// SPDX-License-Identifier: GPL-2.0
/*
 * BitLocker keeps a few places of the volume for itself: they read as zeros, and what is
 * written there is refused, or forgotten. xfsfmt.dll puts them in a file that nobody can
 * change. A volume formatted by another program has no such file: it must not be written.
 *
 * Only the first sector of the partition, read from the disk under BitLocker, tells the
 * places. Layout: https://github.com/libyal/libbde, "BitLocker Drive Encryption (BDE) format".
 */
#include "fsd.h"

/*
 * Once BitLocker knows that the volume is mounted, it moves its places into files of its own:
 * "FVE2.{...}" in this directory. As long as these files hold them, XFS uses no block of them.
 */
#define HOME	L"\\System Volume Information"
#define PART	HOME L"\\FVE2."
#define CHARS(s) (sizeof(s) / sizeof(WCHAR) - 1)

/* Only Windows itself can change these files; nobody can move the directory. */
BOOLEAN
is_bitlocker_file(const UNICODE_STRING *path)
{
	ULONG	chars = path->Length / sizeof(WCHAR);

	return (chars > CHARS(PART) && same_name(path->Buffer, PART, CHARS(PART))) ||
	       (chars == CHARS(HOME) && same_name(path->Buffer, HOME, CHARS(HOME)));
}

#define AREA_SIZE	65536
#define SECTOR_MAX	4096
#define SIGNATURE	"-FVE-FS-"

/* BitLocker To Go: the disk begins like a FAT volume. The second one: used space only. */
static const UCHAR	to_go[2][16] = {
	{ 0x3b, 0xd6, 0x67, 0x49, 0x29, 0x2e, 0xd8, 0x4a, 0x83, 0x99, 0xf6, 0xa3, 0x39, 0xe3, 0xd0, 0x01 },
	{ 0x3b, 0x4d, 0xa8, 0x92, 0x80, 0xdd, 0x0e, 0x4d, 0x9e, 0x4e, 0xb1, 0xe3, 0x28, 0x4e, 0xae, 0xd8 },
};

/* No answer for lack of memory is not an answer: see mount_volume(). */
NTSTATUS
seen(NTSTATUS status, BOOLEAN *no_memory)
{
	if (status == STATUS_INSUFFICIENT_RESOURCES)
		*no_memory = TRUE;
	return status;
}

static BOOLEAN
same(const void *a, const void *b, SIZE_T len)
{
	return RtlCompareMemory(a, b, len) == len;
}

static BOOLEAN
add(struct vcb *vcb, ULONGLONG off, ULONGLONG len)
{
	if (!off || off % 512 || !len || off >= vcb->size || len > vcb->size - off)
		return FALSE;
	vcb->areas[vcb->nr_areas].off = off;
	vcb->areas[vcb->nr_areas++].len = len;
	return TRUE;
}

/* What the first sector of the partition, on the disk, says: where the places are. 0: no BitLocker */
static ULONG
bitlocker_at(const UCHAR *buf)
{
	if (same(buf + 3, SIGNATURE, 8))
		return 176;
	if (same(buf + 424, to_go[0], 16) || same(buf + 424, to_go[1], 16))
		return 440;
	return 0;
}

/* start: place of the partition on the disk. FALSE: encrypted, but the places are not known. */
static BOOLEAN
read_places(struct vcb *vcb, PDEVICE_OBJECT disk, ULONGLONG start, PUCHAR buf, BOOLEAN *no_memory)
{
	ULONGLONG	place, coded;
	ULONG		sectors, at, i;

	if (!NT_SUCCESS(seen(disk_read(disk, vcb->sector, buf, SECTOR_MAX, start), no_memory)))
		return TRUE;
	at = bitlocker_at(buf);
	if (!at)
		/* the volume begins with XFS, the disk under it with FAT: encrypted, but how? */
		return mask_remove(buf) || buf[0] != 0xEB || buf[510] != 0x55 || buf[511] != 0xAA;
	for (i = 0; i < 3; i++) {
		RtlCopyMemory(&place, buf + at + 8 * i, 8);
		if (!add(vcb, place, AREA_SIZE))
			return FALSE;
	}
	/* after a power cut, the three copies can differ */
	for (i = 3; i--;) {
		if (!NT_SUCCESS(seen(disk_read(disk, vcb->sector, buf, SECTOR_MAX,
					       start + vcb->areas[i].off), no_memory)) ||
		    !same(buf, SIGNATURE, 8))
			coded = 0;
		else
			RtlCopyMemory(&coded, buf + 16, 8);
		trace("a copy of BitLocker, MiB", (ULONG)(coded >> 20));
		vcb->coded = min(vcb->coded, coded);
	}
	/* the first sectors of the volume are kept somewhere else, under this encryption */
	if (!same(buf, SIGNATURE, 8) || buf[10] != 2)
		return FALSE;
	RtlCopyMemory(&sectors, buf + 28, 4);
	RtlCopyMemory(&place, buf + 56, 8);
	return add(vcb, place, (ULONGLONG)sectors * 512);
}

