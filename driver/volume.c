// SPDX-License-Identifier: GPL-2.0
/* Volume : montage, verification, verrouillage, demontage, retrait du disque. */
#include "fsd.h"
#include "openxfs_ioctl.h"

NTSTATUS
init_fcb(struct fcb *fcb, struct vcb *vcb, enum fcb_kind kind)
{
	RtlZeroMemory(fcb, sizeof(*fcb));
	fcb->lock = FsRtlAllocateFileLock(NULL, NULL);
	if (!fcb->lock)
		return STATUS_INSUFFICIENT_RESOURCES;
	ExInitializeResourceLite(&fcb->resource);
	ExInitializeResourceLite(&fcb->paging);
	ExInitializeFastMutex(&fcb->mutex);
	fcb->header.NodeTypeCode = 0x5846;	/* « XF » */
	fcb->header.NodeByteSize = sizeof(*fcb);
	fcb->header.Resource = &fcb->resource;
	fcb->header.PagingIoResource = &fcb->paging;
	fcb->header.IsFastIoPossible = kind == FCB_FILE ? FastIoIsPossible :
			FastIoIsNotPossible;
	FsRtlSetupAdvancedHeader(&fcb->header, &fcb->mutex);
	fcb->vcb = vcb;
	fcb->kind = kind;
	ExInitializeResourceLite(&fcb->map_lock);
	InitializeListHead(&fcb->link);
	InitializeListHead(&fcb->names);
	return STATUS_SUCCESS;
}

static void
uninit_fcb(struct fcb *fcb)
{
	FsRtlTeardownPerStreamContexts(&fcb->header);
	FsRtlFreeFileLock(fcb->lock);
	ExDeleteResourceLite(&fcb->resource);
	ExDeleteResourceLite(&fcb->paging);
	ExDeleteResourceLite(&fcb->map_lock);
}

static void
do_iput(void *arg)
{
	xc_iput(arg);
}

void
put_fcb(struct fcb *fcb)
{
	if (--fcb->opens || fcb->kind == FCB_VOLUME)
		return;
	RemoveEntryList(&fcb->link);
	map_cut(fcb, 0);		/* rend la place promise */
	if (fcb->ip)
		core_run(do_iput, fcb->ip);
	fsd_free(fcb->map);
	uninit_fcb(fcb);
	ExFreePoolWithTag(fcb, TAG_FSD);
}

struct fcb *
find_fcb(struct vcb *vcb, uint64_t ino)
{
	PLIST_ENTRY	e;
	struct fcb	*fcb;

	for (e = vcb->fcbs.Flink; e != &vcb->fcbs; e = e->Flink) {
		fcb = CONTAINING_RECORD(e, struct fcb, link);
		if (fcb->st.ino == ino)
			return fcb;
	}
	return NULL;
}

/* --- Montage --- */

struct mount_job {
	struct vcb	*vcb;
	int		error, replayed;
};

static void
do_mount(void *arg)
{
	struct mount_job	*job = arg;
	struct xc_disk		disk = {
		.read	= read_for_core,
		.ctx	= job->vcb,
		.size	= job->vcb->size,
		.write	= job->vcb->writable ? write_for_core : NULL,
		.flush	= job->vcb->writable ? flush_for_core : NULL,
	};

	job->error = xc_mount(&disk, &job->vcb->vol, &job->replayed);
	if (job->error) {
		job->vcb->vol = NULL;
		job->vcb->writable = FALSE;
		return;
	}
	xc_get_info(job->vcb->vol, &job->vcb->info);
	job->vcb->writable = job->vcb->writable && xc_writable(job->vcb->vol);
}

static void
do_umount(void *arg)
{
	struct vcb	*vcb = arg;

	free_indexes(vcb);
	if (vcb->vol)
		xc_umount(vcb->vol);		/* journalise, puis le laisse vide */
	vcb->vol = NULL;
	vcb->dirty = FALSE;
}

/*
 * Rendre le volume : apres cela, le coeur n'ecrira plus rien sur ce disque, et les
 * fichiers encore ouverts ne sont plus lisibles. vcb->lock exclusif.
 */
