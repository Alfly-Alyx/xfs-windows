// SPDX-License-Identifier: GPL-2.0
/*
 * Damage found while the disk is in use. Windows only looks at a disk when it arrives: the driver
 * says that the medium left and came back, and Windows then offers to repair it. The volume stays
 * mounted, its files stay open. See part 5 of docs/adding-a-filesystem.md in VolFormat.
 */
#include "fsd.h"

struct alert {
	PIO_WORKITEM	item;
	PDEVICE_OBJECT	target;		/* with a reference: the disk can leave at any time */
};

/*
 * The physical device under the volume, with a reference, or NULL. Vpb->RealDevice is not always
 * one, and IoReportTargetDeviceChangeAsynchronous() stops the PC if it gets another one.
 */
static PDEVICE_OBJECT
physical_device(PDEVICE_OBJECT target)
{
	PDEVICE_RELATIONS	list;
	PIO_STACK_LOCATION	sp;
	IO_STATUS_BLOCK		ios;
	PDEVICE_OBJECT		found = NULL;
	NTSTATUS		status;
	KEVENT			event;
	PIRP			irp;

	KeInitializeEvent(&event, NotificationEvent, FALSE);
	irp = IoBuildSynchronousFsdRequest(IRP_MJ_PNP, target, NULL, 0, NULL, &event, &ios);
	if (!irp)
		return NULL;
	irp->IoStatus.Status = STATUS_NOT_SUPPORTED;
	irp->IoStatus.Information = 0;
	sp = IoGetNextIrpStackLocation(irp);
	sp->MinorFunction = IRP_MN_QUERY_DEVICE_RELATIONS;
	sp->Parameters.QueryDeviceRelations.Type = TargetDeviceRelation;
	ios.Information = 0;
	status = IoCallDriver(target, irp);
	if (status == STATUS_PENDING) {
		KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, NULL);
		status = ios.Status;
	}
	list = (PDEVICE_RELATIONS)ios.Information;
	if (!NT_SUCCESS(status) || !list)
		return NULL;
	if (list->Count)
		found = list->Objects[0];
	ExFreePool(list);
	return found;
}

/* Is the volume still there, and does it still need the repair? */
static BOOLEAN
is_damaged(PDEVICE_OBJECT target)
{
	PLIST_ENTRY	e;
	struct vcb	*vcb;
	BOOLEAN		yes = FALSE;

	KeEnterCriticalRegion();
	ExAcquireResourceSharedLite(&global.lock, TRUE);
	for (e = global.vcbs.Flink; e != &global.vcbs && !yes; e = e->Flink) {
		vcb = CONTAINING_RECORD(e, struct vcb, link);
		yes = vcb->target == target && vcb->damaged &&
		      !(vcb->flags & (VCB_DISMOUNTED | VCB_LOST | VCB_LOCKED));
	}
	ExReleaseResourceLite(&global.lock);
	KeLeaveCriticalRegion();
	return yes;
}

static VOID NTAPI
send_alert(PDEVICE_OBJECT dev, PVOID arg)
{
	/* GUID_IO_MEDIA_REMOVAL, GUID_IO_MEDIA_ARRIVAL */
	static const GUID	events[2] = {
		{ 0xd07433c1, 0xa98e, 0x11d2, { 0x91, 0x7a, 0x00, 0xa0, 0xc9, 0x06, 0x8f, 0xf3 } },
		{ 0xd07433c0, 0xa98e, 0x11d2, { 0x91, 0x7a, 0x00, 0xa0, 0xc9, 0x06, 0x8f, 0xf3 } } };
	TARGET_DEVICE_CUSTOM_NOTIFICATION n;
	struct alert		*a = arg;
	PDEVICE_OBJECT		pdo = is_damaged(a->target) ? physical_device(a->target) : NULL;
	NTSTATUS		status = STATUS_NO_SUCH_DEVICE;
	ULONG			i;

	UNREFERENCED_PARAMETER(dev);
	trace("alert", !!pdo);
	for (i = 0; pdo && i < 2; i++) {
		RtlZeroMemory(&n, sizeof(n));
		n.Version = 1;
		n.Size = sizeof(n);
		n.Event = events[i];
		n.NameBufferOffset = -1;
		status = IoReportTargetDeviceChangeAsynchronous(pdo, &n, NULL, NULL);
		trace("alert sent", status);
		if (!NT_SUCCESS(status))
			break;
	}
	global.alerted = status;
	if (pdo)
		ObDereferenceObject(pdo);
	ObDereferenceObject(a->target);
	IoFreeWorkItem(a->item);
	ExFreePoolWithTag(a, TAG_FSD);
}

/* A LUKS volume is only read: Windows can't repair it. The caller keeps the volume in memory. */
void
alert_windows(struct vcb *vcb)
{
	struct alert	*a;

	if (vcb->crypt || vcb->exposed)
		return;
	a = ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(*a), TAG_FSD);
	if (!a)
		return;
	/* the work item keeps the driver in memory */
	a->item = IoAllocateWorkItem(global.device);
	if (!a->item) {
		ExFreePoolWithTag(a, TAG_FSD);
		return;
	}
	a->target = vcb->target;
	ObReferenceObject(a->target);
	IoQueueWorkItem(a->item, send_alert, DelayedWorkQueue, a);
}
