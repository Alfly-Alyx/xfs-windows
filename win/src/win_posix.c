// SPDX-License-Identifier: GPL-2.0
/*
 * Fonctions POSIX utilisees par xfsprogs, au-dessus de l'API Win32.
 *
 * SECURITE : cette version n'ouvre que des fichiers image ordinaires. Tout
 * disque, volume ou peripherique Windows est refuse, en lecture comme en
 * ecriture.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#include <bcrypt.h>
#include <io.h>
#include <fcntl.h>
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include <sys/stat.h>

extern char *progname;

static int is_sep(char c)
{
	return c == '\\' || c == '/';
}

/* \\.\..., \\?\..., \??\... : espaces de noms de peripheriques */
static int is_device_path(const char *p)
{
	if (is_sep(p[0]) && is_sep(p[1]) && (p[2] == '.' || p[2] == '?') &&
	    (is_sep(p[3]) || !p[3]))
		return 1;
	if (is_sep(p[0]) && p[1] == '?' && p[2] == '?')
		return 1;
	return 0;
}

static int refuse_device(const char *path)
{
	fprintf(stderr,
"%s: %s: les disques et volumes Windows sont refuses, seuls les fichiers image sont acceptes\n",
		progname, path);
	errno = EACCES;
	return -1;
}

static int is_plain_file(HANDLE h)
{
	BY_HANDLE_FILE_INFORMATION fi;

	return GetFileType(h) == FILE_TYPE_DISK &&
	       GetFileInformationByHandle(h, &fi) &&
	       !(fi.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY |
					FILE_ATTRIBUTE_DEVICE));
}

int win_open(const char *path, int flags, ...)
{
	int	want_trunc = flags & O_TRUNC;
	int	mode = 0, fd;
	HANDLE	h;
	DWORD	n;

	if (flags & O_CREAT) {
		va_list ap;

		va_start(ap, flags);
		mode = va_arg(ap, int);
		va_end(ap);
	}
	if (is_device_path(path))
		return refuse_device(path);

	/*
	 * O_TRUNC est differe : on verifie d'abord que c'est un fichier.
	 * O_EXCL sans O_CREAT n'a de sens que pour un peripherique Linux.
	 */
	flags &= ~O_TRUNC;
	if (!(flags & O_CREAT))
		flags &= ~O_EXCL;
	fd = _open(path, flags | _O_BINARY | _O_NOINHERIT,
		   mode ? (_S_IREAD | _S_IWRITE) : 0);
	if (fd < 0)
		return -1;
	h = (HANDLE)_get_osfhandle(fd);
	if (!is_plain_file(h)) {
		_close(fd);
		return refuse_device(path);
	}
	if (want_trunc && _chsize_s(fd, 0)) {
		int e = errno;

		_close(fd);
		errno = e;
		return -1;
	}
	/* Une image de grande taille ne doit pas occuper sa taille reelle. */
	if (flags & O_CREAT)
		DeviceIoControl(h, FSCTL_SET_SPARSE, NULL, 0, NULL, 0, &n, NULL);
	return fd;
}

int win_stat(const char *path, struct _stat64 *st)
{
	int ret;

	if (is_device_path(path))
		return refuse_device(path);
	ret = _stat64(path, st);
	/* MinGW y met le numero du lecteur ; POSIX veut 0 pour un fichier. */
	if (!ret)
		st->st_rdev = 0;
	return ret;
}

int win_fstat(int fd, struct _stat64 *st)
{
	int ret = _fstat64(fd, st);

	if (!ret)
		st->st_rdev = 0;
	return ret;
}

static int map_error(DWORD e)
{
	switch (e) {
	case ERROR_ACCESS_DENIED:
	case ERROR_LOCK_VIOLATION:
	case ERROR_SHARING_VIOLATION:
		return EACCES;
	case ERROR_WRITE_PROTECT:
		return EROFS;
	case ERROR_DISK_FULL:
	case ERROR_HANDLE_DISK_FULL:
		return ENOSPC;
	case ERROR_INVALID_PARAMETER:
		return EINVAL;
	default:
		return EIO;
	}
}