static void
close_core(struct vcb *vcb)
{
	PLIST_ENTRY	e;
	struct fcb	*fcb;

	for (e = vcb->fcbs.Flink; e != &vcb->fcbs; e = e->Flink) {
		fcb = CONTAINING_RECORD(e, struct fcb, link);
		ExAcquireResourceExclusiveLite(&fcb->map_lock, TRUE);
		fcb->mapped = FALSE;
		map_cut(fcb, 0);
		if (fcb->ip)
			core_run(do_iput, fcb->ip);
		fcb->ip = NULL;
		ExReleaseResourceLite(&fcb->map_lock);
	}
	core_run(do_umount, vcb);
}

static PVPB
alloc_vpb(void)
{
	/* etiquette de Windows : c'est lui qui le liberera */
	PVPB	vpb = ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(VPB), ' bpV');

	if (vpb)
		RtlZeroMemory(vpb, sizeof(VPB));
	return vpb;
}

static void
free_vcb(struct vcb *vcb)
{
	core_run(do_umount, vcb);
	if (vcb->notify_sync)
		FsRtlNotifyUninitializeSync(&vcb->notify_sync);
	if (vcb->volume.lock)
		uninit_fcb(&vcb->volume);
	if (vcb->super)
		ExFreePoolWithTag(vcb->super, TAG_FSD);
	if (vcb->spare_vpb)
		ExFreePoolWithTag(vcb->spare_vpb, ' bpV');
	ExDeleteResourceLite(&vcb->lock);
	ObDereferenceObject(vcb->target);
	IoDeleteDevice(vcb->device);
}

static void
set_label(struct vcb *vcb)
{
	WCHAR	label[NAME_CHARS];
	ULONG	chars, *uuid = (ULONG *)vcb->info.uuid;

	/* l'etiquette XFS (12 octets) tient toujours dans celle du VPB (32) */
	chars = name_to_utf16(vcb->info.label, (ULONG)strlen(vcb->info.label), label);
	vcb->vpb->VolumeLabelLength = (USHORT)(chars * sizeof(WCHAR));
	RtlCopyMemory(vcb->vpb->VolumeLabel, label, chars * sizeof(WCHAR));
	vcb->vpb->SerialNumber = uuid[0] ^ uuid[1] ^ uuid[2] ^ uuid[3];
}

struct label_job {
	struct vcb	*vcb;
	char		label[13];
	int		error;
};

static void
do_label(void *arg)
{
	struct label_job	*job = arg;

	job->error = -EIO;
	if (!job->vcb->vol)
		return;
	job->error = xc_set_label(job->vcb->vol, job->label);
	job->vcb->dirty = TRUE;
}

/* Renommer le volume : la seule chose qui se change ici */
NTSTATUS
fsd_set_volume(PDEVICE_OBJECT dev, PIRP irp, BOOLEAN *sent)
{
	PIO_STACK_LOCATION		sp = SP(irp);
	struct vcb			*vcb = dev->DeviceExtension;
	PFILE_FS_LABEL_INFORMATION	info = irp->AssociatedIrp.SystemBuffer;
	ULONG				max = sp->Parameters.SetVolume.Length;
	struct label_job		job = { vcb };
	char				utf8[32 * 3];
	NTSTATUS			status;
	LONG				len;

	UNREFERENCED_PARAMETER(sent);
	if (dev == global.device || !info || !FCB(sp->FileObject) ||
	    sp->Parameters.SetVolume.FsInformationClass != FileFsLabelInformation)
		return STATUS_INVALID_PARAMETER;
	if (max < FIELD_OFFSET(FILE_FS_LABEL_INFORMATION, VolumeLabel) ||
	    (info->VolumeLabelLength & 1) ||
	    info->VolumeLabelLength > max - FIELD_OFFSET(FILE_FS_LABEL_INFORMATION, VolumeLabel))
		return STATUS_INVALID_PARAMETER;
	if (info->VolumeLabelLength > 12 * sizeof(WCHAR))
		return STATUS_INVALID_VOLUME_LABEL;
	len = name_to_utf8(info->VolumeLabel, info->VolumeLabelLength / sizeof(WCHAR), utf8);
	if (len < 0 || len > 12)
		return STATUS_INVALID_VOLUME_LABEL;
	RtlCopyMemory(job.label, utf8, len);
	status = check_volume(vcb);
	if (!NT_SUCCESS(status))
		return status;
	if (!vcb->writable)
		return STATUS_MEDIA_WRITE_PROTECTED;

	ExAcquireResourceExclusiveLite(&vcb->lock, TRUE);
	status = core_run(do_label, &job);
	if (NT_SUCCESS(status))
		status = core_status(job.error);
	if (NT_SUCCESS(status)) {
		RtlCopyMemory(vcb->info.label, job.label, sizeof(job.label));
		set_label(vcb);
	}
	ExReleaseResourceLite(&vcb->lock);
	return NT_SUCCESS(status) ? commit(vcb, TRUE) : status;
}

