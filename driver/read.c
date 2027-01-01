// SPDX-License-Identifier: GPL-2.0
/* Reading. */
#include "fsd.h"

static NTSTATUS
read_blocks(struct fcb *fcb, PIRP irp, PUCHAR to, ULONGLONG off, ULONG want, ULONG len)
{
	struct vcb	*vcb = fcb->vcb;
	ULONG		mask = vcb->sector - 1;
	ULONGLONG	disk, run;
	ULONG		at = 0, whole;
	struct extent	*e;
	PUCHAR		tmp;
	NTSTATUS	status;

	if (!fcb->mapped)
		return STATUS_VOLUME_DISMOUNTED;

	while (at < want) {
		e = find_extent(fcb, off + at);
		/* a hole, or blocks that are not chosen yet */
		run = e ? min(e->off + e->len - (off + at), want - at) : want - at;
		if (!e || e->disk < 0) {
			RtlZeroMemory(to + at, (SIZE_T)run);
			at += (ULONG)run;
			continue;
		}
		run = min(run, MAX_TRANSFER);
		disk = e->disk + (off + at - e->off);
		whole = ((ULONG)run + mask) & ~mask;
		if (!((disk | at) & mask) && whole <= len - at) {
			status = vol_mdl(vcb, IRP_MJ_READ, irp->MdlAddress,
					  at, whole, disk, NULL);
		} else {
			tmp = ExAllocatePoolWithTag(NonPagedPoolNx, (SIZE_T)run, TAG_FSD);
			if (!tmp)
				return STATUS_INSUFFICIENT_RESOURCES;
			status = vol_read(vcb, vcb->sector, tmp, (ULONG)run, disk);
			if (NT_SUCCESS(status))
				RtlCopyMemory(to + at, tmp, (SIZE_T)run);
			ExFreePoolWithTag(tmp, TAG_FSD);
		}
		if (!NT_SUCCESS(status))
			return status;
		at += (ULONG)run;
	}
	return STATUS_SUCCESS;
}

static NTSTATUS
read_direct(struct fcb *fcb, PIRP irp, ULONGLONG off, ULONG len, ULONG_PTR *done,
	    BOOLEAN *sent)
{
	ULONGLONG	size = fcb->header.FileSize.QuadPart;
	ULONG		want = off < size ? (ULONG)min(len, size - off) : 0;
	NTSTATUS	status;
	PUCHAR		to;

	status = lock_user_buffer(irp, len, IoWriteAccess);
	if (!NT_SUCCESS(status))
		return status;
	ExAcquireResourceSharedLite(&fcb->map_lock, TRUE);
	if (sent && want == len && !IoIsOperationSynchronous(irp) &&
	    start_transfer(fcb, irp, off, len, FALSE)) {
		*sent = TRUE;
		return STATUS_PENDING;
	}
	to = MmGetSystemAddressForMdlSafe(irp->MdlAddress,
					  NormalPagePriority | MdlMappingNoExecute);
	if (!to) {
		ExReleaseResourceLite(&fcb->map_lock);
		return STATUS_INSUFFICIENT_RESOURCES;
	}
	status = read_blocks(fcb, irp, to, off, want, len);
	ExReleaseResourceLite(&fcb->map_lock);
	/* after the end of the file: do not show the rest of the block */
	RtlZeroMemory(to + want, len - want);
	if (NT_SUCCESS(status))
		*done = want;
	return status;
}

/* Windows reads ahead by pieces of 64 KiB, as for its own filesystems. fcb->resource exclusive */
void
start_cache(struct fcb *fcb, PFILE_OBJECT file)
{
	CcInitializeCacheMap(file, (PCC_FILE_SIZES)&fcb->header.AllocationSize, FALSE,
			     &global.cache, fcb);
	CcSetReadAheadGranularity(file, 65536);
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
				start_cache(fcb, file);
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
read_volume(struct vcb *vcb, PIRP irp, ULONGLONG off, ULONG len)
{
	NTSTATUS	status;

	if ((off | len) & (vcb->sector - 1))
		return STATUS_INVALID_PARAMETER;
	if (off >= vcb->size)
		return STATUS_END_OF_FILE;
	len = (ULONG)min(len, vcb->size - off);
	if (!len)
		return STATUS_SUCCESS;
	status = lock_user_buffer(irp, len, IoWriteAccess);
	if (!NT_SUCCESS(status))
		return status;
	return vol_mdl(vcb, IRP_MJ_READ, irp->MdlAddress, 0, len, off,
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
		status = read_volume(vcb, irp, off.QuadPart, len);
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
		return STATUS_ACCESS_DENIED;	/* never opened for reading */
	if (!paging && !FsRtlCheckLockForReadAccess(fcb->lock, irp))
		return STATUS_FILE_LOCK_CONFLICT;

	if (paging || (irp->Flags & IRP_NOCACHE)) {
		if ((off.QuadPart | len) & (vcb->sector - 1))
			return STATUS_INVALID_PARAMETER;
		if (!paging && fcb->section.DataSectionObject) {
			/* the cache may be more recent than the disk */
			IO_STATUS_BLOCK	ios;

			ExAcquireResourceExclusiveLite(&fcb->resource, TRUE);
			CcFlushCache(&fcb->section, &off, len, &ios);
			ExReleaseResourceLite(&fcb->resource);
			/* the disk does not have it: do not give what was there before */
			if (!NT_SUCCESS(ios.Status))
				return ios.Status;
		}
		status = read_direct(fcb, irp, off.QuadPart, len,
				     &irp->IoStatus.Information, paging ? NULL : sent);
		if (*sent)
			return status;		/* the request may already be gone */
	} else {
		status = read_cached(fcb, irp, file, off, len, sp->MinorFunction);
	}
done:
	if (NT_SUCCESS(status) && !paging && (file->Flags & FO_SYNCHRONOUS_IO))
		file->CurrentByteOffset.QuadPart = off.QuadPart +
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
	/* FastIoRead must now let fsd_read check the locks */
	fcb->header.IsFastIoPossible = fcb->vcb->flags & VCB_DISMOUNTED ?
			FastIoIsNotPossible : FastIoIsQuestionable;
	*sent = TRUE;
	status = FsRtlProcessFileLock(fcb->lock, irp, NULL);	/* completes the IRP */
	return status;
}

/* --- FastIo and cache manager --- */

/*
 * A write in two steps: FALSE sends Windows to write_file(), which knows whether the volume is still
 * there and whether the disk must have the data at once. Without these, Windows could call its own.
 */
BOOLEAN NTAPI
fast_prepare(PFILE_OBJECT file, PLARGE_INTEGER off, ULONG len, ULONG key, PMDL *mdl,
	     PIO_STATUS_BLOCK ios, PDEVICE_OBJECT dev)
{
	UNREFERENCED_PARAMETER(file);
	UNREFERENCED_PARAMETER(off);
	UNREFERENCED_PARAMETER(len);
	UNREFERENCED_PARAMETER(key);
	UNREFERENCED_PARAMETER(mdl);
	UNREFERENCED_PARAMETER(ios);
	UNREFERENCED_PARAMETER(dev);
	return FALSE;
}

BOOLEAN NTAPI
fast_written(PFILE_OBJECT file, PLARGE_INTEGER off, PMDL mdl, PDEVICE_OBJECT dev)
{
	UNREFERENCED_PARAMETER(file);
	UNREFERENCED_PARAMETER(off);
	UNREFERENCED_PARAMETER(mdl);
	UNREFERENCED_PARAMETER(dev);
	return FALSE;
}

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
