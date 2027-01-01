// SPDX-License-Identifier: GPL-2.0
/* The disk as libxfs sees it: read by the caller of the core, written in memory. */
#include <stdbool.h>
#include "disk.h"

#define MAX_DISKS	64
#define FD_BASE		100		/* never a real descriptor */

#define CHUNK_SHIFT	12
#define CHUNK_SIZE	(1U << CHUNK_SHIFT)
#define SECTOR		512U
#define BUCKETS		16384U
#define MAX_CHUNKS	(512U << (20 - CHUNK_SHIFT))	/* 512 MiB per volume */

struct chunk {
	struct chunk	*next;
	uint64_t	index;		/* position / CHUNK_SIZE */
	uint8_t		valid;		/* one bit per written sector */
	uint8_t		data[CHUNK_SIZE];
};

struct slot {
	struct xc_disk	disk;
	struct chunk	**table;	/* NULL as long as nothing is written */
	uint32_t	nr;
	bool		used, dead;
};

static struct slot	slots[MAX_DISKS];

static struct slot *
get_slot(
	int			fd)
{
	unsigned int		i = fd - FD_BASE;

	return i < MAX_DISKS && slots[i].used && !slots[i].dead ?
			&slots[i] : NULL;
}

static uint32_t
hash(
	uint64_t		index)
{
	return (index * 0x9e3779b97f4a7c15ULL) >> 50;	/* BUCKETS = 2^14 */
}

/* Except those before this index. */
static void
free_chunks(
	struct slot		*s,
	uint64_t		from)
{
	struct chunk		**p, *c;
	uint32_t		i;

	if (!s->table)
		return;
	for (i = 0; i < BUCKETS; i++) {
		for (p = &s->table[i]; (c = *p); ) {
			if (c->index < from) {
				p = &c->next;
				continue;
			}
			*p = c->next;
			free(c);
			s->nr--;
		}
	}
	if (s->nr)
		return;
	free(s->table);
	s->table = NULL;
}

int
xc_disk_open(
	const struct xc_disk	*disk)
{
	int			i;

	for (i = 0; i < MAX_DISKS; i++) {
		if (slots[i].used)
			continue;
		memset(&slots[i], 0, sizeof(slots[i]));
		slots[i].disk = *disk;
		slots[i].used = true;
		return FD_BASE + i;
	}
	return -ENOMEM;
}

void
xc_disk_close(
	int			fd)
{
	unsigned int		i = fd - FD_BASE;

	if (i < MAX_DISKS && slots[i].used) {	/* dead or not */
		free_chunks(&slots[i], 0);
		slots[i].used = false;
	}
}

void
xc_disk_resize(
	int			fd,
	uint64_t		size)
{
	struct slot		*s = get_slot(fd);

	if (s)
		s->disk.size = size;
}

void
xc_disk_kill(
	int			fd)
{
	struct slot		*s = get_slot(fd);

	if (s) {
		free_chunks(s, 0);
		s->dead = true;
	}
}

void
xc_disk_damaged(
	int			fd)
{
	struct slot		*s = get_slot(fd);

	if (s && s->disk.damaged)
		s->disk.damaged(s->disk.ctx);
}

static struct chunk *
find_chunk(
	struct slot		*s,
	uint64_t		index)
{
	struct chunk		*c;

	if (!s->table)
		return NULL;
	for (c = s->table[hash(index)]; c; c = c->next)
		if (c->index == index)
			return c;
	return NULL;
}

static struct chunk *
add_chunk(
	struct slot		*s,
	uint64_t		index)
{
	struct chunk		*c;

	if (s->nr >= MAX_CHUNKS)
		return NULL;
	if (!s->table) {
		s->table = calloc(BUCKETS, sizeof(*s->table));
		if (!s->table)
			return NULL;
	}
	c = malloc(sizeof(*c));
	if (!c)
		return NULL;
	c->index = index;
	c->valid = 0;
	c->next = s->table[hash(index)];
	s->table[hash(index)] = c;
	s->nr++;
	return c;
}

