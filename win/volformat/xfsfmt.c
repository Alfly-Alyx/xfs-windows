// SPDX-License-Identifier: GPL-2.0
/*
 * xfsfmt.dll: adds XFS to VolFormat (https://github.com/Alfly-Alyx/VolFormat-windows). The
 * filesystem is created by the code of mkfs.xfs, without changing its default values.
 */
#include <stdio.h>
#include <windows.h>
#include <winioctl.h>
#include "volume_io.h"

#define MIN_SIZE	(300ull << 20)	/* limit of mkfs.xfs */
#define MAX_SECTOR	32768
#define LABEL_BYTES	12

static BOOL power_of_2(ULONG n)
{
	return n && !(n & (n - 1));
}

/* Physical sector of the disk if it can be used, as mkfs.xfs does on Linux */
static ULONG best_sector(const VOLUME *vol, ULONG block)
{
	STORAGE_PROPERTY_QUERY q = { StorageAccessAlignmentProperty,
				     PropertyStandardQuery, { 0 } };
	STORAGE_ACCESS_ALIGNMENT_DESCRIPTOR d = { 0 };
	DWORD n;

	if (DeviceIoControl(vol->Handle, IOCTL_STORAGE_QUERY_PROPERTY, &q,
			    sizeof(q), &d, sizeof(d), &n, NULL) &&
	    n >= sizeof(d) && power_of_2(d.BytesPerPhysicalSector) &&
	    d.BytesPerPhysicalSector > vol->SectorSize &&
	    d.BytesPerPhysicalSector <= MAX_SECTOR &&
	    d.BytesPerPhysicalSector <= block &&
	    vol->PartitionOffset % d.BytesPerPhysicalSector == 0)
		return d.BytesPerPhysicalSector;
	return vol->SectorSize;
}

static DWORD get_label(PCWSTR text, char *label)
{
	char utf8[256 * 4];

	label[0] = 0;
	if (!text || !text[0])
		return ERROR_SUCCESS;
	if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, -1, utf8,
				 sizeof(utf8), NULL, NULL))
		return GetLastError() == ERROR_NO_UNICODE_TRANSLATION ?
			ERROR_INVALID_NAME : ERROR_LABEL_TOO_LONG;
	if (strlen(utf8) > LABEL_BYTES)
		return ERROR_LABEL_TOO_LONG;
	strcpy(label, utf8);
	return ERROR_SUCCESS;
}

/* Does this part of the volume, in blocks, touch an area that can't be written? */
static BOOL blocked(uint64_t first, uint64_t count, ULONG block)
{
	unsigned int i;

	for (i = 0; i < areas.nr; i++)
		if (areas.a[i].off < (first + count) * block &&
		    first * block < areas.a[i].off + areas.a[i].len)
			return TRUE;
	return FALSE;
}

/*
 * Keep the headers of all groups, the root directory and the journal away from the areas.
 * Same sizes as mkfs.xfs otherwise: 4 groups, or groups of 1 TiB from 4 TiB.
 */
static BOOL avoid_areas(uint64_t size, ULONG block, uint64_t *group, unsigned int *journal)
{
	uint64_t	blocks = size / block, max = ((1ULL << 40) - 1) / block, ag;
	BOOL		big = size >= 4ULL << 40;
	unsigned int	i, n;

	for (i = 0; i < 1000; i++) {
		*group = big ? max - 64 * i : (blocks + 3) / 4 + 64 * i;
		if (*group > max || blocked(0, 512, block))
			break;
		n = (unsigned int)((blocks + *group - 1) / *group);
		for (ag = 1; ag < n && !blocked(ag * *group, 64, block); ag++)
			;
		if (ag < n)
			continue;
		for (ag = 0; ag < n; ag++) {
			*journal = (unsigned int)((n / 2 + ag) % n);
			/* the last group can be too small */
			if (*journal == n - 1 && blocks - *journal * *group < *group / 10 * 9)
				continue;
			if (!blocked(*journal * *group, *group, block))
				return TRUE;
		}
	}
	return FALSE;
}

static DWORD format(const VOLFMT_REQUEST *req, VOLUME *vol, ULONG block,
		    char *label, BOOL *wrote)
{
	char	prog[] = "mkfs.xfs", b[32], s[32], d[48], l[32];	/* basename() writes into it */
	char	*argv[] = { prog, "-q", "-f", "-K", "-b", b, "-s", s,
			    NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL };
	int	argc = 8;
	uint64_t group;
	unsigned int journal;
	DWORD	rc;

	if (!power_of_2(vol->SectorSize) || vol->SectorSize < 512 ||
	    vol->SectorSize > MAX_SECTOR)
		return ERROR_NOT_SUPPORTED;
	if (vol->Size < MIN_SIZE)
		return ERROR_DISK_FULL;
	if (block < vol->SectorSize)
		return ERROR_INVALID_PARAMETER;

	sprintf(b, "size=%lu", block);
	sprintf(s, "size=%lu", best_sector(vol, block));
	if (label[0]) {
		argv[argc++] = "-L";
		argv[argc++] = label;
	}
	rc = find_areas(vol);
	if (rc)
		return rc;
	if (areas.nr) {
		if (!avoid_areas(vol->Size, block, &group, &journal))
			return ERROR_NOT_SUPPORTED;
		sprintf(d, "agsize=%llu", group * block);
		sprintf(l, "agnum=%u", journal);
		argv[argc++] = "-d";
		argv[argc++] = d;
		argv[argc++] = "-l";
		argv[argc++] = l;
	}
	argv[argc++] = VOL_NAME;
	return vol_run_mkfs(req, vol, argc, argv, wrote);
}

DWORD WINAPI FormatVolume(const VOLFMT_REQUEST *req)
{
	static LONG	used;
	char		label[LABEL_BYTES + 1];
	BOOL		wrote = FALSE;
	VOLUME		vol;
	ULONG		block;
	DWORD		rc;

	if (!req || req->Size < sizeof(*req) || !req->Volume || !req->Progress)
		return ERROR_INVALID_PARAMETER;
	block = req->BlockSize ? req->BlockSize : 4096;
	if (!power_of_2(block) || block < 1024 || block > 65536)
		return ERROR_INVALID_PARAMETER;
	rc = get_label(req->Label, label);
	if (rc)
		return rc;

	rc = VolumeAcquire(req, &vol);
	if (rc)
		return rc;
	/*
	 * mkfs.xfs is meant to be used once per process. VolFormat reloads the DLL for each
	 * format, which resets its variables to zero.
	 */
	if (InterlockedExchange(&used, 1))
		rc = ERROR_ALREADY_INITIALIZED;
	else
		rc = format(req, &vol, block, label, &wrote);
	VolumeRelease(req, &vol);

	/* ERROR_ACCESS_DENIED means that nothing was written */
	if (rc == ERROR_ACCESS_DENIED && wrote)
		rc = ERROR_WRITE_FAULT;
	if (rc == ERROR_SUCCESS) {
		/* Windows gives no letter to a partition of a Linux type */
		VolumeSetType(req->Volume, 0x07);
		req->Progress(req->Context, 100);
	}
	return rc;
}