/* Le disque et le driver savent-ils tous deux ecrire ce volume ? */
static BOOLEAN
can_write(struct vcb *vcb, const UCHAR *super)
{
	ULONG	block = (ULONG)super[4] << 24 | super[5] << 16 | super[6] << 8 | super[7];
	ULONG	sector = super[102] << 8 | super[103];

	return !global.read_only && block >= vcb->sector && sector >= vcb->sector &&
	       NT_SUCCESS(disk_ioctl(vcb->target, IOCTL_DISK_IS_WRITABLE, NULL, 0, NULL, 0));
}

/* Une cle ou un disque externe peut partir a tout moment. */
static BOOLEAN
can_vanish(struct vcb *vcb)
{
	STORAGE_HOTPLUG_INFO	info;

	if (vcb->target->Characteristics & FILE_REMOVABLE_MEDIA)
		return TRUE;
	return NT_SUCCESS(disk_ioctl(vcb->target, IOCTL_STORAGE_GET_HOTPLUG_INFO, NULL, 0,
				     &info, sizeof(info))) &&
	       (info.MediaRemovable || info.MediaHotplug || info.DeviceHotplug);
}

static NTSTATUS
mount_volume(PIO_STACK_LOCATION sp)
{
	PDEVICE_OBJECT		target = sp->Parameters.MountVolume.DeviceObject;
	PVPB			vpb = sp->Parameters.MountVolume.Vpb;
	GET_LENGTH_INFORMATION	length;
	DISK_GEOMETRY		geometry;
	struct mount_job	job;
	PDEVICE_OBJECT		device;
	struct vcb		*vcb;
	PUCHAR			super;
	NTSTATUS		status;
	KIRQL			irql;

	status = disk_ioctl(target, IOCTL_DISK_GET_DRIVE_GEOMETRY, NULL, 0,
			    &geometry, sizeof(geometry));
	if (!NT_SUCCESS(status))
		return status;
	if (geometry.BytesPerSector < 512 || geometry.BytesPerSector > 32768 ||
	    (geometry.BytesPerSector & (geometry.BytesPerSector - 1)))
		return STATUS_UNRECOGNIZED_VOLUME;
	status = disk_ioctl(target, IOCTL_DISK_GET_LENGTH_INFO, NULL, 0,
			    &length, sizeof(length));
	if (!NT_SUCCESS(status))
		return STATUS_UNRECOGNIZED_VOLUME;

	super = ExAllocatePoolWithTag(NonPagedPoolNx, geometry.BytesPerSector, TAG_FSD);
	if (!super)
		return STATUS_INSUFFICIENT_RESOURCES;
	status = disk_read(target, geometry.BytesPerSector, super,
			   geometry.BytesPerSector, 0);
	if (NT_SUCCESS(status) && RtlCompareMemory(super, "XFSB", 4) != 4)
		status = STATUS_UNRECOGNIZED_VOLUME;
	if (NT_SUCCESS(status))
		status = IoCreateDevice(global.driver, sizeof(*vcb), NULL,
				FILE_DEVICE_DISK_FILE_SYSTEM, 0, FALSE, &device);
	if (!NT_SUCCESS(status)) {
		ExFreePoolWithTag(super, TAG_FSD);
		return status;
	}

	device->StackSize = target->StackSize + 1;
	device->AlignmentRequirement = target->AlignmentRequirement;
	vcb = device->DeviceExtension;
	RtlZeroMemory(vcb, sizeof(*vcb));
	vcb->device = device;
	vcb->target = target;
	ObReferenceObject(target);
	vcb->vpb = vpb;
	vcb->sector = geometry.BytesPerSector;
	vcb->size = length.Length.QuadPart;
	vcb->super = super;
	ExInitializeResourceLite(&vcb->lock);
	InitializeListHead(&vcb->fcbs);
	InitializeListHead(&vcb->notify);
	InitializeListHead(&vcb->link);
	vcb->writable = can_write(vcb, super);
	if (can_vanish(vcb))
		vcb->flags |= VCB_HOTPLUG;
	vcb->has_trim = disk_has_trim(target);
	vcb->trim_on_delete = vcb->has_trim && !global.no_trim;
	vcb->spare_vpb = alloc_vpb();
	status = init_fcb(&vcb->volume, vcb, FCB_VOLUME);
	if (NT_SUCCESS(status) && !vcb->spare_vpb)
		status = STATUS_INSUFFICIENT_RESOURCES;
	if (NT_SUCCESS(status)) {
		__try {			/* leve une exception faute de memoire */
			FsRtlNotifyInitializeSync(&vcb->notify_sync);
		} __except (EXCEPTION_EXECUTE_HANDLER) {
			vcb->notify_sync = NULL;
			status = STATUS_INSUFFICIENT_RESOURCES;
		}
	}
	if (NT_SUCCESS(status)) {
		job.vcb = vcb;
		job.error = 0;
		status = core_run(do_mount, &job);
	}
	if (!NT_SUCCESS(status)) {
		free_vcb(vcb);
		return status;
	}
	vcb->volume.header.AllocationSize.QuadPart =
		vcb->volume.header.FileSize.QuadPart =
		vcb->volume.header.ValidDataLength.QuadPart = vcb->size;

	/*
	 * XFS, mais illisible : monter quand meme, sans contenu. Sinon Windows
	 * proposerait de formater le volume.
	 */
	if (job.error) {
		vcb->bad = core_status(job.error);
		if (NT_SUCCESS(vcb->bad))
			vcb->bad = STATUS_DISK_CORRUPT_ERROR;
		RtlCopyMemory(vcb->info.uuid, super + 32, 16);
		RtlCopyMemory(vcb->info.label, super + 108, 12);
		vcb->info.block_size = 4096;
		vcb->info.total_blocks = vcb->size / 4096;
		DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL,
			   "openxfs: volume XFS illisible, erreur %d\n", job.error);
	}
	set_label(vcb);

	ExAcquireResourceExclusiveLite(&global.lock, TRUE);
	InsertTailList(&global.vcbs, &vcb->link);
	ExReleaseResourceLite(&global.lock);

	/* une reference de plus : le VPB nous appartient jusqu'a la fin */
	IoAcquireVpbSpinLock(&irql);
	vpb->DeviceObject = device;
	vpb->ReferenceCount++;
	IoReleaseVpbSpinLock(irql);
	vpb->RealDevice->Flags &= ~DO_VERIFY_VOLUME;
	device->Flags &= ~DO_DEVICE_INITIALIZING;
	return STATUS_SUCCESS;
}

