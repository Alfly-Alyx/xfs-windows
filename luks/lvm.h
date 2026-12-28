/* SPDX-License-Identifier: GPL-2.0 */
/*
 * LVM2 inside an unlocked LUKS volume: finds its logical volumes. Written from what the LVM2 tools
 * put on a disk and from their backup files. Nothing is ever written.
 */
#ifndef LUKS_LVM_H
#define LUKS_LVM_H

#include <stdint.h>

#define LVM_MAX_PARTS	128
#define LVM_MAX_VOLUMES	64

/* bytes, in the physical volume; the parts follow each other in the logical volume */
struct lvm_part {
	uint64_t	from, len;
};

struct lvm_volume {
	char		name[260];	/* "group/volume" */
	uint64_t	size;
	uint32_t	nr;		/* 0: it can't be read here, see why */
	struct lvm_part	parts[LVM_MAX_PARTS];
	char		why[64];	/* "thin", "raid1", "several disks"... */
};

enum lvm_result {
	LVM_OK,
	LVM_NONE,			/* not a physical volume of LVM2 */
	LVM_DAMAGED,
	LVM_READ_ERROR,
	LVM_NO_MEMORY,
};

/* buf: len bytes at off, both multiples of 4096; 0 if it worked */
typedef int (*lvm_read)(void *ctx, void *buf, uint32_t len, uint64_t off);

/* Any bytes of a logical volume with parts; 0 if it worked. size: of the physical volume. */
int lvm_read_volume(lvm_read read, void *ctx, uint64_t size, const struct lvm_volume *v,
		    void *buf, uint32_t len, uint64_t off);

/* size: of the physical volume. list: LVM_MAX_VOLUMES places; only the volumes that people see. */
enum lvm_result lvm_find(lvm_read read, void *ctx, uint64_t size, struct lvm_volume *list, uint32_t *nr);
#endif
