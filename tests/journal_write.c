// SPDX-License-Identifier: GPL-2.0
/*
 * journal_write.exe image operations trace
 *
 * Runs the operations (tests/journal_cut.py) with core/ on an image, and records the exact
 * sequence of the writes and flushes requested from the disk. Without operations: mounts,
 * replays the journal on the image and unmounts.
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "xfs_core.h"

static HANDLE		image;
static FILE		*trace;
static struct xc_vol	*vol;
static struct xc_info	info;

static void put(char type, uint64_t off, const void *data, uint32_t len)
{
	if (!trace)
		return;
	fputc(type, trace);
	fwrite(&off, 8, 1, trace);
	fwrite(&len, 4, 1, trace);
	fwrite(data, 1, len, trace);
}

static int rd(void *ctx, void *buf, uint32_t len, uint64_t off)
{
	OVERLAPPED	at = { .Offset = (DWORD)off, .OffsetHigh = off >> 32 };
	DWORD		n;

	(void)ctx;
	return !ReadFile(image, buf, len, &n, &at) || n != len;
}

static int wr(void *ctx, const void *buf, uint32_t len, uint64_t off)
{
	OVERLAPPED	at = { .Offset = (DWORD)off, .OffsetHigh = off >> 32 };
	DWORD		n;

	(void)ctx;
	if (((off | len) & (info.sector_size ? info.sector_size - 1 : 511)))
		return 1;
	put('W', off, buf, len);
	return !WriteFile(image, buf, len, &n, &at) || n != len;
}

static int flush(void *ctx)
{
	(void)ctx;
	put('F', 0, NULL, 0);
	return 0;
}

static void die(const char *what, int line, int error)
{
	printf("ERREUR ligne %d, %s : %d\n", line, what, error);
	fflush(stdout);
	ExitProcess(1);
}

/* Directory that contains path, and the last name. */
static struct xc_inode *parent(const char *path, const char **name, int line)
{
	struct xc_inode	*dir, *next;
	uint64_t	ino = info.root_ino;
	const char	*end;
	int		error = xc_iget(vol, ino, &dir);

	while (!error && (end = strchr(path, '/'))) {
		error = xc_lookup(dir, path, (unsigned int)(end - path), &ino);
		if (!error)
			error = xc_iget(vol, ino, &next);
		xc_iput(dir);
		dir = next;
		path = end + 1;
	}
	if (error)
		die(path, line, error);
	*name = path;
	return dir;
}

static struct xc_inode *get(const char *path, int line)
{
	const char	*name;
	struct xc_inode	*dir = parent(path, &name, line), *ip;
	uint64_t	ino;
	int		error = xc_lookup(dir, name, (unsigned int)strlen(name), &ino);

	if (!error)
		error = xc_iget(vol, ino, &ip);
	if (error)
		die(path, line, error);
	xc_iput(dir);
	return ip;
}

static uint8_t	data[1 << 20];

/* Content: byte o of the file is (seed + o / 509) & 255. */
static int write_range(struct xc_inode *ip, uint64_t off, uint64_t len, unsigned int seed)
{
	uint64_t	end = off + len, whole, n, i;
	int64_t		disk;
	int		error = xc_allocate(ip, off, len, 0);

	whole = (end + info.block_size - 1) & ~(uint64_t)(info.block_size - 1);
	while (!error && off < whole) {
		n = min(whole - off, sizeof(data));
		error = xc_map(ip, off, &n, &disk);
		if (error || disk == XC_HOLE)
			return error ? error : -1;
		for (i = 0; i < n; i++)
			data[i] = off + i < end ? (uint8_t)(seed + (off + i) / 509) : 0;
		if (wr(NULL, data, (uint32_t)n, disk))
			return -1;
		off += n;
	}
	return error;
}

extern void libxfs_bcache_purge(void);

static int resize(uint64_t bytes, uint64_t disk)
{
	struct xc_moved	moved;
	uint64_t	ino;
	unsigned int	files = 0;
	int		error;

	/* as when another volume is dismounted: nothing is left in the cache */
	error = xc_commit(vol);
	if (error)
		return error;
	libxfs_bcache_purge();
	if (bytes >= info.size)
		return xc_grow(vol, bytes, disk);
	error = xc_shrink_begin(vol, bytes, NULL, NULL);
	if (error)
		return error;
	while ((error = xc_shrink_find(vol, &ino)) > 0) {
		if (!ino)
			continue;
		files++;
		error = xc_shrink_move(vol, &moved);
		if (error)
			break;
	}
	if (!error)
		error = xc_shrink_commit(vol, disk);
	xc_shrink_end(vol);
	printf("%u deplacements\n", files);
	return error;
}

