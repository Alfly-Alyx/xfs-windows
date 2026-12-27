// SPDX-License-Identifier: GPL-2.0
/*
 * Le peu de bibliotheque C dont le coeur a besoin, dans le noyau Windows.
 * Le coeur s'execute sous un verrou global : une seule variable errno suffit.
 */
#include <ntifs.h>
#include <stdarg.h>
#include <stdio.h>

#define TAG_CORE	'cSFX'

struct block {
	size_t	size;
	size_t	pad;		/* alignement sur 16 octets */
};

void *malloc(size_t size)
{
	struct block	*b;

	if (size > MAXULONG)
		return NULL;
	/* Non pagine : le coeur est appele pendant des lectures de pages. */
	b = ExAllocatePoolWithTag(NonPagedPoolNx, size + sizeof(*b), TAG_CORE);
	if (!b)
		return NULL;
	b->size = size;
	return b + 1;
}

void free(void *p)
{
	if (p)
		ExFreePoolWithTag((struct block *)p - 1, TAG_CORE);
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

/* Messages de libxfs : visibles avec un debogueur ou DebugView. */
static FILE *no_file(unsigned int i) { UNREFERENCED_PARAMETER(i); return NULL; }
FILE *(*__imp___acrt_iob_func)(unsigned int) = no_file;

int __mingw_vfprintf(FILE *f, const char *fmt, va_list ap)
{
	char	line[256];

	UNREFERENCED_PARAMETER(f);
	_vsnprintf(line, sizeof(line) - 1, fmt, ap);
	line[sizeof(line) - 1] = '\0';
	DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_WARNING_LEVEL, "openxfs: %s", line);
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

char *strerror(int e) { UNREFERENCED_PARAMETER(e); return "erreur"; }

/* Sonde de pile des grandes fonctions ; la pile du noyau est toujours presente. */
__asm__(".globl ___chkstk_ms\n___chkstk_ms:\n\tret\n");
