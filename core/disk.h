/* SPDX-License-Identifier: GPL-2.0 */
#ifndef OPENXFS_CORE_DISK_H
#define OPENXFS_CORE_DISK_H

#include "xfs_core.h"

/*
 * Donne un descripteur au disque, pour libxfs. Les ecritures ne vont jamais
 * sur le disque : elles restent en memoire et les lectures en tiennent compte.
 */
int xc_disk_open(const struct xc_disk *disk);	/* negatif : trop de volumes */
void xc_disk_close(int fd);

/* Volume abandonne : le descripteur n'est pas rendu, tout acces echoue. */
void xc_disk_kill(int fd);

#endif
