/* SPDX-License-Identifier: GPL-2.0 */
#ifndef UXFS_H
#define UXFS_H

#include <windows.h>
#include "../../third_party/volformat/volchk.h"

/* Options of XfsCheckVolume(). Without XFSCHECK_FIX, nothing is ever written. */
#define XFSCHECK_FIX		1	/* repair */
#define XFSCHECK_VERBOSE	2	/* chkdsk /v */
#define XFSCHECK_DISMOUNT	4	/* chkdsk /x: close the open files */

/* *status, like chkdsk */
#define XFSCHECK_OK		0	/* no problem */
#define XFSCHECK_FIXED		1	/* problems repaired */
#define XFSCHECK_FAILED		3	/* check impossible, or problems left */

/*
 * Checks or repairs an XFS volume with xfs_repair, in a separate process (xfs_check.exe,
 * next to the DLL). The messages go to the standard output.
 *
 * volume: "X:", "\\?\Volume{...}", "\??\X:" or "\Device\...".
 * FALSE: the check could not be done; *status is 3 and GetLastError() tells why.
 * ERROR_UNRECOGNIZED_VOLUME: this is not XFS, and the volume was neither locked nor opened
 * for writing.
 */
BOOL WINAPI XfsCheckVolume(PCWSTR volume, DWORD flags, PULONG status);

/* ChkdskEx(), called by the uraw.dll of VolFormat, is described in volchk.h. */

#endif
