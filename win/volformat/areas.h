/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Parts of a volume that can't be written. BitLocker keeps its keys in three places inside
 * the volume that it encrypts: Windows reads them as zeros, and refuses to write there. NTFS
 * hides them in files; the format puts them in a protected file, so that XFS never uses them.
 */
#pragma once
#include <stdint.h>

#define AREAS_MAX	8
#define AREAS_FILE	".bitlocker-reserved"

struct areas {
	unsigned int	nr;
	struct { uint64_t off, len; } a[AREAS_MAX];	/* bytes, in order */
};

extern struct areas areas;	/* of the volume being formatted */
