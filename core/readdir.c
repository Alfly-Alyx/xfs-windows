// SPDX-License-Identifier: GPL-2.0
/* xfs_readdir() of Linux 6.6, connected to libxfs. */
#include "kernel_shim.h"
#include "dir_shim.h"

#define trace_xfs_readdir(dp)		((void)0)
#define xfs_ilock_data_map_shared(dp)	(1)
#define xfs_iunlock(dp, mode)		((void)0)
#undef ASSERT
#define ASSERT(e)			((void)0)

#include "../third_party/linux/fs/xfs/xfs_dir2_readdir.c"

int
xc_readdir_linux(
	struct xfs_inode	*dp,
	struct dir_context	*ctx)
{
	return xfs_readdir(NULL, dp, ctx, 32768);
}
