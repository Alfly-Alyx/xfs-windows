/* SPDX-License-Identifier: GPL-2.0 */
#pragma once
#include <windows.h>
#include "volume.h"
#include "areas.h"

#define VOL_NAME	"xfswin-volume"	/* the only name mkfs can open */

/* bitlocker.c: fills areas. ERROR_NOT_SUPPORTED if the volume can't be used safely. */
DWORD find_areas(const VOLUME *vol);

/*
 * Runs mkfs_main() on a volume already locked by VolumeAcquire. Returns a Win32 error code.
 * *wrote tells whether the volume was changed.
 */
DWORD vol_run_mkfs(const VOLFMT_REQUEST *req, VOLUME *vol, int argc,
		   char **argv, BOOL *wrote);
