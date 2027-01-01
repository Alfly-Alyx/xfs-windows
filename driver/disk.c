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

/* part: exactly the bytes to transfer. The IRP and the MDL stay to the caller. */
static NTSTATUS
transfer(PDEVICE_OBJECT dev, PIRP irp, UCHAR major, PMDL part, ULONGLONG off, ULONG_PTR *done)
{
	ULONG			len = MmGetMdlByteCount(part);
	PIO_STACK_LOCATION	sp;
	KEVENT			event;
	NTSTATUS		status;

	KeInitializeEvent(&event, NotificationEvent, FALSE);
	irp->MdlAddress = part;
	irp->UserBuffer = MmGetMdlVirtualAddress(part);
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
	return status;
}

/* Read or write len bytes of a locked MDL, starting at skip. */
NTSTATUS
disk_mdl(PDEVICE_OBJECT dev, UCHAR major, PMDL mdl, ULONG skip, ULONG len,
	 ULONGLONG off, ULONG_PTR *done)
{
	PUCHAR		va = (PUCHAR)MmGetMdlVirtualAddress(mdl) + skip;
	PMDL		part;
	PIRP		irp;
	NTSTATUS	status;

	part = IoAllocateMdl(va, len, FALSE, FALSE, NULL);
	if (!part)
		return STATUS_INSUFFICIENT_RESOURCES;
	IoBuildPartialMdl(mdl, part, va, len);
	irp = IoAllocateIrp(dev->StackSize, FALSE);
	if (!irp) {
		IoFreeMdl(part);
		return STATUS_INSUFFICIENT_RESOURCES;
	}
	status = transfer(dev, irp, major, part, off, done);
	IoFreeIrp(irp);
	IoFreeMdl(part);
	if (!NT_SUCCESS(status)) {
		trace(major == IRP_MJ_READ ? "read refused" : "write refused", status);
		trace("at sector", (ULONG)(off >> 9));
		trace("bytes", len);
	}
	return status;
}

/*
 * When Windows has no memory left: the same, in small pieces, with a request kept for this since
 * the mount. What the cache and the journal hold must reach the disk, above all then.
 */
#define PIECE	(64U << 10)

BOOLEAN
spare_init(struct vcb *vcb)
{
	KeInitializeEvent(&vcb->spare_free, SynchronizationEvent, TRUE);
	vcb->spare_irp = IoAllocateIrp(vcb->target->StackSize, FALSE);
	/* at the end of a page, a piece covers one more page */
	vcb->spare_mdl = IoAllocateMdl((PVOID)(ULONG_PTR)(PAGE_SIZE - 1), PIECE + 1, FALSE, FALSE, NULL);
	vcb->has_spare = vcb->spare_irp && vcb->spare_mdl;
	return vcb->has_spare;
}

void
spare_free(struct vcb *vcb)
{
	if (vcb->spare_irp)
		IoFreeIrp(vcb->spare_irp);
	if (vcb->spare_mdl)
		IoFreeMdl(vcb->spare_mdl);
}

static PIRP
spare_take(struct vcb *vcb)
{
	if (!vcb->has_spare)			/* the mount failed */
		return NULL;
	KeWaitForSingleObject(&vcb->spare_free, Executive, KernelMode, FALSE, NULL);
	IoReuseIrp(vcb->spare_irp, STATUS_SUCCESS);
	return vcb->spare_irp;
}

