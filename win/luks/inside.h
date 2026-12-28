/* SPDX-License-Identifier: GPL-2.0 */
/* What an unlocked LUKS volume contains. Only its first 256 KiB and its end are read. */
#ifndef INSIDE_H
#define INSIDE_H

#include "../../core/other_system.h"

/* read: see other_read. buf: OTHER_SIZE bytes. "XFS", another name, or "" if it is not known. */
static inline const char *
inside(other_read read, void *ctx, uint8_t *buf, uint64_t size)
{
	const char	*name;

	if (size < 1048576 || read(ctx, buf, 8192, 0))
		return "";
	if (other_same(buf, "XFSB", 4)) {
		name = other_system(read, ctx, buf, size, 0);
		return name ? name : "XFS";
	}
	if (other_same(buf + 3, "NTFS    ", 8))
		return "NTFS";
	if (other_same(buf + 3, "EXFAT   ", 8))
		return "exFAT";
	if (other_same(buf + 3, "ReFS\0\0\0\0", 8))
		return "ReFS";
	if (other_same(buf, "LUKS\xba\xbe", 6))
		return "LUKS";
	if (other_same(buf + 1024, "\x10\x20\xf5\xf2", 4))
		return "F2FS";
	if (other_same(buf + 82, "FAT32", 5) || other_same(buf + 54, "FAT1", 4))
		return "FAT";
	name = other_system(read, ctx, buf, size, 1);
	if (name)
		return name;
	if (!read(ctx, buf, 4096, 65536) && other_same(buf + 52, "ReIsEr", 6))
		return "ReiserFS";
	return "";
}

#endif
