// SPDX-License-Identifier: GPL-2.0
/*
 * Remplace win_image.c dans xfs_check.exe : xfs_repair y travaille sur un volume,
 * et rien d'autre. uxfs.dll ouvre, verifie et verrouille ce volume, puis transmet
 * sa poignee ; ce programme ne sait rien ouvrir lui-meme.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#include <io.h>
#include <fcntl.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include <sys/stat.h>
#include "volume_name.h"

#define CHUNK	(1U << 20)

static struct {
	int		fd;		/* 0 : pas encore ouvert */
	HANDLE		h;
	uint64_t	size;
	uint32_t	sector;
	int		read_only;
} volume;

static int parse(const char *path)
{
	unsigned long long	handle, size;
	unsigned int		sector, writable;

	if (volume.h)
		return 1;
	if (sscanf(path, VOLUME_NAME, &handle, &size, &sector, &writable) != 4 ||
	    sector < 512 || sector > 32768 || (sector & (sector - 1)) || size % sector)
		return 0;
	volume.h = (HANDLE)(uintptr_t)handle;
	volume.size = size;
	volume.sector = sector;
	volume.read_only = !writable;
	return 1;
}

int win_open(const char *path, int flags, ...)
{
	if (!parse(path) || (flags & O_CREAT)) {
		errno = EACCES;
		return -1;
	}
	if (volume.read_only && (flags & (O_WRONLY | O_RDWR))) {
		errno = EROFS;
		return -1;
	}
	if (!volume.fd)
		volume.fd = _open_osfhandle((intptr_t)volume.h, _O_BINARY | (volume.read_only ? _O_RDONLY : 0));
	/* xfs_repair ouvre parfois le meme volume deux fois */
	return volume.fd < 0 ? -1 : _dup(volume.fd);
}

static int fill_stat(struct _stat64 *st)
{
	memset(st, 0, sizeof(*st));
	st->st_mode = _S_IFREG | _S_IREAD | _S_IWRITE;
	st->st_nlink = 1;
	st->st_size = (int64_t)volume.size;
	return 0;
}

int win_stat(const char *path, struct _stat64 *st)
{
	if (!parse(path)) {
		errno = ENOENT;
		return -1;
	}
	return fill_stat(st);
}

int win_fstat(int fd, struct _stat64 *st)
{
	return volume.h ? fill_stat(st) : _fstat64(fd, st);
}

/* off, len et buf conviennent au disque */
static int transfer(void *buf, DWORD len, uint64_t off, int write)
{
	OVERLAPPED	ov = { .Offset = (DWORD)off, .OffsetHigh = (DWORD)(off >> 32) };
	DWORD		got = 0;

	if ((write ? WriteFile(volume.h, buf, len, &got, &ov) :
		     ReadFile(volume.h, buf, len, &got, &ov)) && got == len)
		return 0;
	errno = GetLastError() == ERROR_WRITE_PROTECT ? EROFS : EIO;
	return -1;
}

static ssize_t do_io(void *buf, size_t len, int64_t off, int write)
{
	uint32_t	mask = volume.sector - 1;
	uint8_t		*bounce = NULL;
	size_t		done = 0;
	uint64_t	pos, start;
	uint32_t	skip, n, span;
	int		error = 0;

	if (off < 0 || (write && volume.read_only)) {
		errno = EINVAL;
		return -1;
	}
	if ((uint64_t)off >= volume.size)
		return 0;
	if (len > volume.size - off)
		len = volume.size - off;
	for (; done < len && !error; done += n) {
		pos = off + done;
		start = pos & ~(uint64_t)mask;
		skip = (uint32_t)(pos - start);
		n = len - done > CHUNK - skip ? CHUNK - skip : (uint32_t)(len - done);
		span = (skip + n + mask) & ~mask;
		if (!skip && span == n && !((uintptr_t)((char *)buf + done) & 511)) {
			error = transfer((char *)buf + done, n, start, write);
			continue;
		}
		if (!bounce)
			bounce = VirtualAlloc(NULL, CHUNK, MEM_COMMIT, PAGE_READWRITE);
		if (!bounce) {
			errno = ENOMEM;
			return -1;
		}
		if (!write || skip || span != n)
			error = transfer(bounce, span, start, 0);
		if (error)
			break;
		if (write) {
			memcpy(bounce + skip, (char *)buf + done, n);
			error = transfer(bounce, span, start, 1);
		} else {
			memcpy((char *)buf + done, bounce + skip, n);
		}
	}
	if (bounce)
		VirtualFree(bounce, 0, MEM_RELEASE);
	return error ? -1 : (ssize_t)done;
}

ssize_t win_pread(int fd, void *buf, size_t len, int64_t off)
{
	(void)fd;
	return do_io(buf, len, off, 0);
}

ssize_t win_pwrite(int fd, const void *buf, size_t len, int64_t off)
{
	(void)fd;
	return do_io((void *)buf, len, off, 1);
}

int win_fsync(int fd)
{
	(void)fd;
	if (volume.read_only || FlushFileBuffers(volume.h))
		return 0;
	errno = EIO;
	return -1;
}

int win_ftruncate(int fd, int64_t len)
{
	(void)fd; (void)len;
	errno = EINVAL;		/* un volume ne change pas de taille */
	return -1;
}
