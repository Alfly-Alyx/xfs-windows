// SPDX-License-Identifier: GPL-2.0
/*
 * Drive letters. Windows gives none to partitions of a Linux type, and nobody mounts a
 * volume without a letter: when a volume arrives, read its start and, if it is XFS, ask the
 * mount manager for a letter.
 */
#include "fsd.h"

static const GUID volume_interface = { 0x53f5630d, 0xb6bf, 0x11d0,
	{ 0x94, 0xf2, 0x00, 0xa0, 0xc9, 0x1e, 0xfb, 0x8b } };

/* where Windows puts the partitions of a type that it does not know, as those of Linux */
static const GUID hidden_interface = { 0x7f108a28, 0x9833, 0x4b3b,
	{ 0xb7, 0x80, 0x2c, 0x6b, 0x5f, 0xa5, 0xc0, 0x62 } };

static const GUID volume_arrival = { 0xcb3a4004, 0x46f0, 0x11d0,
	{ 0xb0, 0x8f, 0x00, 0x60, 0x97, 0x13, 0x05, 0x3f } };

static const GUID volume_removal = { 0xcb3a4005, 0x46f0, 0x11d0,
	{ 0xb0, 0x8f, 0x00, 0x60, 0x97, 0x13, 0x05, 0x3f } };

/* missing from some headers */
#ifndef IOCTL_MOUNTMGR_VOLUME_ARRIVAL_NOTIFICATION
#define IOCTL_MOUNTMGR_VOLUME_ARRIVAL_NOTIFICATION	CTL_CODE('m', 11, METHOD_BUFFERED, FILE_READ_ACCESS)
#endif

#define MOUNTED_DEVICES	L"\\Registry\\Machine\\System\\MountedDevices"

struct arrival {
	LIST_ENTRY	link;		/* global.arrivals, under global.arrivals_lock */
	UNICODE_STRING	name;
	BOOLEAN		hidden, removed;
};

/*
 * A hidden volume that the mount manager knows only through us. It does not see that it leaves,
 * and would keep its letter for a disk that is gone.
 */
struct known {
	LIST_ENTRY	link;		/* global.hidden, under global.letters */
	UNICODE_STRING	name;		/* of its interface */
	UNICODE_STRING	device;
	BOOLEAN		chosen;		/* it has a letter, or the user wants none */
	USHORT		id_len;
	UCHAR		id[64];		/* what the mount manager knows it by */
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
		yes = mask_remove(buf) || RtlCompareMemory(buf, "XFSB", 4) == 4;
	ExFreePoolWithTag(buf, TAG_FSD);
	return yes;
}

static NTSTATUS
open_manager(PFILE_OBJECT *file, PDEVICE_OBJECT *manager)
{
	UNICODE_STRING	path = RTL_CONSTANT_STRING(MOUNTMGR_DEVICE_NAME);

	return IoGetDeviceObjectPointer(&path, FILE_READ_ATTRIBUTES, file, manager);
}

static void
remember(PCUNICODE_STRING name, const MOUNTDEV_NAME *device, const MOUNTDEV_UNIQUE_ID *id)
{
	struct known	*k = fsd_alloc(sizeof(*k) + name->Length + device->NameLength);

	if (!k)
		return;
	k->name.Buffer = (PWCH)(k + 1);
	k->name.Length = k->name.MaximumLength = name->Length;
	RtlCopyMemory(k->name.Buffer, name->Buffer, name->Length);
	k->device.Buffer = k->name.Buffer + name->Length / sizeof(WCHAR);
	k->device.Length = k->device.MaximumLength = device->NameLength;
	RtlCopyMemory(k->device.Buffer, device->Name, device->NameLength);
	if (id->UniqueIdLength <= sizeof(k->id)) {
		k->id_len = id->UniqueIdLength;
		RtlCopyMemory(k->id, id->UniqueId, k->id_len);
	}
	InsertTailList(&global.hidden, &k->link);
}

struct no_letter {
	const void	*id;
	ULONG		len;
	WCHAR		name[60];
	BOOLEAN		letter;		/* it has one */
};

