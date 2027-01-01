// SPDX-License-Identifier: GPL-2.0
/*
 * Reads and writes that nobody waits for: a program that sends many of them at once gets them all
 * to the disk together, as with NTFS. Only for the simple case: without the cache, on blocks that
 * follow each other and that already have their place.
 */
#include "fsd.h"

struct later {
	PIRP		irp;		/* of Windows */
	struct vcb	*vcb;
	struct fcb	*fcb;		/* the open file keeps it until the end of the request */
	PMDL		part;
	ULONGLONG	off;
	ULONG		len;
	BOOLEAN		writing;
	PIO_WORKITEM	item;
};

/* The locks belong to the request, not to the thread that started it. */
#define OWNER(l)	((PVOID)((ULONG_PTR)(l) | 3))

/* Up to DISPATCH_LEVEL */
static void
finish(struct later *l, NTSTATUS status)
{
	PIRP	irp = l->irp;

	irp->IoStatus.Status = status;
	irp->IoStatus.Information = NT_SUCCESS(status) ? l->len : 0;
	ExReleaseRundownProtection(&l->vcb->disk_use);
	ExReleaseResourceForThreadLite(&l->fcb->map_lock, (ERESOURCE_THREAD)OWNER(l));
	if (l->writing)
		ExReleaseResourceForThreadLite(&l->fcb->resource, (ERESOURCE_THREAD)OWNER(l));
	ExFreePoolWithTag(l, TAG_FSD);
	IoCompleteRequest(irp, IO_DISK_INCREMENT);
}

/* The disk may have changed: the ordinary way knows what to do. */
static VOID NTAPI
write_again(PDEVICE_OBJECT unused, PVOID context)
{
	struct later	*l = context;
	NTSTATUS	status;

	UNREFERENCED_PARAMETER(unused);
	IoFreeWorkItem(l->item);
	FsRtlEnterFileSystem();
	status = overwrite(l->fcb, l->irp->MdlAddress, l->off, l->len);
	FsRtlExitFileSystem();
	finish(l, status);
}

static NTSTATUS NTAPI
transferred(PDEVICE_OBJECT dev, PIRP irp, PVOID context)
{
	struct later	*l = context;
	NTSTATUS	status = irp->IoStatus.Status;

	UNREFERENCED_PARAMETER(dev);
	if (NT_SUCCESS(status) && irp->IoStatus.Information != l->len)
		status = STATUS_END_OF_MEDIA;
	IoFreeMdl(l->part);
	IoFreeIrp(irp);
	if (status == STATUS_VERIFY_REQUIRED && l->writing) {
		l->item = IoAllocateWorkItem(global.device);
		if (l->item) {
			IoQueueWorkItem(l->item, write_again, DelayedWorkQueue, l);
			return STATUS_MORE_PROCESSING_REQUIRED;
		}
	}
	finish(l, l->writing ? write_result(l->vcb, status) : status);
	return STATUS_MORE_PROCESSING_REQUIRED;
}

/*
 * With fcb->map_lock shared, and fcb->resource too for a write. TRUE: the request is gone with
 * these locks, return STATUS_PENDING. FALSE: nothing is done.
 */
BOOLEAN
start_transfer(struct fcb *fcb, PIRP irp, ULONGLONG off, ULONG len, BOOLEAN writing)
{
	struct vcb		*vcb = fcb->vcb;
	struct extent		*e;
	struct later		*l;
	PIO_STACK_LOCATION	sp;
	PDEVICE_OBJECT		dev = vcb->target;
	PVOID			va = MmGetMdlVirtualAddress(irp->MdlAddress);
	ULONGLONG		disk;
	PIRP			own;

	if (len > MAX_TRANSFER || vcb->crypt || !fcb->mapped)
		return FALSE;
	e = find_extent(fcb, off);
	if (!e || e->disk < 0 || off + len > e->off + e->len)
		return FALSE;
	disk = e->disk + (off - e->off);
	if (((disk | len) & (vcb->sector - 1)) || (vcb->masked && disk < MASK_SIZE) ||
	    (writing && !vol_kept(vcb)))
		return FALSE;
	l = ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(*l), TAG_FSD);
	if (!l)
		return FALSE;
	own = IoAllocateIrp(dev->StackSize, FALSE);
	l->part = IoAllocateMdl(va, len, FALSE, FALSE, NULL);
	if (!own || !l->part || !ExAcquireRundownProtection(&vcb->disk_use)) {
		if (own)
			IoFreeIrp(own);
		if (l->part)
			IoFreeMdl(l->part);
		ExFreePoolWithTag(l, TAG_FSD);
		return FALSE;
	}
	IoBuildPartialMdl(irp->MdlAddress, l->part, va, len);
	l->irp = irp;
	l->vcb = vcb;
	l->fcb = fcb;
	l->off = off;
	l->len = len;
	l->writing = writing;

	own->MdlAddress = l->part;
	own->UserBuffer = va;
	own->Flags = IRP_NOCACHE | (writing ? IRP_WRITE_OPERATION : IRP_READ_OPERATION);
	own->RequestorMode = KernelMode;
	own->Tail.Overlay.Thread = PsGetCurrentThread();
	sp = IoGetNextIrpStackLocation(own);
	sp->MajorFunction = writing ? IRP_MJ_WRITE : IRP_MJ_READ;
	/* see disk_mdl() */
	sp->Flags = writing ? 0 : SL_OVERRIDE_VERIFY_VOLUME;
	sp->Parameters.Read.Length = len;
	sp->Parameters.Read.ByteOffset.QuadPart = disk;
	IoSetCompletionRoutine(own, transferred, l, TRUE, TRUE, TRUE);

	ExSetResourceOwnerPointer(&fcb->map_lock, OWNER(l));
	if (writing)
		ExSetResourceOwnerPointer(&fcb->resource, OWNER(l));
	IoMarkIrpPending(irp);
	(void)IoCallDriver(dev, own);
	return TRUE;
}
