/* SPDX-License-Identifier: GPL-2.0 */
#ifndef XFSWIN_CORE_DISK_H
#define XFSWIN_CORE_DISK_H

#include "xfs_core.h"

/*
 * Gives a descriptor to the disk, for libxfs. Its writes stay in memory and the reads take
 * them into account; only the journal (journal.c) sends them to the disk, when it is allowed
 * to.
 */
void xc_disk_damaged(int fd);	/* tells the caller of xc_mount() */
int xc_disk_open(const struct xc_disk *disk);	/* negative: too many volumes */
void xc_disk_close(int fd);

void xc_disk_resize(int fd, uint64_t size);

/* Abandoned volume: every access fails until xc_disk_close(). */
void xc_disk_kill(int fd);

/* Write the sectors kept in memory to their place, then forget them. */
int xc_disk_sync(int fd);
/* The same, but the first XC_DISK_START bytes stay in memory. */
#define XC_DISK_START	16384
int xc_disk_sync_rest(int fd);
/* Forget these without writing them: their blocks are freed. */
void xc_disk_drop(int fd, uint64_t off, uint64_t len);
/* Immediate write, and flush of the disk cache. */
int xc_disk_write(int fd, const void *buf, uint32_t len, uint64_t off);
int xc_disk_flush(int fd);
/* What the disk itself holds, whatever is kept in memory. */
int xc_disk_look(int fd, void *buf, uint32_t len, uint64_t off);

#endif