static NTSTATUS NTAPI
find_no_letter(PWSTR name, ULONG type, PVOID data, ULONG len, PVOID context, PVOID entry)
{
	struct no_letter	*n = context;

	UNREFERENCED_PARAMETER(entry);
	if (!name || type != REG_BINARY || len != n->len || RtlCompareMemory(data, n->id, len) != len)
		return STATUS_SUCCESS;
	if (!_wcsnicmp(name, L"\\DosDevices\\", 12))
		n->letter = TRUE;
	if (name[0] == '#' && wcslen(name) < RTL_NUMBER_OF(n->name))
		RtlCopyMemory(n->name, name, (wcslen(name) + 1) * sizeof(WCHAR));
	return STATUS_SUCCESS;
}

/* the name of the value which says that the volume with this identifier has no letter, or "" */
static void
look_for_no_letter(const MOUNTMGR_MOUNT_POINTS *points, ULONG size, struct no_letter *n)
{
	const MOUNTMGR_MOUNT_POINT	*p = points->MountPoints;
	RTL_QUERY_REGISTRY_TABLE	table[2];

	n->name[0] = 0;
	n->len = 0;
	if (!points->NumberOfMountPoints || p->UniqueIdOffset > size - p->UniqueIdLength)
		return;
	n->id = (const UCHAR *)points + p->UniqueIdOffset;
	n->len = p->UniqueIdLength;
	RtlZeroMemory(table, sizeof(table));
	table[0].QueryRoutine = find_no_letter;
	RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, MOUNTED_DEVICES, table, n, NULL);
}

#define NO_GUID	L"\\??\\Volume{00000000-0000-0000-0000-000000000000}"

/* The name that Windows makes for the volume of a partition. FALSE: another kind of volume. */
static BOOLEAN
volume_name(const UCHAR *id, ULONG len, WCHAR name[RTL_NUMBER_OF(NO_GUID)])
{
	GUID	guid = { 0 };
	PCUCHAR	b = (PCUCHAR)&guid;
	ULONG	i, n = 11;
	/* the order of the bytes in the text */
	static const UCHAR order[16] = { 3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15 };

	if (len == 12) {					/* MBR: signature, offset */
		RtlCopyMemory(&guid.Data1, id, 4);
		RtlCopyMemory(guid.Data4, id + 4, 8);
	} else if (len == 24 && RtlCompareMemory(id, "DMIO:ID:", 8) == 8) {
		RtlCopyMemory(&guid, id + 8, 16);		/* GPT */
	} else {
		return FALSE;
	}
	RtlCopyMemory(name, NO_GUID, sizeof(NO_GUID));
	for (i = 0; i < 16; i++) {
		if (name[n] == L'-')
			n++;
		name[n++] = L"0123456789abcdef"[b[order[i]] >> 4];
		name[n++] = L"0123456789abcdef"[b[order[i]] & 15];
	}
	return TRUE;
}

