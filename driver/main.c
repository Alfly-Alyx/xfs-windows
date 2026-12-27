// SPDX-License-Identifier: GPL-2.0
/* Chargement du driver et aiguillage des requetes. */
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
		/* les commandes du disque, par une ouverture du volume */
		if (is_volume && FCB(sp->FileObject) &&
		    FCB(sp->FileObject)->kind == FCB_VOLUME)
			return forward(dev, irp, sent);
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
		/* pour Windows, un volume sans droits : il accepte alors la demande */
		if (is_volume && ((struct vcb *)dev->DeviceExtension)->writable)
			return STATUS_INVALID_DEVICE_REQUEST;
		return STATUS_MEDIA_WRITE_PROTECTED;
	case IRP_MJ_SET_VOLUME_INFORMATION:
		return STATUS_MEDIA_WRITE_PROTECTED;
	default:
		return STATUS_INVALID_DEVICE_REQUEST;
	}
}

static LONG
filter(NTSTATUS code)
{
	/* une erreur de lecture levee par le cache est normale ; un bogue non */
	return FsRtlIsNtstatusExpected(code) ? EXCEPTION_EXECUTE_HANDLER :
			EXCEPTION_CONTINUE_SEARCH;
}

static NTSTATUS NTAPI
dispatch(PDEVICE_OBJECT dev, PIRP irp)
{
	BOOLEAN		sent = FALSE;
	NTSTATUS	status;

	FsRtlEnterFileSystem();
	irp->IoStatus.Information = 0;
	__try {
		status = handle(dev, irp, &sent);
	} __except (filter(GetExceptionCode())) {
		status = GetExceptionCode();
		irp->IoStatus.Information = 0;
	}
	if (!sent) {
		irp->IoStatus.Status = status;
		IoCompleteRequest(irp, NT_SUCCESS(status) ? IO_DISK_INCREMENT :
				  IO_NO_INCREMENT);
	}
	FsRtlExitFileSystem();
	return status;
}

static NTSTATUS NTAPI
dispatch_pnp(PDEVICE_OBJECT dev, PIRP irp)
{
	/* Information et Status appartiennent aux drivers du dessous */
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

/* Valeur DWORD du registre ; 0 si elle manque. */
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

	/* 1 : ne jamais rien ecrire */
	if (path) {
		RtlCopyMemory(path, registry->Buffer, registry->Length);
		global.read_only = !!read_setting(RTL_REGISTRY_ABSOLUTE, path, L"Parameters",
						  L"ReadOnly");
		fsd_free(path);
	}
	/* « fsutil behavior set DisableDeleteNotify 1 » */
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
	ExInitializeFastMutex(&global.closes_lock);
	KeInitializeEvent(&global.wake, SynchronizationEvent, FALSE);
	ExInitializeResourceLite(&global.lock);
	ExInitializeResourceLite(&global.core);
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

	/* Pas de DriverUnload : un systeme de fichiers reste charge. */
	global.device->Flags &= ~DO_DEVICE_INITIALIZING;
	IoRegisterShutdownNotification(global.device);
	IoRegisterFileSystem(global.device);
	automount_start();
	return STATUS_SUCCESS;
}
