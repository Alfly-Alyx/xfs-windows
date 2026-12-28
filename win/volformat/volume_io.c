// SPDX-License-Identifier: GPL-2.0
/*
 * Access of mkfs.xfs to the volume given by VolFormat. Replaces win_image.c in xfsfmt.dll:
 * the DLL can only open this volume, no other file.
 *
 * Order of the writes:
 *  1. mkfs checks all its parameters without writing anything;
 *  2. its first write erases the old signatures at both ends of the volume (and the rest of
 *  the volume without VOLFMT_QUICK);
 *  3. sector 0, which holds the superblock, stays in memory until all the rest is on the
 *  disk. An interrupted format thus never looks like an XFS volume.
 */
#include <errno.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include <sys/stat.h>
#include "volume_io.h"
#include "../include/win_file.h"

#define VOL_FD		0x584653	/* not a descriptor of the CRT */
#define CHUNK		(1024 * 1024)
#define SB_INPROGRESS	126		/* position of sb_inprogress */

int mkfs_main(int argc, char **argv);

static const VOLFMT_REQUEST *request;
static VOLUME	*volume;
static uint64_t	size;			/* multiple of the sector size */
static uint8_t	*bounce;		/* CHUNK bytes, aligned to a page */
static uint8_t	*sector0;
static BOOL	writing;
static uint64_t	position;		/* of lseek and write */
static uint64_t	written, expected;
static ULONG	percent_base, percent_shown;
static jmp_buf	leave;
static DWORD	result;
struct areas	areas;

static void __attribute__((noreturn)) stop(DWORD error)
{
	result = error;
	longjmp(leave, 1);
}

void vol_exit(int code)
{
	(void)code;	/* mkfs only leaves through exit() on an error */
	stop(ERROR_GEN_FAILURE);
}

static void check(DWORD error)
{
	if (error)
		stop(error);
}

/* 100 is reserved for the end, when everything is on the disk */
static void progress(uint64_t done, uint64_t total, ULONG from, ULONG to)
{
	ULONG p = done >= total ? to :
		  from + (ULONG)((double)done / total * (to - from));

	if (p > percent_shown)
		percent_shown = p;
	if (!request->Progress(request->Context, percent_shown))
		stop(ERROR_CANCELLED);
}

static void read_sectors(uint64_t off, void *buf, DWORD len)
{
	LARGE_INTEGER	pos = { .QuadPart = (LONGLONG)off };
	DWORD		got;

	if (!SetFilePointerEx(volume->Handle, pos, NULL, FILE_BEGIN) ||
	    !ReadFile(volume->Handle, buf, len, &got, NULL))
		stop(GetLastError());
	if (got != len)
		stop(ERROR_READ_FAULT);
	if (writing && !off)
		memcpy(buf, sector0, volume->SectorSize);
}

/* mkfs only erases with zeros in the areas; they already read as zeros */
static void put(uint64_t off, const uint8_t *buf, DWORD len)
{
	uint64_t	from, to, end = off + len;
	unsigned int	i;

	for (i = 0; i < areas.nr && off < end; i++) {
		from = areas.a[i].off;
		to = from + areas.a[i].len;
		if (to <= off || from >= end)
			continue;
		if (from > off) {
			check(VolumeWrite(volume, off, buf, (DWORD)(from - off)));
			buf += from - off;
			off = from;
		}
		for (; off < to && off < end; off++)
			if (*buf++)
				stop(ERROR_WRITE_PROTECT);
	}
	if (off < end)
		check(VolumeWrite(volume, off, buf, (DWORD)(end - off)));
}

static void write_sectors(uint64_t off, uint8_t *buf, DWORD len)
{
	if (!off) {
		memcpy(sector0, buf, volume->SectorSize);
		memset(buf, 0, volume->SectorSize);
	}
	put(off, buf, len);
}

static void zero(uint64_t from, uint64_t to, BOOL show)
{
	uint64_t off;
	DWORD	len;

	memset(bounce, 0, CHUNK);
	for (off = from; off < to; off += len) {
		len = to - off < CHUNK ? (DWORD)(to - off) : CHUNK;
		put(off, bounce, len);
		if (show)
			progress(off + len - from, to - from, 0, percent_base);
	}
}

static void begin_writing(void)
{
	/* last chance to cancel without losing anything */
	progress(0, 1, 0, 0);
	writing = TRUE;
	zero(0, CHUNK, FALSE);
	zero(size - CHUNK, size, FALSE);
	if (!(request->Flags & VOLFMT_QUICK)) {
		percent_base = 95;
		zero(CHUNK, size - CHUNK, TRUE);
	}
	check(VolumeFlush(volume));
}