static NTSTATUS
read_link(PCUNICODE_STRING link, PUNICODE_STRING target)
{
	OBJECT_ATTRIBUTES	attributes;
	NTSTATUS		status;
	HANDLE			h;

	InitializeObjectAttributes(&attributes, (PUNICODE_STRING)link,
				   OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
	status = ZwOpenSymbolicLinkObject(&h, SYMBOLIC_LINK_QUERY, &attributes);
	if (!NT_SUCCESS(status))
		return status;
	status = ZwQuerySymbolicLinkObject(h, target, NULL);
	ZwClose(h);
	return status;
}

#define POINTS_SIZE	8192

struct freeing {
	const struct known	*k;
	PDEVICE_OBJECT		manager;
	MOUNTMGR_MOUNT_POINT	*in;
	MOUNTMGR_MOUNT_POINTS	*points;
	struct no_letter	before;
	BOOLEAN			asked, had_letter;
};

/* Makes the mount manager forget the links of the device, or this one, and writes them again in its key. */
static NTSTATUS
forget(struct freeing *f, PCUNICODE_STRING link)
{
	PCUNICODE_STRING	what = link ? link : &f->k->device;
	ULONG			len = sizeof(*f->in) + what->Length, i;
	WCHAR			name[100];
	NTSTATUS		status;

	RtlZeroMemory(f->in, sizeof(*f->in));
	if (link) {
		f->in->SymbolicLinkNameOffset = sizeof(*f->in);
		f->in->SymbolicLinkNameLength = what->Length;
	} else {
		f->in->DeviceNameOffset = sizeof(*f->in);
		f->in->DeviceNameLength = what->Length;
	}
	RtlCopyMemory(f->in + 1, what->Buffer, what->Length);
	/* without the whole answer, nothing is deleted */
	status = disk_ioctl(f->manager, IOCTL_MOUNTMGR_QUERY_POINTS, f->in, len, f->points, POINTS_SIZE);
	if (NT_SUCCESS(status)) {
		if (!f->asked)
			look_for_no_letter(f->points, POINTS_SIZE, &f->before);
		f->asked = TRUE;
		status = disk_ioctl(f->manager, IOCTL_MOUNTMGR_DELETE_POINTS, f->in, len, f->points, POINTS_SIZE);
	}
	trace(link ? "link deleted" : "links deleted", status);
	for (i = 0; NT_SUCCESS(status) && i < f->points->NumberOfMountPoints; i++) {
		const MOUNTMGR_MOUNT_POINT	*p = &f->points->MountPoints[i];

		len = p->SymbolicLinkNameLength;
		if (!len || len >= sizeof(name) || p->SymbolicLinkNameOffset > POINTS_SIZE - len ||
		    p->UniqueIdOffset > POINTS_SIZE - p->UniqueIdLength)
			continue;
		RtlCopyMemory(name, (PUCHAR)f->points + p->SymbolicLinkNameOffset, len);
		name[len / sizeof(WCHAR)] = 0;
		if (len == 14 * sizeof(WCHAR) && name[13] == L':' && !_wcsnicmp(name, L"\\DosDevices\\", 12))
			f->had_letter = TRUE;
		RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, MOUNTED_DEVICES, name, REG_BINARY,
			(PUCHAR)f->points + p->UniqueIdOffset, p->UniqueIdLength);
	}
	return status;
}

static BOOLEAN
leads_to(PCUNICODE_STRING link, PCUNICODE_STRING device)
{
	WCHAR		space[128];
	UNICODE_STRING	target = { .MaximumLength = sizeof(space), .Buffer = space };

	return NT_SUCCESS(read_link(link, &target)) && RtlEqualUnicodeString(&target, device, TRUE);
}

/*
 * The volume gets the same letter when it comes back: its links leave, and stay in the registry.
 * Without a letter because the user removed it, it has a value "#{...}" there, that the mount
 * manager deletes with the links: written again too. With a letter, this value must not stay:
 * the mount manager also writes it when the letter is deleted here.
 */
static void
free_letter(const struct known *k)
{
	struct freeing		*f = fsd_alloc(sizeof(*f));
	struct no_letter	after;
	PFILE_OBJECT		file;
	NTSTATUS		status = STATUS_INSUFFICIENT_RESOURCES;
	WCHAR			name[RTL_NUMBER_OF(NO_GUID)], letter[] = L"\\DosDevices\\C:";
	UNICODE_STRING		link;
	ULONG			i;

	if (!f)
		return;
	f->k = k;
	f->in = fsd_alloc(sizeof(*f->in) + max(k->device.Length, sizeof(name)));
	f->points = fsd_alloc(POINTS_SIZE);
	if (f->in && f->points)
		status = open_manager(&file, &f->manager);
	if (NT_SUCCESS(status)) {
		status = forget(f, NULL);
		if (!NT_SUCCESS(status)) {
			/*
			 * Asked by the name of a device, it opens this device: an error once it is really
			 * gone. It would then keep the links, and the volume would lose its letter.
			 */
			if (volume_name(k->id, k->id_len, name)) {
				RtlInitUnicodeString(&link, name);
				if (leads_to(&link, &k->device))
					status = forget(f, &link);
			}
			for (RtlInitUnicodeString(&link, letter); letter[12] <= L'Z'; letter[12]++)
				if (leads_to(&link, &k->device))
					status = forget(f, &link);
		}
		if (NT_SUCCESS(status)) {
			look_for_no_letter(f->points, POINTS_SIZE, &after);
			if (!f->had_letter && f->before.name[0]) {
				if (!after.name[0] && after.len)
					RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, MOUNTED_DEVICES,
						f->before.name, REG_BINARY, (PVOID)after.id, after.len);
			} else {
				for (i = 0; after.name[0] && i < 8; i++) {
					RtlDeleteRegistryValue(RTL_REGISTRY_ABSOLUTE, MOUNTED_DEVICES,
						after.name);
					look_for_no_letter(f->points, POINTS_SIZE, &after);
				}
			}
		}
		ObDereferenceObject(file);
	}
	trace("letter given back", status);
	fsd_free(f->in);
	fsd_free(f->points);
	fsd_free(f);
}

