// SPDX-License-Identifier: GPL-2.0
/*
 * XFS inside a LUKS volume, read-only. xfsunlock.exe asks for the password, computes the key and
 * gives it here (FSCTL_XFSWIN_UNLOCK); the next mount of this volume takes it. Without a key, a
 * LUKS volume is never mounted. The key only stays in nonpaged memory; it is zeroed when the
 * volume is dismounted or removed, and before Windows sleeps, hibernates or stops.
 */
#include "fsd.h"
#include "xfsfsd_ioctl.h"
#include "sectors.h"

#define TAG_LUKS	'kuLX'
#define PART		65536		/* read and decrypted together */
#define SPARE		(2 * PART)

struct crypt {
	LIST_ENTRY		link;		/* waiting: global.unlocked */
	PDEVICE_OBJECT		device;		/* waiting: the volume, referenced */
	PFILE_OBJECT		owner;		/* waiting: who gave the key */
	FAST_MUTEX		lock;		/* keys */
	struct luks_keys	keys;
	BOOLEAN			open;		/* keys can be used */
	FAST_MUTEX		spare_lock;
	PUCHAR			spare;		/* when there is no more memory */
	ULONG			sector;
	ULONGLONG		offset, length;
	CHAR			uuid[40];
	/* XFS is in these parts of the decrypted data, one after the other */
	ULONG			parts;
	struct {
		ULONGLONG	from, len;
	} part[XFSWIN_MAX_PARTS];
	ULONGLONG		size;		/* of all the parts */
};

static PVOID	power_callback, power_object;

/* After this, nothing more can be decrypted. */
void
luks_erase(struct crypt *c)
{
	if (!c)
		return;
	ExAcquireFastMutex(&c->lock);
	if (c->open)
		luks_close_keys(&c->keys);
	c->open = FALSE;
	ExReleaseFastMutex(&c->lock);
}

void
luks_free(struct crypt *c)
{
	if (!c)
		return;
	luks_erase(c);
	if (c->device)
		ObDereferenceObject(c->device);
	if (c->spare) {
		RtlSecureZeroMemory(c->spare, SPARE);
		ExFreePoolWithTag(c->spare, TAG_LUKS);
	}
	ExFreePoolWithTag(c, TAG_LUKS);
}

ULONGLONG
luks_length(const struct crypt *c)
{
	return c->size;
}

/* off, len: any alignment, in all the decrypted data */
static NTSTATUS
read_clear(struct crypt *c, PDEVICE_OBJECT dev, ULONG sector, PVOID buf, ULONG len, ULONGLONG off)
{
	PUCHAR		to = buf, in, out, mem;
	ULONGLONG	start;
	ULONG		part, before, whole;
	BOOLEAN		direct;
	NTSTATUS	status = STATUS_SUCCESS;

	if (off > c->length || len > c->length - off)
		return STATUS_END_OF_FILE;
	mem = ExAllocatePoolWithTag(NonPagedPoolNx, SPARE, TAG_LUKS);
	in = mem;
	if (!in) {
		ExAcquireFastMutex(&c->spare_lock);
		in = c->spare;
	}
	out = in + PART;
	for (; len && NT_SUCCESS(status); len -= part, to += part, off += part) {
		before = (ULONG)(off & (c->sector - 1));
		start = off - before;
		part = min(len, PART - before);
		whole = (before + part + c->sector - 1) & ~(c->sector - 1);
		direct = whole == part;
		status = disk_read(dev, sector, in, whole, c->offset + start);
		if (!NT_SUCCESS(status))
			break;
		ExAcquireFastMutex(&c->lock);
		status = c->open ? luks_decrypt(&c->keys, in, direct ? to : out, whole, start) :
				STATUS_VOLUME_DISMOUNTED;
		ExReleaseFastMutex(&c->lock);
		if (NT_SUCCESS(status) && !direct)
			RtlCopyMemory(to, out + before, part);
	}
	if (mem)
		ExFreePoolWithTag(mem, TAG_LUKS);
	else
		ExReleaseFastMutex(&c->spare_lock);
	return status;
}

/* off, len: any alignment, in the volume of XFS. buf: nonpaged or locked memory. */
NTSTATUS
luks_read(struct crypt *c, PDEVICE_OBJECT dev, ULONG sector, PVOID buf, ULONG len, ULONGLONG off)
{
	PUCHAR		to = buf;
	ULONG		i, now;
	NTSTATUS	status = STATUS_SUCCESS;

	if (off > c->size || len > c->size - off)
		return STATUS_END_OF_FILE;
	for (i = 0; i < c->parts && len && NT_SUCCESS(status); i++) {
		if (off >= c->part[i].len) {
			off -= c->part[i].len;
			continue;
		}
		now = (ULONG)min(len, c->part[i].len - off);
		status = read_clear(c, dev, sector, to, now, c->part[i].from + off);
		to += now;
		len -= now;
		off = 0;
	}
	return status;
}

