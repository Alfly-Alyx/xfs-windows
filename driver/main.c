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
	struct vcb		*vcb = dev->DeviceExtension;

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
	/* the open file keeps the volume in memory */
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

/* --- study of the resizing, never to be merged: what Windows asks a mounted volume --- */

static char		*probe_text;
static ULONG		probe_len;
static FAST_MUTEX	probe_lock;
ULONG			probe_mode;
#define PROBE_MAX	(256 << 10)
#define FSCTL_PROBE_READ CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 0xF70, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define FSCTL_PROBE_MODE CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 0xF71, METHOD_BUFFERED, FILE_ANY_ACCESS)

struct probe { char line[256]; ULONG n; };

static void
probe_text_add(struct probe *p, const char *s)
{
	while (*s && p->n < sizeof(p->line) - 1)
		p->line[p->n++] = *s++;
}

static void
probe_hex(struct probe *p, ULONGLONG v, int digits)
{
	while (digits-- > 0 && p->n < sizeof(p->line) - 1)
		p->line[p->n++] = "0123456789abcdef"[v >> (digits * 4) & 15];
}

/* before the request: the buffer is shared with the answer */
static BOOLEAN
probe_begin(PDEVICE_OBJECT dev, PIRP irp, struct probe *p)
{
	PIO_STACK_LOCATION	sp = SP(irp);
	UNICODE_STRING		*name;
	PUCHAR			in = irp->AssociatedIrp.SystemBuffer;
	ULONG			i, start, len = 0, code;

	p->n = 0;
	if (dev == global.device || !probe_text)
		return FALSE;
	if (sp->MajorFunction == IRP_MJ_FILE_SYSTEM_CONTROL &&
	    sp->MinorFunction != IRP_MN_USER_FS_REQUEST)
		return FALSE;
	if (sp->MajorFunction != IRP_MJ_FILE_SYSTEM_CONTROL &&
	    sp->MajorFunction != IRP_MJ_DEVICE_CONTROL &&
	    sp->MajorFunction != IRP_MJ_QUERY_VOLUME_INFORMATION)
		return FALSE;
	if (NT_SUCCESS(SeLocateProcessImageName(PsGetCurrentProcess(), &name))) {
		for (start = i = name->Length / sizeof(WCHAR); i && name->Buffer[i - 1] != '\\'; i--)
			start = i - 1;
		for (i = start; i < name->Length / sizeof(WCHAR) && p->n < 40; i++)
			p->line[p->n++] = (char)name->Buffer[i];
		ExFreePool(name);
	}
	if (sp->MajorFunction == IRP_MJ_QUERY_VOLUME_INFORMATION) {
		probe_text_add(p, " info ");
		probe_hex(p, sp->Parameters.QueryVolume.FsInformationClass, 2);
		return TRUE;
	}
	code = sp->Parameters.DeviceIoControl.IoControlCode;
	probe_text_add(p, sp->MajorFunction == IRP_MJ_DEVICE_CONTROL ? " ioctl " : " fsctl ");
	probe_hex(p, code, 8);
	probe_text_add(p, " in ");
	if (in && (code & 3) == METHOD_BUFFERED)
		len = min(sp->Parameters.DeviceIoControl.InputBufferLength, 48);
	for (i = 0; i < len; i++)
		probe_hex(p, in[i], 2);
	return TRUE;
}

static void
probe_end(struct probe *p, NTSTATUS status, BOOLEAN sent)
{
	probe_text_add(p, sent ? " below " : " = ");
	probe_hex(p, (ULONG)status, 8);
	probe_text_add(p, "\n");
	ExAcquireFastMutex(&probe_lock);
	if (probe_len + p->n <= PROBE_MAX) {
		RtlCopyMemory(probe_text + probe_len, p->line, p->n);
		probe_len += p->n;
	}
	ExReleaseFastMutex(&probe_lock);
}

/* on \Xfs. TRUE: it was for the study */
static BOOLEAN
probe_control(PDEVICE_OBJECT dev, PIRP irp, NTSTATUS *status)
{
	PIO_STACK_LOCATION	sp = SP(irp);
	ULONG			code = sp->Parameters.FileSystemControl.FsControlCode, len;

	if (dev != global.device || sp->MajorFunction != IRP_MJ_FILE_SYSTEM_CONTROL ||
	    sp->MinorFunction != IRP_MN_USER_FS_REQUEST ||
	    (code != FSCTL_PROBE_READ && code != FSCTL_PROBE_MODE))
		return FALSE;
	*status = STATUS_INVALID_PARAMETER;
	if (!irp->AssociatedIrp.SystemBuffer)
		return TRUE;
	if (code == FSCTL_PROBE_MODE) {
		if (sp->Parameters.FileSystemControl.InputBufferLength != sizeof(ULONG))
			return TRUE;
		probe_mode = *(PULONG)irp->AssociatedIrp.SystemBuffer;
	} else {
		ExAcquireFastMutex(&probe_lock);
		len = min(probe_len, sp->Parameters.FileSystemControl.OutputBufferLength);
		RtlCopyMemory(irp->AssociatedIrp.SystemBuffer, probe_text, len);
		probe_len = 0;
		ExReleaseFastMutex(&probe_lock);
		irp->IoStatus.Information = len;
	}
	*status = STATUS_SUCCESS;
	return TRUE;
}

static NTSTATUS NTAPI
dispatch(PDEVICE_OBJECT dev, PIRP irp)
{
	BOOLEAN		sent = FALSE, seen = FALSE;
	struct probe	probe;
	NTSTATUS	status;

	STAT_BEGIN(begun);
#ifdef XFSWIN_STATS
	ULONG		what = irp->Flags & IRP_PAGING_IO ? STAT_PAGING : SP(irp)->MajorFunction;
#endif
	FsRtlEnterFileSystem();
	seen = probe_begin(dev, irp, &probe);
	irp->IoStatus.Information = 0;
	__try {
		if (!probe_control(dev, irp, &status))
			status = handle(dev, irp, &sent);
	} __except (filter(GetExceptionCode())) {
		status = GetExceptionCode();
		irp->IoStatus.Information = 0;
	}
	if (seen)
		probe_end(&probe, status, sent);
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
	ExInitializeFastMutex(&probe_lock);
	probe_text = ExAllocatePoolWithTag(NonPagedPoolNx, PROBE_MAX, TAG_FSD);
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