static BOOLEAN
letter_chosen(const struct known *k)
{
	RTL_QUERY_REGISTRY_TABLE	table[2];
	struct no_letter		n = { .id = k->id, .len = k->id_len };

	if (!k->id_len)
		return FALSE;
	RtlZeroMemory(table, sizeof(table));
	table[0].QueryRoutine = find_no_letter;
	RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, MOUNTED_DEVICES, table, &n, NULL);
	return n.letter || n.name[0];
}

/*
 * The user took its letter away, and the mount manager did not always write it down: the volume would get
 * a new letter at its return.
 */
static void
keep_without_letter(const struct known *k)
{
	WCHAR		name[RTL_NUMBER_OF(NO_GUID)];
	NTSTATUS	status;

	if (!k->chosen || letter_chosen(k) || !volume_name(k->id, k->id_len, name))
		return;
	name[9] = L'#';				/* "\\??\\Volume{...}": "#{...}" */
	status = RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, MOUNTED_DEVICES, name + 9, REG_BINARY,
				       (PVOID)k->id, k->id_len);
	trace("without letter", status);
}

static void
volume_left(PCUNICODE_STRING name)
{
	PLIST_ENTRY	e, next;
	struct known	*k;

	for (e = global.hidden.Flink; e != &global.hidden; e = next) {
		next = e->Flink;
		k = CONTAINING_RECORD(e, struct known, link);
		if (!RtlEqualUnicodeString(&k->name, name, TRUE))
			continue;
		RemoveEntryList(e);
		free_letter(k);
		keep_without_letter(k);
		fsd_free(k);
	}
}

/* Does this link of Windows lead to a device that is gone? */
static BOOLEAN
leads_nowhere(PCUNICODE_STRING link)
{
	WCHAR			space[128];
	UNICODE_STRING		target = { .MaximumLength = sizeof(space), .Buffer = space };
	PFILE_OBJECT		file;
	PDEVICE_OBJECT		dev;
	NTSTATUS		status;

	if (!NT_SUCCESS(read_link(link, &target)))
		return FALSE;
	status = IoGetDeviceObjectPointer(&target, FILE_READ_ATTRIBUTES, &file, &dev);
	if (NT_SUCCESS(status))
		ObDereferenceObject(file);
	return status == STATUS_OBJECT_NAME_NOT_FOUND || status == STATUS_OBJECT_PATH_NOT_FOUND ||
	       status == STATUS_NO_SUCH_DEVICE || status == STATUS_DEVICE_DOES_NOT_EXIST ||
	       status == STATUS_DELETE_PENDING;
}

/*
 * The volume is back, and a link of its last time can still be there, to a device that is gone: the
 * mount manager then gives no name at all to the volume, and forgets its letter.
 */
static void
remove_if_old(PCWSTR name)
{
	UNICODE_STRING	link;
	NTSTATUS	status;

	RtlInitUnicodeString(&link, name);
	if (leads_nowhere(&link)) {
		status = IoDeleteSymbolicLink(&link);
		trace("old link removed", status);
	}
}

static NTSTATUS NTAPI
remove_old_link(PWSTR name, ULONG type, PVOID data, ULONG len, PVOID context, PVOID entry)
{
	const MOUNTDEV_UNIQUE_ID	*id = context;

	UNREFERENCED_PARAMETER(entry);
	if (!name || type != REG_BINARY || len != id->UniqueIdLength ||
	    RtlCompareMemory(data, id->UniqueId, len) != len ||
	    (_wcsnicmp(name, L"\\DosDevices\\", 12) && _wcsnicmp(name, L"\\??\\Volume{", 11)))
		return STATUS_SUCCESS;
	remove_if_old(name);
	return STATUS_SUCCESS;
}