/*
 * The whole disk of this volume; the caller releases *file. NULL: none, or several, and BitLocker
 * does not accept a volume made of several parts.
 */
static PDEVICE_OBJECT
disk_under(struct vcb *vcb, PFILE_OBJECT *file, ULONGLONG *start, BOOLEAN *no_memory)
{
	VOLUME_DISK_EXTENTS	where;
	WCHAR			text[48], digits[12];
	UNICODE_STRING		name = { 0, sizeof(text), text }, number = { 0, sizeof(digits), digits };
	PDEVICE_OBJECT		disk;

	if (vcb->sector > SECTOR_MAX ||
	    !NT_SUCCESS(seen(disk_ioctl(vcb->target, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS,
					NULL, 0, &where, sizeof(where)), no_memory)) || where.NumberOfDiskExtents != 1)
		return NULL;
	RtlIntegerToUnicodeString(where.Extents[0].DiskNumber, 10, &number);
	RtlAppendUnicodeToString(&name, L"\\Device\\Harddisk");
	RtlAppendUnicodeStringToString(&name, &number);
	RtlAppendUnicodeToString(&name, L"\\Partition0");
	*start = where.Extents[0].StartingOffset.QuadPart;
	/* access to the attributes only: causes no mount */
	return NT_SUCCESS(seen(IoGetDeviceObjectPointer(&name, FILE_READ_ATTRIBUTES, file,
							&disk), no_memory)) ? disk : NULL;
}

/* What the disk holds under BitLocker, not decrypted. */
NTSTATUS
read_under_bitlocker(struct vcb *vcb, PVOID buf, ULONG len, ULONGLONG off)
{
	NTSTATUS		status = STATUS_NOT_SUPPORTED;
	PDEVICE_OBJECT		disk;
	PFILE_OBJECT		file;
	ULONGLONG		start;
	BOOLEAN			no_memory = FALSE;

	disk = disk_under(vcb, &file, &start, &no_memory);
	if (!disk)
		return no_memory ? STATUS_INSUFFICIENT_RESOURCES : status;
	status = disk_read(disk, vcb->sector, buf, len, start + off);
	ObDereferenceObject(file);
	return status;
}

/* Fills vcb->areas and vcb->coded. FALSE: this volume must not be written. */
BOOLEAN
find_areas(struct vcb *vcb)
{
	PDEVICE_OBJECT		disk;
	PFILE_OBJECT		file;
	ULONGLONG		start;
	PUCHAR			buf;
	BOOLEAN			known = FALSE;

	vcb->nr_areas = 0;
	vcb->coded = MAXLONGLONG;
	disk = disk_under(vcb, &file, &start, &vcb->no_memory);
	if (!disk)
		return TRUE;
	buf = ExAllocatePoolWithTag(NonPagedPoolNx, SECTOR_MAX, TAG_FSD);
	if (buf) {
		known = read_places(vcb, disk, start, buf, &vcb->no_memory);
		ExFreePoolWithTag(buf, TAG_FSD);
	} else {
		vcb->no_memory = TRUE;
	}
	ObDereferenceObject(file);
	trace("places of BitLocker", vcb->nr_areas);
	return known;
}

/* Now, not when the volume was mounted. */
NTSTATUS
has_bitlocker(struct vcb *vcb, BOOLEAN *yes)
{
	PDEVICE_OBJECT		disk;
	PFILE_OBJECT		file;
	ULONGLONG		start;
	PUCHAR			buf;
	BOOLEAN			no_memory = FALSE;

	*yes = FALSE;
	disk = disk_under(vcb, &file, &start, &no_memory);
	if (!disk)
		return no_memory ? STATUS_INSUFFICIENT_RESOURCES : STATUS_SUCCESS;
	buf = ExAllocatePoolWithTag(NonPagedPoolNx, SECTOR_MAX, TAG_FSD);
	if (buf) {
		*yes = NT_SUCCESS(seen(disk_read(disk, vcb->sector, buf, SECTOR_MAX, start), &no_memory)) &&
		       bitlocker_at(buf);
		ExFreePoolWithTag(buf, TAG_FSD);
	} else {
		no_memory = TRUE;
	}
	ObDereferenceObject(file);
	return no_memory ? STATUS_INSUFFICIENT_RESOURCES : STATUS_SUCCESS;
}
