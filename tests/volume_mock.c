// SPDX-License-Identifier: GPL-2.0
/*
 * Replaces third_party/volformat/volume.c in xfsfmt_test.dll: the "volume" is an image file.
 * Like a disk, refuses any unaligned access.
 *
 *   MOCK_SECTOR  sector size (512)
 *   MOCK_FAIL    number of the write that fails
 *   MOCK_AREAS   "off:len off:len": parts that can't be written, as with BitLocker
 *   MOCK_BUSY    1: volume in use, except with VOLFMT_FORCE
 */
#include <stdio.h>
#include <stdlib.h>
#include "volume.h"
#include "../win/volformat/areas.h"

static unsigned long	writes, fail_at;
static int		sector0_written, dirty;

static unsigned long env(const char *name, unsigned long def)
{
	char text[32];

	return GetEnvironmentVariableA(name, text, sizeof(text)) ?
		strtoul(text, NULL, 10) : def;
}

DWORD VolumeAcquire(const VOLFMT_REQUEST *req, PVOLUME vol)
{
	LARGE_INTEGER len;

	memset(vol, 0, sizeof(*vol));
	/* image in the current directory: never a device */
	if (wcspbrk(req->Volume, L"\\/:"))
		return ERROR_BAD_PATHNAME;
	if (env("MOCK_BUSY", 0) && !(req->Flags & VOLFMT_FORCE))
		return ERROR_ACCESS_DENIED;
	vol->Name = req->Volume;
	vol->SectorSize = env("MOCK_SECTOR", 512);
	fail_at = env("MOCK_FAIL", 0);
	vol->Handle = CreateFileW(req->Volume, GENERIC_READ | GENERIC_WRITE, 0,
				  NULL, OPEN_EXISTING, 0, NULL);
	if (vol->Handle == INVALID_HANDLE_VALUE)
		return GetLastError();
	GetFileSizeEx(vol->Handle, &len);
	vol->Size = len.QuadPart;
	return ERROR_SUCCESS;
}

DWORD find_areas(const VOLUME *vol)
{
	char	text[200], *p = text;

	(void)vol;
	areas.nr = 0;
	if (!GetEnvironmentVariableA("MOCK_AREAS", text, sizeof(text)))
		return ERROR_SUCCESS;
	while (*p && areas.nr < AREAS_MAX) {
		areas.a[areas.nr].off = strtoull(p, &p, 10);
		areas.a[areas.nr++].len = strtoull(p + 1, &p, 10);
		p += *p != 0;
	}
	return ERROR_SUCCESS;
}

DWORD VolumeWrite(PVOLUME vol, ULONGLONG off, const void *data, ULONG len)
{
	LARGE_INTEGER	pos = { .QuadPart = (LONGLONG)off };
	const char	*p = data;
	ULONG		i;
	DWORD		done;

	if (off % vol->SectorSize || len % vol->SectorSize || !len ||
	    off + len > vol->Size) {
		printf("MOCK: ecriture invalide %llu+%lu\n", off, len);
		return ERROR_INVALID_PARAMETER;
	}
	if (sector0_written) {
		printf("MOCK: ecriture apres le superbloc\n");
		return ERROR_INTERNAL_ERROR;
	}
	if (!off) {
		for (i = 0; i < vol->SectorSize && !p[i]; i++)
			;
		if (i < vol->SectorSize) {
			if (dirty || len != vol->SectorSize) {
				printf("MOCK: superbloc ecrit trop tot\n");
				return ERROR_INTERNAL_ERROR;
			}
			sector0_written = 1;
		}
	}
	for (i = 0; i < areas.nr; i++) {
		if (off < areas.a[i].off + areas.a[i].len && areas.a[i].off < off + len) {
			printf("MOCK: ecriture dans une zone reservee\n");
			return ERROR_WRITE_PROTECT;
		}
	}
	if (++writes == fail_at)
		return ERROR_ACCESS_DENIED;
	dirty = 1;
	if (!SetFilePointerEx(vol->Handle, pos, NULL, FILE_BEGIN) ||
	    !WriteFile(vol->Handle, data, len, &done, NULL) || done != len)
		return ERROR_WRITE_FAULT;
	return ERROR_SUCCESS;
}

DWORD VolumeFlush(PVOLUME vol)
{
	dirty = 0;
	return FlushFileBuffers(vol->Handle) ? ERROR_SUCCESS : GetLastError();
}

void VolumeRelease(const VOLFMT_REQUEST *req, PVOLUME vol)
{
	(void)req;
	printf("ecritures=%lu superbloc=%d\n", writes, sector0_written);
	CloseHandle(vol->Handle);
}

DWORD VolumeSetType(PCWSTR name, BYTE type)
{
	(void)name;
	printf("type=%02x\n", type);
	return ERROR_SUCCESS;
}
