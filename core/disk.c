// SPDX-License-Identifier: GPL-2.0
/* Disque vu par libxfs : lecture par l'appelant du coeur, ecriture en memoire. */
#include <stdbool.h>
#include "disk.h"

#define MAX_DISKS	64
#define FD_BASE		100		/* jamais un vrai descripteur */

#define CHUNK_SHIFT	12
#define CHUNK_SIZE	(1U << CHUNK_SHIFT)
#define SECTOR		512U
#define BUCKETS		16384U
#define MAX_CHUNKS	(512U << (20 - CHUNK_SHIFT))	/* 512 Mio par volume */

struct chunk {
	struct chunk	*next;
	uint64_t	index;		/* position / CHUNK_SIZE */
	uint8_t		valid;		/* un bit par secteur ecrit */
	uint8_t		data[CHUNK_SIZE];
};

struct slot {
	struct xc_disk	disk;
	struct chunk	**table;	/* NULL tant que rien n'est ecrit */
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

static void
free_chunks(
	struct slot		*s)
{
	struct chunk		*c;
	uint32_t		i;

	if (!s->table)
		return;
	for (i = 0; i < BUCKETS; i++) {
		while ((c = s->table[i])) {
			s->table[i] = c->next;
			free(c);
		}
	}
	free(s->table);
	s->table = NULL;
	s->nr = 0;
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
	struct slot		*s = get_slot(fd);

	if (s) {
		free_chunks(s);
		s->used = false;
	}
}

void
xc_disk_kill(
	int			fd)
{
	struct slot		*s = get_slot(fd);

	if (s) {
		free_chunks(s);
		s->dead = true;
	}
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
	    len > INT32_MAX || s->disk.read(s->disk.ctx, buf, len, off)) {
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

/*
 * Le reste de ce que libxfs demande au systeme. Le coeur ne lui donne jamais
 * de nom de fichier : rien n'est ouvert.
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