/* mdl: see disk_mdl(); NULL: buf, in nonpaged memory. */
static NTSTATUS
spare_io(struct vcb *vcb, UCHAR major, PMDL mdl, PVOID buf, ULONG len, ULONGLONG off,
	 ULONG_PTR *done)
{
	PUCHAR		va = buf;
	PMDL		part = vcb->spare_mdl;
	ULONG		at, now;
	ULONG_PTR	one;
	NTSTATUS	status = STATUS_SUCCESS;

	if (done)
		*done = 0;
	for (at = 0; at < len && NT_SUCCESS(status); at += now) {
		now = min(len - at, PIECE);
		if (!spare_take(vcb))
			return STATUS_INSUFFICIENT_RESOURCES;
		MmInitializeMdl(part, va + at, now);
		if (mdl)
			IoBuildPartialMdl(mdl, part, va + at, now);
		else
			MmBuildMdlForNonPagedPool(part);
		status = transfer(vcb->target, vcb->spare_irp, major, part, off + at, &one);
		if (mdl)
			MmPrepareMdlForReuse(part);
		KeSetEvent(&vcb->spare_free, IO_NO_INCREMENT, FALSE);
		if (done)
			*done += one;
		if (NT_SUCCESS(status) && one != now) {
			if (!done)
				status = STATUS_END_OF_MEDIA;
			break;
		}
	}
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

/* Same memory. To write, off and len are multiples of the sector. */
NTSTATUS
vol_buf(struct vcb *vcb, UCHAR major, PVOID buf, ULONG len, ULONGLONG off)
{
	NTSTATUS	status;

	status = major == IRP_MJ_READ ? disk_read(vcb->target, vcb->sector, buf, len, off) :
		 aligned(vcb->target, major, buf, len, off);
	if (status == STATUS_INSUFFICIENT_RESOURCES && !((off | len) & (vcb->sector - 1)))
		status = spare_io(vcb, major, NULL, buf, len, off, NULL);
	return status;
}

static NTSTATUS
plain_mdl(struct vcb *vcb, UCHAR major, PMDL mdl, ULONG skip, ULONG len, ULONGLONG off,
	  ULONG_PTR *done)
{
	NTSTATUS	status = disk_mdl(vcb->target, major, mdl, skip, len, off, done);

	if (status == STATUS_INSUFFICIENT_RESOURCES)
		status = spare_io(vcb, major, mdl, (PUCHAR)MmGetMdlVirtualAddress(mdl) + skip,
				  len, off, done);
	return status;
}

/* Flush the cache of the disk itself. */
static NTSTATUS
disk_flush(struct vcb *vcb)
{
	PDEVICE_OBJECT	dev = vcb->target;
	PIRP		irp = IoAllocateIrp(dev->StackSize, FALSE);
	BOOLEAN		spare = !irp;
	KEVENT		event;
	NTSTATUS	status;

	if (spare && !(irp = spare_take(vcb)))
		return STATUS_INSUFFICIENT_RESOURCES;
	KeInitializeEvent(&event, NotificationEvent, FALSE);
	irp->RequestorMode = KernelMode;
	irp->Tail.Overlay.Thread = PsGetCurrentThread();
	IoGetNextIrpStackLocation(irp)->MajorFunction = IRP_MJ_FLUSH_BUFFERS;
	IoSetCompletionRoutine(irp, io_done, &event, TRUE, TRUE, TRUE);
	(void)send(dev, irp);
	KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, NULL);
	status = irp->IoStatus.Status;
	if (spare)
		KeSetEvent(&vcb->spare_free, IO_NO_INCREMENT, FALSE);
	else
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
	if (!NT_SUCCESS(status) && code == IOCTL_STORAGE_MANAGE_DATA_SET_ATTRIBUTES)
		trace("trim refused", status);
	return status;
}

/*
 * How many times the medium of this drive was replaced. Possible wherever a write is: nothing here
 * waits for an APC.
 */
NTSTATUS
media_count(struct vcb *vcb, PULONG count)
{
	PDEVICE_OBJECT		dev = vcb->target;
	PIRP			irp = IoAllocateIrp(dev->StackSize, FALSE);
	BOOLEAN			spare = !irp;
	PIO_STACK_LOCATION	sp;
	KEVENT			event;
	NTSTATUS		status;

	if (spare && !(irp = spare_take(vcb)))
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
	if (spare)
		KeSetEvent(&vcb->spare_free, IO_NO_INCREMENT, FALSE);
	else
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
	if (!NT_SUCCESS(media_count(vcb, &count)) || count != vcb->media) {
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
			vol_buf(vcb, IRP_MJ_READ, buf, len, off));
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
	status = plain_mdl(vcb, major, mdl, skip, len, off, done);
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
			major == IRP_MJ_READ ? plain_mdl(vcb, major, mdl, skip, len, off, done) :
			!media_kept(vcb) ? STATUS_VERIFY_REQUIRED :
			write_result(vcb, plain_mdl(vcb, major, mdl, skip, len, off, done)));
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
			vol_buf(vcb, IRP_MJ_WRITE, buf, len, off)));
}

NTSTATUS
vol_flush(struct vcb *vcb)
{
	FOR_VOLUME(STAT_FLUSH, vcb->suspect ? STATUS_IO_DEVICE_ERROR :
			write_result(vcb, disk_flush(vcb)));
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