ssize_t win_pread(int fd, void *buf, size_t len, int64_t off)
{
	uint32_t	mask = volume->SectorSize - 1;
	size_t		done = 0;

	if (fd != VOL_FD || off < 0) {
		errno = EBADF;
		return -1;
	}
	if ((uint64_t)off >= size)
		return 0;
	if (len > size - off)
		len = size - off;
	while (done < len) {
		uint64_t	pos = off + done, start = pos & ~(uint64_t)mask;
		uint32_t	skip = (uint32_t)(pos - start);
		size_t		n = len - done;

		if (n > CHUNK - skip)
			n = CHUNK - skip;
		read_sectors(start, bounce, (DWORD)((skip + n + mask) & ~(size_t)mask));
		memcpy((char *)buf + done, bounce + skip, n);
		done += n;
	}
	return (ssize_t)done;
}

ssize_t win_pwrite(int fd, const void *buf, size_t len, int64_t off)
{
	uint32_t	mask = volume->SectorSize - 1;
	size_t		done = 0;

	if (fd != VOL_FD || off < 0) {
		errno = EBADF;
		return -1;
	}
	/*
	 * mkfs follows the old superblock to erase its copies; if that volume was larger, it
	 * stops at the first error.
	 */
	if ((uint64_t)off > size || len > size - off) {
		errno = ENOSPC;
		return -1;
	}
	if (!writing)
		begin_writing();
	while (done < len) {
		uint64_t	pos = off + done, start = pos & ~(uint64_t)mask;
		uint32_t	skip = (uint32_t)(pos - start);
		size_t		n = len - done;
		DWORD		span;

		if (n > CHUNK - skip)
			n = CHUNK - skip;
		span = (DWORD)((skip + n + mask) & ~(size_t)mask);
		if (skip || span != n)
			read_sectors(start, bounce, span);
		memcpy(bounce + skip, (const char *)buf + done, n);
		write_sectors(start, bounce, span);
		done += n;
	}
	written += len;
	progress(written, expected, percent_base, 99);
	return (ssize_t)done;
}

int64_t vol_lseek(int fd, int64_t off, int whence)
{
	if (fd != VOL_FD || whence != SEEK_SET || off < 0) {
		errno = EINVAL;
		return -1;
	}
	position = (uint64_t)off;
	return off;
}

int vol_write(int fd, const void *buf, unsigned int len)
{
	ssize_t n = win_pwrite(fd, buf, len, (int64_t)position);

	if (n > 0)
		position += (uint64_t)n;
	return (int)n;
}

int win_open(const char *path, int flags, ...)
{
	(void)flags;
	if (strcmp(path, VOL_NAME)) {
		errno = EACCES;
		return -1;
	}
	return VOL_FD;
}

int vol_close(int fd)
{
	(void)fd;	/* VolFormat releases the volume */
	return 0;
}

/* Seen by mkfs as an ordinary file of the size of the volume. */
int win_fstat(int fd, struct _stat64 *st)
{
	if (fd != VOL_FD) {
		errno = EBADF;
		return -1;
	}
	memset(st, 0, sizeof(*st));
	st->st_mode = _S_IFREG | _S_IREAD | _S_IWRITE;
	st->st_nlink = 1;
	st->st_size = (int64_t)size;
	return 0;
}

int win_stat(const char *path, struct _stat64 *st)
{
	if (strcmp(path, VOL_NAME)) {
		errno = ENOENT;
		return -1;
	}
	return win_fstat(VOL_FD, st);
}

int win_fsync(int fd)
{
	(void)fd;
	if (writing)
		check(VolumeFlush(volume));
	return 0;
}

int win_ftruncate(int fd, int64_t len)
{
	(void)fd; (void)len;
	errno = EINVAL;		/* a volume does not change its size */
	return -1;
}

static void commit(void)
{
	if (!writing || memcmp(sector0, "XFSB", 4) || sector0[SB_INPROGRESS])
		stop(ERROR_INTERNAL_ERROR);
	check(VolumeFlush(volume));
	memcpy(bounce, sector0, volume->SectorSize);
	check(VolumeWrite(volume, 0, bounce, volume->SectorSize));
	check(VolumeFlush(volume));
}

DWORD vol_run_mkfs(const VOLFMT_REQUEST *req, VOLUME *vol, int argc,
		   char **argv, BOOL *wrote)
{
	request = req;
	volume = vol;
	size = vol->Size - vol->Size % vol->SectorSize;
	/* most of a quick format is the journal: 64 MB to 2 GB */
	expected = size / 2048;
	if (expected < 70u << 20)
		expected = 70u << 20;
	if (expected > 2100ull << 20)
		expected = 2100ull << 20;

	bounce = VirtualAlloc(NULL, CHUNK, MEM_COMMIT, PAGE_READWRITE);
	sector0 = calloc(1, vol->SectorSize);
	if (!bounce || !sector0) {
		result = ERROR_NOT_ENOUGH_MEMORY;
	} else if (!setjmp(leave)) {
		if (mkfs_main(argc, argv))
			stop(ERROR_GEN_FAILURE);
		commit();
		result = ERROR_SUCCESS;
	}
	free(sector0);
	if (bounce)
		VirtualFree(bounce, 0, MEM_RELEASE);
	*wrote = writing;
	return result;
}