static void
remove_old_links(PDEVICE_OBJECT dev)
{
	RTL_QUERY_REGISTRY_TABLE	table[2];
	union device_name		*id = fsd_alloc(sizeof(*id));
	WCHAR				name[RTL_NUMBER_OF(NO_GUID)];

	if (id && NT_SUCCESS(disk_ioctl(dev, IOCTL_MOUNTDEV_QUERY_UNIQUE_ID, NULL, 0, id, sizeof(*id)))) {
		RtlZeroMemory(table, sizeof(table));
		table[0].QueryRoutine = remove_old_link;
		RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, MOUNTED_DEVICES, table, id, NULL);
		/* it can be there without being in the registry any more */
		if (volume_name(((const MOUNTDEV_UNIQUE_ID *)id)->UniqueId, ((const MOUNTDEV_UNIQUE_ID *)id)->UniqueIdLength, name))
			remove_if_old(name);
	}
	fsd_free(id);
}

struct letter_of {
	const MOUNTDEV_UNIQUE_ID	*id;
	BOOLEAN				found;
};

static NTSTATUS NTAPI
find_letter(PWSTR name, ULONG type, PVOID data, ULONG len, PVOID context, PVOID entry)
{
	struct letter_of	*l = context;

	UNREFERENCED_PARAMETER(entry);
	if (name && type == REG_BINARY && !_wcsnicmp(name, L"\\DosDevices\\", 12) &&
	    len == l->id->UniqueIdLength && RtlCompareMemory(data, l->id->UniqueId, len) == len)
		l->found = TRUE;
	return STATUS_SUCCESS;
}

/* Did this volume already have a letter on this computer? */
static BOOLEAN
had_letter(PDEVICE_OBJECT dev)
{
	RTL_QUERY_REGISTRY_TABLE	table[2];
	union device_name		*id = fsd_alloc(sizeof(*id));
	struct letter_of		l = { (const MOUNTDEV_UNIQUE_ID *)id, FALSE };

	if (id && NT_SUCCESS(disk_ioctl(dev, IOCTL_MOUNTDEV_QUERY_UNIQUE_ID, NULL, 0, id, sizeof(*id)))) {
		RtlZeroMemory(table, sizeof(table));
		table[0].QueryRoutine = find_letter;
		RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, MOUNTED_DEVICES, table, &l, NULL);
	}
	fsd_free(id);
	return l.found;
}

static NTSTATUS NTAPI
value_is_there(PWSTR name, ULONG type, PVOID data, ULONG len, PVOID context, PVOID entry)
{
	UNREFERENCED_PARAMETER(name);
	UNREFERENCED_PARAMETER(type);
	UNREFERENCED_PARAMETER(data);
	UNREFERENCED_PARAMETER(len);
	UNREFERENCED_PARAMETER(context);
	UNREFERENCED_PARAMETER(entry);
	return STATUS_SUCCESS;
}

/*
 * When the disk leaves and returns quickly, the mount manager can give its links back to the volume
 * without writing them in its key. The user could then no longer take the letter away, and the next
 * time the volume would get another one.
 */
