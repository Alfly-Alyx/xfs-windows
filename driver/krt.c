// SPDX-License-Identifier: GPL-2.0
/*
 * The little C library the core needs, in the Windows kernel. The core runs under a global
 * lock: a single errno variable is enough.
 */
#include <ntifs.h>
#include <stdarg.h>
#include <stdio.h>

NTKERNELAPI VOID NTAPI KeQuerySystemTimePrecise(PLARGE_INTEGER time);

#define TAG_CORE	'cSFX'

struct block {			/* aligned to 16 bytes */
	size_t		size;
	void		*owner;		/* volume, or NULL */
	struct block	*next, *prev;
};

extern void	*libxfs_owner;
static struct block	*blocks;	/* those that have an owner; global.core protects them */

void *malloc(size_t size)
{
	struct block	*b;

	if (size > MAXULONG)
		return NULL;
	/* Nonpaged: the core is called during paging reads. */
	b = ExAllocatePoolWithTag(NonPagedPoolNx, size + sizeof(*b), TAG_CORE);
	if (!b)
		return NULL;
	b->size = size;
	b->owner = libxfs_owner;
	if (b->owner) {
		b->prev = NULL;
		b->next = blocks;
		if (blocks)
			blocks->prev = b;
		blocks = b;
	}
	return b + 1;
}

static void free_block(struct block *b)
{
	if (b->owner) {
		if (b->prev)
			b->prev->next = b->next;
		else
			blocks = b->next;
		if (b->next)
			b->next->prev = b->prev;
	}
	ExFreePoolWithTag(b, TAG_CORE);
}

void free(void *p)
{
	if (p)
		free_block((struct block *)p - 1);
}

/* All that is left of an abandoned volume. */
void krt_free_owned(void *owner)
{
	struct block	*b, *next;

	for (b = blocks; b; b = next) {
		next = b->next;
		if (b->owner == owner)
			free_block(b);
	}
}

void *calloc(size_t n, size_t size)
{
	void	*p;

	if (size && n > MAXULONG / size)
		return NULL;
	p = malloc(n * size);
	if (p)
		RtlZeroMemory(p, n * size);
	return p;
}

void *realloc(void *old, size_t size)
{
	void	*p = malloc(size);
	size_t	was;

	if (p && old) {
		was = ((struct block *)old - 1)->size;
		RtlCopyMemory(p, old, was < size ? was : size);
		free(old);
	}
	return p;
}

static int	last_errno;
static int *errno_location(void) { return &last_errno; }
int *(*__imp__errno)(void) = errno_location;

/* Messages of libxfs: visible with a debugger or DebugView. */
static FILE *no_file(unsigned int i) { UNREFERENCED_PARAMETER(i); return NULL; }
FILE *(*__imp___acrt_iob_func)(unsigned int) = no_file;

int __mingw_vfprintf(FILE *f, const char *fmt, va_list ap)
{
	char	line[256];

	UNREFERENCED_PARAMETER(f);
	_vsnprintf(line, sizeof(line) - 1, fmt, ap);
	line[sizeof(line) - 1] = '\0';
	DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_WARNING_LEVEL,
		   strlen(line) && line[strlen(line) - 1] == '\n' ? "xfsfsd: %s" :
		   "xfsfsd: %s\n", line);
	return 0;
}

int __mingw_vsnprintf(char *buf, size_t size, const char *fmt, va_list ap)
{
	int	n;

	if (!size)
		return 0;
	n = _vsnprintf(buf, size - 1, fmt, ap);
	buf[size - 1] = '\0';
	return n;
}

int fputc(int c, FILE *f) { UNREFERENCED_PARAMETER(f); return c; }

/*
 * Referenced by libxfs functions that the core does not call (command line tools, empty
 * journal): the linker asks for them all the same.
 */
int	__mingw_initcharmax;
size_t fwrite(const void *p, size_t size, size_t n, FILE *f)
{
	UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(size); UNREFERENCED_PARAMETER(f);
	return n;
}
int fputs(const char *s, FILE *f) { UNREFERENCED_PARAMETER(s); UNREFERENCED_PARAMETER(f); return 0; }
void perror(const char *s) { UNREFERENCED_PARAMETER(s); }
int close(int fd) { UNREFERENCED_PARAMETER(fd); return 0; }
int write(int fd, const void *p, unsigned int n)
{
	UNREFERENCED_PARAMETER(fd); UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(n);
	return -1;
}
long long lseek64(int fd, long long off, int whence)
{
	UNREFERENCED_PARAMETER(fd); UNREFERENCED_PARAMETER(off); UNREFERENCED_PARAMETER(whence);
	return -1;
}
static LONGLONG unix_time(LONGLONG *rest)	/* seconds; rest: 100 ns */
{
	LARGE_INTEGER	now;

	KeQuerySystemTimePrecise(&now);
	*rest = now.QuadPart % 10000000;
	return now.QuadPart / 10000000 - 11644473600LL;
}
static long long get_time(long long *t)
{
	LONGLONG	rest, now = unix_time(&rest);

	if (t)
		*t = now;
	return now;
}
long long (*__imp__time64)(long long *) = get_time;
static void *no_localtime(const long long *t) { UNREFERENCED_PARAMETER(t); return NULL; }
void *(*__imp__localtime64)(const long long *) = no_localtime;
char *asctime(const void *t) { UNREFERENCED_PARAMETER(t); return ""; }

int mingw_gettimeofday(void *tv, void *tz)
{
	LONG		*out = tv;		/* struct timeval of Windows */
	LONGLONG	rest;

	UNREFERENCED_PARAMETER(tz);
	out[0] = (LONG)unix_time(&rest);
	out[1] = (LONG)(rest / 10);
	return 0;
}

char *strerror(int e) { UNREFERENCED_PARAMETER(e); return "erreur"; }

/* Stack probe of large functions; the kernel stack is always present. */
__asm__(".globl ___chkstk_ms\n___chkstk_ms:\n\tret\n");
