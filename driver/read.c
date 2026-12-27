// SPDX-License-Identifier: GPL-2.0
/* Lecture. Le volume ne changeant pas, aucun verrou n'est necessaire ici. */
#include "fsd.h"

#define MAX_TRANSFER	(1U << 20)

static struct extent *
find_extent(struct fcb *fcb, ULONGLONG pos)
{
	ULONG	low = 0, high = fcb->nr_map, mid;

	while (low < high) {
		mid = (low + high) / 2;
		if (pos < fcb->map[mid].off)
			high = mid;
		else if (pos >= fcb->map[mid].off + fcb->map[mid].len)
			low = mid + 1;
		else
			return &fcb->map[mid];
	}
	return NULL;
}

static NTSTATUS
read_direct(struct fcb *fcb, PIRP irp, ULONGLONG off, ULONG len, ULONG_PTR *done)
{
	struct vcb	*vcb = fcb->vcb;
	ULONG		mask = vcb->sector - 1;
	ULONGLONG	size = fcb->header.FileSize.QuadPart, disk, run;
	ULONG		want = (ULONG)min(len, size - off), at = 0, whole;
	struct extent	*e;
	PUCHAR		to, tmp;
	NTSTATUS	status;

	status = lock_user_buffer(irp, len, IoWriteAccess);
	if (!NT_SUCCESS(status))
		return status;
	to = MmGetSystemAddressForMdlSafe(irp->MdlAddress,
					  NormalPagePriority | MdlMappingNoExecute);
	if (!to)
		return STATUS_INSUFFICIENT_RESOURCES;

	while (at < want) {
		e = find_extent(fcb, off + at);
		if (!e)
			return STATUS_FILE_CORRUPT_ERROR;
		run = min(e->off + e->len - (off + at), want - at);
		if (e->disk == XC_HOLE) {
			RtlZeroMemory(to + at, (SIZE_T)run);
			at += (ULONG)run;
			continue;
		}
		run = min(run, MAX_TRANSFER);
		disk = e->disk + (off + at - e->off);
		whole = ((ULONG)run + mask) & ~mask;
		if (!((disk | at) & mask) && whole <= len - at) {
			status = disk_mdl(vcb->target, IRP_MJ_READ, irp->MdlAddress,
					  at, whole, disk, NULL);
		} else {
			tmp = ExAllocatePoolWithTag(NonPagedPoolNx, (SIZE_T)run, TAG_FSD);
			if (!tmp)
				return STATUS_INSUFFICIENT_RESOURCES;
			status = disk_read(vcb->target, vcb->sector, tmp, (ULONG)run, disk);
			if (NT_SUCCESS(status))
				RtlCopyMemory(to + at, tmp, (SIZE_T)run);
			ExFreePoolWithTag(tmp, TAG_FSD);
		}
		if (!NT_SUCCESS(status))
			return status;
		at += (ULONG)run;
	}
	/* apres la fin du fichier : ne pas montrer le reste du bloc */
	RtlZeroMemory(to + want, len - want);
	*done = want;
	return STATUS_SUCCESS;
}

static NTSTATUS
read_cached(struct fcb *fcb, PIRP irp, PFILE_OBJECT file, LARGE_INTEGER off, ULONG len,
	    UCHAR minor)
{
	ULONGLONG	size = fcb->header.FileSize.QuadPart;
	PVOID		to;

	len = (ULONG)min(len, size - off.QuadPart);
	if (!file->PrivateCacheMap) {
		ExAcquireResourceExclusiveLite(&fcb->resource, TRUE);
		__try {
			if (!file->PrivateCacheMap)
				CcInitializeCacheMap(file,
					(PCC_FILE_SIZES)&fcb->header.AllocationSize,
					FALSE, &global.cache, fcb);
		} __finally {
			ExReleaseResourceLite(&fcb->resource);
		}
	}
	if (minor & IRP_MN_MDL) {
		CcMdlRead(file, &off, len, &irp->MdlAddress, &irp->IoStatus);
		return irp->IoStatus.Status;
	}
	to = irp->MdlAddress ? MmGetSystemAddressForMdlSafe(irp->MdlAddress,
				NormalPagePriority | MdlMappingNoExecute) :
			irp->UserBuffer;
	if (!to)
		return STATUS_INSUFFICIENT_RESOURCES;
	if (!CcCopyRead(file, &off, len, TRUE, to, &irp->IoStatus))
		return STATUS_UNEXPECTED_IO_ERROR;
	return irp->IoStatus.Status;
}

