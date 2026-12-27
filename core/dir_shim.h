/* SPDX-License-Identifier: GPL-2.0 */
/* What xfs_dir2_readdir.c expects from the Linux kernel. */
#ifndef OPENXFS_DIR_SHIM_H
#define OPENXFS_DIR_SHIM_H

#include "libxfs.h"

#define filldir_t	xc_filldir_t	/* already used by platform_defs.h */

struct dir_context;
typedef bool (*filldir_t)(struct dir_context *dc, const char *name, int len,
		loff_t pos, uint64_t ino, unsigned int type);
struct dir_context {
	filldir_t	actor;
	loff_t		pos;
};

static inline bool
dir_emit(struct dir_context *dc, const char *name, int len, uint64_t ino,
		unsigned int type)
{
	return dc->actor(dc, name, len, dc->pos, ino, type);
}

#ifndef DT_UNKNOWN
enum { DT_UNKNOWN = 0, DT_FIFO = 1, DT_CHR = 2, DT_DIR = 4, DT_BLK = 6,
       DT_REG = 8, DT_LNK = 10, DT_SOCK = 12, DT_WHT = 14 };
#endif

#endif
