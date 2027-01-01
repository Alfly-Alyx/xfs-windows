// SPDX-License-Identifier: GPL-2.0
/* Disk access: always waited for, with an IRP of our own. */
#include "fsd.h"

#define DISK_STACK	(10 * 1024)	/* for the drivers of the disk, filters included */

struct call {
	PDEVICE_OBJECT	dev;
	PIRP		irp;
	NTSTATUS	status;
};

static VOID NTAPI
send_deep(PVOID arg)
{
	struct call	*c = arg;

	c->status = IoCallDriver(c->dev, c->irp);
}

/* The core may have used a good part of the stack: see core_run(). */
static NTSTATUS
send(PDEVICE_OBJECT dev, PIRP irp)
{
	struct call	c = { dev, irp, STATUS_SUCCESS };

	if (IoGetRemainingStackSize() < DISK_STACK &&
	    NT_SUCCESS(KeExpandKernelStackAndCallout(send_deep, &c, MAXIMUM_EXPANSION_SIZE)))
		return c.status;
	return IoCallDriver(dev, irp);
}

static NTSTATUS NTAPI
io_done(PDEVICE_OBJECT dev, PIRP irp, PVOID event)
{
	UNREFERENCED_PARAMETER(dev);
	UNREFERENCED_PARAMETER(irp);
	KeSetEvent(event, IO_DISK_INCREMENT, FALSE);
	return STATUS_MORE_PROCESSING_REQUIRED;		/* freed by the caller */
}

/* Read or write len bytes of a locked MDL, starting at skip. */
NTSTATUS
disk_mdl(PDEVICE_OBJECT dev, UCHAR major, PMDL mdl, ULONG skip, ULONG len,
	 ULONGLONG off, ULONG_PTR *done)
{
	PUCHAR			va = (PUCHAR)MmGetMdlVirtualAddress(mdl) + skip;
	PIO_STACK_LOCATION	sp;
	KEVENT			event;
	PMDL			part;
	PIRP			irp;
	NTSTATUS		status;

	part = IoAllocateMdl(va, len, FALSE, FALSE, NULL);
	if (!part)
		return STATUS_INSUFFICIENT_RESOURCES;
	IoBuildPartialMdl(mdl, part, va, len);
	irp = IoAllocateIrp(dev->StackSize, FALSE);
	if (!irp) {
		IoFreeMdl(part);
		return STATUS_INSUFFICIENT_RESOURCES;
	}
	KeInitializeEvent(&event, NotificationEvent, FALSE);
	irp->MdlAddress = part;
	irp->UserBuffer = va;
	irp->Flags = IRP_NOCACHE | (major == IRP_MJ_READ ? IRP_READ_OPERATION :
				    IRP_WRITE_OPERATION);
	irp->RequestorMode = KernelMode;
	irp->Tail.Overlay.Thread = PsGetCurrentThread();
	sp = IoGetNextIrpStackLocation(irp);
	sp->MajorFunction = major;
	/* a write to a disk that may have changed must fail */
	sp->Flags = major == IRP_MJ_READ ? SL_OVERRIDE_VERIFY_VOLUME : 0;
	/* Read and Write have the same layout */
	sp->Parameters.Read.Length = len;
	sp->Parameters.Read.ByteOffset.QuadPart = off;
	IoSetCompletionRoutine(irp, io_done, &event, TRUE, TRUE, TRUE);

	/* io_done keeps the IRP: the event is always signalled */
	(void)send(dev, irp);
	KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, NULL);
	status = irp->IoStatus.Status;
	if (done)
		*done = irp->IoStatus.Information;
	else if (NT_SUCCESS(status) && irp->IoStatus.Information != len)
		status = STATUS_END_OF_MEDIA;
	IoFreeIrp(irp);
	IoFreeMdl(part);
	return status;
}

static NTSTATUS
aligned(PDEVICE_OBJECT dev, UCHAR major, PVOID buf, ULONG len, ULONGLONG off)
{
	PMDL		mdl = IoAllocateMdl(buf, len, FALSE, FALSE, NULL);
	NTSTATUS	status;

	if (!mdl)
		return STATUS_INSUFFICIENT_RESOURCES;
	MmBuildMdlForNonPagedPool(mdl);
	status = disk_mdl(dev, major, mdl, 0, len, off, NULL);
	IoFreeMdl(mdl);
	return status;
}