int main(int argc, char **argv)
{
	struct xc_disk		disk = { .read = rd, .write = wr, .flush = flush };
	struct xc_owner		owner = { 0, 0 };
	struct xc_inode		*dir, *to, *ip;
	LARGE_INTEGER		size;
	const char		*name, *name2;
	char			text[8300], op[20], a[4096], b[4096];
	unsigned long long	x, y;
	unsigned int		seed;
	int			replayed, error, line = 0, n;
	FILE			*ops = NULL;

	image = CreateFileA(argv[1], GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
	if (image == INVALID_HANDLE_VALUE || !GetFileSizeEx(image, &size))
		return 2;
	disk.size = size.QuadPart;
	if (argc > 3) {
		ops = fopen(argv[2], "r");
		trace = fopen(argv[3], "wb");
		if (!ops || !trace)
			return 2;
		setvbuf(trace, NULL, _IOFBF, 1 << 20);
	}
	error = xc_init();
	if (!error)
		error = xc_mount(&disk, &vol, &replayed);
	if (error)
		die("montage", 0, error);
	xc_get_info(vol, &info);
	if (!xc_writable(vol))
		die("volume en lecture seule", 0, 0);
	while (ops && fgets(text, sizeof(text), ops)) {
		line++;
		n = sscanf(text, "%19s %4095s %4095s", op, a, b);
		dir = to = ip = NULL;
		if (!strcmp(op, "commit")) {
			error = xc_commit(vol);
		} else if (!strcmp(op, "mkdir") || !strcmp(op, "create")) {
			dir = parent(a, &name, line);
			error = xc_create(dir, name, (unsigned int)strlen(name),
				*op == 'm' ? XC_IFDIR | 0755 : XC_IFREG | 0644, &owner, &ip);
		} else if (!strcmp(op, "rm")) {
			dir = parent(a, &name, line);
			error = xc_remove(dir, name, (unsigned int)strlen(name));
		} else if (!strcmp(op, "mv") && n == 3) {
			dir = parent(a, &name, line);
			to = parent(b, &name2, line);
			error = xc_rename(dir, name, (unsigned int)strlen(name),
					  to, name2, (unsigned int)strlen(name2));
		} else if (!strcmp(op, "link") && n == 3) {
			ip = get(a, line);
			to = parent(b, &name2, line);
			error = xc_link(ip, to, name2, (unsigned int)strlen(name2));
		} else if (!strcmp(op, "symlink") && n == 3) {
			to = parent(b, &name2, line);
			error = xc_symlink(to, name2, (unsigned int)strlen(name2), a, &owner, &ip);
			if (!error && (error = xc_readlink(ip, (char *)data)) == 0 && strcmp((char *)data, a))
				error = -1;		/* text of a deleted link */
		} else if (!strcmp(op, "chmod") && sscanf(text, "%*s %*s %o", &seed) == 1) {
			struct xc_stat	st = { .mode = seed, .mtime = { seed * 1000000LL, 7 } };

			ip = get(a, line);
			error = xc_setattr(ip, &st, XC_SET_MODE | XC_SET_MTIME);
		} else if (!strcmp(op, "xattr") && n == 3) {
			unsigned int	len = sizeof(data);

			ip = get(a, line);
			error = xc_setxattr(ip, "essai", b, (unsigned int)strlen(b));
			if (!error)
				error = xc_getxattr(ip, "essai", data, &len);
			if (!error && (len != strlen(b) || memcmp(data, b, len)))
				error = -1;
			if (!error)
				error = xc_refresh(ip);
		} else if (!strcmp(op, "write") &&
			   sscanf(text, "%*s %*s %llu %llu %u", &x, &y, &seed) == 3) {
			ip = get(a, line);
			error = write_range(ip, x, y, seed);
		} else if (!strcmp(op, "truncate") && sscanf(text, "%*s %*s %llu", &x) == 1) {
			ip = get(a, line);
			error = xc_truncate(ip, x);
		} else if (!strcmp(op, "resize") && sscanf(text, "%*s %llu", &x) == 1) {
			uint64_t	least = 0, before = info.total_blocks;

			xc_smallest(vol, &least);
			error = resize(x ? x : least, disk.size);
			xc_get_info(vol, &info);
			printf("ligne %d : taille %llu, minimum %llu, erreur %d, libre %llu\n", line,
			       x ? x : (unsigned long long)least, (unsigned long long)least, error,
			       (unsigned long long)info.free_blocks);
			if (before == info.total_blocks && (error == -28 || error == -22 || error == -16))
				error = 0;	/* refused: nothing changed */
		} else {
			die("operation inconnue", line, 0);
		}
		if (error)
			die(text, line, error);
		if (ip)
			xc_iput(ip);
		if (to)
			xc_iput(to);
		if (dir)
			xc_iput(dir);
		put(!strcmp(op, "commit") ? 'C' : 'O', line, NULL, 0);
	}
	error = xc_umount(vol);
	if (error)
		die("demontage", line, error);
	if (trace)
		fclose(trace);
	printf("%d operations%s\n", line, replayed ? ", journal rejoue" : "");
	return 0;
}
