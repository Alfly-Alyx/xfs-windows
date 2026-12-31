// SPDX-License-Identifier: GPL-2.0
/* The metadata of an LVM2 physical volume. The disk is not trusted: everything is checked. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lvm.h"

#define SECTOR		512
#define MAX_TEXT	(16U << 20)
#define MAX_DEPTH	16
#define MAX_AREAS	4
#define FIRST_CRC	0xf597a6cfU

static uint64_t
little(const uint8_t *p, int n)
{
	uint64_t	v = 0;

	while (n--)
		v = v << 8 | p[n];
	return v;
}

/* CRC-32 of zip files, but with another start, and not inverted at the end */
static uint32_t
checksum(const uint8_t *p, size_t len)
{
	uint32_t	crc = FIRST_CRC;
	int		i;

	while (len--) {
		crc ^= *p++;
		for (i = 0; i < 8; i++)
			crc = crc >> 1 ^ (crc & 1 ? 0xedb88320U : 0);
	}
	return crc;
}

/* Any place and length, through a function that only reads whole blocks. */
static int
read_any(lvm_read read, void *ctx, uint64_t size, void *to, uint32_t len, uint64_t off)
{
	uint8_t		*buf = malloc(65536), *p = to;
	uint32_t	skip, part, whole;
	int		error = !buf || off > size || len > size - off;

	for (; len && !error; len -= part, p += part, off += part) {
		skip = (uint32_t)(off & 4095);
		part = len < 65536 - skip ? len : 65536 - skip;
		whole = (skip + part + 4095) & ~4095U;
		error = off - skip + whole > size || read(ctx, buf, whole, off - skip);
		if (!error)
			memcpy(p, buf + skip, part);
	}
	free(buf);
	return error;
}

/* --- The text: "name = value" and "name { ... }", found in place, nothing is copied --- */

struct span {
	const char	*p, *end;		/* p NULL: missing */
};