/* --- Demontage --- */

static void
purge(struct vcb *vcb)
{
	PLIST_ENTRY	e, next;
	struct fcb	*fcb;

	for (e = vcb->fcbs.Flink; e != &vcb->fcbs; e = next) {
		fcb = CONTAINING_RECORD(e, struct fcb, link);
		fcb->opens++;		/* la purge peut fermer des fichiers */
		if (fcb->section.ImageSectionObject)
			MmFlushImageSection(&fcb->section, MmFlushForWrite);
		if (fcb->section.DataSectionObject)
			CcPurgeCacheSection(&fcb->section, NULL, 0, FALSE);
		next = e->Flink;
		put_fcb(fcb);
	}
}

/* Plus aucun acces par ce volume ; la suite passera par un nouveau montage. */
void
dismount(struct vcb *vcb)
{
	PDEVICE_OBJECT	real = vcb->vpb->RealDevice;
	PLIST_ENTRY	e;
	KIRQL		irql;

	if (vcb->flags & VCB_DISMOUNTED)
		return;
	flush_volume(vcb);
	IoAcquireVpbSpinLock(&irql);
	vcb->flags |= VCB_DISMOUNTED;
	if (real->Vpb == vcb->vpb) {
		vcb->spare_vpb->Type = IO_TYPE_VPB;
		vcb->spare_vpb->Size = sizeof(VPB);
		vcb->spare_vpb->RealDevice = real;
		vcb->spare_vpb->Flags = vcb->vpb->Flags & VPB_REMOVE_PENDING;
		real->Vpb = vcb->spare_vpb;
		vcb->spare_vpb = NULL;
	}
	vcb->vpb->Flags &= ~(VPB_MOUNTED | VPB_LOCKED);
	vcb->vpb->Flags |= VPB_PERSISTENT;
	IoReleaseVpbSpinLock(irql);

	for (e = vcb->fcbs.Flink; e != &vcb->fcbs; e = e->Flink)
		CONTAINING_RECORD(e, struct fcb, link)->header.IsFastIoPossible =
			FastIoIsNotPossible;
	purge(vcb);
	/* avant qu'un nouveau montage lise le disque */
	close_core(vcb);
}

