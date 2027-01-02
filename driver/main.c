// SPDX-License-Identifier: GPL-2.0
/* Loading of the driver and dispatch of the requests. */
#include "fsd.h"

struct global global;

PVOID
fsd_alloc(SIZE_T size)
{
	PVOID	p = ExAllocatePoolWithTag(PagedPool, size, TAG_FSD);

	if (p)
		RtlZeroMemory(p, size);
	return p;
}

void
fsd_free(PVOID p)
{
	if (p)
		ExFreePoolWithTag(p, TAG_FSD);
}

static NTSTATUS
forward(PDEVICE_OBJECT dev, PIRP irp, BOOLEAN *sent)
{
	*sent = TRUE;
	IoSkipCurrentIrpStackLocation(irp);
	return IoCallDriver(((struct vcb *)dev->DeviceExtension)->target, irp);
}

/*
 * A disk command, through an open of the volume. The program sees the decrypted volume: its size,
 * and a disk that can't be written.
 */
static NTSTATUS
disk_command(PDEVICE_OBJECT dev, PIRP irp, BOOLEAN *sent)
{
	PIO_STACK_LOCATION	sp = SP(irp);
	struct vcb		*vcb = dev->DeviceExtension;
	GET_LENGTH_INFORMATION	*length = irp->AssociatedIrp.SystemBuffer;

	if (sp->Parameters.DeviceIoControl.IoControlCode == IOCTL_STORAGE_MANAGE_DATA_SET_ATTRIBUTES &&
	    program_of(irp) != RESIZER_NONE) {
		BOOLEAN		mine;
		NTSTATUS	status = trim_for_windows(vcb, irp, sp, &mine);

		if (mine)
			return status;
	}
	/* between the two requests of FSCTL_SHRINK_VOLUME: never less than what the files need */
	if (sp->Parameters.DeviceIoControl.IoControlCode == IOCTL_VOLUME_PREPARE_FOR_SHRINK &&
	    (!irp->AssociatedIrp.SystemBuffer ||
	     sp->Parameters.DeviceIoControl.InputBufferLength < sizeof(ULONGLONG) || !vcb->shrink_to ||
	     *(PULONGLONG)irp->AssociatedIrp.SystemBuffer < vcb->shrink_to))
		return STATUS_INVALID_PARAMETER;
	if (vcb->crypt)
		switch (sp->Parameters.DeviceIoControl.IoControlCode) {
		case IOCTL_DISK_GET_LENGTH_INFO:
			if (!length || sp->Parameters.DeviceIoControl.OutputBufferLength < sizeof(*length))
				return STATUS_BUFFER_TOO_SMALL;
			length->Length.QuadPart = vcb->size;
			irp->IoStatus.Information = sizeof(*length);
			return STATUS_SUCCESS;
		case IOCTL_DISK_IS_WRITABLE:
		case IOCTL_STORAGE_MANAGE_DATA_SET_ATTRIBUTES:
			return STATUS_MEDIA_WRITE_PROTECTED;
		}
	return forward(dev, irp, sent);
}

static NTSTATUS
handle(PDEVICE_OBJECT dev, PIRP irp, BOOLEAN *sent)
{
	PIO_STACK_LOCATION	sp = SP(irp);
	BOOLEAN			is_volume = dev != global.device;

	switch (sp->MajorFunction) {
	case IRP_MJ_CREATE:		return fsd_create(dev, irp, sent);
	case IRP_MJ_CLEANUP:		return fsd_cleanup(dev, irp, sent);
	case IRP_MJ_CLOSE:		return fsd_close(dev, irp, sent);
	case IRP_MJ_READ:		return fsd_read(dev, irp, sent);
	case IRP_MJ_WRITE:		return fsd_write(dev, irp, sent);
	case IRP_MJ_DIRECTORY_CONTROL:	return fsd_directory(dev, irp, sent);
	case IRP_MJ_QUERY_INFORMATION:	return fsd_query_info(dev, irp, sent);
	case IRP_MJ_SET_INFORMATION:	return fsd_set_info(dev, irp, sent);
	case IRP_MJ_QUERY_VOLUME_INFORMATION:
					return fsd_query_volume(dev, irp, sent);
	case IRP_MJ_FILE_SYSTEM_CONTROL: return fsd_fsctl(dev, irp, sent);
	case IRP_MJ_LOCK_CONTROL:	return fsd_lock(dev, irp, sent);
	case IRP_MJ_PNP:		return fsd_pnp(dev, irp, sent);
	case IRP_MJ_DEVICE_CONTROL:
		/* the disk commands, through an open of the volume */
		if (is_volume && FCB(sp->FileObject) &&
		    FCB(sp->FileObject)->kind == FCB_VOLUME)
			return disk_command(dev, irp, sent);
		return STATUS_INVALID_DEVICE_REQUEST;
	case IRP_MJ_FLUSH_BUFFERS:	return fsd_flush(dev, irp, sent);
	case IRP_MJ_SYSTEM_CONTROL:
		if (is_volume)
			return forward(dev, irp, sent);
		return STATUS_INVALID_DEVICE_REQUEST;
	case IRP_MJ_SHUTDOWN:		return fsd_shutdown(dev, irp, sent);
	case IRP_MJ_QUERY_EA:
		return STATUS_NO_EAS_ON_FILE;
	case IRP_MJ_SET_EA:
		return STATUS_EAS_NOT_SUPPORTED;
	case IRP_MJ_SET_SECURITY:
		/* for Windows, a volume without rights: it then accepts the request */
		if (is_volume && ((struct vcb *)dev->DeviceExtension)->writable)
			return STATUS_INVALID_DEVICE_REQUEST;
		return STATUS_MEDIA_WRITE_PROTECTED;
	case IRP_MJ_SET_VOLUME_INFORMATION:	return fsd_set_volume(dev, irp, sent);
	default:
		return STATUS_INVALID_DEVICE_REQUEST;
	}
}