static void
complete_registry(PDEVICE_OBJECT manager, const MOUNTDEV_NAME *device)
{
	RTL_QUERY_REGISTRY_TABLE	table[2];
	MOUNTMGR_MOUNT_POINT		*in = fsd_alloc(sizeof(*in) + device->NameLength);
	MOUNTMGR_MOUNT_POINTS		*points = fsd_alloc(POINTS_SIZE);
	WCHAR				name[100];
	NTSTATUS			status = STATUS_INSUFFICIENT_RESOURCES;
	ULONG				i, len;

	if (in && points) {
		in->DeviceNameOffset = sizeof(*in);
		in->DeviceNameLength = device->NameLength;
		RtlCopyMemory(in + 1, device->Name, device->NameLength);
		status = disk_ioctl(manager, IOCTL_MOUNTMGR_QUERY_POINTS, in, sizeof(*in) + device->NameLength,
				    points, POINTS_SIZE);
	}
	for (i = 0; NT_SUCCESS(status) && i < points->NumberOfMountPoints; i++) {
		const MOUNTMGR_MOUNT_POINT	*p = &points->MountPoints[i];

		len = p->SymbolicLinkNameLength;
		if (!len || len >= sizeof(name) || p->SymbolicLinkNameOffset > POINTS_SIZE - len ||
		    p->UniqueIdOffset > POINTS_SIZE - p->UniqueIdLength)
			continue;
		RtlCopyMemory(name, (PUCHAR)points + p->SymbolicLinkNameOffset, len);
		name[len / sizeof(WCHAR)] = 0;
		if (name[0] != L'\\')				/* "#": no letter */
			continue;
		RtlZeroMemory(table, sizeof(table));
		table[0].QueryRoutine = value_is_there;
		table[0].Flags = RTL_QUERY_REGISTRY_REQUIRED;
		table[0].Name = name;
		if (RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, MOUNTED_DEVICES, table, NULL, NULL) !=
		    STATUS_OBJECT_NAME_NOT_FOUND)
			continue;
		status = RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, MOUNTED_DEVICES, name, REG_BINARY,
			(PUCHAR)points + p->UniqueIdOffset, p->UniqueIdLength);
		trace("link missing from the registry", status);
	}
	trace("links of the volume", NT_SUCCESS(status) ? (NTSTATUS)points->NumberOfMountPoints : status);
	fsd_free(in);
	fsd_free(points);
}

static void
ask_letter(PDEVICE_OBJECT dev, PCUNICODE_STRING hidden)
{
	MOUNTMGR_DRIVE_LETTER_INFORMATION	letter;
	MOUNTMGR_QUERY_AUTO_MOUNT		automount;
	union device_name			*name, *id;
	PFILE_OBJECT				file;
	PDEVICE_OBJECT				manager;
	NTSTATUS				status;

	name = fsd_alloc(2 * sizeof(*name));
	if (!name)
		return;
	id = name + 1;
	status = disk_ioctl(dev, IOCTL_MOUNTDEV_QUERY_DEVICE_NAME, NULL, 0, name,
			    sizeof(*name));
	if (NT_SUCCESS(status))
		status = open_manager(&file, &manager);
	if (NT_SUCCESS(status)) {
		/* "mountvol /N": no letter for a new volume, those already known keep theirs */
		if (!NT_SUCCESS(disk_ioctl(manager, IOCTL_MOUNTMGR_QUERY_AUTO_MOUNT, NULL, 0,
					   &automount, sizeof(automount))))
			automount.CurrentState = Enabled;
		/*
		 * Nobody told it about a hidden volume. It gives back a letter that it knows, but
		 * also a new one, whatever "mountvol /N" says.
		 */
		if (hidden && (automount.CurrentState != Disabled || had_letter(dev))) {
			remove_old_links(dev);
			status = disk_ioctl(manager, IOCTL_MOUNTMGR_VOLUME_ARRIVAL_NOTIFICATION,
				name, FIELD_OFFSET(MOUNTDEV_NAME, Name) + name->name.NameLength,
				NULL, 0);
			trace("hidden volume", status);
			if (NT_SUCCESS(status)) {
				if (!NT_SUCCESS(disk_ioctl(dev, IOCTL_MOUNTDEV_QUERY_UNIQUE_ID, NULL, 0,
							   id, sizeof(*id))))
					id->name.NameLength = 0;
				remember(hidden, &name->name, (const MOUNTDEV_UNIQUE_ID *)id);
			}
		}
		if (automount.CurrentState != Disabled)
			status = disk_ioctl(manager, IOCTL_MOUNTMGR_NEXT_DRIVE_LETTER,
				name, FIELD_OFFSET(MOUNTDEV_NAME, Name) +
				name->name.NameLength, &letter, sizeof(letter));
		if (hidden) {
			struct known	*k = CONTAINING_RECORD(global.hidden.Blink, struct known, link);

			complete_registry(manager, &name->name);
			if (!IsListEmpty(&global.hidden) && RtlEqualUnicodeString(&k->name, hidden, TRUE))
				k->chosen = letter_chosen(k);
		}
		ObDereferenceObject(file);
	}
	trace("letter", status);
	if (!NT_SUCCESS(status))
		DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_WARNING_LEVEL,
			   "xfsfsd: no drive letter, error %x\n", status);
	fsd_free(name);
}

