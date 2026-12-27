// SPDX-License-Identifier: GPL-2.0
/*
 * Acces de mkfs.xfs au volume fourni par VolFormat. Remplace win_image.c dans
 * xfsfmt.dll : la DLL ne peut ouvrir que ce volume, aucun autre fichier.
 *
 * Ordre des ecritures :
 *  1. mkfs verifie tous ses parametres sans rien ecrire ;
 *  2. sa premiere ecriture efface les anciennes signatures aux deux bouts du
 *     volume (et le reste du volume sans VOLFMT_QUICK) ;
 *  3. le secteur 0, qui contient le superbloc, reste en memoire jusqu'a ce que
 *     tout le reste soit sur le disque. Un formatage interrompu ne ressemble
 *     donc jamais a un volume XFS.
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

#define VOL_FD		0x584653	/* pas un descripteur du CRT */
#define CHUNK		(1024 * 1024)
#define SB_INPROGRESS	126		/* position de sb_inprogress */

int mkfs_main(int argc, char **argv);

static const VOLFMT_REQUEST *request;
static VOLUME	*volume;
static uint64_t	size;			/* multiple de la taille de secteur */
static uint8_t	*bounce;		/* CHUNK octets, aligne sur une page */
static uint8_t	*sector0;
static BOOL	writing;
static uint64_t	position;		/* de lseek et write */
static uint64_t	written, expected;
static ULONG	percent_base, percent_shown;
static jmp_buf	leave;
static DWORD	result;

static void __attribute__((noreturn)) stop(DWORD error)
{
	result = error;
	longjmp(leave, 1);
}

void vol_exit(int code)
{
	(void)code;	/* mkfs ne sort par exit() que sur une erreur */
	stop(ERROR_GEN_FAILURE);
}

static void check(DWORD error)
{
	if (error)
		stop(error);
}

/* 100 est reserve a la fin, quand tout est sur le disque */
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

static void write_sectors(uint64_t off, uint8_t *buf, DWORD len)
{
	if (!off) {
		memcpy(sector0, buf, volume->SectorSize);
		memset(buf, 0, volume->SectorSize);
	}
	check(VolumeWrite(volume, off, buf, len));
}

static void zero(uint64_t from, uint64_t to, BOOL show)
{
	uint64_t off;
	DWORD	len;

	memset(bounce, 0, CHUNK);
	for (off = from; off < to; off += len) {
		len = to - off < CHUNK ? (DWORD)(to - off) : CHUNK;
		check(VolumeWrite(volume, off, bounce, len));
		if (show)
			progress(off + len - from, to - from, 0, percent_base);
	}
}

static void begin_writing(void)
{
	/* derniere occasion d'annuler sans rien perdre */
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
	 * mkfs suit l'ancien superbloc pour effacer ses copies ; si ce volume
	 * etait plus grand, il s'arrete a la premiere erreur.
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
	(void)fd;	/* VolFormat libere le volume */
	return 0;
}

/* Vu par mkfs comme un fichier ordinaire de la taille du volume. */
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
	errno = EINVAL;		/* un volume ne change pas de taille */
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
	/* l'essentiel d'un formatage rapide est le journal : 64 Mo a 2 Go */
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
