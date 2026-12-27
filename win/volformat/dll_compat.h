/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Inclus de force dans tout le code de xfsprogs lie a xfsfmt.dll. La DLL
 * tourne dans le processus de VolFormat : exit() le fermerait.
 */
#ifndef OPENXFS_DLL_COMPAT_H
#define OPENXFS_DLL_COMPAT_H

#include <stdint.h>
#include <stdlib.h>
#include <locale.h>
#include <io.h>
#include <unistd.h>

void		vol_exit(int code) __attribute__((noreturn));
int		vol_close(int fd);
int64_t		vol_lseek(int fd, int64_t off, int whence);
int		vol_write(int fd, const void *buf, unsigned int len);

#define exit(c)			vol_exit(c)
#define abort()			vol_exit(1)
#define close(fd)		vol_close(fd)
#undef lseek
#define lseek(fd, o, w)		vol_lseek((fd), (o), (w))
#define write(fd, b, n)		vol_write((fd), (b), (n))
/* les reglages regionaux sont ceux de VolFormat */
#define setlocale(c, l)		((void)0)

#endif