static LONG
filter(NTSTATUS code)
{
	/* a read error raised by the cache is normal; a bug is not */
	return FsRtlIsNtstatusExpected(code) ? EXCEPTION_EXECUTE_HANDLER :
			EXCEPTION_CONTINUE_SEARCH;
}

/* IO_FILE_SYSTEM_CORRUPT_WITH_NAME of ntiologc.h: event 55 of the System log */
#define CORRUPT_WITH_NAME	((NTSTATUS)0xC0040037)

/* Once per mount. NTFS writes it too. VolFormat waits for it to offer a repair. No lock held. */
void
log_damaged(struct vcb *vcb)
{
	UCHAR			buf[sizeof(OBJECT_NAME_INFORMATION) + ERROR_LOG_MAXIMUM_SIZE];
	POBJECT_NAME_INFORMATION name = (POBJECT_NAME_INFORMATION)buf;
	PIO_ERROR_LOG_PACKET	entry;
	ULONG			size;

	if (!vcb->damaged || (vcb->flags & (VCB_DISMOUNTED | VCB_LOST | VCB_LOCKED)) ||
	    InterlockedExchange(&vcb->logged, 1))
		return;
	/* \Device\HarddiskVolume5: the other devices of the volume may have no name */
	if (!NT_SUCCESS(ObQueryNameString(vcb->vpb->RealDevice, name, sizeof(buf), &size)))
		return;
	size = sizeof(*entry) + name->Name.Length + sizeof(WCHAR);
	if (!name->Name.Length || size > ERROR_LOG_MAXIMUM_SIZE)
		return;
	entry = IoAllocateErrorLogEntry(global.driver, (UCHAR)size);
	if (!entry)
		return;
	RtlZeroMemory(entry, size);
	entry->ErrorCode = CORRUPT_WITH_NAME;
	entry->FinalStatus = STATUS_DISK_CORRUPT_ERROR;
	entry->NumberOfStrings = 1;
	entry->StringOffset = sizeof(*entry);
	RtlCopyMemory(entry + 1, name->Name.Buffer, name->Name.Length);
	IoWriteErrorLogEntry(entry);
}

/*
 * Something that a program believes written did not reach the disk, and nobody is left to receive
 * the error: the message of Windows and event 50, as with NTFS and FAT. path: NULL, the metadata.
 */
void
tell_lost(struct vcb *vcb, PUNICODE_STRING path)
{
	ULONG			size, len = path ? path->Length : 0, room = 512 + len;
	POBJECT_NAME_INFORMATION name = fsd_alloc(room);
	PIO_ERROR_LOG_PACKET	entry;
	PWSTR			end;

	trace("write lost", len);
	if (!name)
		return;
	if (NT_SUCCESS(ObQueryNameString(vcb->vpb->RealDevice, name, 512, &size)) &&
	    name->Name.Length) {
		end = name->Name.Buffer + name->Name.Length / sizeof(WCHAR);
		if (len)
			RtlCopyMemory(end, path->Buffer, len);
		name->Name.MaximumLength = name->Name.Length = (USHORT)(name->Name.Length + len);
		IoRaiseInformationalHardError(STATUS_LOST_WRITEBEHIND_DATA, &name->Name, NULL);
		/* the log has less room: the start of a long name */
		len = min(name->Name.Length, (ERROR_LOG_MAXIMUM_SIZE - sizeof(*entry)) /
			  sizeof(WCHAR) * sizeof(WCHAR) - sizeof(WCHAR));
		size = sizeof(*entry) + len + sizeof(WCHAR);
		entry = IoAllocateErrorLogEntry(global.driver, (UCHAR)size);
		if (entry) {
			RtlZeroMemory(entry, size);
			entry->ErrorCode = IO_LOST_DELAYED_WRITE;
			entry->FinalStatus = STATUS_LOST_WRITEBEHIND_DATA;
			entry->NumberOfStrings = 1;
			entry->StringOffset = sizeof(*entry);
			RtlCopyMemory(entry + 1, name->Name.Buffer, len);
			IoWriteErrorLogEntry(entry);
		}
	}
	fsd_free(name);
}