/* All of it was written, and is still in memory: the disk has nothing to add. */
static bool
in_memory(
	struct slot		*s,
	uint64_t		off,
	size_t			len)
{
	struct chunk		*c;
	uint32_t		in, part, want;

	for (; len; off += part, len -= part) {
		in = off & (CHUNK_SIZE - 1);
		part = CHUNK_SIZE - in < len ? CHUNK_SIZE - in : len;
		want = ((1U << part / SECTOR) - 1) << in / SECTOR;
		c = find_chunk(s, off >> CHUNK_SHIFT);
		if (!c || (c->valid & want) != want)
			return false;
	}
	return true;
}

ssize_t
win_pread(
	int			fd,
	void			*buf,
	size_t			len,
	int64_t			off)
{
	struct slot		*s = get_slot(fd);
	uint8_t			*to = buf;
	size_t			done;

	if (!s || off < 0 || ((off | len) & (SECTOR - 1)) ||
	    (uint64_t)off > s->disk.size || len > s->disk.size - off ||
	    len > INT32_MAX || (!in_memory(s, off, len) &&
				 s->disk.read(s->disk.ctx, buf, len, off))) {
		errno = EIO;
		return -1;
	}
	if (!s->table)
		return len;
	for (done = 0; done < len; done += SECTOR) {
		uint64_t	pos = off + done;
		uint32_t	in = pos & (CHUNK_SIZE - 1);
		struct chunk	*c = find_chunk(s, pos >> CHUNK_SHIFT);

		if (c && (c->valid & (1U << (in / SECTOR))))
			memcpy(to + done, c->data + in, SECTOR);
	}
	return len;
}

ssize_t
win_pwrite(
	int			fd,
	const void		*buf,
	size_t			len,
	int64_t			off)
{
	struct slot		*s = get_slot(fd);
	const uint8_t		*from = buf;
	size_t			done;

	if (!s || off < 0 || ((off | len) & (SECTOR - 1)) ||
	    (uint64_t)off > s->disk.size || len > s->disk.size - off ||
	    len > INT32_MAX) {
		errno = EIO;
		return -1;
	}
	for (done = 0; done < len; done += SECTOR) {
		uint64_t	pos = off + done;
		uint32_t	in = pos & (CHUNK_SIZE - 1);
		struct chunk	*c = find_chunk(s, pos >> CHUNK_SHIFT);

		if (!c)
			c = add_chunk(s, pos >> CHUNK_SHIFT);
		if (!c) {
			errno = ENOMEM;
			return -1;
		}
		memcpy(c->data + in, from + done, SECTOR);
		c->valid |= 1U << (in / SECTOR);
	}
	return len;
}

static int
by_index(
	const void		*a,
	const void		*b)
{
	const struct chunk	*x = *(struct chunk * const *)a;
	const struct chunk	*y = *(struct chunk * const *)b;

	return x->index < y->index ? -1 : x->index > y->index;
}

int
xc_disk_write(
	int			fd,
	const void		*buf,
	uint32_t		len,
	uint64_t		off)
{
	struct slot		*s = get_slot(fd);

	if (!s || !s->disk.write || off > s->disk.size ||
	    len > s->disk.size - off)
		return -EIO;
	return s->disk.write(s->disk.ctx, buf, len, off) ? -EIO : 0;
}

int
xc_disk_look(
	int			fd,
	void			*buf,
	uint32_t		len,
	uint64_t		off)
{
	struct slot		*s = get_slot(fd);

	return s && !s->disk.read(s->disk.ctx, buf, len, off) ? 0 : -EIO;
}

int
xc_disk_flush(
	int			fd)
{
	struct slot		*s = get_slot(fd);

	return s && !s->disk.flush(s->disk.ctx) ? 0 : -EIO;
}

#define SYNC_CHUNKS	(256U << (10 - 2))	/* 1 MiB per write */