/* buf: nonpaged memory. Any alignment is accepted. */
NTSTATUS
disk_read(PDEVICE_OBJECT dev, ULONG sector, PVOID buf, ULONG len, ULONGLONG off)
{
	ULONG		before = (ULONG)(off & (sector - 1));
	ULONGLONG	whole = ((ULONGLONG)before + len + sector - 1) & ~(ULONGLONG)(sector - 1);
	PUCHAR		tmp;
	NTSTATUS	status;

	if (!before && whole == len)
		return aligned(dev, IRP_MJ_READ, buf, len, off);
	if (whole > MAXLONG)
		return STATUS_INVALID_PARAMETER;
	tmp = ExAllocatePoolWithTag(NonPagedPoolNx, (SIZE_T)whole, TAG_FSD);
	if (!tmp)
		return STATUS_INSUFFICIENT_RESOURCES;
	status = aligned(dev, IRP_MJ_READ, tmp, (ULONG)whole, off - before);
	if (NT_SUCCESS(status))
		RtlCopyMemory(buf, tmp + before, len);
	ExFreePoolWithTag(tmp, TAG_FSD);
	return status;
}

/* Same memory; off and len are multiples of the sector. */
NTSTATUS
disk_write(PDEVICE_OBJECT dev, PVOID buf, ULONG len, ULONGLONG off)
{
	return aligned(dev, IRP_MJ_WRITE, buf, len, off);
}

/* Flush the cache of the disk itself. */
NTSTATUS
disk_flush(PDEVICE_OBJECT dev)
{
	PIRP		irp = IoAllocateIrp(dev->StackSize, FALSE);
	KEVENT		event;
	NTSTATUS	status;

	if (!irp)
		return STATUS_INSUFFICIENT_RESOURCES;
	KeInitializeEvent(&event, NotificationEvent, FALSE);
	irp->RequestorMode = KernelMode;
	irp->Tail.Overlay.Thread = PsGetCurrentThread();
	IoGetNextIrpStackLocation(irp)->MajorFunction = IRP_MJ_FLUSH_BUFFERS;
	IoSetCompletionRoutine(irp, io_done, &event, TRUE, TRUE, TRUE);
	(void)send(dev, irp);
	KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, NULL);
	status = irp->IoStatus.Status;
	IoFreeIrp(irp);
	/* a disk without a cache may not know this command */
	return status == STATUS_INVALID_DEVICE_REQUEST || status == STATUS_NOT_SUPPORTED ||
	       status == STATUS_NOT_IMPLEMENTED ? STATUS_SUCCESS : status;
}

NTSTATUS
disk_ioctl(PDEVICE_OBJECT dev, ULONG code, PVOID in, ULONG in_len, PVOID out, ULONG out_len)
{
	IO_STATUS_BLOCK	ios;
	KEVENT		event;
	PIRP		irp;
	NTSTATUS	status;

	KeInitializeEvent(&event, NotificationEvent, FALSE);
	irp = IoBuildDeviceIoControlRequest(code, dev, in, in_len, out, out_len, FALSE,
					    &event, &ios);
	if (!irp)
		return STATUS_INSUFFICIENT_RESOURCES;
	/* as a write, a TRIM must not reach a disk that may have changed */
	if (code != IOCTL_STORAGE_MANAGE_DATA_SET_ATTRIBUTES)
		IoGetNextIrpStackLocation(irp)->Flags |= SL_OVERRIDE_VERIFY_VOLUME;
	status = send(dev, irp);
	if (status == STATUS_PENDING) {
		KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, NULL);
		status = ios.Status;
	}
	return status;
}

/*
 * How many times the medium of this drive was replaced. Possible wherever a write is: nothing here
 * waits for an APC.
 */