/*
 * Libere un volume demonte dont plus rien ne se sert. busy : references au VPB
 * tenues par l'operation en cours (1 pour une ouverture ou une fermeture).
 */
BOOLEAN
try_delete_vcb(struct vcb *vcb, LONG busy)
{
	PVPB	vpb;
	BOOLEAN	gone = FALSE, free_vpb = FALSE;
	KIRQL	irql;

	ExAcquireResourceExclusiveLite(&global.lock, TRUE);
	IoAcquireVpbSpinLock(&irql);
	vpb = vcb->vpb;
	if ((vcb->flags & VCB_DISMOUNTED) && !vcb->opens &&
	    vpb->ReferenceCount == (ULONG)busy + 1) {
		gone = TRUE;
		vpb->DeviceObject = NULL;
		vpb->ReferenceCount--;
		if (vpb->RealDevice->Vpb != vpb) {
			/* sinon Windows le liberera avec la derniere reference */
			free_vpb = !vpb->ReferenceCount;
			vpb->Flags &= ~VPB_PERSISTENT;
		}
	}
	IoReleaseVpbSpinLock(irql);
	if (free_vpb)
		ExFreePool(vpb);
	if (gone) {
		RemoveEntryList(&vcb->link);
		free_vcb(vcb);
	}
	ExReleaseResourceLite(&global.lock);
	return gone;
}

/* Le disque est-il toujours celui qui a ete monte ? Sans verrou. */
NTSTATUS
check_volume(struct vcb *vcb)
{
	PDEVICE_OBJECT	real = vcb->vpb->RealDevice;
	NTSTATUS	status;

	if (!(vcb->flags & VCB_DISMOUNTED) && (real->Flags & DO_VERIFY_VOLUME)) {
		status = IoVerifyVolume(real, FALSE);
		if (!NT_SUCCESS(status) && !(vcb->flags & VCB_DISMOUNTED))
			return status;
	}
	return vcb->flags & VCB_DISMOUNTED ? STATUS_VOLUME_DISMOUNTED : STATUS_SUCCESS;
}

/*
 * Tout le superbloc : Linux le modifie a chaque montage, et un disque revenu avec
 * un autre contenu doit etre relu.
 */
BOOLEAN
same_disk(struct vcb *vcb)
{
	PDEVICE_OBJECT	real = vcb->vpb->RealDevice;
	PVOID		now = ExAllocatePoolWithTag(NonPagedPoolNx, vcb->sector, TAG_FSD);
	BOOLEAN		same = FALSE;

	if (!now)
		return FALSE;
	if (NT_SUCCESS(disk_read(vcb->target, vcb->sector, now, vcb->sector, 0)))
		same = RtlCompareMemory(now, vcb->super, vcb->sector) == vcb->sector;
	ExFreePoolWithTag(now, TAG_FSD);
	if (same)
		real->Flags &= ~DO_VERIFY_VOLUME;
	else
		vcb->flags |= VCB_LOST;
	return same;
}

struct verify_job {
	struct vcb	*vcb;
	BOOLEAN		same;
};

static void
do_verify(void *arg)
{
	struct verify_job	*job = arg;

	job->same = same_disk(job->vcb);
}