/*
 * Once per mount, tell Windows that the volume is there (BitLocker waits for this before it
 * decrypts a volume for good) and, if it does, that it needs chkdsk, as NTFS does. The events
 * need an open file, and no lock held: they are sent at the end of an ordinary request.
 */
static void
tell_windows(PDEVICE_OBJECT dev, PIRP irp)
{
	PIO_STACK_LOCATION	sp = SP(irp);
	struct vcb		*vcb;

	if (dev == global.device || (irp->Flags & IRP_PAGING_IO))
		return;
	switch (sp->MajorFunction) {
	case IRP_MJ_FILE_SYSTEM_CONTROL:
		if (sp->MinorFunction != IRP_MN_USER_FS_REQUEST)
			return;
		break;
	case IRP_MJ_READ:
	case IRP_MJ_WRITE:
	case IRP_MJ_DIRECTORY_CONTROL:
	case IRP_MJ_QUERY_INFORMATION:
	case IRP_MJ_SET_INFORMATION:
	case IRP_MJ_QUERY_VOLUME_INFORMATION:
	case IRP_MJ_CLEANUP:
		break;
	default:
		return;
	}
	/* after a close, the volume may be gone; for the others, the open file keeps it in memory */
	vcb = dev->DeviceExtension;
	if (!sp->FileObject || !FCB(sp->FileObject) ||
	    (vcb->flags & (VCB_DISMOUNTED | VCB_LOST | VCB_LOCKED)))
		return;
	if (!vcb->announced && !InterlockedExchange(&vcb->announced, 1))
		FsRtlNotifyVolumeEvent(sp->FileObject, FSRTL_VOLUME_MOUNT);
	if (!vcb->damaged || vcb->told)
		return;
	if (!InterlockedExchange(&vcb->told, 1))
		FsRtlNotifyVolumeEvent(sp->FileObject, FSRTL_VOLUME_NEEDS_CHKDSK);
	if (!InterlockedExchange(&vcb->alerted, 1))
		alert_windows(vcb);
	log_damaged(vcb);
}

static NTSTATUS NTAPI
dispatch(PDEVICE_OBJECT dev, PIRP irp)
{
	BOOLEAN		sent = FALSE;
	NTSTATUS	status;

	STAT_BEGIN(begun);
#ifdef XFSWIN_STATS
	ULONG		what = irp->Flags & IRP_PAGING_IO ? STAT_PAGING : SP(irp)->MajorFunction;
#endif
	FsRtlEnterFileSystem();
	irp->IoStatus.Information = 0;
	__try {
		status = handle(dev, irp, &sent);
	} __except (filter(GetExceptionCode())) {
		status = GetExceptionCode();
		irp->IoStatus.Information = 0;
		/* nothing here refuses to wait: this is how the cache of Windows can say it has no memory */
		if (status == STATUS_CANT_WAIT)
			status = STATUS_INSUFFICIENT_RESOURCES;
	}
	if (!sent) {
		tell_windows(dev, irp);
		irp->IoStatus.Status = status;
		IoCompleteRequest(irp, NT_SUCCESS(status) ? IO_DISK_INCREMENT :
				  IO_NO_INCREMENT);
	}
	FsRtlExitFileSystem();
	STAT_END(what, begun);
	return status;
}

static NTSTATUS NTAPI
dispatch_pnp(PDEVICE_OBJECT dev, PIRP irp)
{
	/* Information and Status belong to the drivers below */
	BOOLEAN		sent = FALSE;
	NTSTATUS	status;

	FsRtlEnterFileSystem();
	status = fsd_pnp(dev, irp, &sent);
	if (!sent) {
		irp->IoStatus.Status = status;
		IoCompleteRequest(irp, IO_NO_INCREMENT);
	}
	FsRtlExitFileSystem();
	return status;
}

static void
do_init(void *arg)
{
	xc_free_owned = krt_free_owned;
	xc_can_begin = krt_ready;
	*(int *)arg = xc_init();
}

