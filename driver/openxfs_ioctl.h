/* SPDX-License-Identifier: GPL-2.0 */
/* Requete propre a openxfs.sys, pour xfsdefrag.exe et d'autres outils. */
#ifndef OPENXFS_IOCTL_H
#define OPENXFS_IOCTL_H

/*
 * Envoyer TRIM pour l'espace libre. Sur une poignee du volume (\\.\X:) ouverte en
 * lecture et ecriture ; entree et sortie : OPENXFS_TRIM. Chaque appel ne fait
 * qu'une partie du travail et avance Offset : rappeler tant que Length n'est pas
 * nul. ERROR_NOT_SUPPORTED : le disque n'accepte pas TRIM.
 */
#define FSCTL_OPENXFS_TRIM	CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 0xF58, METHOD_BUFFERED, \
					 FILE_READ_DATA | FILE_WRITE_DATA)

typedef struct {
	ULONGLONG	Offset;		/* octets, depuis le debut du volume */
	ULONGLONG	Length;		/* ~0 : jusqu'a la fin ; puis ce qui reste */
	ULONGLONG	Minimum;	/* ignorer les parties libres plus petites */
	ULONGLONG	Trimmed;	/* sortie : octets signales au disque */
} OPENXFS_TRIM;

#endif