static NTSTATUS
verify_volume(struct vcb *vcb)
{
	PDEVICE_OBJECT	real = vcb->vpb->RealDevice;
	struct verify_job job = { vcb, FALSE };
	NTSTATUS	status = STATUS_SUCCESS;

	ExAcquireResourceExclusiveLite(&vcb->lock, TRUE);
	if (vcb->flags & VCB_DISMOUNTED) {
		status = STATUS_WRONG_VOLUME;
	} else if (real->Flags & DO_VERIFY_VOLUME) {
		status = core_run(do_verify, &job);
		if (NT_SUCCESS(status) && !job.same) {
			dismount(vcb);
			status = STATUS_WRONG_VOLUME;
		}
	}
	ExReleaseResourceLite(&vcb->lock);
	return status;
}

/* --- Verrouillage --- */

static NTSTATUS
lock_volume(struct vcb *vcb, PFILE_OBJECT file)
{
	NTSTATUS	status;
	KIRQL		irql;

	/* file : seul fichier ouvert permis */
	if ((vcb->flags & (VCB_LOCKED | VCB_DISMOUNTED)) ||
	    vcb->handles > (file ? 1 : 0))
		return STATUS_ACCESS_DENIED;
	/* un outil doit trouver le disque a jour, journal vide */
	status = flush_volume(vcb);
	if (!NT_SUCCESS(status))
		return status;
	purge(vcb);
	close_core(vcb);
	vcb->flags |= VCB_LOCKED;
	vcb->locker = file;
	IoAcquireVpbSpinLock(&irql);
	vcb->vpb->Flags |= VPB_LOCKED;
	IoReleaseVpbSpinLock(irql);
	return STATUS_SUCCESS;
}

void
unlock_volume(struct vcb *vcb)
{
	struct mount_job job = { .vcb = vcb };
	KIRQL		irql;

	vcb->flags &= ~VCB_LOCKED;
	vcb->locker = NULL;
	IoAcquireVpbSpinLock(&irql);
	vcb->vpb->Flags &= ~VPB_LOCKED;
	IoReleaseVpbSpinLock(irql);
	if (vcb->flags & VCB_DISMOUNTED)
		return;
	/* autre contenu, ou fichiers encore tenus par le cache : tout reprendre */
	if ((vcb->flags & VCB_REWRITTEN) || !IsListEmpty(&vcb->fcbs)) {
		dismount(vcb);
		return;
	}
	if (vcb->bad)
		return;
	vcb->writable = can_write(vcb, vcb->super);
	if (!NT_SUCCESS(core_run(do_mount, &job)) || job.error)
		dismount(vcb);
}

/* --- IRP_MJ_FILE_SYSTEM_CONTROL --- */

struct link_job {
	struct fcb		*fcb;
	REPARSE_DATA_BUFFER	*r;
	ULONG			size;
	int			error;
};

static void
do_read_link(void *arg)
{
	struct link_job	*job = arg;

	job->error = job->fcb->ip ? read_reparse(job->fcb->ip, job->r, &job->size) : -EIO;
}

static NTSTATUS
get_reparse(struct fcb *fcb, PIRP irp, ULONG max)
{
	PVOID		out = irp->AssociatedIrp.SystemBuffer;
	struct link_job	job = { fcb };
	NTSTATUS	status;
	ULONG		size;

	if (fcb->kind != FCB_LINK)
		return STATUS_NOT_A_REPARSE_POINT;
	job.r = fsd_alloc(REPARSE_MAX);
	if (!job.r)
		return STATUS_INSUFFICIENT_RESOURCES;
	status = core_run(do_read_link, &job);
	if (NT_SUCCESS(status))
		status = core_status(job.error);
	if (NT_SUCCESS(status)) {
		size = job.size;
		if (max < REPARSE_DATA_BUFFER_HEADER_SIZE) {
			status = STATUS_BUFFER_TOO_SMALL;
		} else {
			irp->IoStatus.Information = min(size, max);
			RtlCopyMemory(out, job.r, irp->IoStatus.Information);
			if (size > max)
				status = STATUS_BUFFER_OVERFLOW;
		}
	}
	fsd_free(job.r);
	return status;
}