/* DWORD value of the registry; 0 if it is missing. */
static ULONG
read_setting(ULONG root, PCWSTR path, PCWSTR key, PCWSTR value)
{
	RTL_QUERY_REGISTRY_TABLE	table[3];
	ULONG				result = 0, none = 0;

	RtlZeroMemory(table, sizeof(table));
	table[0].Flags = RTL_QUERY_REGISTRY_SUBKEY;
	table[0].Name = (PWCHAR)key;
	table[1].Flags = RTL_QUERY_REGISTRY_DIRECT | 0x100;	/* TYPECHECK */
	table[1].Name = (PWCHAR)value;
	table[1].EntryContext = &result;
	table[1].DefaultType = REG_DWORD << 24 | REG_DWORD;
	table[1].DefaultData = &none;
	table[1].DefaultLength = sizeof(none);
	return NT_SUCCESS(RtlQueryRegistryValues(root, path, table, NULL, NULL)) ? result : 0;
}

static void
read_settings(PUNICODE_STRING registry)
{
	PWCHAR	path = fsd_alloc(registry->Length + sizeof(WCHAR));

	/* 1: never write anything */
	if (path) {
		RtlCopyMemory(path, registry->Buffer, registry->Length);
		global.read_only = !!read_setting(RTL_REGISTRY_ABSOLUTE, path, L"Parameters",
						  L"ReadOnly");
		fsd_free(path);
	}
	/* "fsutil behavior set DisableDeleteNotify 1" */
	global.no_trim = !!read_setting(RTL_REGISTRY_CONTROL, L"", L"FileSystem",
					L"DisableDeleteNotification");
}

NTSTATUS NTAPI DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry);

NTSTATUS NTAPI
DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry)
{
	UNICODE_STRING	name = RTL_CONSTANT_STRING(L"\\Xfs");
	NTSTATUS	status;
	int		i, error = 0;

	global.driver = driver;
	read_settings(registry);
	InitializeListHead(&global.vcbs);
	InitializeListHead(&global.closes);
	InitializeListHead(&global.unlocked);
	ExInitializeFastMutex(&global.unlocked_lock);
	ExInitializeFastMutex(&global.closes_lock);
	KeInitializeEvent(&global.wake, SynchronizationEvent, FALSE);
	ExInitializeResourceLite(&global.lock);
	ExInitializeResourceLite(&global.core);
	ExInitializeResourceLite(&global.letters);
	InitializeListHead(&global.hidden);
	ExInitializeFastMutex(&global.arrivals_lock);
	InitializeListHead(&global.arrivals);
	status = IoCreateDevice(driver, 0, &name, FILE_DEVICE_DISK_FILE_SYSTEM, 0,
				FALSE, &global.device);
	if (NT_SUCCESS(status)) {
		status = core_run(do_init, &error);
		if (NT_SUCCESS(status) && error)
			status = core_status(error);
		if (NT_SUCCESS(status))
			status = background_start();
		if (!NT_SUCCESS(status))
			IoDeleteDevice(global.device);
	}
	if (!NT_SUCCESS(status)) {
		ExDeleteResourceLite(&global.letters);
		ExDeleteResourceLite(&global.core);
		ExDeleteResourceLite(&global.lock);
		return status;
	}

	for (i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++)
		driver->MajorFunction[i] = dispatch;
	driver->MajorFunction[IRP_MJ_PNP] = dispatch_pnp;

	global.cache.AcquireForLazyWrite = cache_acquire;
	global.cache.ReleaseFromLazyWrite = cache_release;
	global.cache.AcquireForReadAhead = cache_acquire;
	global.cache.ReleaseFromReadAhead = cache_release;

	global.fast_io.SizeOfFastIoDispatch = sizeof(global.fast_io);
	global.fast_io.FastIoCheckIfPossible = fast_check;
	global.fast_io.FastIoRead = FsRtlCopyRead;
	global.fast_io.FastIoQueryBasicInfo = fast_basic;
	global.fast_io.FastIoQueryStandardInfo = fast_standard;
	global.fast_io.FastIoQueryNetworkOpenInfo = fast_network;
	global.fast_io.MdlRead = FsRtlMdlReadDev;
	global.fast_io.MdlReadComplete = FsRtlMdlReadCompleteDev;
	global.fast_io.PrepareMdlWrite = fast_prepare;
	global.fast_io.MdlWriteComplete = fast_written;
	driver->FastIoDispatch = &global.fast_io;

	/* No DriverUnload: a filesystem stays loaded. */
	global.device->Flags &= ~DO_DEVICE_INITIALIZING;
	IoRegisterShutdownNotification(global.device);
	IoRegisterFileSystem(global.device);
	luks_start();
	automount_start();
	trace("loaded", 0);
	return STATUS_SUCCESS;
}
