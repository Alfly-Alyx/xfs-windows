// SPDX-License-Identifier: GPL-2.0
/*
 * Drive letters. Windows gives none to partitions of a Linux type, and nobody mounts a
 * volume without a letter: when a volume arrives, read its start and, if it is XFS, ask the
 * mount manager for a letter.
 */
#include "fsd.h"

static const GUID volume_interface = { 0x53f5630d, 0xb6bf, 0x11d0,
	{ 0x94, 0xf2, 0x00, 0xa0, 0xc9, 0x1e, 0xfb, 0x8b } };

static const GUID volume_arrival = { 0xcb3a4004, 0x46f0, 0x11d0,
	{ 0xb0, 0x8f, 0x00, 0x60, 0x97, 0x13, 0x05, 0x3f } };

struct arrival {
	PIO_WORKITEM	item;
	UNICODE_STRING	name;
};

/* Reply of variable size from the mount manager. */
union device_name {
	MOUNTDEV_NAME			name;
	MOUNTMGR_DRIVE_LETTER_TARGET	target;		/* same layout */
	UCHAR				space[1024];
};

static BOOLEAN
starts_with_xfs(PDEVICE_OBJECT dev)
{
	DISK_GEOMETRY	geometry;
	PUCHAR		buf;
	BOOLEAN		yes = FALSE;
	ULONG		size;

	if (!NT_SUCCESS(disk_ioctl(dev, IOCTL_DISK_GET_DRIVE_GEOMETRY, NULL, 0,
				   &geometry, sizeof(geometry))))
		return FALSE;
	size = geometry.BytesPerSector;
	if (size < 512 || size > 32768 || (size & (size - 1)))
		return FALSE;
	buf = ExAllocatePoolWithTag(NonPagedPoolNx, size, TAG_FSD);
	if (!buf)
		return FALSE;
	if (NT_SUCCESS(disk_read(dev, size, buf, size, 0)))
		yes = RtlCompareMemory(buf, "XFSB", 4) == 4;
	ExFreePoolWithTag(buf, TAG_FSD);
	return yes;
}

static void
ask_letter(PDEVICE_OBJECT dev)
{
	MOUNTMGR_DRIVE_LETTER_INFORMATION	letter;
	MOUNTMGR_QUERY_AUTO_MOUNT		automount;
	UNICODE_STRING				path = RTL_CONSTANT_STRING(MOUNTMGR_DEVICE_NAME);
	union device_name			*name;
	PFILE_OBJECT				file;
	PDEVICE_OBJECT				manager;
	NTSTATUS				status;

	name = fsd_alloc(sizeof(*name));
	if (!name)
		return;
	status = disk_ioctl(dev, IOCTL_MOUNTDEV_QUERY_DEVICE_NAME, NULL, 0, name,
			    sizeof(*name));
	if (NT_SUCCESS(status))
		status = IoGetDeviceObjectPointer(&path, FILE_READ_ATTRIBUTES, &file,
						  &manager);
	if (NT_SUCCESS(status)) {
		/* honour "mountvol /N" */
		status = disk_ioctl(manager, IOCTL_MOUNTMGR_QUERY_AUTO_MOUNT, NULL, 0,
				    &automount, sizeof(automount));
		if (!NT_SUCCESS(status) || automount.CurrentState != Disabled)
			status = disk_ioctl(manager, IOCTL_MOUNTMGR_NEXT_DRIVE_LETTER,
				name, FIELD_OFFSET(MOUNTDEV_NAME, Name) +
				name->name.NameLength, &letter, sizeof(letter));
		ObDereferenceObject(file);
	}
	trace("letter", status);
	if (!NT_SUCCESS(status))
		DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_WARNING_LEVEL,
			   "xfsfsd: no drive letter, error %x\n", status);
	fsd_free(name);
}

static VOID NTAPI
look_at_volume(PDEVICE_OBJECT unused, PVOID context)
{
	struct arrival	*a = context;
	PFILE_OBJECT	file;
	PDEVICE_OBJECT	dev;

	UNREFERENCED_PARAMETER(unused);
	/* access to the attributes only: causes no mount */
	trace("volume arrived", 0);
	if (NT_SUCCESS(IoGetDeviceObjectPointer(&a->name, FILE_READ_ATTRIBUTES,
						&file, &dev))) {
		if (starts_with_xfs(dev))
			ask_letter(dev);
		ObDereferenceObject(file);
	}
	IoFreeWorkItem(a->item);
	fsd_free(a);
}

static NTSTATUS NTAPI
on_interface(PVOID notification, PVOID context)
{
	PDEVICE_INTERFACE_CHANGE_NOTIFICATION	n = notification;
	struct arrival				*a;

	UNREFERENCED_PARAMETER(context);
	if (RtlCompareMemory(&n->Event, &volume_arrival,
			     sizeof(GUID)) != sizeof(GUID))
		return STATUS_SUCCESS;
	/* nothing can be opened from this function */
	a = fsd_alloc(sizeof(*a) + n->SymbolicLinkName->Length);
	if (!a)
		return STATUS_SUCCESS;
	a->name.Buffer = (PWCH)(a + 1);
	a->name.Length = a->name.MaximumLength = n->SymbolicLinkName->Length;
	RtlCopyMemory(a->name.Buffer, n->SymbolicLinkName->Buffer, a->name.Length);
	a->item = IoAllocateWorkItem(global.device);
	if (a->item)
		IoQueueWorkItem(a->item, look_at_volume, DelayedWorkQueue, a);
	else
		fsd_free(a);
	return STATUS_SUCCESS;
}

void
automount_start(void)
{
	NTSTATUS	status;

	/* with the volumes that are already there */
	status = IoRegisterPlugPlayNotification(EventCategoryDeviceInterfaceChange,
			PNPNOTIFY_DEVICE_INTERFACE_INCLUDE_EXISTING_INTERFACES,
			(PVOID)&volume_interface, global.driver, on_interface, NULL,
			&global.pnp);
	if (!NT_SUCCESS(status))
		DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_WARNING_LEVEL,
			   "xfsfsd: no automatic letters, error %x\n", status);
}