static BOOLEAN
is_luks(const UCHAR *first)
{
	return RtlCompareMemory(first, "LUKS\xba\xbe", 6) == 6;
}

/*
 * A mount reads this first sector (at least 512 bytes): has somebody unlocked this volume? The
 * caller owns the result.
 */
struct crypt *
luks_claim(PDEVICE_OBJECT device, const UCHAR *first)
{
	PLIST_ENTRY	e;
	struct crypt	*c, *found = NULL;

	if (!is_luks(first))
		return NULL;
	ExAcquireFastMutex(&global.unlocked_lock);
	for (e = global.unlocked.Flink; e != &global.unlocked && !found; e = e->Flink) {
		c = CONTAINING_RECORD(e, struct crypt, link);
		if (c->device == device &&
		    RtlCompareMemory(c->uuid, first + 168, sizeof(c->uuid)) == sizeof(c->uuid))
			found = c;
	}
	if (found)
		RemoveEntryList(&found->link);
	ExReleaseFastMutex(&global.unlocked_lock);
	trace("LUKS on", (ULONG)(ULONG_PTR)device);
	trace(found ? "key taken by a mount" : "LUKS volume, no key", 0);
	if (found) {
		ObDereferenceObject(found->device);
		found->device = NULL;
	}
	return found;
}

/* The keys that no mount took. owner: only those that came through this file; NULL: all */
void
luks_forget(PFILE_OBJECT owner)
{
	PLIST_ENTRY	e, next;
	LIST_ENTRY	old;
	struct crypt	*c;

	InitializeListHead(&old);
	ExAcquireFastMutex(&global.unlocked_lock);
	for (e = global.unlocked.Flink; e != &global.unlocked; e = next) {
		next = e->Flink;
		c = CONTAINING_RECORD(e, struct crypt, link);
		if (owner && c->owner != owner)
			continue;
		RemoveEntryList(e);
		InsertTailList(&old, e);
	}
	ExReleaseFastMutex(&global.unlocked_lock);
	while (!IsListEmpty(&old))
		luks_free(CONTAINING_RECORD(RemoveHeadList(&old), struct crypt, link));
}

static BOOLEAN
good_key_size(ULONG len)
{
	return len == 16 || len == 24 || len == 32;
}

/* FALSE: a part is not inside the decrypted data. */
static BOOLEAN
accept_parts(struct crypt *c, const XFSWIN_UNLOCK *u)
{
	ULONGLONG	from, len;
	ULONG		i;

	if (u->Parts > XFSWIN_MAX_PARTS)
		return FALSE;
	c->parts = 1;
	c->part[0].len = c->size = c->length;
	if (!u->Parts)
		return TRUE;
	c->parts = u->Parts;
	c->size = 0;
	for (i = 0; i < u->Parts; i++) {
		from = u->Part[i].From;
		len = u->Part[i].Length;
		if (!len || ((from | len) & 511) || from > c->length || len > c->length - from ||
		    len > (ULONGLONG)MAXLONGLONG - c->size)
			return FALSE;
		c->part[i].from = from;
		c->part[i].len = len;
		c->size += len;
	}
	return TRUE;
}

