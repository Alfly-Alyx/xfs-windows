// SPDX-License-Identifier: GPL-2.0
/*
 * Describes the whole content of an image with core/, without writing anything. Same format
 * as tests/core_tree.py, which reads the volume mounted by Linux.
 */
#include <windows.h>
#include <bcrypt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "xfs_core.h"


struct entry {
	struct entry	*next;
	uint64_t	ino;
	char		name[XC_NAME_MAX + 1];
};

static HANDLE		image;
static int		bad;
static struct xc_vol	*vol;
static uint8_t		data[1 << 20];
static uint64_t		seen[1 << 20];		/* hash table of inodes */

static void fail(const char *what, const char *path, int error)
{
	printf("ERREUR %s %s: %d (classe %d)\n", what, path, error, xc_error(error));
	bad++;
}

static int read_image(void *ctx, void *buf, uint32_t len, uint64_t off)
{
	OVERLAPPED	at = { .Offset = (DWORD)off, .OffsetHigh = off >> 32 };
	DWORD		n;

	(void)ctx;
	return !ReadFile(image, buf, len, &n, &at) || n != len;
}

static int first_time(uint64_t ino)
{
	uint32_t h = (uint32_t)(ino * 0x9e3779b97f4a7c15ull >> 44);

	while (seen[h] && seen[h] != ino)
		h = (h + 1) & ((1 << 20) - 1);
	if (seen[h])
		return 0;
	seen[h] = ino;
	return 1;
}

static void hash_file(struct xc_inode *ip, const char *path, uint64_t size)
{
	BCRYPT_ALG_HANDLE	alg;
	BCRYPT_HASH_HANDLE	hash;
	UCHAR			digest[20];
	uint64_t		off = 0, len;
	int64_t			disk;
	int			error, i;

	BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA1_ALGORITHM, NULL, 0);
	BCryptCreateHash(alg, &hash, NULL, 0, NULL, 0, 0);
	while (off < size) {
		len = size - off;
		error = xc_map(ip, off, &len, &disk);
		if (error) {
			fail("map", path, error);
			break;
		}
		if (len > sizeof(data))
			len = sizeof(data);
		if (disk == XC_HOLE)
			memset(data, 0, len);
		else if (read_image(NULL, data, (uint32_t)len, disk))
			fail("lecture", path, 0);
		BCryptHashData(hash, data, (ULONG)len, 0);
		off += len;
	}
	BCryptFinishHash(hash, digest, sizeof(digest), 0);
	BCryptDestroyHash(hash);
	BCryptCloseAlgorithmProvider(alg, 0);
	for (i = 0; i < 20; i++)
		printf("%02x", digest[i]);
}

static int collect(void *ctx, const char *name, unsigned int len, uint64_t ino,
		   uint64_t pos)
{
	struct entry **tail = ctx, *e;
	static int n;

	(void)pos;
	/* stop often, to try resuming */
	if (++n % 7 == 0)
		return 0;
	e = calloc(1, sizeof(*e));
	memcpy(e->name, name, len);
	e->ino = ino;
	e->next = *tail;
	*tail = e;
	return 1;
}

static void walk(uint64_t ino, const char *path)
{
	struct xc_inode	*ip;
	struct xc_stat	st;
	struct entry	*list = NULL, *e;
	uint64_t	pos = 0, found;
	int		error, eof = 0;
	char		link[XC_LINK_MAX + 1];

	printf("N %s %llu\n", path, ino);
	error = xc_iget(vol, ino, &ip);
	if (error) {
		fail("iget", path, error);
		return;
	}
	xc_getattr(ip, &st);
	if (first_time(ino)) {
		printf("I %llu %o %u %u %u %llu %llu %lld.%09u %lld.%09u ",
		       ino, st.mode, st.nlink, st.uid, st.gid,
		       st.size, st.allocated / 512, st.mtime.sec, st.mtime.nsec,
		       st.ctime.sec, st.ctime.nsec);
		if ((st.mode & XC_IFMT) == XC_IFREG) {
			hash_file(ip, path, st.size);
		} else if ((st.mode & XC_IFMT) == XC_IFLNK) {
			error = xc_readlink(ip, link);
			if (error)
				fail("readlink", path, error);
			else
				fputs(link, stdout);
		}
		putchar('\n');
	}
	if ((st.mode & XC_IFMT) == XC_IFDIR) {
		while (!eof) {
			error = xc_readdir(ip, &pos, &eof, collect, &list);
			if (error) {
				fail("readdir", path, error);
				break;
			}
		}
		for (e = list; e; e = e->next) {
			char	*sub;

			error = xc_lookup(ip, e->name, strlen(e->name), &found);
			if (error || found != e->ino)
				fail("lookup", e->name, error);
			if (!strcmp(e->name, ".") || !strcmp(e->name, ".."))
				continue;
			sub = malloc(strlen(path) + strlen(e->name) + 2);
			sprintf(sub, "%s/%s", path, e->name);
			walk(e->ino, sub);
			free(sub);
		}
		if (xc_lookup(ip, "\1absent", 7, &found) != -ENOENT)
			fail("absent", path, 0);
		while (list) {
			e = list->next;
			free(list);
			list = e;
		}
	}
	xc_iput(ip);
}

int main(int argc, char **argv)
{
	struct xc_info	info;
	struct xc_disk	disk = { .read = read_image };
	LARGE_INTEGER	size;
	int		error, i, replayed;

	if (argc < 2)
		return 1;
	image = CreateFileA(argv[1], GENERIC_READ, FILE_SHARE_READ, NULL,
			    OPEN_EXISTING, 0, NULL);
	if (image == INVALID_HANDLE_VALUE || !GetFileSizeEx(image, &size))
		return 1;
	disk.size = size.QuadPart;
	/* mount twice: the unmount must give everything back */
	if (xc_init())
		return 1;
	for (i = 0; i < 2; i++) {
		error = xc_mount(&disk, &vol, &replayed);
		if (error) {
			printf("montage: classe %d\n", xc_error(error));
			xc_exit();
			return 10 + xc_error(error);
		}
		if (i) {
			if (replayed)
				fprintf(stderr, "journal rejoue en memoire\n");
			xc_get_info(vol, &info);
			printf("V %u %llu %s\n", info.block_size,
			       info.total_blocks, info.label);
			walk(info.root_ino, ".");
		}
		xc_umount(vol);
	}
	xc_exit();
	return bad != 0;
}
