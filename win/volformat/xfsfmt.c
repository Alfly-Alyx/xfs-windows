// SPDX-License-Identifier: GPL-2.0
/*
 * xfsfmt.dll: adds XFS to VolFormat (https://github.com/Alfly-Alyx/VolFormat). The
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

static DWORD format(const VOLFMT_REQUEST *req, VOLUME *vol, ULONG block,
		    char *label, BOOL *wrote)
{
	char	prog[] = "mkfs.xfs", b[32], s[32];	/* basename() writes into it */
	char	*argv[] = { prog, "-q", "-f", "-K", "-b", b, "-s", s,
			    VOL_NAME, NULL, NULL, NULL };
	int	argc = 9;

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
		argv[8] = "-L";
		argv[9] = label;
		argv[10] = VOL_NAME;
		argc = 11;
	}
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