static NTSTATUS
change_reparse(struct vcb *vcb, PIRP irp, PIO_STACK_LOCATION sp, BOOLEAN set)
{
	REPARSE_DATA_BUFFER	*r = irp->AssociatedIrp.SystemBuffer;
	ULONG			len = sp->Parameters.FileSystemControl.InputBufferLength;

	if (!vcb->writable)
		return STATUS_MEDIA_WRITE_PROTECTED;
	if (!r || len < REPARSE_DATA_BUFFER_HEADER_SIZE ||
	    len < REPARSE_DATA_BUFFER_HEADER_SIZE + (ULONG)r->ReparseDataLength)
		return STATUS_IO_REPARSE_DATA_INVALID;
	return set ? set_reparse(vcb, sp->FileObject, r, len) :
			delete_reparse(vcb, sp->FileObject, r->ReparseTag);
}

static NTSTATUS
user_fsctl(struct vcb *vcb, PIRP irp, PIO_STACK_LOCATION sp)
{
	PFILE_OBJECT	file = sp->FileObject;
	struct fcb	*fcb = FCB(file);
	ULONG		code = sp->Parameters.FileSystemControl.FsControlCode;
	ULONG		max = sp->Parameters.FileSystemControl.OutputBufferLength;
	NTSTATUS	status = STATUS_SUCCESS;

	if (!fcb)
		return STATUS_INVALID_PARAMETER;
	switch (code) {
	case FSCTL_GET_REPARSE_POINT:
		return get_reparse(fcb, irp, max);
	case FSCTL_IS_VOLUME_MOUNTED:
		return vcb->flags & VCB_DISMOUNTED ? STATUS_VOLUME_DISMOUNTED :
				STATUS_SUCCESS;
	case FSCTL_IS_VOLUME_DIRTY:
		if (max < sizeof(ULONG) || !irp->AssociatedIrp.SystemBuffer)
			return STATUS_INVALID_PARAMETER;
		*(PULONG)irp->AssociatedIrp.SystemBuffer = 0;
		irp->IoStatus.Information = sizeof(ULONG);
		return STATUS_SUCCESS;
	case FSCTL_SET_REPARSE_POINT:
		return change_reparse(vcb, irp, sp, TRUE);
	case FSCTL_DELETE_REPARSE_POINT:
		return change_reparse(vcb, irp, sp, FALSE);
	case FSCTL_GET_VOLUME_BITMAP:
	case FSCTL_GET_RETRIEVAL_POINTERS:
	case FSCTL_MOVE_FILE:
	case FSCTL_OPENXFS_TRIM:
		return space_fsctl(vcb, irp, sp);
	case FSCTL_SET_SPARSE:
		/* un fichier XFS peut toujours avoir des trous */
		return !vcb->writable ? STATUS_MEDIA_WRITE_PROTECTED :
		       fcb->kind == FCB_FILE ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
	case FSCTL_SET_COMPRESSION:
	case FSCTL_SET_ZERO_DATA:
		return vcb->writable ? STATUS_INVALID_DEVICE_REQUEST :
				STATUS_MEDIA_WRITE_PROTECTED;
	case FSCTL_LOCK_VOLUME:
	case FSCTL_UNLOCK_VOLUME:
	case FSCTL_DISMOUNT_VOLUME:
	case FSCTL_ALLOW_EXTENDED_DASD_IO:
		break;
	default:
		return STATUS_INVALID_DEVICE_REQUEST;
	}

	if (fcb->kind != FCB_VOLUME)
		return STATUS_INVALID_PARAMETER;
	/* previent les programmes qui gardent un dossier ouvert ; sans verrou */
	if (code == FSCTL_LOCK_VOLUME)
		FsRtlNotifyVolumeEvent(file, FSRTL_VOLUME_LOCK);
	else if (code == FSCTL_DISMOUNT_VOLUME)
		FsRtlNotifyVolumeEvent(file, FSRTL_VOLUME_DISMOUNT);

	ExAcquireResourceExclusiveLite(&vcb->lock, TRUE);
	switch (code) {
	case FSCTL_LOCK_VOLUME:
		status = lock_volume(vcb, file);
		break;
	case FSCTL_UNLOCK_VOLUME:
		if (vcb->locker == file)
			unlock_volume(vcb);
		else
			status = STATUS_NOT_LOCKED;
		break;
	case FSCTL_DISMOUNT_VOLUME:
		if (vcb->flags & VCB_DISMOUNTED)
			status = STATUS_VOLUME_DISMOUNTED;
		else if ((vcb->flags & VCB_LOCKED) && vcb->locker != file)
			status = STATUS_ACCESS_DENIED;
		else
			dismount(vcb);
		break;
	}
	ExReleaseResourceLite(&vcb->lock);

	if (code == FSCTL_LOCK_VOLUME && !NT_SUCCESS(status))
		FsRtlNotifyVolumeEvent(file, FSRTL_VOLUME_LOCK_FAILED);
	else if (code == FSCTL_UNLOCK_VOLUME && NT_SUCCESS(status))
		FsRtlNotifyVolumeEvent(file, FSRTL_VOLUME_UNLOCK);
	return status;
}