static const char *
skip(const char *p, const char *end)
{
	while (p < end) {
		if (*p == '#')
			while (p < end && *p != '\n')
				p++;
		else if (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r' || *p == ',')
			p++;
		else
			break;
	}
	return p;
}

/* After the string that begins at p; NULL: it does not end. */
static const char *
skip_string(const char *p, const char *end)
{
	for (p++; p < end && *p != '"'; p++)
		if (*p == '\\')
			p++;
	return p < end ? p + 1 : NULL;
}

/* After the block "{...}" or the list "[...]" that begins at p. */
static const char *
skip_block(const char *p, const char *end)
{
	int	depth = 0;

	do {
		p = skip(p, end);
		if (p >= end)
			return NULL;
		if (*p == '{' || *p == '[') {
			if (++depth > MAX_DEPTH)
				return NULL;
		} else if (*p == '}' || *p == ']') {
			depth--;
		} else if (*p == '"') {
			p = skip_string(p, end);
			if (!p)
				return NULL;
			continue;
		}
		p++;
	} while (depth);
	return p;
}

static int
in_name(char c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
	       c == '_' || c == '-' || c == '.' || c == '+' || c == '/';
}

/*
 * The next member of a block, at *at. value: what is after "=", or inside "{" and "}" for a
 * block. 0: no more, or damaged.
 */
static int
next(const char **at, const char *end, struct span *name, struct span *value, int *block)
{
	const char	*p = skip(*at, end), *q;

	name->p = p;
	while (p < end && in_name(*p))
		p++;
	name->end = p;
	p = skip(p, end);
	if (name->p == name->end || p >= end)
		return 0;
	*block = *p == '{';
	if (*block) {
		q = skip_block(p, end);
		if (!q)
			return 0;
		value->p = p + 1;
		value->end = q - 1;
	} else {
		if (*p != '=')
			return 0;
		p = skip(p + 1, end);
		if (p >= end)
			return 0;
		if (*p == '"')
			q = skip_string(p, end);
		else if (*p == '[')
			q = skip_block(p, end);
		else
			for (q = p; q < end && in_name(*q); )
				q++;
		if (!q || q == p)
			return 0;
		value->p = p;
		value->end = q;
	}
	*at = q;
	return 1;
}

static int
is(struct span s, const char *text)
{
	size_t	len = strlen(text);

	return s.p && (size_t)(s.end - s.p) == len && !memcmp(s.p, text, len);
}

static struct span
member(struct span block, const char *name, int want_block)
{
	const char	*at = block.p;
	struct span	n, v, none = { NULL, NULL };
	int		b;

	while (at && next(&at, block.end, &n, &v, &b))
		if (b == want_block && is(n, name))
			return v;
	return none;
}

static int
number(struct span block, const char *name, uint64_t max, uint64_t *out)
{
	struct span	v = member(block, name, 0);

	*out = 0;
	if (!v.p)
		return 0;
	for (; v.p < v.end; v.p++) {
		if (*v.p < '0' || *v.p > '9' || *out > max / 10)
			return 0;
		*out = *out * 10 + (*v.p - '0');
	}
	return *out <= max;
}

/* The content of a string, without its quotes; names of LVM have no special characters. */
static struct span
text(struct span v)
{
	struct span	none = { NULL, NULL };

	if (!v.p || v.end - v.p < 2 || *v.p != '"')
		return none;
	v.p++;
	v.end--;
	return v;
}

/* Does this list of strings contain this one? */
static int
has(struct span list, const char *want)
{
	const char	*p = list.p ? list.p + 1 : NULL, *q;
	struct span	s;

	while (p) {
		p = skip(p, list.end);
		if (p >= list.end || *p != '"')
			return 0;
		q = skip_string(p, list.end);
		if (!q)
			return 0;
		s.p = p;
		s.end = q;
		if (is(text(s), want))
			return 1;
		p = q;
	}
	return 0;
}

/* The same name; a missing one is never the same. */
static int
same(struct span a, struct span b)
{
	return a.p && b.p && a.end - a.p == b.end - b.p && !memcmp(a.p, b.p, a.end - a.p);
}

static void
because(struct lvm_volume *v, struct span why)
{
	v->nr = 0;
	snprintf(v->why, sizeof(v->why), "%.*s", (int)(why.p ? why.end - why.p : 1), why.p ? why.p : "?");
}

static void
because_of(struct lvm_volume *v, const char *why)
{
	struct span	s = { why, why + strlen(why) };

	because(v, s);
}

/* --- The volumes --- */

struct group {
	struct span	name, all, ours;	/* ours: the name of this disk, "pv0" */
	uint64_t	extent;			/* bytes */
	uint64_t	first, count;		/* where the extents of this disk begin; how many */
	uint64_t	size;
};

/* stripes = ["pv0", 25]. 0: another disk, or part of another logical volume */
static int
read_stripe(const struct group *g, struct span list, uint64_t *extent)
{
	const char	*p, *q;
	struct span	s;

	if (!list.p || *list.p != '[')
		return 0;
	p = skip(list.p + 1, list.end);
	if (p >= list.end || *p != '"')
		return 0;
	q = skip_string(p, list.end);
	if (!q)
		return 0;
	s.p = p;
	s.end = q;
	s = text(s);
	if (!same(s, g->ours))
		return 0;
	p = skip(q, list.end);
	*extent = 0;
	for (q = p; q < list.end && *q >= '0' && *q <= '9'; q++) {
		if (*extent > UINT32_MAX)
			return 0;
		*extent = *extent * 10 + (*q - '0');
	}
	return q > p;
}

static void
read_parts(const struct group *g, struct span lv, struct lvm_volume *v)
{
	struct span	segment, type;
	struct lvm_part	*last;
	uint64_t	segments, start, count, stripes, at, done = 0, i;
	char		name[24];

	if (!number(lv, "segment_count", 1U << 20, &segments) || !segments) {
		because_of(v, "?");
		return;
	}
	for (i = 1; i <= segments; i++) {
		snprintf(name, sizeof(name), "segment%u", (unsigned int)i);
		segment = member(lv, name, 1);
		type = text(member(segment, "type", 0));
		if (!is(type, "striped") && !is(type, "linear")) {
			because(v, type);
			return;
		}
		if (!number(segment, "start_extent", UINT32_MAX, &start) || start != done ||
		    !number(segment, "extent_count", UINT32_MAX, &count) || !count ||
		    !number(segment, "stripe_count", UINT32_MAX, &stripes)) {
			because_of(v, "?");
			return;
		}
		if (stripes != 1) {
			because_of(v, "striped");
			return;
		}
		if (!read_stripe(g, member(segment, "stripes", 0), &at)) {
			because_of(v, "several disks");
			return;
		}
		if (at >= g->count || count > g->count - at) {
			because_of(v, "?");
			return;
		}
		done += count;
		last = v->nr ? &v->parts[v->nr - 1] : NULL;
		if (last && last->from + last->len == g->first + at * g->extent) {
			last->len += count * g->extent;
			continue;
		}
		if (v->nr == LVM_MAX_PARTS) {
			because_of(v, "too many parts");
			return;
		}
		v->parts[v->nr].from = g->first + at * g->extent;
		v->parts[v->nr++].len = count * g->extent;
	}
	v->size = done * g->extent;
}

/*
 * What a snapshot keeps is not a filesystem; and while a snapshot is being put back into its
 * origin, the origin does not hold the right content.
 */
static int
is_snapshot(struct span volumes, struct span name)
{
	const char	*at = volumes.p;
	struct span	n, lv, segment, merging;
	int		block;

	while (at && next(&at, volumes.end, &n, &lv, &block)) {
		if (!block)
			continue;
		segment = member(lv, "segment1", 1);
		merging = text(member(segment, "merging_store", 0));
		if (same(name, text(member(segment, "cow_store", 0))) || same(name, merging) ||
		    (merging.p && same(name, text(member(segment, "origin", 0)))))
			return 1;
	}
	return 0;
}

/* id: as in the label, without the dashes of the text */
static int
same_id(struct span s, const uint8_t *id)
{
	int	i = 0;

	for (; s.p && s.p < s.end; s.p++)
		if (*s.p != '-' && (i == 32 || (uint8_t)*s.p != id[i++]))
			return 0;
	return i == 32;
}

static enum lvm_result
read_text(const char *p, uint32_t len, const uint8_t *id, uint64_t size, struct lvm_volume *list, uint32_t *nr)
{
	struct span	all = { p, p + len }, n, v, disks, volumes;
	struct group	g;
	struct lvm_volume *lv;
	const char	*at = p;
	uint64_t	sectors;
	int		block;

	/* the group is the first block */
	memset(&g, 0, sizeof(g));
	while (!g.all.p && next(&at, all.end, &n, &v, &block))
		if (block) {
			g.name = n;
			g.all = v;
		}
	disks = member(g.all, "physical_volumes", 1);
	if (!g.all.p || !disks.p || !number(g.all, "extent_size", 1U << 30, &sectors) || !sectors)
		return LVM_DAMAGED;
	g.extent = sectors * SECTOR;
	for (at = disks.p; !g.ours.p && next(&at, disks.end, &n, &v, &block); )
		if (block && same_id(text(member(v, "id", 0)), id)) {
			g.ours = n;
			if (!number(v, "pe_start", UINT64_MAX / 2048, &sectors) ||
			    !number(v, "pe_count", UINT32_MAX, &g.count))
				return LVM_DAMAGED;
			g.first = sectors * SECTOR;
		}
	if (!g.ours.p || g.first > size || g.count > (size - g.first) / g.extent)
		return LVM_DAMAGED;
	volumes = member(g.all, "logical_volumes", 1);
	for (at = volumes.p; at && *nr < LVM_MAX_VOLUMES && next(&at, volumes.end, &n, &v, &block); ) {
		if (!block || !has(member(v, "status", 0), "VISIBLE"))
			continue;
		lv = &list[(*nr)++];
		memset(lv, 0, sizeof(*lv));
		snprintf(lv->name, sizeof(lv->name), "%.*s/%.*s", (int)(g.name.end - g.name.p), g.name.p,
			 (int)(n.end - n.p), n.p);
		if (is_snapshot(volumes, n))
			because_of(lv, "snapshot");
		else
			read_parts(&g, v, lv);
	}
	return LVM_OK;
}

static enum lvm_result
read_area(lvm_read read, void *ctx, uint64_t size, uint64_t area, uint64_t area_size, const uint8_t *id,
	  struct lvm_volume *list, uint32_t *nr)
{
	uint8_t		h[SECTOR];
	uint64_t	at, len;
	uint32_t	first;
	char		*p;
	enum lvm_result	result = LVM_READ_ERROR;

	if (read_any(read, ctx, size, h, sizeof(h), area))
		return LVM_READ_ERROR;
	if (checksum(h + 4, SECTOR - 4) != little(h, 4) || memcmp(h + 4, " LVM2 x[5A%r0N*>", 16) ||
	    little(h + 20, 4) != 1 || little(h + 24, 8) != area)
		return LVM_DAMAGED;
	area_size = little(h + 32, 8);
	at = little(h + 40, 8);
	len = little(h + 48, 8);
	/* no text here, or "ignored": another area has it */
	if (!at || !len || little(h + 60, 4) & 1)
		return LVM_NONE;
	if (area > size || area_size > size - area || area_size <= SECTOR || at < SECTOR || at >= area_size ||
	    len > area_size - SECTOR || len > MAX_TEXT)
		return LVM_DAMAGED;
	p = malloc(len);
	if (!p)
		return LVM_NO_MEMORY;
	/* the text can go on at the start of the area */
	first = (uint32_t)(len < area_size - at ? len : area_size - at);
	if (!read_any(read, ctx, size, p, first, area + at) &&
	    !read_any(read, ctx, size, p + first, (uint32_t)len - first, area + SECTOR))
		result = checksum((uint8_t *)p, len) == little(h + 56, 4) ?
			 read_text(p, (uint32_t)len, id, size, list, nr) : LVM_DAMAGED;
	free(p);
	return result;
}

enum lvm_result
lvm_find(lvm_read read, void *ctx, uint64_t size, struct lvm_volume *list, uint32_t *nr)
{
	uint8_t		start[4 * SECTOR], *l = NULL;
	uint32_t	i, at, skipped = 0;
	uint64_t	off;
	enum lvm_result	result = LVM_DAMAGED, one;

	*nr = 0;
	if (read_any(read, ctx, size, start, sizeof(start), 0))
		return LVM_READ_ERROR;
	for (i = 0; i < 4 && !l; i++) {
		l = start + i * SECTOR;
		if (memcmp(l, "LABELONE", 8) || memcmp(l + 24, "LVM2 001", 8) || little(l + 8, 8) != i)
			l = NULL;
	}
	if (!l)
		return LVM_NONE;
	at = (uint32_t)little(l + 20, 4);
	if (checksum(l + 20, SECTOR - 20) != little(l + 16, 4) || at < 32 || at > SECTOR - 40 - 16)
		return LVM_DAMAGED;
	/* two lists of places, each closed by zeros: the data, then the areas of metadata */
	for (i = at + 40; i + 16 <= SECTOR; i += 16) {
		off = little(l + i, 8);
		if (!off) {
			skipped++;
			if (skipped == 2)
				break;
		} else if (skipped) {
			*nr = 0;
			one = read_area(read, ctx, size, off, little(l + i + 8, 8), l + at, list, nr);
			if (one == LVM_OK || one == LVM_NO_MEMORY)
				return one;
			result = one;
		}
	}
	*nr = 0;
	return result == LVM_NONE ? LVM_DAMAGED : result;
}

int
lvm_read_volume(lvm_read read, void *ctx, uint64_t size, const struct lvm_volume *v,
		void *buf, uint32_t len, uint64_t off)
{
	uint8_t		*to = buf;
	uint32_t	i, now;

	for (i = 0; i < v->nr && len; i++) {
		if (off >= v->parts[i].len) {
			off -= v->parts[i].len;
			continue;
		}
		now = len < v->parts[i].len - off ? len : (uint32_t)(v->parts[i].len - off);
		if (read_any(read, ctx, size, to, now, v->parts[i].from + off))
			return -1;
		to += now;
		len -= now;
		off = 0;
	}
	return len ? -1 : 0;
}
