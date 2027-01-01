// SPDX-License-Identifier: GPL-2.0
/*
 * two_volumes.exe image image seed
 *
 * Two volumes are mounted, and the disk of one of them disappears: its memory is freed at once, as
 * the driver does (driver/krt.c). The other one must not have lost anything by this. Freed memory is
 * kept and filled with 0xDD: reading it stops the program, and writing to it is seen at the end.
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "xfs_core.h"

#define ALIVE	0x6576696c61565341ULL
#define DEAD	0x6461656461565341ULL

struct block {
	struct block	*next, *prev;
	void		*owner;
	size_t		size;
	uint64_t	pad, magic;
};

extern void		*libxfs_owner;
void libxfs_bcache_purge(void);
static struct block	blocks = { &blocks, &blocks }, *dead;

void *__real_malloc(size_t size);
void __real_free(void *p);

void *__wrap_malloc(size_t size)
{
	struct block	*b = __real_malloc(sizeof(*b) + size);

	if (!b)
		return NULL;
	*b = (struct block){ blocks.next, &blocks, libxfs_owner, size, 0, ALIVE };
	b->next->prev = blocks.next = b;
	return b + 1;
}

static void stop(const char *what, int error)
{
	printf("ERREUR %s : %d\n", what, error);
	fflush(stdout);
	ExitProcess(1);
}

static void bury(struct block *b)
{
	b->next->prev = b->prev;
	b->prev->next = b->next;
	b->magic = DEAD;
	memset(b + 1, 0xDD, b->size);
	b->next = dead;
	dead = b;
}

void __wrap_free(void *p)
{
	struct block	*b = (struct block *)p - 1;

	if (!p)
		return;
	if (b->magic == DEAD)
		stop("memoire rendue deux fois", (int)b->size);
	if (b->magic != ALIVE)
		__real_free(p);		/* given by the C library */
	else
		bury(b);
}

void *__wrap_calloc(size_t n, size_t size)
{
	void	*p = __wrap_malloc(n * size);

	return p ? memset(p, 0, n * size) : NULL;
}

void *__wrap_realloc(void *old, size_t size)
{
	void	*p = __wrap_malloc(size);

	if (p && old) {
		memcpy(p, old, min(size, ((struct block *)old - 1)->size));
		__wrap_free(old);
	}
	return p;
}

static void free_owned(void *owner)
{
	struct block	*b, *next;

	for (b = blocks.next; b != &blocks; b = next) {
		next = b->next;
		if (b->owner == owner)
			bury(b);
	}
}

static LONG WINAPI on_crash(EXCEPTION_POINTERS *e)
{
	if ((ULONG_PTR)e->ExceptionRecord->ExceptionInformation[1] < 65536)
		stop("adresse nulle", (int)e->ExceptionRecord->ExceptionCode);
	printf("code en %llx, ", (unsigned long long)((char *)e->ExceptionRecord->ExceptionAddress -
		(char *)GetModuleHandleA(NULL)));
	stop("memoire rendue lue", (int)e->ExceptionRecord->ExceptionCode);
	return 0;
}

struct volume {
	HANDLE		image;
	BOOL		gone;
	struct xc_vol	*vol;
	uint64_t	root;
};

static OVERLAPPED at(uint64_t off)
{
	return (OVERLAPPED){ .Offset = (DWORD)off, .OffsetHigh = off >> 32 };
}

static int rd(void *ctx, void *buf, uint32_t len, uint64_t off)
{
	struct volume	*v = ctx;
	OVERLAPPED	o = at(off);
	DWORD		n;

	return v->gone || !ReadFile(v->image, buf, len, &n, &o) || n != len;
}

static int wr(void *ctx, const void *buf, uint32_t len, uint64_t off)
{
	struct volume	*v = ctx;
	OVERLAPPED	o = at(off);
	DWORD		n;

	return v->gone || !WriteFile(v->image, buf, len, &n, &o) || n != len;
}

static int flush(void *ctx)
{
	return ((struct volume *)ctx)->gone;
}

static void mount(struct volume *v)
{
	struct xc_disk	disk = { rd, v, 0, wr, flush };
	LARGE_INTEGER	size;
	struct xc_info	info;
	int		replayed, error;

	GetFileSizeEx(v->image, &size);
	disk.size = size.QuadPart;
	v->gone = FALSE;
	error = xc_mount(&disk, &v->vol, &replayed);
	if (error)
		stop("montage", error);
	xc_get_info(v->vol, &info);
	v->root = info.root_ino;
}

/* Some files in a new directory: nothing is journaled yet. */
static void change(struct volume *v, const char *prefix, int turn, int count)
{
	struct xc_owner	owner = { 0, 0 };
	struct xc_inode	*root, *dir, *ip;
	char		name[64];
	int		i, error = xc_iget(v->vol, v->root, &root);

	snprintf(name, sizeof(name), "%s-%d", prefix, turn);
	if (!error)
		error = xc_create(root, name, (unsigned int)strlen(name), 0040755, &owner, &dir);
	for (i = 0; i < count && !error; i++) {
		snprintf(name, sizeof(name), "fichier-%d", i);
		error = xc_create(dir, name, (unsigned int)strlen(name), 0100644, &owner, &ip);
		if (!error)
			xc_iput(ip);
	}
	if (error)
		stop(name, error);
	xc_iput(dir);
	xc_iput(root);
}

static void commit(struct volume *v)
{
	int	error = xc_commit(v->vol);

	if (error)
		stop("journal", error);
}

int main(int argc, char **argv)
{
	struct volume	kept = { 0 }, lost = { 0 };
	struct block	*b;
	int		turn, error;
	size_t		i;

	if (argc != 4)
		return 2;
	srand(atoi(argv[3]));
	SetUnhandledExceptionFilter(on_crash);
	if (xc_init())
		stop("preparation", 0);
	xc_free_owned = free_owned;
	kept.image = CreateFileA(argv[1], GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
	lost.image = CreateFileA(argv[2], GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
	mount(&kept);
	for (turn = 0; turn < 8; turn++) {
		mount(&lost);
		change(&lost, "perdu", turn, 1 + rand() % 200);
		change(&kept, "garde", turn, 1 + rand() % 200);
		commit(rand() % 4 ? &lost : &kept);	/* writes what both have in the cache */
		change(&kept, "apres", turn, 1 + rand() % 50);
		if (rand() % 2)
			change(&lost, "encore", turn, 1 + rand() % 50);
		if (rand() % 2) {	/* its first block is no longer in the cache: nobody can read it again */
			commit(&lost);
			commit(&kept);
			libxfs_bcache_purge();
			if (rand() % 2)
				change(&lost, "ensuite", turn, 1);
		}
		lost.gone = TRUE;
		error = xc_umount(lost.vol);
		if (!error)
			stop("demontage sans disque", 0);
		if (rand() % 3)
			commit(&kept);
		change(&kept, "ensuite", turn, 1 + rand() % 50);
	}
	error = xc_umount(kept.vol);
	if (error)
		stop("demontage", error);
	for (b = dead; b; b = b->next)
		for (i = 0; i < b->size; i++)
			if (((uint8_t *)(b + 1))[i] != 0xDD)
				stop("memoire rendue ecrite", (int)b->size);
	error = 0;
	for (b = blocks.next; b != &blocks; b = b->next)
		error += b->owner != NULL;
	printf("%d tours, %d blocs oublies\n", turn, error);
	return 0;
}
