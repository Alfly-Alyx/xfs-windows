/* SPDX-License-Identifier: GPL-2.0 */
/* Requests shared by the tests. */
#ifndef TEST_H
#define TEST_H

#include "ntos.h"

extern BOOLEAN	names_kept;	/* no room to move, delete or convert a name: later lines find it where it was */

int	atoi(const char *);
int	sscanf(const char *, const char *, ...);

/* Opened as by the I/O manager. */
struct open {
	FILE_OBJECT	file;
	PVPB		vpb;
	ULONG_PTR	info;
	WCHAR		*reparse;	/* new full path */
};

NTSTATUS mount(void);
NTSTATUS open_at(struct open *o, struct open *from, const WCHAR *path, ULONG chars, ACCESS_MASK access, ULONG share, ULONG disposition, ULONG options, UCHAR sl);
void close(struct open *o);
NTSTATUS read_at(struct open *o, PVOID buf, ULONG len, LONGLONG off, BOOLEAN direct, ULONG *got);
NTSTATUS query(struct open *o, int class, PVOID buf, ULONG len, ULONG *got);
NTSTATUS list(struct open *o, int class, const WCHAR *pattern, UCHAR flags, PVOID buf, ULONG len, ULONG *got);
NTSTATUS fsctl(struct open *o, ULONG code, PVOID buf, ULONG len, ULONG *got);
NTSTATUS pnp(UCHAR minor);
void shut_down(void);
void unpool(PVOID p);
void check_clean(const char *when);

void write_test(const char *ops);		/* write.c */

#endif