static NTSTATUS
accept_key(const XFSWIN_UNLOCK *u, PFILE_OBJECT owner, KPROCESSOR_MODE mode)
{
	struct luks_cipher	cipher;
	struct crypt		*c;
	PFILE_OBJECT		volume;
	NTSTATUS		status;

	if ((u->Mode != LUKS_XTS && u->Mode != LUKS_CBC) || !good_key_size(u->KeyLength) ||
	    (u->IvKeyLength ? !good_key_size(u->IvKeyLength) : u->Mode == LUKS_XTS) ||
	    u->Sector < 512 || u->Sector > 4096 || (u->Sector & (u->Sector - 1)) ||
	    !u->Offset || (u->Offset & 511) || (LONGLONG)u->Offset < 0 ||
	    !u->Length || (u->Length & (u->Sector - 1)) || (LONGLONG)u->Length < 0)
		return STATUS_INVALID_PARAMETER;
	c = ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(*c), TAG_LUKS);
	if (!c)
		return STATUS_INSUFFICIENT_RESOURCES;
	RtlZeroMemory(c, sizeof(*c));
	ExInitializeFastMutex(&c->lock);
	ExInitializeFastMutex(&c->spare_lock);
	c->owner = owner;
	c->sector = u->Sector;
	c->offset = u->Offset;
	c->length = u->Length;
	RtlCopyMemory(c->uuid, u->Uuid, sizeof(c->uuid));
	c->spare = ExAllocatePoolWithTag(NonPagedPoolNx, SPARE, TAG_LUKS);
	status = c->spare ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
	if (NT_SUCCESS(status) && !accept_parts(c, u))
		status = STATUS_INVALID_PARAMETER;
	if (NT_SUCCESS(status))
		status = ObReferenceObjectByHandle((HANDLE)(ULONG_PTR)u->Volume, FILE_READ_DATA,
				*__imp_IoFileObjectType, mode, (PVOID *)&volume, NULL);
	if (NT_SUCCESS(status)) {
		/* the device of the volume: the one that a mount gets as Vpb->RealDevice */
		c->device = volume->DeviceObject;
		ObReferenceObject(c->device);
		ObDereferenceObject(volume);
		if (!c->device->Vpb)
			status = STATUS_INVALID_PARAMETER;
	}
	if (NT_SUCCESS(status)) {
		RtlZeroMemory(&cipher, sizeof(cipher));
		cipher.mode = u->Mode;
		cipher.key_len = u->KeyLength;
		cipher.iv_key_len = u->IvKeyLength;
		cipher.sector = u->Sector;
		cipher.first = u->First;
		cipher.narrow = !!u->Narrow;
		RtlCopyMemory(cipher.key, u->Key, sizeof(cipher.key));
		RtlCopyMemory(cipher.iv_key, u->IvKey, sizeof(cipher.iv_key));
		status = luks_open_keys(&c->keys, &cipher);
		RtlSecureZeroMemory(&cipher, sizeof(cipher));
	}
	trace("key for", (ULONG)(ULONG_PTR)c->device);
	trace("key", status);
	if (!NT_SUCCESS(status)) {
		luks_free(c);
		return status;
	}
	c->open = TRUE;
	ExAcquireFastMutex(&global.unlocked_lock);
	InsertTailList(&global.unlocked, &c->link);
	ExReleaseFastMutex(&global.unlocked_lock);
	return STATUS_SUCCESS;
}

/* FSCTL_XFSWIN_UNLOCK, on \Xfs: administrators only */
NTSTATUS
luks_unlock(PIRP irp, PIO_STACK_LOCATION sp)
{
	XFSWIN_UNLOCK	*u = irp->AssociatedIrp.SystemBuffer;
	ULONG		len = sp->Parameters.FileSystemControl.InputBufferLength;
	LUID		manage = RtlConvertLongToLuid(SE_MANAGE_VOLUME_PRIVILEGE);
	NTSTATUS	status = STATUS_INVALID_PARAMETER;

	if (!u)
		return status;
	if (!SeSinglePrivilegeCheck(manage, irp->RequestorMode))
		status = STATUS_PRIVILEGE_NOT_HELD;
	else if (len == sizeof(*u) && u->Size == sizeof(*u))
		status = accept_key(u, sp->FileObject, irp->RequestorMode);
	/* the copy made by Windows for this request */
	RtlSecureZeroMemory(u, len);
	return status;
}

/* The mounted volume of this device, referenced; NULL: XFS has not mounted it. */
struct vcb *
mounted_on(PDEVICE_OBJECT device)
{
	PLIST_ENTRY	e;
	struct vcb	*vcb, *found = NULL;

	ExAcquireResourceSharedLite(&global.lock, TRUE);
	for (e = global.vcbs.Flink; e != &global.vcbs && !found; e = e->Flink) {
		vcb = CONTAINING_RECORD(e, struct vcb, link);
		if (vcb->vpb->RealDevice != device || (vcb->flags & (VCB_DISMOUNTED | VCB_LOST)))
			continue;
		ExAcquireResourceExclusiveLite(&vcb->lock, TRUE);
		vcb->opens++;
		ExReleaseResourceLite(&vcb->lock);
		found = vcb;
	}
	ExReleaseResourceLite(&global.lock);
	return found;
}

static BOOLEAN
starts_with_luks(PDEVICE_OBJECT device)
{
	PDEVICE_OBJECT	top = IoGetAttachedDeviceReference(device);
	DISK_GEOMETRY	geometry;
	PUCHAR		buf = NULL;
	BOOLEAN		yes = FALSE;

	if (NT_SUCCESS(disk_ioctl(top, IOCTL_DISK_GET_DRIVE_GEOMETRY, NULL, 0, &geometry, sizeof(geometry))) &&
	    geometry.BytesPerSector >= 512 && geometry.BytesPerSector <= 32768)
		buf = ExAllocatePoolWithTag(NonPagedPoolNx, geometry.BytesPerSector, TAG_LUKS);
	if (buf) {
		yes = NT_SUCCESS(disk_read(top, geometry.BytesPerSector, buf, geometry.BytesPerSector, 0)) && is_luks(buf);
		ExFreePoolWithTag(buf, TAG_LUKS);
	}
	ObDereferenceObject(top);
	return yes;
}

