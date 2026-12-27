// SPDX-License-Identifier: GPL-2.0
/* Acces au disque : toujours attendu, avec un IRP a nous. */
#include "fsd.h"

static NTSTATUS NTAPI
io_done(PDEVICE_OBJECT dev, PIRP irp, PVOID event)
{
	UNREFERENCED_PARAMETER(dev);
	UNREFERENCED_PARAMETER(irp);
	KeSetEvent(event, IO_DISK_INCREMENT, FALSE);
	return STATUS_MORE_PROCESSING_REQUIRED;		/* libere par l'appelant */
}

/* Lire ou ecrire len octets d'un MDL verrouille, a partir de skip. */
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
	/* une ecriture sur un disque peut-etre change doit echouer */
	sp->Flags = major == IRP_MJ_READ ? SL_OVERRIDE_VERIFY_VOLUME : 0;
	/* Read et Write ont la meme disposition */
	sp->Parameters.Read.Length = len;
	sp->Parameters.Read.ByteOffset.QuadPart = off;
	IoSetCompletionRoutine(irp, io_done, &event, TRUE, TRUE, TRUE);

	/* io_done garde l'IRP : l'evenement est toujours signale */
	(void)IoCallDriver(dev, irp);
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

/* buf : memoire non paginee. Tout alignement est accepte. */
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

/* Meme memoire ; off et len sont des multiples du secteur. */
NTSTATUS
disk_write(PDEVICE_OBJECT dev, PVOID buf, ULONG len, ULONGLONG off)
{
	return aligned(dev, IRP_MJ_WRITE, buf, len, off);
}

/* Vider le cache du disque lui-meme. */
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
	(void)IoCallDriver(dev, irp);
	KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, NULL);
	status = irp->IoStatus.Status;
	IoFreeIrp(irp);
	/* un disque sans cache peut ne pas connaitre cette commande */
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
	IoGetNextIrpStackLocation(irp)->Flags |= SL_OVERRIDE_VERIFY_VOLUME;
	status = IoCallDriver(dev, irp);
	if (status == STATUS_PENDING) {
		KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, NULL);
		status = ios.Status;
	}
	return status;
}

/* Le gestionnaire d'E/S libere irp->MdlAddress a la fin de la requete. */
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
