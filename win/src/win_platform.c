// SPDX-License-Identifier: GPL-2.0
/* Windows equivalent of libfrog/linux.c of xfsprogs. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include "win_file.h"

extern char *progname;

int platform_check_ismounted(char *path, char *block, void *s, int verbose)
{
	(void)path; (void)block; (void)s; (void)verbose;
	return 0;	/* image file: never mounted by Windows */
}

int platform_check_iswritable(char *path, char *block, void *s)
{
	(void)path; (void)block; (void)s;
	return 0;
}

void platform_set_blocksize(int fd, char *path, dev_t device, int bsz, bool fatal)
{
	(void)fd; (void)path; (void)device; (void)bsz; (void)fatal;
}

int platform_flush_device(int fd, dev_t device)
{
	(void)device;
	return win_fsync(fd);
}

void platform_findsizes(char *path, int fd, long long *sz, int *bsz)
{
	struct _stat64 st;

	if (win_fstat(fd, &st) < 0) {
		fprintf(stderr, "%s: cannot stat the device file \"%s\": %s\n",
			progname, path, strerror(errno));
		exit(1);
	}
	*sz = st.st_size >> 9;
	*bsz = 512;
}

int platform_direct_blockdev(void)
{
	return 0;
}

int platform_align_blockdev(void)
{
	return 4096;
}

int platform_nproc(void)
{
	DWORD n = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);

	return n ? (int)n : 1;
}

unsigned long platform_physmem(void)		/* in kilobytes */
{
	MEMORYSTATUSEX ms = { .dwLength = sizeof(ms) };
	uint64_t kb;

	if (!GlobalMemoryStatusEx(&ms)) {
		fprintf(stderr, "%s: can't determine memory size\n", progname);
		exit(1);
	}
	kb = ms.ullTotalPhys >> 10;
	return kb > 0x3fffffff ? 0x3fffffff : (unsigned long)kb; /* long = 32 bits */
}

/* No /etc/projects on Windows. */
struct fs_project *getprnam(const char *name)
{
	(void)name;
	return NULL;
}