static NTSTATUS
volume_io(struct vcb *vcb, PIRP irp, UCHAR major, ULONGLONG off, ULONG len)
{
	NTSTATUS	status;

	if ((off | len) & (vcb->sector - 1))
		return STATUS_INVALID_PARAMETER;
	if (off >= vcb->size)
		return major == IRP_MJ_READ ? STATUS_END_OF_FILE : STATUS_DISK_FULL;
	len = (ULONG)min(len, vcb->size - off);
	if (!len)
		return STATUS_SUCCESS;
	status = lock_user_buffer(irp, len, major == IRP_MJ_READ ? IoWriteAccess :
				  IoReadAccess);
	if (!NT_SUCCESS(status))
		return status;
	return disk_mdl(vcb->target, major, irp->MdlAddress, 0, len, off,
			&irp->IoStatus.Information);
}

NTSTATUS
fsd_read(PDEVICE_OBJECT dev, PIRP irp, BOOLEAN *sent)
{
	PIO_STACK_LOCATION	sp = SP(irp);
	PFILE_OBJECT		file = sp->FileObject;
	struct vcb		*vcb = dev->DeviceExtension;
	LARGE_INTEGER		off = sp->Parameters.Read.ByteOffset;
	ULONG			len = sp->Parameters.Read.Length;
	BOOLEAN			paging = !!(irp->Flags & IRP_PAGING_IO);
	struct fcb		*fcb;
	NTSTATUS		status;

	UNREFERENCED_PARAMETER(sent);
	if (dev == global.device || !file || !(fcb = FCB(file)))
		return STATUS_INVALID_DEVICE_REQUEST;
	if (sp->MinorFunction & IRP_MN_COMPLETE) {
		CcMdlReadComplete(file, irp->MdlAddress);
		irp->MdlAddress = NULL;
		return STATUS_SUCCESS;
	}
	if (off.QuadPart < 0)
		return STATUS_INVALID_PARAMETER;
	if (fcb->kind == FCB_VOLUME) {
		status = volume_io(vcb, irp, IRP_MJ_READ, off.QuadPart, len);
		goto done;
	}
	if (fcb->kind == FCB_DIR)
		return STATUS_INVALID_DEVICE_REQUEST;
	if (!paging) {
		status = check_volume(vcb);
		if (!NT_SUCCESS(status))
			return status;
	} else if (vcb->flags & VCB_DISMOUNTED) {
		return STATUS_VOLUME_DISMOUNTED;
	}
	if (!len)
		return STATUS_SUCCESS;
	if (fcb->kind != FCB_FILE || off.QuadPart >= fcb->header.FileSize.QuadPart)
		return STATUS_END_OF_FILE;
	if (!fcb->mapped)
		return STATUS_ACCESS_DENIED;	/* jamais ouvert en lecture */
	if (!paging && !FsRtlCheckLockForReadAccess(fcb->lock, irp))
		return STATUS_FILE_LOCK_CONFLICT;

	if (paging || (irp->Flags & IRP_NOCACHE)) {
		if ((off.QuadPart | len) & (vcb->sector - 1))
			return STATUS_INVALID_PARAMETER;
		status = read_direct(fcb, irp, off.QuadPart, len,
				     &irp->IoStatus.Information);
	} else {
		status = read_cached(fcb, irp, file, off, len, sp->MinorFunction);
	}
done:
	if (NT_SUCCESS(status) && !paging && (file->Flags & FO_SYNCHRONOUS_IO))
		file->CurrentByteOffset.QuadPart = off.QuadPart +
				irp->IoStatus.Information;
	return status;
}