/* FSCTL_XFSWIN_LOOK, on \Xfs: which entries of the menu does this drive need? */
NTSTATUS
luks_look(PIRP irp, PIO_STACK_LOCATION sp)
{
	PULONGLONG	in = irp->AssociatedIrp.SystemBuffer;
	ULONG		kind = XFSWIN_OTHER;
	PDEVICE_OBJECT	device;
	PFILE_OBJECT	volume;
	struct vcb	*vcb;
	BOOLEAN		encrypted;
	NTSTATUS	status;

	if (!in || sp->Parameters.FileSystemControl.InputBufferLength != sizeof(*in) ||
	    sp->Parameters.FileSystemControl.OutputBufferLength < sizeof(ULONG))
		return STATUS_INVALID_PARAMETER;
	status = ObReferenceObjectByHandle((HANDLE)(ULONG_PTR)*in, FILE_READ_ATTRIBUTES,
			*__imp_IoFileObjectType, irp->RequestorMode, (PVOID *)&volume, NULL);
	if (!NT_SUCCESS(status))
		return status;
	device = volume->DeviceObject;
	if (device->Vpb && device->DeviceType == FILE_DEVICE_DISK) {
		vcb = mounted_on(device);
		if (!vcb)
			kind = starts_with_luks(device) ? XFSWIN_LUKS_LOCKED : XFSWIN_OTHER;
		else if (vcb->crypt)
			kind = XFSWIN_LUKS_UNLOCKED;
		else if (vcb->writable && !vcb->bad && !vcb->damaged &&
			 NT_SUCCESS(has_bitlocker(vcb, &encrypted)) && !encrypted)
			kind = XFSWIN_CAN_ENCRYPT;
		if (vcb)
			release_vcb(vcb);
	}
	ObDereferenceObject(volume);
	*(PULONG)irp->AssociatedIrp.SystemBuffer = kind;
	irp->IoStatus.Information = sizeof(ULONG);
	return STATUS_SUCCESS;
}

/*
 * Windows writes the memory to the disk when it hibernates, and also when it stops with "fast
 * startup": the unlocked volumes are locked first. It does not tell sleep from hibernation.
 */
static void
lock_all(void)
{
	PLIST_ENTRY	e;
	struct vcb	*vcb, *found;

	luks_forget(NULL);
	do {
		found = NULL;
		ExAcquireResourceSharedLite(&global.lock, TRUE);
		for (e = global.vcbs.Flink; e != &global.vcbs && !found; e = e->Flink) {
			vcb = CONTAINING_RECORD(e, struct vcb, link);
			if (!vcb->crypt || (vcb->flags & VCB_DISMOUNTED))
				continue;
			ExAcquireResourceExclusiveLite(&vcb->lock, TRUE);
			vcb->opens++;		/* stays in memory */
			ExReleaseResourceLite(&vcb->lock);
			found = vcb;
		}
		ExReleaseResourceLite(&global.lock);
		if (found) {
			ExAcquireResourceExclusiveLite(&found->lock, TRUE);
			dismount(found);
			ExReleaseResourceLite(&found->lock);
			release_vcb(found);
		}
	} while (found);
	trace("keys erased", 0);
}

static VOID NTAPI
lock_later(PDEVICE_OBJECT unused, PVOID item)
{
	UNREFERENCED_PARAMETER(unused);
	FsRtlEnterFileSystem();
	lock_all();
	FsRtlExitFileSystem();
	IoFreeWorkItem(item);
}

static VOID NTAPI
power_changes(PVOID context, PVOID what, PVOID on)
{
	PIO_WORKITEM	item;

	UNREFERENCED_PARAMETER(context);
	if (what != (PVOID)PO_CB_SYSTEM_STATE_LOCK || on)
		return;
	trace("sleep", KeGetCurrentIrql());
	if (KeGetCurrentIrql() == PASSIVE_LEVEL) {
		FsRtlEnterFileSystem();
		lock_all();
		FsRtlExitFileSystem();
		return;
	}
	item = IoAllocateWorkItem(global.device);
	if (item)
		IoQueueWorkItem(item, lock_later, CriticalWorkQueue, item);
}

void
luks_start(void)
{
	UNICODE_STRING		name = RTL_CONSTANT_STRING(L"\\Callback\\PowerState");
	OBJECT_ATTRIBUTES	oa;
	PCALLBACK_OBJECT	object;

	InitializeObjectAttributes(&oa, &name, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
	if (NT_SUCCESS(ExCreateCallback(&object, &oa, FALSE, TRUE))) {
		power_object = object;
		power_callback = ExRegisterCallback(object, power_changes, NULL);
	}
	if (!power_callback)
		DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_WARNING_LEVEL,
			   "xfsfsd: LUKS volumes stay unlocked during a sleep\n");
}
