/* SPDX-License-Identifier: GPL-2.0 */
#pragma once
#include <windows.h>
#include "volume.h"

#define VOL_NAME	"openxfs-volume"	/* seul nom que mkfs peut ouvrir */

/*
 * Execute mkfs_main() sur un volume deja verrouille par VolumeAcquire. Renvoie
 * un code d'erreur Win32. *wrote indique si le volume a ete modifie.
 */
DWORD vol_run_mkfs(const VOLFMT_REQUEST *req, VOLUME *vol, int argc,
		   char **argv, BOOL *wrote);
