// SPDX-License-Identifier: GPL-2.0
/* Volume: mount, verification, locking, dismount, removal of the disk. */
#include "fsd.h"
#include "other_system.h"
#include "xfsfsd_ioctl.h"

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
	ExInitializeFastMutex(&fcb->lost_lock);
	fcb->header.NodeTypeCode = 0x5846;	/* "XF" */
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
	InitializeListHead(&fcb->same);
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
	unlist_fcb(fcb);
	map_cut(fcb, 0);		/* gives back the promised space */
	if (fcb->ip)
		core_run(do_iput, fcb->ip);
	fsd_free(fcb->map);
	uninit_fcb(fcb);
	ExFreePoolWithTag(fcb, TAG_FSD);
}

/* Windows keeps many files open for its cache, long after their close. */
#define INO_BUCKETS	4096

static PLIST_ENTRY
bucket(struct vcb *vcb, uint64_t ino)
{
	return &vcb->by_ino[(ino * 0x9e3779b97f4a7c15ULL) >> 52];
}

/* fcb->st.ino is known. vcb->lock exclusive. */
void
list_fcb(struct fcb *fcb)
{
	InsertTailList(&fcb->vcb->fcbs, &fcb->link);
	InsertHeadList(bucket(fcb->vcb, fcb->st.ino), &fcb->same);
}

/* Its inode number is free, or it goes away. */
void
unlist_fcb(struct fcb *fcb)
{
	RemoveEntryList(&fcb->link);
	InitializeListHead(&fcb->link);
	RemoveEntryList(&fcb->same);
	InitializeListHead(&fcb->same);
}

struct fcb *
find_fcb(struct vcb *vcb, uint64_t ino)
{
	PLIST_ENTRY	head = bucket(vcb, ino), e;
	struct fcb	*fcb;

	for (e = head->Flink; e != head; e = e->Flink) {
		fcb = CONTAINING_RECORD(e, struct fcb, same);
		if (fcb->st.ino == ino)
			return fcb;
	}
	return NULL;
}

/* --- Mount --- */

struct mount_job {
	struct vcb	*vcb;
	int		error, replayed;
};

/*
 * Not saved on the disk: like Linux, the next mount finds the damage again. A volume that was
 * only unplugged is not damaged: its journal is replayed.
 */
static void
set_damaged(void *ctx)
{
	struct vcb	*vcb = ctx;

	if (!vcb->damaged)
		DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL,
			   "xfsfsd: damaged XFS volume, to be repaired\n");
	vcb->damaged = TRUE;
}

/* Mounts the volume without writing, to see if XFS knows the parts that BitLocker keeps. */
static BOOLEAN
is_exposed(struct vcb *vcb, struct xc_disk disk)
{
	struct xc_vol	*vol;
	int		replayed, known;

	disk.write = NULL;
	disk.flush = NULL;
	if (xc_mount(&disk, &vol, &replayed))
		return FALSE;		/* the real mount gives the error */
	known = xc_reserved(vol, vcb->areas, vcb->nr_areas);
	xc_umount(vol);
	return known != 1;
}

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
		.damaged = set_damaged,
	};

	struct mask_job		mask = { job->vcb, FALSE, STATUS_SUCCESS };

	if (job->vcb->writable && (job->vcb->exposed ||
				   (job->vcb->nr_areas && is_exposed(job->vcb, disk)))) {
		DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL,
			   "xfsfsd: not made for BitLocker, read-only\n");
		job->vcb->exposed = TRUE;
		job->vcb->writable = FALSE;
		disk.write = NULL;
		disk.flush = NULL;
	}
	/* the machine stopped while BitLocker was being turned on: the superblock comes back */
	if (job->vcb->masked && !job->vcb->mask_owner && job->vcb->writable)
		do_mask(&mask);
	job->error = xc_mount(&disk, &job->vcb->vol, &job->replayed);
	if (job->error) {
		job->vcb->vol = NULL;
		job->vcb->writable = FALSE;
		return;
	}
	xc_get_info(job->vcb->vol, &job->vcb->info);
	job->vcb->writable = job->vcb->writable && xc_writable(job->vcb->vol);
}

struct umount_job {
	struct vcb	*vcb;
	BOOLEAN		busy;
};