/*
 * Takes the oldest event, not the one that queued it: Windows runs several work items at once, and
 * the departure of a disk handled after its return would take its letter away for good.
 */
static VOID NTAPI
look_at_volume(PDEVICE_OBJECT unused, PVOID item)
{
	struct arrival	*a;
	PFILE_OBJECT	file;
	PDEVICE_OBJECT	dev;

	UNREFERENCED_PARAMETER(unused);
	KeEnterCriticalRegion();
	ExAcquireResourceExclusiveLite(&global.letters, TRUE);
	ExAcquireFastMutex(&global.arrivals_lock);
	a = CONTAINING_RECORD(RemoveHeadList(&global.arrivals), struct arrival, link);
	ExReleaseFastMutex(&global.arrivals_lock);
	/* access to the attributes only: causes no mount */
	trace(a->removed ? "volume left" : "volume arrived", 0);
	if (a->removed) {
		volume_left(&a->name);
	} else if (NT_SUCCESS(IoGetDeviceObjectPointer(&a->name, FILE_READ_ATTRIBUTES,
						&file, &dev))) {
		if (starts_with_xfs(dev))
			ask_letter(dev, a->hidden ? &a->name : NULL);
		ObDereferenceObject(file);
	}
	ExReleaseResourceLite(&global.letters);
	KeLeaveCriticalRegion();
	IoFreeWorkItem(item);
	fsd_free(a);
}

static NTSTATUS NTAPI
on_interface(PVOID notification, PVOID context)
{
	PDEVICE_INTERFACE_CHANGE_NOTIFICATION	n = notification;
	struct arrival				*a;
	PIO_WORKITEM				item;
	BOOLEAN					removed;

	removed = context && RtlCompareMemory(&n->Event, &volume_removal, sizeof(GUID)) == sizeof(GUID);
	if (!removed && RtlCompareMemory(&n->Event, &volume_arrival, sizeof(GUID)) != sizeof(GUID))
		return STATUS_SUCCESS;
	/* nothing can be opened from this function */
	a = fsd_alloc(sizeof(*a) + n->SymbolicLinkName->Length);
	if (!a)
		return STATUS_SUCCESS;
	a->hidden = context != NULL;
	a->removed = removed;
	a->name.Buffer = (PWCH)(a + 1);
	a->name.Length = a->name.MaximumLength = n->SymbolicLinkName->Length;
	RtlCopyMemory(a->name.Buffer, n->SymbolicLinkName->Buffer, a->name.Length);
	item = IoAllocateWorkItem(global.device);
	if (!item) {
		fsd_free(a);
		return STATUS_SUCCESS;
	}
	ExAcquireFastMutex(&global.arrivals_lock);
	InsertTailList(&global.arrivals, &a->link);
	ExReleaseFastMutex(&global.arrivals_lock);
	IoQueueWorkItem(item, look_at_volume, DelayedWorkQueue, item);		/* one for each event */
	return STATUS_SUCCESS;
}

void
automount_start(void)
{
	const GUID	*interfaces[] = { &volume_interface, &hidden_interface };
	NTSTATUS	status;
	PVOID		entry;
	ULONG		i;

	/* with the volumes that are already there; the context tells the hidden ones */
	for (i = 0; i < 2; i++) {
		status = IoRegisterPlugPlayNotification(EventCategoryDeviceInterfaceChange,
				PNPNOTIFY_DEVICE_INTERFACE_INCLUDE_EXISTING_INTERFACES,
				(PVOID)interfaces[i], global.driver, on_interface,
				i ? global.driver : NULL, &entry);
		if (!NT_SUCCESS(status))
			DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_WARNING_LEVEL,
				   "xfsfsd: no automatic letters, error %x\n", status);
	}
}
