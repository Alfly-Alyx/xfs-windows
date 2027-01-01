// SPDX-License-Identifier: GPL-2.0
/*
 * Location of the blocks of an open file: a sorted array, without gaps, that starts at the
 * start of the file. Beyond its end, nothing is allocated.
 */
#include "fsd.h"

static ULONGLONG
end_of(const struct extent *e)
{
	return e->off + e->len;
}

static BOOLEAN
follows(const struct extent *a, LONGLONG disk)
{
	if (a->disk < 0 || disk < 0)
		return a->disk == disk;
	return a->disk + (LONGLONG)a->len == disk;
}

/* Index of the part that contains pos; nr_map if there is none. */
static ULONG
find_index(struct fcb *fcb, ULONGLONG pos)
{
	ULONG	low = 0, high = fcb->nr_map, mid;

	while (low < high) {
		mid = (low + high) / 2;
		if (pos < fcb->map[mid].off)
			high = mid;
		else if (pos >= end_of(&fcb->map[mid]))
			low = mid + 1;
		else
			return mid;
	}
	return fcb->nr_map;
}

struct extent *
find_extent(struct fcb *fcb, ULONGLONG pos)
{
	ULONG	i = find_index(fcb, pos);

	return i < fcb->nr_map ? &fcb->map[i] : NULL;
}

static BOOLEAN
make_room(struct fcb *fcb, ULONG nr)
{
	ULONG		max = fcb->max_map ? fcb->max_map : 4;
	struct extent	*bigger;

	if (nr <= fcb->max_map)
		return TRUE;
	while (max < nr)
		max *= 2;
	if (max > MAXLONG / sizeof(*bigger))
		return FALSE;
	bigger = fsd_alloc(max * sizeof(*bigger));
	if (!bigger)
		bigger = fsd_alloc((max = nr) * sizeof(*bigger));
	if (!bigger)
		return FALSE;
	if (fcb->nr_map)
		RtlCopyMemory(bigger, fcb->map, fcb->nr_map * sizeof(*bigger));
	fsd_free(fcb->map);
	fcb->map = bigger;
	fcb->max_map = max;
	return TRUE;
}

BOOLEAN
map_room(struct fcb *fcb, ULONG nr)
{
	return make_room(fcb, fcb->nr_map + nr + 3);
}

NTSTATUS
map_set(struct fcb *fcb, ULONGLONG off, ULONGLONG len, LONGLONG disk)
{
	struct extent	piece[3], *map;
	ULONGLONG	end = off + len, total;
	ULONG		low, high, n = 0;

	if (!len)
		return STATUS_SUCCESS;
	/* at most: a hole before, and a part split in three */
	if (!make_room(fcb, fcb->nr_map + 3))
		return STATUS_INSUFFICIENT_RESOURCES;
	map = fcb->map;
	total = fcb->nr_map ? end_of(&map[fcb->nr_map - 1]) : 0;
	if (off > total) {
		if (fcb->nr_map && map[fcb->nr_map - 1].disk == XC_HOLE) {
			map[fcb->nr_map - 1].len += off - total;
		} else {
			map[fcb->nr_map].off = total;
			map[fcb->nr_map].len = off - total;
			map[fcb->nr_map++].disk = XC_HOLE;
		}
		total = off;
	}

	low = off == total ? fcb->nr_map : find_index(fcb, off);
	if (low < fcb->nr_map && map[low].off < off) {
		piece[n] = map[low];
		piece[n++].len = off - map[low].off;
	} else if (low && follows(&map[low - 1], disk)) {
		piece[n++] = map[--low];		/* to be extended */
	}
	if (n && follows(&piece[n - 1], disk)) {
		piece[n - 1].len += len;
	} else {
		piece[n].off = off;
		piece[n].len = len;
		piece[n++].disk = disk;
	}

	high = end >= total ? fcb->nr_map : find_index(fcb, end);
	if (high < fcb->nr_map) {
		struct extent	rest = map[high];
		ULONGLONG	cut = end - rest.off;

		rest.off = end;
		rest.len -= cut;
		if (rest.disk >= 0)
			rest.disk += cut;
		if (follows(&piece[n - 1], rest.disk)) {
			piece[n - 1].len += rest.len;
			high++;
		} else if (cut) {
			piece[n++] = rest;
			high++;
		}
	}
	RtlMoveMemory(map + low + n, map + high, (fcb->nr_map - high) * sizeof(*map));
	RtlCopyMemory(map + low, piece, n * sizeof(*map));
	fcb->nr_map = low + n + (fcb->nr_map - high);
	return STATUS_SUCCESS;
}

NTSTATUS
map_load(struct fcb *fcb, struct xc_inode *ip, ULONGLONG off, ULONGLONG end)
{
	NTSTATUS	status;
	uint64_t	len;
	int64_t		disk;
	int		error;

	while (off < end) {
		len = end - off;
		error = xc_map(ip, off, &len, &disk);
		if (error)
			return core_status(error);
		status = map_set(fcb, off, len, disk);
		if (!NT_SUCCESS(status))
			return status;
		off += len;
	}
	return STATUS_SUCCESS;
}

void
map_cut(struct fcb *fcb, ULONGLONG off)
{
	ULONG	bits = fcb->vcb->info.block_size, i;
	struct extent *e;

	for (i = fcb->nr_map; i > 0; i--) {
		e = &fcb->map[i - 1];
		if (end_of(e) <= off)
			break;
		if (e->disk == DELAYED)
			InterlockedAdd64(&fcb->vcb->reserved,
				-(LONG64)((end_of(e) - max(e->off, off)) / bits));
		if (e->off < off) {
			e->len = off - e->off;
			break;
		}
		fcb->nr_map--;
	}
}
