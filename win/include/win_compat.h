/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Couche de compatibilite POSIX -> Windows pour xfsprogs.
 * Ce fichier est inclus de force (-include) avant chaque fichier C.
 *
 * Windows x64 est LLP64 : `long` fait 32 bits, un pointeur 64 bits.
 */
#ifndef OPENXFS_WIN_COMPAT_H
#define OPENXFS_WIN_COMPAT_H

#ifndef _WIN32
#error "ce fichier ne sert qu'a la cible Windows"
#endif

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <errno.h>
#include <io.h>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <time.h>
#include <pthread.h>
#include <sys/time.h>
#include <unistd.h>

/* Types Linux absents de MinGW */
typedef uint8_t		__u8;
typedef uint16_t	__u16;
typedef uint32_t	__u32;
typedef unsigned long long __u64;
typedef int8_t		__s8;
typedef int16_t		__s16;
typedef int32_t		__s32;
typedef long long	__s64;
typedef long long	__kernel_long_t;	/* comme Linux x86-64 */
typedef int64_t		loff_t;
typedef unsigned int	uint;
typedef unsigned int	uid_t;
typedef unsigned int	gid_t;
typedef unsigned int	nlink_t;

#ifndef __BYTE_ORDER
#define __LITTLE_ENDIAN	1234
#define __BIG_ENDIAN	4321
#define __BYTE_ORDER	__LITTLE_ENDIAN
#endif

/* E/S : implementations dans win/src/win_image.c et win_posix.c */
int	win_open(const char *path, int flags, ...);
int	win_stat(const char *path, struct _stat64 *st);
int	win_fstat(int fd, struct _stat64 *st);
ssize_t	win_pread(int fd, void *buf, size_t len, int64_t off);
ssize_t	win_pwrite(int fd, const void *buf, size_t len, int64_t off);
int	win_fsync(int fd);
int	win_ftruncate(int fd, int64_t len);
void	win_random(void *buf, size_t len);
static inline long win_random31(void) { uint32_t v; win_random(&v, 4); return v & 0x7fffffff; }
int	getsubopt(char **optionp, char *const *tokens, char **valuep);

#define __bitwise

struct rcu_head { void *next; void (*func)(struct rcu_head *); };

#define ffs(x)		__builtin_ffs(x)
#define bzero(p, n)	memset((p), 0, (n))
#define gettimeofday(tv, tz)	mingw_gettimeofday((tv), (tz))
#define localtime_r(t, tm)	(localtime_s((tm), (t)) ? NULL : (tm))
#define random()	win_random31()

/* Les bascules O_DIRECT de xfs_repair sont sans objet ici. */
#define F_GETFL		3
#define F_SETFL		4
static inline int fcntl(int fd, int cmd, long arg) { (void)fd; (void)cmd; (void)arg; return 0; }

#define _SC_PAGE_SIZE	30
static inline long sysconf(int n) { return n == _SC_PAGE_SIZE ? 4096 : -1; }

/* Les objets RCU ne sont liberes qu'au demontage, sans lecteur concurrent. */
#define rcu_read_lock()		do { } while (0)
#define rcu_read_unlock()	do { } while (0)
#define call_rcu(h, f)		(f)(h)

#ifndef ESTALE
#define ESTALE		1116
#endif

#ifndef NBBY
#define NBBY		8
#endif
#define MAXPATHLEN	4096
#define roundup(x, y)	((((x) + ((y) - 1)) / (y)) * (y))
#define howmany(x, y)	(((x) + ((y) - 1)) / (y))

/*
 * Ces valeurs sont ecrites sur le disque dans di_mode : elles doivent etre
 * celles de Linux. MinGW definit S_IFBLK a 0x3000, ce qui serait faux.
 */
#undef S_IFMT
#undef S_IFBLK
#undef S_ISBLK
#define S_IFMT		0170000
#define S_IFSOCK	0140000
#define S_IFLNK		0120000
#define S_IFBLK		0060000
#define S_ISBLK(m)	(((m) & S_IFMT) == S_IFBLK)
#define S_ISLNK(m)	(((m) & S_IFMT) == S_IFLNK)
#define S_ISSOCK(m)	(((m) & S_IFMT) == S_IFSOCK)
#define S_ISUID		0004000
#define S_ISGID		0002000
#define S_ISVTX		0001000
_Static_assert(S_IFREG == 0100000 && S_IFDIR == 0040000 &&
	       S_IFCHR == 0020000 && S_IFIFO == 0010000, "modes POSIX");

#ifndef EUCLEAN
#define EUCLEAN		1117
#endif
#ifndef ENODATA
#define ENODATA		1061
#endif
#ifndef EBADMSG
#define EBADMSG		1074
#endif
#ifndef EDQUOT
#define EDQUOT		1122
#endif

#define O_DIRECT	0
#define O_SYNC		0

#undef stat
#undef fstat
#define stat		_stat64
#define _stat64(p, s)	win_stat((p), (s))
#define fstat(f, s)	win_fstat((f), (s))
#define open		win_open
#define pread		win_pread
#define pwrite		win_pwrite
#define fsync		win_fsync
#undef ftruncate
#define ftruncate	win_ftruncate
#define ftruncate64	win_ftruncate
#define memalign(a, s)	malloc(s)	/* pas d'E/S directe : malloc suffit */
#define getpagesize()	4096

#endif