/*
 * Seul un outil de formatage ecrit : sur le volume lui-meme, verrouille ou
 * demonte. Ce que le coeur a lu devient alors perime.
 */
NTSTATUS
fsd_write(PDEVICE_OBJECT dev, PIRP irp, BOOLEAN *sent)
{
	PIO_STACK_LOCATION	sp = SP(irp);
	PFILE_OBJECT		file = sp->FileObject;
	struct vcb		*vcb = dev->DeviceExtension;
	NTSTATUS		status;

	UNREFERENCED_PARAMETER(sent);
	if (dev == global.device || !file || !FCB(file))
		return STATUS_INVALID_DEVICE_REQUEST;
	if (FCB(file)->kind != FCB_VOLUME)
		return STATUS_MEDIA_WRITE_PROTECTED;
	if (sp->Parameters.Write.ByteOffset.QuadPart < 0)
		return STATUS_INVALID_PARAMETER;
	ExAcquireResourceExclusiveLite(&vcb->lock, TRUE);
	if (!(vcb->flags & VCB_DISMOUNTED) && vcb->locker != file)
		status = STATUS_ACCESS_DENIED;
	else
		status = STATUS_SUCCESS;
	if (NT_SUCCESS(status))
		vcb->flags |= VCB_REWRITTEN;
	ExReleaseResourceLite(&vcb->lock);
	if (NT_SUCCESS(status))
		status = volume_io(vcb, irp, IRP_MJ_WRITE,
				   sp->Parameters.Write.ByteOffset.QuadPart,
				   sp->Parameters.Write.Length);
	if (NT_SUCCESS(status) && (file->Flags & FO_SYNCHRONOUS_IO))
		file->CurrentByteOffset.QuadPart =
			sp->Parameters.Write.ByteOffset.QuadPart +
			irp->IoStatus.Information;
	return status;
}

NTSTATUS
fsd_lock(PDEVICE_OBJECT dev, PIRP irp, BOOLEAN *sent)
{
	PFILE_OBJECT	file = SP(irp)->FileObject;
	struct fcb	*fcb;
	NTSTATUS	status;

	if (dev == global.device || !(fcb = FCB(file)) || fcb->kind != FCB_FILE)
		return STATUS_INVALID_PARAMETER;
	/* FastIoRead doit desormais laisser fsd_read verifier les verrous */
	fcb->header.IsFastIoPossible = fcb->vcb->flags & VCB_DISMOUNTED ?
			FastIoIsNotPossible : FastIoIsQuestionable;
	*sent = TRUE;
	status = FsRtlProcessFileLock(fcb->lock, irp, NULL);	/* termine l'IRP */
	return status;
}

/* --- FastIo et gestionnaire de cache --- */

BOOLEAN NTAPI
fast_check(PFILE_OBJECT file, PLARGE_INTEGER off, ULONG len, BOOLEAN wait, ULONG key,
	   BOOLEAN reading, PIO_STATUS_BLOCK ios, PDEVICE_OBJECT dev)
{
	struct fcb	*fcb = FCB(file);
	LARGE_INTEGER	length = { .QuadPart = len };

	UNREFERENCED_PARAMETER(wait);
	UNREFERENCED_PARAMETER(ios);
	UNREFERENCED_PARAMETER(dev);
	return fcb && reading && fcb->kind == FCB_FILE && fcb->mapped &&
	       !(fcb->vcb->flags & VCB_DISMOUNTED) &&
	       FsRtlFastCheckLockForRead(fcb->lock, off, &length, key, file,
					 PsGetCurrentProcess());
}

BOOLEAN NTAPI
cache_acquire(PVOID context, BOOLEAN wait)
{
	struct fcb	*fcb = context;

	return ExAcquireResourceSharedLite(&fcb->resource, wait);
}

VOID NTAPI
cache_release(PVOID context)
{
	struct fcb	*fcb = context;

	ExReleaseResourceLite(&fcb->resource);
}