NTSTATUS
fsd_fsctl(PDEVICE_OBJECT dev, PIRP irp, BOOLEAN *sent)
{
	PIO_STACK_LOCATION	sp = SP(irp);

	UNREFERENCED_PARAMETER(sent);
	switch (sp->MinorFunction) {
	case IRP_MN_MOUNT_VOLUME:
		return dev == global.device ? mount_volume(sp) :
				STATUS_INVALID_DEVICE_REQUEST;
	case IRP_MN_VERIFY_VOLUME:
		return dev != global.device ? verify_volume(dev->DeviceExtension) :
				STATUS_INVALID_DEVICE_REQUEST;
	case IRP_MN_USER_FS_REQUEST:
	case IRP_MN_KERNEL_CALL:
		return dev != global.device ?
				user_fsctl(dev->DeviceExtension, irp, sp) :
				STATUS_INVALID_DEVICE_REQUEST;
	default:
		return STATUS_INVALID_DEVICE_REQUEST;
	}
}

/* --- IRP_MJ_PNP : le disque part, ou Windows demande s'il peut partir --- */

static NTSTATUS NTAPI
pnp_done(PDEVICE_OBJECT dev, PIRP irp, PVOID event)
{
	UNREFERENCED_PARAMETER(dev);
	UNREFERENCED_PARAMETER(irp);
	KeSetEvent(event, IO_NO_INCREMENT, FALSE);
	return STATUS_MORE_PROCESSING_REQUIRED;
}

static NTSTATUS
send_and_wait(PDEVICE_OBJECT target, PIRP irp)
{
	KEVENT	event;

	KeInitializeEvent(&event, NotificationEvent, FALSE);
	IoCopyCurrentIrpStackLocationToNext(irp);
	IoSetCompletionRoutine(irp, pnp_done, &event, TRUE, TRUE, TRUE);
	(void)IoCallDriver(target, irp);
	KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, NULL);
	return irp->IoStatus.Status;
}

NTSTATUS
fsd_pnp(PDEVICE_OBJECT dev, PIRP irp, BOOLEAN *sent)
{
	struct vcb	*vcb = dev->DeviceExtension;
	NTSTATUS	status;

	if (dev == global.device)
		return STATUS_INVALID_DEVICE_REQUEST;

	switch (SP(irp)->MinorFunction) {
	case IRP_MN_QUERY_REMOVE_DEVICE:	/* « Ejecter » */
		ExAcquireResourceExclusiveLite(&vcb->lock, TRUE);
		status = vcb->flags & VCB_DISMOUNTED ? STATUS_SUCCESS :
				lock_volume(vcb, NULL);
		ExReleaseResourceLite(&vcb->lock);
		if (!NT_SUCCESS(status))
			return status;
		status = send_and_wait(vcb->target, irp);
		ExAcquireResourceExclusiveLite(&vcb->lock, TRUE);
		if (NT_SUCCESS(status))
			dismount(vcb);
		else if ((vcb->flags & VCB_LOCKED) && !vcb->locker)
			unlock_volume(vcb);
		ExReleaseResourceLite(&vcb->lock);
		try_delete_vcb(vcb, 0);
		return status;

	case IRP_MN_SURPRISE_REMOVAL:		/* disque arrache */
	case IRP_MN_REMOVE_DEVICE:
		status = send_and_wait(vcb->target, irp);
		ExAcquireResourceExclusiveLite(&vcb->lock, TRUE);
		vcb->flags |= VCB_LOST;		/* il n'y a plus ou ecrire */
		dismount(vcb);
		ExReleaseResourceLite(&vcb->lock);
		try_delete_vcb(vcb, 0);
		return status;

	default:
		*sent = TRUE;
		IoSkipCurrentIrpStackLocation(irp);
		return IoCallDriver(vcb->target, irp);
	}
}