static ssize_t do_io(int fd, void *buf, size_t len, int64_t off, int write)
{
	HANDLE	h = (HANDLE)_get_osfhandle(fd);
	size_t	done = 0;

	if (h == INVALID_HANDLE_VALUE) {
		errno = EBADF;
		return -1;
	}
	while (done < len) {
		uint64_t	pos = (uint64_t)off + done;
		OVERLAPPED	ov = { 0 };
		DWORD		want = len - done > (1u << 30) ? (1u << 30) : (DWORD)(len - done);
		DWORD		got = 0;
		BOOL		ok;

		ov.Offset = (DWORD)pos;
		ov.OffsetHigh = (DWORD)(pos >> 32);
		ok = write ? WriteFile(h, (char *)buf + done, want, &got, &ov)
			   : ReadFile(h, (char *)buf + done, want, &got, &ov);
		if (!ok) {
			DWORD e = GetLastError();

			if (!write && e == ERROR_HANDLE_EOF)
				break;
			if (done)
				break;
			errno = map_error(e);
			return -1;
		}
		if (!got)
			break;
		done += got;
	}
	return (ssize_t)done;
}

ssize_t win_pread(int fd, void *buf, size_t len, int64_t off)
{
	return do_io(fd, buf, len, off, 0);
}

ssize_t win_pwrite(int fd, const void *buf, size_t len, int64_t off)
{
	return do_io(fd, (void *)buf, len, off, 1);
}

/* FlushFileBuffers vide le cache Windows et demande au disque de vider le sien. */
int win_fsync(int fd)
{
	HANDLE h = (HANDLE)_get_osfhandle(fd);

	if (FlushFileBuffers(h))
		return 0;
	if (GetLastError() == ERROR_ACCESS_DENIED)	/* ouvert en lecture seule */
		return 0;
	errno = map_error(GetLastError());
	return -1;
}

int win_ftruncate(int fd, int64_t len)
{
	return _chsize_s(fd, len) ? -1 : 0;
}

void win_random(void *buf, size_t len)
{
	if (BCryptGenRandom(NULL, buf, (ULONG)len, BCRYPT_USE_SYSTEM_PREFERRED_RNG)) {
		fprintf(stderr, "%s: generateur aleatoire indisponible\n", progname);
		exit(1);
	}
}

void uuid_generate(unsigned char u[16])
{
	win_random(u, 16);
	u[6] = (u[6] & 0x0f) | 0x40;
	u[8] = (u[8] & 0x3f) | 0x80;
}

void uuid_unparse(const unsigned char u[16], char *out)
{
	int i;

	for (i = 0; i < 16; i++) {
		if (i == 4 || i == 6 || i == 8 || i == 10)
			*out++ = '-';
		sprintf(out, "%02x", u[i]);
		out += 2;
	}
}

int uuid_parse(const char *s, unsigned char u[16])
{
	int i;

	if (strlen(s) != 36)
		return -1;
	for (i = 0; i < 16; i++) {
		unsigned v;

		if (i == 4 || i == 6 || i == 8 || i == 10)
			if (*s++ != '-')
				return -1;
		if (strspn(s, "0123456789abcdefABCDEF") < 2 || sscanf(s, "%2x", &v) != 1)
			return -1;
		u[i] = (unsigned char)v;
		s += 2;
	}
	return 0;
}

int getsubopt(char **optionp, char *const *tokens, char **valuep)
{
	char	*opt = *optionp, *end, *val;
	size_t	len;
	int	i;

	*valuep = NULL;
	if (!*opt)
		return -1;
	end = strchr(opt, ',');
	if (end)
		*end++ = '\0';
	else
		end = opt + strlen(opt);
	val = strchr(opt, '=');
	len = val ? (size_t)(val - opt) : strlen(opt);
	*optionp = end;
	for (i = 0; tokens[i]; i++) {
		if (strlen(tokens[i]) == len && !strncmp(opt, tokens[i], len)) {
			*valuep = val ? val + 1 : NULL;
			return i;
		}
	}
	*valuep = opt;		/* comme glibc : l'option inconnue entiere */
	return -1;
}