NTSTATUS
media_count(PDEVICE_OBJECT dev, PULONG count)
{
	PIRP			irp = IoAllocateIrp(dev->StackSize, FALSE);
	PIO_STACK_LOCATION	sp;
	KEVENT			event;
	NTSTATUS		status;

	if (!irp)
		return STATUS_INSUFFICIENT_RESOURCES;
	KeInitializeEvent(&event, NotificationEvent, FALSE);
	irp->RequestorMode = KernelMode;
	irp->Tail.Overlay.Thread = PsGetCurrentThread();
	irp->AssociatedIrp.SystemBuffer = count;
	sp = IoGetNextIrpStackLocation(irp);
	sp->MajorFunction = IRP_MJ_DEVICE_CONTROL;
	sp->Flags = SL_OVERRIDE_VERIFY_VOLUME;
	sp->Parameters.DeviceIoControl.IoControlCode = IOCTL_DISK_CHECK_VERIFY;
	sp->Parameters.DeviceIoControl.OutputBufferLength = sizeof(*count);
	IoSetCompletionRoutine(irp, io_done, &event, TRUE, TRUE, TRUE);
	(void)send(dev, irp);
	KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, NULL);
	status = irp->IoStatus.Status;
	if (NT_SUCCESS(status) && irp->IoStatus.Information != sizeof(*count))
		status = STATUS_NOT_SUPPORTED;
	IoFreeIrp(irp);
	return status;
}

/*
 * The disk driver of Windows only tells a file system that is mounted right on the disk that its
 * medium was replaced, and tells it once: another program may have got the answer. Its count
 * remains. Nobody replaces a card in less than this time: asking more often would be useless.
 */
#define MEDIA_STAYS	2000000		/* 200 ms */

BOOLEAN
media_kept(struct vcb *vcb)
{
	LARGE_INTEGER	now;
	ULONG		count;

	if (!vcb->removable)
		return TRUE;
	KeQuerySystemTimePrecise(&now);
	if (now.QuadPart >= vcb->media_seen && now.QuadPart - vcb->media_seen < MEDIA_STAYS)
		return TRUE;
	if (!NT_SUCCESS(media_count(vcb->target, &count)) || count != vcb->media) {
		vcb->media_seen = 0;
		if (!(vcb->flags & VCB_DISMOUNTED))		/* not for the mount that follows */
			vcb->vpb->RealDevice->Flags |= DO_VERIFY_VOLUME;
		return FALSE;
	}
	vcb->media_seen = now.QuadPart;
	return TRUE;
}

/*
 * Requests to the disk of a mounted volume. When the disk leaves, fsd_pnp() refuses new ones
 * and waits for the end of the others: the drivers of the disk are unloaded right after.
 */
#define FOR_VOLUME(what, call)						\
	NTSTATUS	status;						\
									\
	STAT_BEGIN(begun);						\
	if (!ExAcquireRundownProtection(&vcb->disk_use))		\
		return STATUS_NO_SUCH_DEVICE;				\
	status = call;							\
	ExReleaseRundownProtection(&vcb->disk_use);			\
	STAT_END(what, begun);						\
	return status

BOOLEAN
vol_kept(struct vcb *vcb)
{
	BOOLEAN	kept;

	if (!vcb->removable || !ExAcquireRundownProtection(&vcb->disk_use))
		return TRUE;
	kept = media_kept(vcb);
	ExReleaseRundownProtection(&vcb->disk_use);
	return kept;
}

NTSTATUS
vol_read(struct vcb *vcb, ULONG sector, PVOID buf, ULONG len, ULONGLONG off)
{
	FOR_VOLUME(STAT_READ, vcb->crypt ? luks_read(vcb->crypt, vcb->target, sector, buf, len, off) :
			vcb->masked && off < MASK_SIZE ? mask_read(vcb, buf, len, off) :
			disk_read(vcb->target, sector, buf, len, off));
}

/* An encrypted volume is only read. */
static NTSTATUS
crypt_mdl(struct vcb *vcb, UCHAR major, PMDL mdl, ULONG skip, ULONG len, ULONGLONG off,
	  ULONG_PTR *done)
{
	NTSTATUS	status;
	PUCHAR		to;

	if (major != IRP_MJ_READ)
		return STATUS_MEDIA_WRITE_PROTECTED;
	to = MmGetSystemAddressForMdlSafe(mdl, NormalPagePriority | MdlMappingNoExecute);
	if (!to)
		return STATUS_INSUFFICIENT_RESOURCES;
	status = luks_read(vcb->crypt, vcb->target, vcb->sector, to + skip, len, off);
	if (done)
		*done = NT_SUCCESS(status) ? len : 0;
	return status;
}

