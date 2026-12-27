/* SPDX-License-Identifier: GPL-2.0 */
#ifndef OPENXFS_CORE_DISK_H
#define OPENXFS_CORE_DISK_H

#include "xfs_core.h"

/*
 * Donne un descripteur au disque, pour libxfs. Ses ecritures restent en memoire
 * et les lectures en tiennent compte ; seul le journal (journal.c) les envoie au
 * disque, quand il a le droit de le faire.
 */
int xc_disk_open(const struct xc_disk *disk);	/* negatif : trop de volumes */
void xc_disk_close(int fd);

/* Volume abandonne : le descripteur n'est pas rendu, tout acces echoue. */
void xc_disk_kill(int fd);

/* Ecrire a leur place les secteurs gardes en memoire, puis les oublier. */
int xc_disk_sync(int fd);
/* Oublier ceux-ci sans les ecrire : leurs blocs sont rendus. */
void xc_disk_drop(int fd, uint64_t off, uint64_t len);
/* Ecriture immediate, et vidage du cache du disque. */
int xc_disk_write(int fd, const void *buf, uint32_t len, uint64_t off);
int xc_disk_flush(int fd);

#endif
