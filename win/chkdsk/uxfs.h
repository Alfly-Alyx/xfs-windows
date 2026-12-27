/* SPDX-License-Identifier: GPL-2.0 */
#ifndef UXFS_H
#define UXFS_H

#include <windows.h>

/* Options de XfsCheckVolume(). Sans XFSCHECK_FIX, rien n'est jamais ecrit. */
#define XFSCHECK_FIX		1	/* reparer */
#define XFSCHECK_VERBOSE	2	/* chkdsk /v */
#define XFSCHECK_DISMOUNT	4	/* chkdsk /x : fermer les fichiers ouverts */

/* *status, comme chkdsk */
#define XFSCHECK_OK		0	/* aucun probleme */
#define XFSCHECK_FIXED		1	/* problemes repares */
#define XFSCHECK_FAILED		3	/* verification impossible, ou problemes restants */

/*
 * Verifie ou repare un volume XFS avec xfs_repair, dans un processus a part
 * (xfs_check.exe, a cote de la DLL). Les messages vont sur la sortie standard.
 *
 * volume : « X: », « \\?\Volume{...} », « \??\X: » ou « \Device\... ».
 * FALSE : la verification n'a pas pu se faire ; *status vaut 3 et GetLastError()
 * dit pourquoi. ERROR_UNRECOGNIZED_VOLUME : ce n'est pas de l'XFS, et le volume n'a
 * ete ni verrouille, ni ouvert en ecriture.
 */
BOOL WINAPI XfsCheckVolume(PCWSTR volume, DWORD flags, PULONG status);

/*
 * Entree appelee par le chkdsk de Windows, PROVISOIRE : non documentee par
 * Microsoft, a adapter quand le module commun de VolFormat fixera la sienne.
 */
typedef struct {
	USHORT	Length;			/* octets */
	USHORT	MaximumLength;
	PWSTR	Buffer;
} UXFS_STRING;

typedef struct {
	ULONG	Length;
	ULONG	Flags;			/* 0x1 : /v ; 0x6 : /r ; 0x100 : /x */
} UXFS_CHKDSK_OPTIONS;

/* message : objet de Windows, jamais utilise */
BOOL WINAPI ChkdskEx(const UXFS_STRING *volume, PVOID message, BOOLEAN fix,
		     const UXFS_CHKDSK_OPTIONS *options, PULONG status);

#endif