/* The start of a volume that has a mask, for a program: it only sees the superblock. */
static NTSTATUS
mask_mdl(struct vcb *vcb, UCHAR major, PMDL mdl, ULONG skip, ULONG len, ULONGLONG off,
	 ULONG_PTR *done)
{
	NTSTATUS	status;
	PUCHAR		to;

	if (major != IRP_MJ_READ)
		return STATUS_ACCESS_DENIED;
	to = MmGetSystemAddressForMdlSafe(mdl, NormalPagePriority | MdlMappingNoExecute);
	if (!to)
		return STATUS_INSUFFICIENT_RESOURCES;
	status = disk_mdl(vcb->target, major, mdl, skip, len, off, done);
	if (NT_SUCCESS(status) && !off && len >= MASK_SIZE)
		mask_remove(to + skip);
	return status;
}

/*
 * A disk that refuses a write may also have lost others that it had accepted, still in its own
 * cache: nobody can tell. From then on nothing more is journaled: the next mount replays the
 * journal, which has kept all that is needed. A defect of one place of the disk loses nothing
 * else, and what follows says nothing about the disk.
 */
NTSTATUS
write_result(struct vcb *vcb, NTSTATUS status)
{
	switch (status) {
	case STATUS_DEVICE_DATA_ERROR:
	case STATUS_CRC_ERROR:
	case STATUS_INSUFFICIENT_RESOURCES:
	case STATUS_VERIFY_REQUIRED:
	case STATUS_MEDIA_WRITE_PROTECTED:
	case STATUS_ACCESS_DENIED:
	case STATUS_INVALID_PARAMETER:
		break;
	default:
		if (!NT_SUCCESS(status) && !(vcb->flags & VCB_LOCKED))
			vcb->suspect = TRUE;
	}
	return status;
}

NTSTATUS
vol_mdl(struct vcb *vcb, UCHAR major, PMDL mdl, ULONG skip, ULONG len, ULONGLONG off,
	ULONG_PTR *done)
{
	FOR_VOLUME(major == IRP_MJ_READ ? STAT_READ : STAT_WRITE, vcb->crypt ? crypt_mdl(vcb, major, mdl, skip, len, off, done) :
			vcb->masked && off < MASK_SIZE ? mask_mdl(vcb, major, mdl, skip, len, off, done) :
			major == IRP_MJ_READ ? disk_mdl(vcb->target, major, mdl, skip, len, off, done) :
			!media_kept(vcb) ? STATUS_VERIFY_REQUIRED :
			write_result(vcb, disk_mdl(vcb->target, major, mdl, skip, len, off, done)));
}

NTSTATUS
vol_ioctl(struct vcb *vcb, ULONG code, PVOID in, ULONG in_len, PVOID out, ULONG out_len)
{
	FOR_VOLUME(STAT_IOCTL, disk_ioctl(vcb->target, code, in, in_len, out, out_len));
}

NTSTATUS
vol_write(struct vcb *vcb, PVOID buf, ULONG len, ULONGLONG off)
{
	FOR_VOLUME(STAT_WRITE, write_result(vcb, vcb->crypt ? STATUS_MEDIA_WRITE_PROTECTED :
			!media_kept(vcb) ? STATUS_VERIFY_REQUIRED :
			vcb->masked && off < MASK_SIZE ? mask_write(vcb, buf, len, off) :
			disk_write(vcb->target, buf, len, off)));
}

NTSTATUS
vol_flush(struct vcb *vcb)
{
	FOR_VOLUME(STAT_FLUSH, vcb->suspect ? STATUS_IO_DEVICE_ERROR :
			write_result(vcb, disk_flush(vcb->target)));
}

/* The I/O manager frees irp->MdlAddress at the end of the request. */
NTSTATUS
lock_user_buffer(PIRP irp, ULONG len, LOCK_OPERATION op)
{
	NTSTATUS	status = STATUS_SUCCESS;

	if (irp->MdlAddress)
		return STATUS_SUCCESS;
	if (!IoAllocateMdl(irp->UserBuffer, len, FALSE, FALSE, irp))
		return STATUS_INSUFFICIENT_RESOURCES;
	__try {
		MmProbeAndLockPages(irp->MdlAddress, irp->RequestorMode, op);
	} __except (EXCEPTION_EXECUTE_HANDLER) {
		status = GetExceptionCode();
		IoFreeMdl(irp->MdlAddress);
		irp->MdlAddress = NULL;
		if (!FsRtlIsNtstatusExpected(status))
			status = STATUS_INVALID_USER_BUFFER;
	}
	return status;
}