static void
do_umount(void *arg)
{
	struct umount_job	*job = arg;
	struct vcb		*vcb = job->vcb;

	job->busy = vcb->trimming;
	if (job->busy)
		return;
	free_indexes(vcb);
	if (vcb->vol)
		xc_umount(vcb->vol);		/* writes the journal, then leaves it empty */
	vcb->vol = NULL;
	vcb->dirty = FALSE;
}

/* The disk can receive another content as soon as this returns: no TRIM may still be on its way. */
static void
umount_core(struct vcb *vcb)
{
	struct umount_job	job = { vcb, FALSE };

	for (;;) {
		if (!NT_SUCCESS(core_run(do_umount, &job)) || !job.busy)
			return;
		KeWaitForSingleObject(&vcb->trim_idle, Executive, KernelMode, FALSE, NULL);
	}
}

/*
 * Give the volume back: after this, the core writes nothing more to this disk, and the files
 * that are still open can't be read any more. vcb->lock exclusive.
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
	umount_core(vcb);
}

static PVPB
alloc_vpb(void)
{
	/* Windows tag: Windows is the one that frees it */
	PVPB	vpb = ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(VPB), ' bpV');

	if (vpb)
		RtlZeroMemory(vpb, sizeof(VPB));
	return vpb;
}

static void
free_vcb(struct vcb *vcb)
{
	umount_core(vcb);
	if (vcb->notify_sync)
		FsRtlNotifyUninitializeSync(&vcb->notify_sync);
	if (vcb->volume.lock)
		uninit_fcb(&vcb->volume);
	if (vcb->by_ino)
		ExFreePoolWithTag(vcb->by_ino, TAG_FSD);
	if (vcb->super)
		ExFreePoolWithTag(vcb->super, TAG_FSD);
	if (vcb->spare_vpb)
		ExFreePoolWithTag(vcb->spare_vpb, ' bpV');
	ExDeleteResourceLite(&vcb->lock);
	luks_free(vcb->crypt);
	ObDereferenceObject(vcb->target);
	IoDeleteDevice(vcb->device);
}