/* Neighbouring sectors go together, in disk order. */
static int
sync_chunks(
	int			fd,
	uint64_t		from)
{
	struct slot		*s = get_slot(fd);
	struct chunk		**list, *c;
	uint8_t			*buf;
	uint64_t		start = 0, pos;
	uint32_t		used = 0, i, k, n = 0, room;
	int			error = 0;

	if (!s)
		return -EIO;
	if (!s->nr)
		return 0;
	list = malloc(s->nr * sizeof(*list));
	room = (s->nr < SYNC_CHUNKS ? s->nr : SYNC_CHUNKS) * CHUNK_SIZE;
	while (!(buf = malloc(room)) && room > CHUNK_SIZE)
		room = (room / CHUNK_SIZE + 1) / 2 * CHUNK_SIZE;
	if (!list || !buf) {
		free(list);
		free(buf);
		return -ENOMEM;
	}
	for (i = 0; i < BUCKETS; i++)
		for (c = s->table[i]; c; c = c->next)
			if (c->index >= from)
				list[n++] = c;
	qsort(list, n, sizeof(*list), by_index);
	for (i = 0; !error && i < n; i++) {
		for (k = 0; !error && k < CHUNK_SIZE / SECTOR; k++) {
			if (!(list[i]->valid & (1U << k)))
				continue;
			pos = (list[i]->index << CHUNK_SHIFT) + k * SECTOR;
			if (used && (pos != start + used ||
				     used == room)) {
				error = xc_disk_write(fd, buf, used, start);
				used = 0;
			}
			if (!used)
				start = pos;
			memcpy(buf + used, list[i]->data + k * SECTOR, SECTOR);
			used += SECTOR;
		}
	}
	if (!error && used)
		error = xc_disk_write(fd, buf, used, start);
	free(list);
	free(buf);
	if (!error)
		free_chunks(s, from);
	return error;
}

int
xc_disk_sync(
	int			fd)
{
	return sync_chunks(fd, 0);
}

int
xc_disk_sync_rest(
	int			fd)
{
	return sync_chunks(fd, XC_DISK_START >> CHUNK_SHIFT);
}

void
xc_disk_drop(
	int			fd,
	uint64_t		off,
	uint64_t		len)
{
	struct slot		*s = get_slot(fd);
	struct chunk		*c;
	uint32_t		i;
	int			k;

	if (!s || !s->table)
		return;
	if (len >> CHUNK_SHIFT < s->nr) {
		for (; len; off += SECTOR, len -= SECTOR) {
			c = find_chunk(s, off >> CHUNK_SHIFT);
			if (c)
				c->valid &= ~(1U << ((off & (CHUNK_SIZE - 1)) / SECTOR));
		}
		return;
	}
	for (i = 0; i < BUCKETS; i++)
		for (c = s->table[i]; c; c = c->next)
			for (k = 0; k < CHUNK_SIZE / SECTOR; k++)
				if ((c->index << CHUNK_SHIFT) + k * SECTOR - off < len)
					c->valid &= ~(1U << k);
}

/*
 * The rest of what libxfs asks from the system. The core never gives it a file name: nothing
 * is opened.
 */
int win_open(const char *path, int flags, ...) { errno = ENOENT; return -1; }
int win_stat(const char *path, struct _stat64 *st) { errno = ENOENT; return -1; }
int win_fstat(int fd, struct _stat64 *st) { errno = EBADF; return -1; }
int win_fsync(int fd) { return 0; }
int platform_check_ismounted(char *path, char *block, void *s, int verbose) { return 0; }
int platform_check_iswritable(char *path, char *block, void *s) { return 0; }
void platform_set_blocksize(int fd, char *path, dev_t dev, int bsz, bool fatal) { }
int platform_flush_device(int fd, dev_t device) { return 0; }
void platform_findsizes(char *path, int fd, long long *sz, int *bsz) { *sz = 0; *bsz = 512; }
int platform_direct_blockdev(void) { return 0; }
int platform_align_blockdev(void) { return 4096; }
