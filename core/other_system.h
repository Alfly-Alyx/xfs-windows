/* SPDX-License-Identifier: GPL-2.0 */
/*
 * An old XFS superblock can survive under something else: "mdadm --create" leaves the first
 * 4 KiB alone, for example. Such a disk is not XFS any more, and not a damaged XFS either:
 * mounting or repairing it would destroy its real content. Shared by the driver and uxfs.dll.
 */
#ifndef OTHER_SYSTEM_H
#define OTHER_SYSTEM_H

#include <stdint.h>

/* 0 if all bytes were read; off and len are multiples of 4096 */
typedef int (*other_read)(void *ctx, void *buf, uint32_t len, uint64_t off);

#define OTHER_SIZE	65536		/* room needed in buf */

static inline uint64_t
other_num(const uint8_t *p, int bytes, int big_endian)
{
	uint64_t	n = 0;
	int		i;

	for (i = 0; i < bytes; i++)
		n = n << 8 | p[big_endian ? i : bytes - 1 - i];
	return n;
}

static inline int
other_same(const uint8_t *p, const char *text, int len)
{
	int	i;

	for (i = 0; i < len && p[i] == (uint8_t)text[i]; i++)
		;
	return i == len;
}

/* Linux RAID, formats 1.x and 0.90; off: where p is on the disk. */
static inline int
other_raid(const uint8_t *p, uint64_t off)
{
	if (other_num(p, 4, 0) == 0xa92b4efc && other_num(p + 4, 4, 0) == 1)
		return other_num(p + 144, 8, 0) == off / 512;
	return (other_num(p, 4, 0) == 0xa92b4efc && other_num(p + 4, 4, 0) == 0) ||
	       (other_num(p, 4, 1) == 0xa92b4efc && other_num(p + 4, 4, 1) == 0);
}

/*
 * Name of what replaced XFS on this disk, or NULL. The first sector contains an XFS superblock.
 * suspect: XFS can't be mounted; looks also where a healthy volume can contain files.
 */
static inline const char *
other_system(other_read read, void *ctx, uint8_t *buf, uint64_t size, int suspect)
{
	uint64_t	end, off;
	int		i;

	if (size < 1048576 || read(ctx, buf, 8192, 0))
		return 0;
	end = other_num(buf + 8, 8, 1);
	end = end > size / 512 ? size + 1 : end * other_num(buf + 4, 4, 1);

	for (i = 1; i < 4; i++)
		if (other_same(buf + i * 512, "LABELONE", 8) && other_same(buf + i * 512 + 24, "LVM2", 4))
			return "LVM";
	if (other_raid(buf + 4096, 4096))
		return "RAID";
	if (other_same(buf + 4096 + 24, "\xc6\x85\x73\xf6\x4e\x1a\x45\xca\x82\x65\xf5\x7f\x48\xba\x6d\x81", 16))
		return "bcache";
	if (other_same(buf + 4086, "SWAPSPACE2", 10))
		return "swap";
	/* the AGI of XFS is here, or nothing with sectors of 4 KiB */
	if (!other_same(buf + 1024, "XAGI", 4)) {
		if (other_num(buf + 1080, 2, 0) == 0xef53 && other_num(buf + 1100, 4, 0) <= 1)
			return "ext";
		if (other_same(buf + 1024, "H+", 2) || other_same(buf + 1024, "HX", 2))
			return "HFS+";
	}
	/* RAID with its description at the end: after the end of a healthy XFS */
	off = ((size / 512 - 16) & ~7ULL) * 512;
	if ((end <= off || end > size) && !read(ctx, buf, 4096, off) && other_raid(buf, off))
		return "RAID";
	off = (size & ~65535ULL) - 65536;
	if ((end <= off || end > size) && !read(ctx, buf, 4096, off) && other_raid(buf, off))
		return "RAID";

	if (!suspect)
		return 0;
	if (!read(ctx, buf, 4096, 65536) && other_same(buf + 64, "_BHRfS_M", 8))
		return "btrfs";
	for (off = 131072; off < 262144; off += 65536) {
		if (read(ctx, buf, 65536, off))
			return 0;
		for (i = 0; i < 65536; i += 1024)
			if (other_num(buf + i, 8, 0) == 0x00bab10c || other_num(buf + i, 8, 1) == 0x00bab10c)
				return "ZFS";
	}
	return 0;
}

#endif