static void
set_label(struct vcb *vcb)
{
	WCHAR	label[NAME_CHARS];
	ULONG	chars, *uuid = (ULONG *)vcb->info.uuid;

	/* the XFS label (12 bytes) always fits in the one of the VPB (32) */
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

/* Rename the volume: the only thing that can be changed here */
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

/* Can both the disk and the driver write this volume? */
static BOOLEAN
can_write(struct vcb *vcb, const UCHAR *super)
{
	ULONG	block = (ULONG)super[4] << 24 | super[5] << 16 | super[6] << 8 | super[7];
	ULONG	sector = super[102] << 8 | super[103];
	NTSTATUS status;

	if (vcb->crypt || global.read_only || block < vcb->sector || sector < vcb->sector)
		return FALSE;
	/* like FAT: another error does not mean that the disk is protected */
	status = vol_ioctl(vcb, IOCTL_DISK_IS_WRITABLE, NULL, 0, NULL, 0);
	trace("writable", status);
	return status != STATUS_MEDIA_WRITE_PROTECTED;
}

/*
 * A USB key or an external disk can leave at any time, except with "Better performance" in the
 * Device Manager: Windows then asks to eject it, and NTFS and FAT write as on an internal disk.
 */
static BOOLEAN
can_vanish(struct vcb *vcb)
{
	STORAGE_HOTPLUG_INFO	info;

	if (!NT_SUCCESS(vol_ioctl(vcb, IOCTL_STORAGE_GET_HOTPLUG_INFO, NULL, 0, &info,
				  sizeof(info))))
		return !!(vcb->target->Characteristics & FILE_REMOVABLE_MEDIA);
	return !info.WriteCacheEnableOverride &&
	       ((vcb->target->Characteristics & FILE_REMOVABLE_MEDIA) || info.MediaRemovable ||
		info.MediaHotplug || info.DeviceHotplug);
}

struct disk_part {
	PDEVICE_OBJECT	dev;
	struct crypt	*crypt;
	ULONG		sector;
};

static int
read_part(void *ctx, void *buf, uint32_t len, uint64_t off)
{
	struct disk_part	*p = ctx;

	return !NT_SUCCESS(p->crypt ? luks_read(p->crypt, p->dev, p->sector, buf, len, off) :
			   disk_read(p->dev, p->sector, buf, len, off));
}

/* Only an old XFS superblock is left: this disk belongs to something else. */
static BOOLEAN
is_replaced(PDEVICE_OBJECT target, struct crypt *crypt, ULONG sector, ULONGLONG size,
	    BOOLEAN suspect)
{
	struct disk_part	part = { target, crypt, sector };
	PUCHAR			buf = ExAllocatePoolWithTag(NonPagedPoolNx, OTHER_SIZE, TAG_FSD);
	const char		*name = NULL;

	if (buf) {
		name = other_system(read_part, &part, buf, size, suspect);
		ExFreePoolWithTag(buf, TAG_FSD);
	}
	if (name)
		DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL,
			   "xfsfsd: old XFS superblock under %s, not mounted\n", name);
	return name != NULL;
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
	struct crypt		*crypt = NULL;
	struct vcb		*vcb;
	PUCHAR			super;
	BOOLEAN			masked = FALSE;
	ULONG			i;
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
	if (NT_SUCCESS(status)) {
		masked = mask_remove(super);
		crypt = luks_claim(vpb->RealDevice, super);
	}
	if (crypt) {
		length.Length.QuadPart = min(length.Length.QuadPart, (LONGLONG)luks_length(crypt));
		status = luks_read(crypt, target, geometry.BytesPerSector, super,
				   geometry.BytesPerSector, 0);
		trace("mount of an unlocked volume", status);
	}
	if (NT_SUCCESS(status) && (RtlCompareMemory(super, "XFSB", 4) != 4 ||
	    is_replaced(target, crypt, geometry.BytesPerSector, length.Length.QuadPart, FALSE)))
		status = STATUS_UNRECOGNIZED_VOLUME;
	if (NT_SUCCESS(status))
		status = IoCreateDevice(global.driver, sizeof(*vcb), NULL,
				FILE_DEVICE_DISK_FILE_SYSTEM, 0, FALSE, &device);
	if (!NT_SUCCESS(status)) {
		luks_free(crypt);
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
	vcb->crypt = crypt;
	vcb->masked = masked;
	vcb->vpb = vpb;
	vcb->sector = geometry.BytesPerSector;
	vcb->size = length.Length.QuadPart;
	vcb->super = super;
	ExInitializeResourceLite(&vcb->lock);
	ExInitializeRundownProtection(&vcb->disk_use);
	KeInitializeEvent(&vcb->trim_idle, NotificationEvent, TRUE);
	InitializeListHead(&vcb->fcbs);
	InitializeListHead(&vcb->notify);
	InitializeListHead(&vcb->link);
	vcb->writable = can_write(vcb, super);
	vcb->exposed = vcb->writable && !find_areas(vcb);
	if (can_vanish(vcb))
		vcb->flags |= VCB_HOTPLUG;
	vcb->has_trim = !crypt && disk_has_trim(target);
	vcb->trim_on_delete = vcb->has_trim && !global.no_trim;
	vcb->spare_vpb = alloc_vpb();
	status = init_fcb(&vcb->volume, vcb, FCB_VOLUME);
	vcb->by_ino = ExAllocatePoolWithTag(NonPagedPoolNx, INO_BUCKETS * sizeof(*vcb->by_ino), TAG_FSD);
	for (i = 0; vcb->by_ino && i < INO_BUCKETS; i++)
		InitializeListHead(&vcb->by_ino[i]);
	if (NT_SUCCESS(status) && (!vcb->spare_vpb || !vcb->by_ino))
		status = STATUS_INSUFFICIENT_RESOURCES;
	if (NT_SUCCESS(status)) {
		__try {			/* raises an exception when out of memory */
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
	if (NT_SUCCESS(status) && job.error && is_replaced(target, crypt, vcb->sector, vcb->size, TRUE))
		status = STATUS_UNRECOGNIZED_VOLUME;
	if (!NT_SUCCESS(status)) {
		free_vcb(vcb);
		return status;
	}
	vcb->volume.header.AllocationSize.QuadPart =
		vcb->volume.header.FileSize.QuadPart =
		vcb->volume.header.ValidDataLength.QuadPart = vcb->size;

	/*
	 * XFS, but unreadable: mount it anyway, without content. Otherwise Windows would
	 * offer to format the volume.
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
			   "xfsfsd: unreadable XFS volume, error %d\n", job.error);
	}
	set_label(vcb);
	/* Windows looks at a disk that arrives by itself */
	vcb->alerted = vcb->damaged;

	ExAcquireResourceExclusiveLite(&global.lock, TRUE);
	InsertTailList(&global.vcbs, &vcb->link);
	ExReleaseResourceLite(&global.lock);

	/* one more reference: the VPB is ours until the end */
	IoAcquireVpbSpinLock(&irql);
	vpb->DeviceObject = device;
	vpb->ReferenceCount++;
	IoReleaseVpbSpinLock(irql);
	vpb->RealDevice->Flags &= ~DO_VERIFY_VOLUME;
	device->Flags &= ~DO_DEVICE_INITIALIZING;
	/* the I/O manager took a reference for us, given back only by itself if a mount fails */
	ObDereferenceObject(target);
	trace("mounted", vcb->bad);
	return STATUS_SUCCESS;
}

/* --- Dismount --- */

static void
purge(struct vcb *vcb)
{
	PLIST_ENTRY	e, next;
	struct fcb	*fcb;

	for (e = vcb->fcbs.Flink; e != &vcb->fcbs; e = next) {
		fcb = CONTAINING_RECORD(e, struct fcb, link);
		fcb->opens++;		/* the purge can close files */
		if (fcb->section.ImageSectionObject)
			MmFlushImageSection(&fcb->section, MmFlushForWrite);
		if (fcb->section.DataSectionObject)
			CcPurgeCacheSection(&fcb->section, NULL, 0, FALSE);
		next = e->Flink;
		put_fcb(fcb);
	}
}

/* No more access through this volume; what follows goes through a new mount. */
void
dismount(struct vcb *vcb)
{
	PDEVICE_OBJECT	real = vcb->vpb->RealDevice;
	PLIST_ENTRY	e;
	KIRQL		irql;

	if (vcb->flags & VCB_DISMOUNTED)
		return;
	/* the last moment when Windows can be told that something could not be written */
	flush_volume(vcb);
	if (vcb->dirty)
		commit(vcb, FALSE);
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
	/* before a new mount reads the disk */
	close_core(vcb);
	luks_erase(vcb->crypt);
}

/* global.lock exclusive. */
static BOOLEAN
delete_if_unused(struct vcb *vcb, LONG busy)
{
	PVPB	vpb;
	BOOLEAN	gone = FALSE, free_vpb = FALSE;
	KIRQL	irql;

	IoAcquireVpbSpinLock(&irql);
	vpb = vcb->vpb;
	if ((vcb->flags & VCB_DISMOUNTED) && !vcb->opens &&
	    vpb->ReferenceCount == (ULONG)busy + 1) {
		gone = TRUE;
		vpb->DeviceObject = NULL;
		vpb->ReferenceCount--;
		if (vpb->RealDevice->Vpb != vpb) {
			/* otherwise Windows frees it with the last reference */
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
	return gone;
}

/*
 * Free a dismounted volume that nothing uses any more. busy: references to the VPB held by
 * the current operation (1 for an open or a close). If another operation still holds one,
 * delete_unused_vcbs() comes back later.
 */
void
try_delete_vcb(struct vcb *vcb, LONG busy)
{
	ExAcquireResourceExclusiveLite(&global.lock, TRUE);
	delete_if_unused(vcb, busy);
	ExReleaseResourceLite(&global.lock);
}

/* End of an operation without a file, which had increased vcb->opens under vcb->lock. */
void
release_vcb(struct vcb *vcb)
{
	ExAcquireResourceExclusiveLite(&global.lock, TRUE);
	ExAcquireResourceExclusiveLite(&vcb->lock, TRUE);
	vcb->opens--;
	ExReleaseResourceLite(&vcb->lock);
	delete_if_unused(vcb, 0);
	ExReleaseResourceLite(&global.lock);
}

/*
 * Background task. A dismounted volume must not stay: its disk can be gone, and this device
 * no longer exists for Windows.
 */
void
delete_unused_vcbs(void)
{
	PLIST_ENTRY	e, next;
	struct vcb	*vcb;
	BOOLEAN		any = FALSE;

	ExAcquireResourceSharedLite(&global.lock, TRUE);
	for (e = global.vcbs.Flink; e != &global.vcbs; e = e->Flink) {
		vcb = CONTAINING_RECORD(e, struct vcb, link);
		any |= (vcb->flags & VCB_DISMOUNTED) && !vcb->opens;
	}
	ExReleaseResourceLite(&global.lock);
	if (!any)
		return;
	ExAcquireResourceExclusiveLite(&global.lock, TRUE);
	for (e = global.vcbs.Flink; e != &global.vcbs; e = next) {
		next = e->Flink;
		delete_if_unused(CONTAINING_RECORD(e, struct vcb, link), 0);
	}
	ExReleaseResourceLite(&global.lock);
}

/* Is the disk still the one that was mounted? Without locks. */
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
 * The whole superblock: Linux changes it at each mount, and a disk that comes back with
 * another content must be read again.
 */
BOOLEAN
same_disk(struct vcb *vcb)
{
	PDEVICE_OBJECT	real = vcb->vpb->RealDevice;
	PVOID		now = ExAllocatePoolWithTag(NonPagedPoolNx, vcb->sector, TAG_FSD);
	BOOLEAN		same = FALSE;

	if (!now)
		return FALSE;
	if (NT_SUCCESS(vol_read(vcb, vcb->sector, now, vcb->sector, 0)))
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
	vcb->opens++;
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
	release_vcb(vcb);
	return status;
}

/* --- Locking --- */

static NTSTATUS
lock_volume(struct vcb *vcb, PFILE_OBJECT file)
{
	NTSTATUS	status;
	KIRQL		irql;

	/* file: the only open file allowed */
	if ((vcb->flags & (VCB_LOCKED | VCB_DISMOUNTED)) ||
	    vcb->handles > (file ? 1 : 0))
		return STATUS_ACCESS_DENIED;
	/* LUKS: never written, so nothing to give up. A dismount would erase the key. */
	if (!vcb->crypt) {
		/* a tool must find the disk up to date, with an empty journal */
		status = flush_volume(vcb);
		if (NT_SUCCESS(status) && vcb->dirty)
			status = commit(vcb, TRUE);
		if (!NT_SUCCESS(status))
			return status;
		purge(vcb);
		close_core(vcb);
	}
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
	if ((vcb->flags & VCB_DISMOUNTED) || vcb->crypt)
		return;
	/* another content, or files still held by the cache: start all over */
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

/*
 * XFS has none of these states: no short names, no files kept in a WIM image... BitLocker
 * asks before it decrypts a volume for good, and gives up without an answer.
 */
static NTSTATUS
persistent_state(struct vcb *vcb, PIRP irp, PIO_STACK_LOCATION sp)
{
	PFILE_FS_PERSISTENT_VOLUME_INFORMATION	p = irp->AssociatedIrp.SystemBuffer;

	if (vcb->flags & (VCB_DISMOUNTED | VCB_LOST))
		return STATUS_VOLUME_DISMOUNTED;
	if (!p || sp->Parameters.FileSystemControl.InputBufferLength < sizeof(*p) ||
	    sp->Parameters.FileSystemControl.OutputBufferLength < sizeof(*p))
		return STATUS_BUFFER_TOO_SMALL;
	if (p->Version != 1)
		return STATUS_NOT_SUPPORTED;
	p->VolumeFlags = p->FlagMask & PERSISTENT_VOLUME_STATE_SHORT_NAME_CREATION_DISABLED;
	p->Reserved = 0;
	irp->IoStatus.Information = sizeof(*p);
	return STATUS_SUCCESS;
}

/*
 * BitLocker wants the blocks of this file for itself, and then writes there without us: the
 * journal on the disk must know them first, or a power cut would give them to other files.
 */
static NTSTATUS
pin_file(struct vcb *vcb, struct fcb *fcb, PIRP irp, PIO_STACK_LOCATION sp)
{
	MARK_HANDLE_INFO	*in = irp->AssociatedIrp.SystemBuffer;
	NTSTATUS		status;

	if (irp->RequestorMode == UserMode)
		return STATUS_INVALID_DEVICE_REQUEST;
	if (!in || sp->Parameters.FileSystemControl.InputBufferLength < sizeof(*in) ||
	    in->HandleInfo != MARK_HANDLE_PROTECT_CLUSTERS || fcb->kind != FCB_FILE)
		return STATUS_INVALID_PARAMETER;
	if (!vcb->writable)
		return STATUS_MEDIA_WRITE_PROTECTED;
	ExAcquireResourceExclusiveLite(&fcb->resource, TRUE);
	status = flush_file(fcb);
	ExReleaseResourceLite(&fcb->resource);
	if (NT_SUCCESS(status))
		status = commit(vcb, TRUE);
	if (NT_SUCCESS(status))
		fcb->pinned = TRUE;
	return status;
}

/*
 * Study of the resizing: 1 says yes to Windows and does NOTHING (the content past the new end is
 * lost); 2 and 8 change the name of the filesystem; 4 answers like NTFS about its numbers.
 */
extern ULONG probe_mode;

/* 16: really changes the size (core/resize.c) */
struct resize_job {
	struct vcb	*vcb;
	ULONGLONG	bytes, disk;
	uint64_t	least;
	int		error;
};

static void
do_resize(void *arg)
{
	struct resize_job	*job = arg;

	job->error = -EIO;
	if (!job->vcb->vol)
		return;
	job->error = job->bytes ? xc_resize(job->vcb->vol, job->bytes, job->disk) :
			xc_smallest(job->vcb->vol, &job->least);
	xc_get_info(job->vcb->vol, &job->vcb->info);
}

static NTSTATUS
probe_resize(struct vcb *vcb, PIRP irp, PIO_STACK_LOCATION sp)
{
	BOOLEAN				grow = sp->Parameters.FileSystemControl.FsControlCode ==
						FSCTL_EXTEND_VOLUME;
	ULONG				len = sp->Parameters.FileSystemControl.InputBufferLength;
	PVOID				in = irp->AssociatedIrp.SystemBuffer;
	SHRINK_VOLUME_INFORMATION	*s = in;
	GET_LENGTH_INFORMATION		length;
	struct resize_job		job = { .vcb = vcb };
	NTSTATUS			status;

	if (!in || len < (grow ? sizeof(LONGLONG) : sizeof(*s)))
		return STATUS_INVALID_PARAMETER;
	if (FCB(sp->FileObject)->kind != FCB_VOLUME)
		return STATUS_INVALID_PARAMETER;
	if (!vcb->writable)
		return STATUS_MEDIA_WRITE_PROTECTED;
	status = commit(vcb, TRUE);
	if (!NT_SUCCESS(status))
		return status;
	ExAcquireResourceExclusiveLite(&vcb->lock, TRUE);
	if (vcb->flags & (VCB_DISMOUNTED | VCB_LOCKED | VCB_LOST)) {
		status = STATUS_ACCESS_DENIED;
		goto out;
	}
	status = disk_ioctl(vcb->target, IOCTL_DISK_GET_LENGTH_INFO, NULL, 0, &length,
			    sizeof(length));
	if (!NT_SUCCESS(status))
		goto out;
	job.disk = length.Length.QuadPart;
	if (grow) {
		job.bytes = *(PULONGLONG)in * vcb->sector;
		if (job.bytes > job.disk || job.bytes < vcb->info.total_blocks * vcb->info.block_size)
			status = STATUS_INVALID_PARAMETER;
	} else if (s->ShrinkRequestType == ShrinkPrepare) {
		vcb->shrink_to = s->NewNumberOfSectors * vcb->sector;
		goto out;
	} else if (s->ShrinkRequestType == ShrinkCommit) {
		job.bytes = vcb->shrink_to;
		vcb->shrink_to = 0;
		if (!job.bytes)
			status = STATUS_INVALID_PARAMETER;
	} else {
		vcb->shrink_to = 0;
		goto out;
	}
	vcb->probe_slow = !!(probe_mode & 32);
	if (NT_SUCCESS(status))
		status = core_run(do_resize, &job);
	vcb->probe_slow = FALSE;
	if (NT_SUCCESS(status))
		status = core_status(job.error);
	if (NT_SUCCESS(status)) {
		vcb->size = grow ? job.disk : job.bytes;
		vcb->volume.header.AllocationSize.QuadPart =
			vcb->volume.header.FileSize.QuadPart =
			vcb->volume.header.ValidDataLength.QuadPart = vcb->size;
	}
out:
	ExReleaseResourceLite(&vcb->lock);
	return status;
}

/* on a volume: the smallest size, in bytes */
#define FSCTL_PROBE_LEAST CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 0xF72, METHOD_BUFFERED, FILE_ANY_ACCESS)

static NTSTATUS
probe_least(struct vcb *vcb, PIRP irp, ULONG max)
{
	struct resize_job	job = { .vcb = vcb };
	NTSTATUS		status;

	if (max < sizeof(ULONGLONG) || !irp->AssociatedIrp.SystemBuffer)
		return STATUS_BUFFER_TOO_SMALL;
	status = core_run(do_resize, &job);
	if (NT_SUCCESS(status))
		status = core_status(job.error);
	*(PULONGLONG)irp->AssociatedIrp.SystemBuffer = job.least;
	irp->IoStatus.Information = sizeof(ULONGLONG);
	return status;
}

static NTSTATUS
probe_ntfs_data(struct vcb *vcb, PIRP irp, ULONG max)
{
	NTFS_VOLUME_DATA_BUFFER	*d = irp->AssociatedIrp.SystemBuffer;

	if (!d || max < sizeof(*d))
		return STATUS_BUFFER_TOO_SMALL;
	RtlZeroMemory(d, sizeof(*d));
	d->VolumeSerialNumber.QuadPart = vcb->vpb->SerialNumber;
	d->NumberSectors.QuadPart = vcb->size / vcb->sector;
	d->TotalClusters.QuadPart = vcb->size / vcb->info.block_size;
	d->FreeClusters.QuadPart = vcb->info.free_blocks;
	d->BytesPerSector = vcb->sector;
	d->BytesPerCluster = vcb->info.block_size;
	d->BytesPerFileRecordSegment = 1024;
	irp->IoStatus.Information = sizeof(*d);
	return STATUS_SUCCESS;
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
	if ((code == FSCTL_SHRINK_VOLUME || code == FSCTL_EXTEND_VOLUME) && (probe_mode & 16))
		return probe_resize(vcb, irp, sp);
	if (code == FSCTL_PROBE_LEAST)
		return probe_least(vcb, irp, max);
	if ((code == FSCTL_SHRINK_VOLUME || code == FSCTL_EXTEND_VOLUME) && (probe_mode & 1))
		return STATUS_SUCCESS;
	if (code == FSCTL_GET_NTFS_VOLUME_DATA && (probe_mode & 4))
		return probe_ntfs_data(vcb, irp, max);
	switch (code) {
	case FSCTL_GET_REPARSE_POINT:
		return get_reparse(fcb, irp, max);
	case FSCTL_IS_VOLUME_MOUNTED:
		return vcb->flags & VCB_DISMOUNTED ? STATUS_VOLUME_DISMOUNTED :
				STATUS_SUCCESS;
	case FSCTL_IS_VOLUME_DIRTY:
		if (max < sizeof(ULONG) || !irp->AssociatedIrp.SystemBuffer)
			return STATUS_INVALID_PARAMETER;
		if (vcb->flags & (VCB_DISMOUNTED | VCB_LOST))
			return STATUS_VOLUME_DISMOUNTED;
		*(PULONG)irp->AssociatedIrp.SystemBuffer =
				vcb->damaged ? VOLUME_IS_DIRTY : 0;
		irp->IoStatus.Information = sizeof(ULONG);
		return STATUS_SUCCESS;
	case FSCTL_MARK_HANDLE:
		return pin_file(vcb, fcb, irp, sp);
	case FSCTL_GET_RETRIEVAL_POINTER_BASE:
		/* cluster 0 is the start of the volume */
		if (max < sizeof(RETRIEVAL_POINTER_BASE) || !irp->AssociatedIrp.SystemBuffer)
			return STATUS_BUFFER_TOO_SMALL;
		RtlZeroMemory(irp->AssociatedIrp.SystemBuffer, sizeof(RETRIEVAL_POINTER_BASE));
		irp->IoStatus.Information = sizeof(RETRIEVAL_POINTER_BASE);
		return STATUS_SUCCESS;
	case FSCTL_QUERY_PERSISTENT_VOLUME_STATE:
		return persistent_state(vcb, irp, sp);
	case FSCTL_XFSWIN_CAN_REPAIR:
		return vcb->crypt ? STATUS_FILE_ENCRYPTED :
		       vcb->exposed ? STATUS_MEDIA_WRITE_PROTECTED : STATUS_SUCCESS;
	case FSCTL_XFSWIN_ALERT:
		if (fcb->kind != FCB_VOLUME || !vcb->damaged ||
		    (vcb->flags & (VCB_DISMOUNTED | VCB_LOST | VCB_LOCKED)))
			return STATUS_INVALID_DEVICE_REQUEST;
		alert_windows(vcb);
		return STATUS_SUCCESS;
	case FSCTL_XFSWIN_IS_LUKS:
		return vcb->crypt ? STATUS_SUCCESS : STATUS_INVALID_DEVICE_REQUEST;
	case FSCTL_SET_REPARSE_POINT:
		return change_reparse(vcb, irp, sp, TRUE);
	case FSCTL_DELETE_REPARSE_POINT:
		return change_reparse(vcb, irp, sp, FALSE);
	case FSCTL_GET_VOLUME_BITMAP:
	case FSCTL_GET_RETRIEVAL_POINTERS:
	case FSCTL_MOVE_FILE:
	case FSCTL_XFSWIN_TRIM:
		return space_fsctl(vcb, irp, sp);
	case FSCTL_SET_SPARSE:
		/* an XFS file can always have holes */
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
	case FSCTL_XFSWIN_MASK:
		break;
	default:
		return STATUS_INVALID_DEVICE_REQUEST;
	}

	if (fcb->kind != FCB_VOLUME)
		return STATUS_INVALID_PARAMETER;
	/* tells the programs that keep a directory open; without locks */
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
	case FSCTL_XFSWIN_MASK:
		status = mask_fsctl(vcb, file, irp->AssociatedIrp.SystemBuffer,
				    sp->Parameters.FileSystemControl.InputBufferLength, max,
				    &irp->IoStatus.Information);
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
		if (dev != global.device)
			return user_fsctl(dev->DeviceExtension, irp, sp);
		switch (sp->Parameters.FileSystemControl.FsControlCode) {
		case FSCTL_XFSWIN_UNLOCK:
			return luks_unlock(irp, sp);
		case FSCTL_XFSWIN_LOOK:
			return luks_look(irp, sp);
		default:
			return STATUS_INVALID_DEVICE_REQUEST;
		}
	default:
		return STATUS_INVALID_DEVICE_REQUEST;
	}
}

/* --- IRP_MJ_PNP: the disk leaves, or Windows asks whether it can leave --- */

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

	trace("pnp", SP(irp)->MinorFunction);
	switch (SP(irp)->MinorFunction) {
	case IRP_MN_QUERY_REMOVE_DEVICE:	/* "Eject" */
		ExAcquireResourceExclusiveLite(&vcb->lock, TRUE);
		vcb->opens++;
		status = vcb->flags & VCB_DISMOUNTED ? STATUS_SUCCESS :
				lock_volume(vcb, NULL);
		ExReleaseResourceLite(&vcb->lock);
		if (!NT_SUCCESS(status)) {
			release_vcb(vcb);
			return status;
		}
		status = send_and_wait(vcb->target, irp);
		ExAcquireResourceExclusiveLite(&vcb->lock, TRUE);
		if (NT_SUCCESS(status))
			dismount(vcb);
		else if ((vcb->flags & VCB_LOCKED) && !vcb->locker)
			unlock_volume(vcb);
		ExReleaseResourceLite(&vcb->lock);
		release_vcb(vcb);
		return status;

	case IRP_MN_SURPRISE_REMOVAL:		/* disk unplugged */
	case IRP_MN_REMOVE_DEVICE:
		ExAcquireResourceExclusiveLite(&vcb->lock, TRUE);
		vcb->opens++;
		vcb->flags |= VCB_LOST;		/* there is nowhere left to write */
		ExReleaseResourceLite(&vcb->lock);
		status = send_and_wait(vcb->target, irp);
		/* after this, the drivers below can be unloaded at any time */
		ExWaitForRundownProtectionRelease(&vcb->disk_use);
		ExAcquireResourceExclusiveLite(&vcb->lock, TRUE);
		dismount(vcb);
		ExReleaseResourceLite(&vcb->lock);
		release_vcb(vcb);
		return status;

	default:
		*sent = TRUE;
		IoSkipCurrentIrpStackLocation(irp);
		return IoCallDriver(vcb->target, irp);
	}
}
