// SPDX-License-Identifier: GPL-2.0
/*
 * win_tree.exe X: [limite] : decrit un volume avec l'API de Windows, au meme
 * format que tests/fsd_tree.py. Les fichiers sont lus tour a tour par le cache,
 * sans cache et par une projection en memoire.
 */
#include <windows.h>
#include <winioctl.h>
#include <bcrypt.h>
#include <stdio.h>
#include <stdlib.h>
#include <io.h>

#define CHUNK	(1U << 20)

static BCRYPT_ALG_HANDLE	alg;
static BYTE			*buf;
static ULONG			files, errors;
static WCHAR			path[32768];

typedef struct {
	ULONG	tag;
	USHORT	length, reserved;
	USHORT	sub_off, sub_len, print_off, print_len;
	ULONG	flags;
	WCHAR	names[1];
} REPARSE;

static void put(const WCHAR *s, int n)
{
	static char	out[100000];
	int		k = WideCharToMultiByte(CP_UTF8, 0, s, n, out, sizeof(out), NULL, NULL);

	fwrite(out, 1, k, stdout);
}

static void failed(const char *what)
{
	DWORD	e = GetLastError();

	errors++;
	printf("ERREUR %s %lu ", what, e);
	put(path + 4, (int)wcslen(path + 4));
	putchar('\n');
}

static ULONGLONG ino_of(DWORD flags, BY_HANDLE_FILE_INFORMATION *i)
{
	HANDLE	h = CreateFileW(path, FILE_READ_ATTRIBUTES, 7, NULL, OPEN_EXISTING,
				FILE_FLAG_BACKUP_SEMANTICS | flags, NULL);
	BOOL	ok;

	if (h == INVALID_HANDLE_VALUE)
		return 0;
	ok = GetFileInformationByHandle(h, i);
	CloseHandle(h);
	return ok ? (ULONGLONG)i->nFileIndexHigh << 32 | i->nFileIndexLow : 0;
}

static void hash_file(ULONGLONG size)
{
	int			mode = files++ % 3, i;
	HANDLE			h, map = NULL;
	BCRYPT_HASH_HANDLE	hash;
	UCHAR			digest[20];
	ULONGLONG		off = 0;
	DWORD			got;
	void			*view;

	h = CreateFileW(path, GENERIC_READ, 7, NULL, OPEN_EXISTING,
			mode == 1 ? FILE_FLAG_NO_BUFFERING : 0, NULL);
	if (h == INVALID_HANDLE_VALUE) {
		failed("ouverture");
		return;
	}
	BCryptCreateHash(alg, &hash, NULL, 0, NULL, 0, 0);
	if (mode == 2 && size) {
		map = CreateFileMappingW(h, NULL, PAGE_READONLY, 0, 0, NULL);
		if (!map)
			failed("projection");
	}
	while (off < size) {
		got = (DWORD)min(size - off, CHUNK);
		if (map) {
			view = MapViewOfFile(map, FILE_MAP_READ, off >> 32, (DWORD)off, got);
			if (!view) {
				failed("vue");
				break;
			}
			BCryptHashData(hash, view, got, 0);
			UnmapViewOfFile(view);
		} else {
			if (!ReadFile(h, buf, CHUNK, &got, NULL) || !got) {
				failed("lecture");
				break;
			}
			BCryptHashData(hash, buf, got, 0);
		}
		off += got;
	}
	BCryptFinishHash(hash, digest, 20, 0);
	BCryptDestroyHash(hash);
	if (map)
		CloseHandle(map);
	CloseHandle(h);
	putchar(' ');
	for (i = 0; i < 20; i++)
		printf("%02x", digest[i]);
}

static void link_target(void)
{
	static ULONGLONG		space[17000 / 8];
	REPARSE				*r = (REPARSE *)space;
	BY_HANDLE_FILE_INFORMATION	i;
	DWORD				got;
	ULONGLONG			ino;
	HANDLE	h = CreateFileW(path, FILE_READ_ATTRIBUTES, 7, NULL, OPEN_EXISTING,
				FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);

	if (h == INVALID_HANDLE_VALUE ||
	    !DeviceIoControl(h, FSCTL_GET_REPARSE_POINT, NULL, 0, r, sizeof(space), &got, NULL)) {
		failed("lien");
	} else {
		putchar(' ');
		put(r->names + r->sub_off / 2, r->sub_len / 2);
	}
	if (h != INVALID_HANDLE_VALUE)
		CloseHandle(h);
	ino = ino_of(0, &i);
	if (ino)
		printf(" -> %llu", ino);
	else
		printf(" -> rien");
}

static void walk(size_t len)
{
	WIN32_FIND_DATAW		d;
	BY_HANDLE_FILE_INFORMATION	i;
	ULONGLONG			ino, size;
	HANDLE				find;
	size_t				n;
	BOOL				is_link;

	wcscpy(path + len, L"\\*");
	find = FindFirstFileExW(path, FindExInfoBasic, &d, FindExSearchNameMatch, NULL,
				files & 1 ? FIND_FIRST_EX_LARGE_FETCH : 0);
	if (find == INVALID_HANDLE_VALUE) {
		if (GetLastError() != ERROR_FILE_NOT_FOUND)
			failed("liste");
		return;
	}
	do {
		if (!wcscmp(d.cFileName, L".") || !wcscmp(d.cFileName, L".."))
			continue;
		n = len + 1 + wcslen(d.cFileName);
		wcscpy(path + len + 1, d.cFileName);
		is_link = !!(d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT);
		ino = ino_of(FILE_FLAG_OPEN_REPARSE_POINT, &i);
		if (!ino) {
			failed("attributs");
			continue;
		}
		size = (ULONGLONG)d.nFileSizeHigh << 32 | d.nFileSizeLow;
		printf(is_link ? "L " : d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY ? "D " : "F ");
		put(path + 6, (int)n - 6);
		printf(" %llu %lx %llu %llu %lu", ino, d.dwFileAttributes, size,
		       (ULONGLONG)d.ftLastWriteTime.dwHighDateTime << 32 | d.ftLastWriteTime.dwLowDateTime,
		       i.nNumberOfLinks);
		if (is_link)
			link_target();
		else if (!(d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
			hash_file(size);
		putchar('\n');
		if (!is_link && (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
			walk(n);
	} while (FindNextFileW(find, &d));
	if (GetLastError() != ERROR_NO_MORE_FILES)
		failed("suite de la liste");
	FindClose(find);
}

int wmain(int argc, WCHAR **argv)
{
	WCHAR	root[4] = L"X:\\", label[64], type[64];
	DWORD	spc, bps, free_c, total;

	if (argc < 2)
		return 2;
	root[0] = argv[1][0];
	setvbuf(stdout, NULL, _IOFBF, 1 << 16);
	_setmode(1, 0x8000);
	buf = VirtualAlloc(NULL, CHUNK, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
	BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA1_ALGORITHM, NULL, 0);
	if (!GetVolumeInformationW(root, label, 64, NULL, NULL, NULL, type, 64) ||
	    !GetDiskFreeSpaceW(root, &spc, &bps, &free_c, &total)) {
		printf("ERREUR volume %lu\n", GetLastError());
		return 1;
	}
	printf("V ");
	put(label, (int)wcslen(label));
	printf(" %lu %lu\n", total, spc * bps);
	wcscpy(path, L"\\\\?\\X:");
	path[4] = root[0];
	walk(6);
	return errors != 0;
}
