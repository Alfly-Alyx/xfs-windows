// SPDX-License-Identifier: GPL-2.0
/*
 * Finds the parts of a BitLocker volume that can't be written. The volume itself does not
 * tell; the first sector of the partition, read from the disk, gives their places. Layout:
 * https://github.com/libyal/libbde, "BitLocker Drive Encryption (BDE) format".
 */
#include <windows.h>
#include <winioctl.h>
#include <stdlib.h>
#include <string.h>
#include "volume.h"
#include "areas.h"

#define AREA_SIZE	65536
#define SIGNATURE	"-FVE-FS-"

static BOOL read_at(HANDLE h, void *buf, DWORD len, ULONGLONG off)
{
	LARGE_INTEGER	pos = { .QuadPart = (LONGLONG)off };
	DWORD		got;

	return SetFilePointerEx(h, pos, NULL, FILE_BEGIN) && ReadFile(h, buf, len, &got, NULL) &&
	       got == len;
}

static int by_place(const void *a, const void *b)
{
	const uint64_t	*x = a, *y = b;

	return *x < *y ? -1 : *x > *y;
}

static DWORD add(uint64_t off, uint64_t len, uint64_t size)
{
	if (!off || off % 512 || !len || off >= size || len > size - off)
		return ERROR_NOT_SUPPORTED;
	areas.a[areas.nr].off = off;
	areas.a[areas.nr++].len = len;
	return ERROR_SUCCESS;
}

/* The places given by the disk, or nothing if BitLocker does not encrypt it. buf: 8192 bytes. */
static DWORD from_disk(HANDLE disk, uint64_t start, const VOLUME *vol, BYTE *buf)
{
	uint64_t	place, old[2];
	int		i, at;
	DWORD		rc;

	if (!read_at(disk, buf, 4096, start))
		return GetLastError();
	if (!memcmp(buf + 3, SIGNATURE, 8))
		at = 176;
	else if (!memcmp(buf + 424, "\x3b\xd6\x67\x49\x29\x2e\xd8\x4a\x83\x99\xf6\xa3\x39\xe3\xd0\x01", 16) ||
		 !memcmp(buf + 424, "\x3b\x4d\xa8\x92\x80\xdd\x0e\x4d\x9e\x4e\xb1\xe3\x28\x4e\xae\xd8", 16))
		at = 440;		/* BitLocker To Go: the disk begins like a FAT volume */
	else if (buf[0] == 0xEB && buf[510] == 0x55 && buf[511] == 0xAA)
		/* FAT on the disk, and something else in the volume: encrypted, but how? */
		return !read_at(vol->Handle, buf + 4096, 4096, 0) ? GetLastError() :
		       memcmp(buf, buf + 4096, 512) ? ERROR_NOT_SUPPORTED : ERROR_SUCCESS;
	else
		return ERROR_SUCCESS;
	for (i = 0; i < 3; i++) {
		memcpy(&place, buf + at + 8 * i, 8);
		rc = add(place, AREA_SIZE, vol->Size);
		if (rc)
			return rc;
	}
	/* the first sectors of the volume are kept somewhere else, under this encryption */
	if (!read_at(disk, buf, 4096, start + areas.a[0].off))
		return GetLastError();
	if (memcmp(buf, SIGNATURE, 8) || buf[10] != 2)
		return ERROR_NOT_SUPPORTED;	/* Windows Vista, or not known */
	memcpy(&i, buf + 28, 4);
	memcpy(&old[0], buf + 56, 8);
	return add(old[0], (uint64_t)(uint32_t)i * 512, vol->Size);
}

static BOOL write_at(HANDLE h, const void *buf, ULONGLONG off)
{
	LARGE_INTEGER	pos = { .QuadPart = (LONGLONG)off };
	DWORD		done;

	return SetFilePointerEx(h, pos, NULL, FILE_BEGIN) && WriteFile(h, buf, 4096, &done, NULL);
}

/*
 * Windows accepts zeros in its areas, and forgets them: something else must be written. The
 * old content comes back at once. buf: 8192 bytes.
 */
static BOOL writable(const VOLUME *vol, BYTE *buf, uint64_t off)
{
	memset(buf + 4096, 0xa5, 4096);
	return read_at(vol->Handle, buf, 4096, off) && write_at(vol->Handle, buf + 4096, off) &&
	       write_at(vol->Handle, buf, off);
}

DWORD find_areas(const VOLUME *vol)
{
	VOLUME_DISK_EXTENTS	e;
	WCHAR			name[40];
	HANDLE			disk;
	DWORD			rc, got;
	unsigned int		i, n;
	uint64_t		end;
	BYTE			*buf;

	areas.nr = 0;
	if (!DeviceIoControl(vol->Handle, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, NULL, 0, &e, sizeof(e),
			     &got, NULL)) {
		rc = GetLastError();
		/* an encryption program without a disk under its volume: not BitLocker */
		if (rc == ERROR_INVALID_FUNCTION || rc == ERROR_NOT_SUPPORTED || rc == ERROR_INVALID_PARAMETER)
			return ERROR_SUCCESS;
		/* no answer, for lack of memory for example: it can be BitLocker */
		if (rc != ERROR_MORE_DATA)
			return rc;
	}
	if (!e.NumberOfDiskExtents)
		return ERROR_SUCCESS;
	wsprintfW(name, L"\\\\.\\PhysicalDrive%lu", e.Extents[0].DiskNumber);
	disk = CreateFileW(name, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0,
			   NULL);
	if (disk == INVALID_HANDLE_VALUE)
		return GetLastError();
	buf = VirtualAlloc(NULL, 8192, MEM_COMMIT, PAGE_READWRITE);
	rc = buf ? from_disk(disk, e.Extents[0].StartingOffset.QuadPart, vol, buf) : ERROR_NOT_ENOUGH_MEMORY;
	CloseHandle(disk);

	/*
	 * BitLocker To Go follows the clusters of a FAT volume: its places only begin at a sector.
	 * Whole blocks are kept; what BitLocker does not use in them is lost.
	 */
	for (i = 0; i < areas.nr; i++) {
		end = (areas.a[i].off + areas.a[i].len + 4095) & ~4095ULL;
		areas.a[i].off &= ~4095ULL;
		areas.a[i].len = end - areas.a[i].off;
	}
	/* touching parts become one */
	qsort(areas.a, areas.nr, sizeof(areas.a[0]), by_place);
	for (i = n = 0; i < areas.nr; i++) {
		end = areas.a[i].off + areas.a[i].len;
		if (n && areas.a[i].off <= areas.a[n - 1].off + areas.a[n - 1].len) {
			if (end > areas.a[n - 1].off + areas.a[n - 1].len)
				areas.a[n - 1].len = end - areas.a[n - 1].off;
		} else {
			areas.a[n++] = areas.a[i];
		}
	}
	areas.nr = n;
	/* better no format than a place that XFS would use by mistake */
	for (i = 0; !rc && i < areas.nr; i++) {
		end = areas.a[i].off + areas.a[i].len;
		if (end > vol->Size || !writable(vol, buf, areas.a[i].off - 4096) ||
		    writable(vol, buf, areas.a[i].off) || writable(vol, buf, end - 4096) ||
		    (end < vol->Size && !writable(vol, buf, end)))
			rc = ERROR_NOT_SUPPORTED;
	}
	if (buf)
		VirtualFree(buf, 0, MEM_RELEASE);
	return rc;
}
