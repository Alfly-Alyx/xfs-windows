// SPDX-License-Identifier: GPL-2.0
/*
 * xfsdefrag: TRIM or defragmentation of an XFS volume mounted by xfsfsd.sys.
 *
 * defrag.exe refuses any filesystem it does not know. This one follows the same rules as it
 * does for NTFS: a disk without seek time (SSD) gets TRIM, a hard disk is analysed, then
 * defragmented if it needs it; a part of 64 MiB or more does not count as a fragment.
 */
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>
#include <winioctl.h>
#include "../../driver/xfsfsd_ioctl.h"

#define BIG_FRAGMENT	(64LL << 20)
#define NEEDS_DEFRAG	10			/* percent */
#define MOVE_BYTES	(16LL << 20)		/* per request: Ctrl+C stays quick */

#ifndef FSCTL_MOVE_FILE
#error winioctl.h trop ancien
#endif

/* Exit codes, stable: other programs start this one. See the README. */
enum { NOT_XFS = 1, BAD_USAGE, NO_ACCESS, FAILED, STOPPED, BUSY };

static BOOL		french, verbose, scheduled;
static volatile LONG	stop;

#define T(en, fr)	(french ? L##fr : L##en)

static BOOL WINAPI on_break(DWORD type)
{
	(void)type;
	InterlockedExchange(&stop, 1);
	return TRUE;
}

static void explain(const WCHAR *what, DWORD error)
{
	WCHAR	text[300] = L"";

	FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, error, 0,
		       text, 300, NULL);
	fwprintf(stderr, L"%ls : %lu %ls\n", what, error, text);
}

/* --- Volume --- */

struct run {
	LONGLONG	start, len;		/* clusters */
};

struct volume {
	WCHAR		letter;
	HANDLE		h;
	LONGLONG	cluster;		/* bytes */
	struct run	*free;
	size_t		nr_free, max_free;
	BOOL		stale;			/* files moved since the map was read */
	/* analysis */
	ULONGLONG	files, fragmented, fragments;
	ULONGLONG	bytes, loose;		/* loose: in pieces of less than 64 MiB */
	ULONGLONG	moved, skipped;
};

static BOOL add_run(struct run **list, size_t *nr, size_t *max, LONGLONG start, LONGLONG len)
{
	struct run	*bigger;

	if (*nr == *max) {
		*max = *max ? *max * 2 : 256;
		bigger = realloc(*list, *max * sizeof(**list));
		if (!bigger)
			return FALSE;
		*list = bigger;
	}
	(*list)[(*nr)++] = (struct run){ start, len };
	return TRUE;
}

static BOOL read_free(struct volume *v)
{
	static union {
		VOLUME_BITMAP_BUFFER	b;
		BYTE			room[(1 << 20) + 16];
	}				map;
	STARTING_LCN_INPUT_BUFFER	in = { 0 };
	LONGLONG			i, n, lcn, from = -1;
	DWORD				got;
	BOOL				more;

	v->nr_free = 0;
	v->stale = FALSE;
	do {
		more = FALSE;
		if (!DeviceIoControl(v->h, FSCTL_GET_VOLUME_BITMAP, &in, sizeof(in), &map,
				     sizeof(map), &got, NULL)) {
			if (GetLastError() != ERROR_MORE_DATA)
				return FALSE;
			more = TRUE;
		}
		n = min(map.b.BitmapSize.QuadPart,
			(LONGLONG)(got - FIELD_OFFSET(VOLUME_BITMAP_BUFFER, Buffer)) * 8);
		for (i = 0; i < n; i++) {
			lcn = map.b.StartingLcn.QuadPart + i;
			if (!(map.b.Buffer[i / 8] >> (i & 7) & 1)) {
				if (from < 0)
					from = lcn;
			} else if (from >= 0) {
				if (!add_run(&v->free, &v->nr_free, &v->max_free, from, lcn - from))
					return FALSE;
				from = -1;
			}
		}
		in.StartingLcn.QuadPart = map.b.StartingLcn.QuadPart + n;
	} while (more && n);
	return from < 0 || add_run(&v->free, &v->nr_free, &v->max_free, from,
				   in.StartingLcn.QuadPart - from);
}

/* The smallest place where len fits, otherwise the largest one. */
static struct run *find_room(struct volume *v, LONGLONG len)
{
	struct run	*best = NULL, *biggest = NULL;
	size_t		i;

	for (i = 0; i < v->nr_free; i++) {
		struct run	*r = &v->free[i];

		if (r->len >= len && (!best || r->len < best->len))
			best = r;
		if (!biggest || r->len > biggest->len)
			biggest = r;
	}
	return best ? best : biggest;
}

/* --- Files --- */

struct extent {
	LONGLONG	vcn, len, lcn;
};

struct extents {
	struct extent	*e;
	size_t		nr, max;
};

static BOOL read_extents(HANDLE h, struct extents *x)
{
	static union {
		RETRIEVAL_POINTERS_BUFFER	p;
		BYTE				room[65536];
	}				out;
	STARTING_VCN_INPUT_BUFFER	in = { 0 };
	LONGLONG			vcn;
	DWORD				got, i;
	BOOL				more;

	x->nr = 0;
	do {
		more = FALSE;
		if (!DeviceIoControl(h, FSCTL_GET_RETRIEVAL_POINTERS, &in, sizeof(in), &out,
				     sizeof(out), &got, NULL)) {
			if (GetLastError() == ERROR_HANDLE_EOF)
				return TRUE;
			if (GetLastError() != ERROR_MORE_DATA)
				return FALSE;
			more = TRUE;
		}
		vcn = out.p.StartingVcn.QuadPart;
		for (i = 0; i < out.p.ExtentCount; i++) {
			struct extent	*e;

			if (x->nr == x->max) {
				size_t	max = x->max ? x->max * 2 : 64;

				e = realloc(x->e, max * sizeof(*e));
				if (!e)
					return FALSE;
				x->e = e;
				x->max = max;
			}
			e = &x->e[x->nr++];
			e->vcn = vcn;
			e->lcn = out.p.Extents[i].Lcn.QuadPart;
			vcn = out.p.Extents[i].NextVcn.QuadPart;
			e->len = vcn - e->vcn;
		}
		in.StartingVcn.QuadPart = vcn;
	} while (more);
	return TRUE;
}

/* A part of the file without holes, from *i to the end returned in *i; number of pieces. */
static size_t next_part(const struct extents *x, size_t *i, LONGLONG *vcn, LONGLONG *len)
{
	size_t	pieces = 0;

	while (*i < x->nr && x->e[*i].lcn < 0)
		++*i;
	*len = 0;
	if (*i < x->nr)
		*vcn = x->e[*i].vcn;
	for (; *i < x->nr && x->e[*i].lcn >= 0; ++*i, pieces++)
		*len += x->e[*i].len;
	return pieces;
}

static BOOL needs_moving(struct volume *v, const struct extents *x, size_t first, size_t last)
{
	/* two small neighbouring pieces, at least */
	for (; first + 1 < last; first++)
		if (x->e[first].len * v->cluster < BIG_FRAGMENT ||
		    x->e[first + 1].len * v->cluster < BIG_FRAGMENT)
			return TRUE;
	return FALSE;
}

static BOOL move(struct volume *v, HANDLE h, LONGLONG vcn, LONGLONG lcn, LONGLONG len)
{
	MOVE_FILE_DATA	m = { .FileHandle = h };
	DWORD		got;
	LONGLONG	part;

	for (; len && !stop; vcn += part, lcn += part, len -= part) {
		part = min(len, max(MOVE_BYTES / v->cluster, 1));
		m.StartingVcn.QuadPart = vcn;
		m.StartingLcn.QuadPart = lcn;
		m.ClusterCount = (DWORD)part;
		if (!DeviceIoControl(v->h, FSCTL_MOVE_FILE, &m, sizeof(m), NULL, 0, &got, NULL))
			return FALSE;
		v->moved += part * v->cluster;
		v->stale = TRUE;
	}
	return TRUE;
}

static void defragment(struct volume *v, HANDLE h, const struct extents *x, const WCHAR *path)
{
	LONGLONG	vcn = 0, len, part;
	size_t		i = 0, first, pieces;
	LONGLONG	enough;
	struct run	*room;
	int		tries;

	while (i < x->nr && !stop) {
		first = i;
		pieces = next_part(x, &i, &vcn, &len);
		if (pieces < 2 || !needs_moving(v, x, first, i))
			continue;
		/* without a place for all: at least four pieces in one, or a big one */
		enough = min(len * 4 / (LONGLONG)pieces, BIG_FRAGMENT / v->cluster);
		for (tries = 0; len && !stop; vcn += part, len -= part) {
			part = 0;
			room = find_room(v, len);
			if (!room || (room->len < len && room->len < enough)) {
				/* the files moved so far left room behind them */
				if (v->stale && read_free(v))
					continue;
				v->skipped++;
				return;
			}
			part = min(len, room->len);
			if (move(v, h, vcn, room->start, part)) {
				room->start += part;
				room->len -= part;
				continue;
			}
			/* XFS keeps a part of this group for itself: less, or another place */
			if (GetLastError() == ERROR_DISK_FULL) {
				room->len = part / 2;
				part = 0;
				continue;
			}
			/* the place was taken by another program: read the map again */
			if (GetLastError() == ERROR_NOT_SUPPORTED || tries++ == 3 || !read_free(v)) {
				if (verbose)
					explain(path, GetLastError());
				v->skipped++;
				return;
			}
			part = 0;
		}
	}
}

static void one_file(struct volume *v, const WCHAR *path, BOOL work)
{
	static struct extents	x;
	LONGLONG		vcn, len;
	size_t			i = 0, first, pieces;
	BOOL			bad = FALSE;
	HANDLE			h;

	h = CreateFileW(path, FILE_READ_ATTRIBUTES | SYNCHRONIZE,
			FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
			FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
	if (h == INVALID_HANDLE_VALUE)
		return;
	if (read_extents(h, &x)) {
		if (!work)
			v->files++;
		while (i < x.nr) {
			first = i;
			pieces = next_part(&x, &i, &vcn, &len);
			if (!work)
				v->bytes += len * v->cluster;
			if (pieces < 2 || !needs_moving(v, &x, first, i))
				continue;
			bad = TRUE;
			for (; !work && first < i; first++)
				if (x.e[first].lcn >= 0 && x.e[first].len * v->cluster < BIG_FRAGMENT) {
					v->loose += x.e[first].len * v->cluster;
					v->fragments++;
				}
		}
		if (bad && !work) {
			v->fragmented++;
			if (verbose)
				wprintf(L"  %ls (%lu)\n", path + 4, (unsigned long)x.nr);
		}
		if (bad && work)
			defragment(v, h, &x, path + 4);
	}
	CloseHandle(h);
}

/* path: \\?\ prefix, without a final \; there is room to add a name */
static void walk(struct volume *v, WCHAR *path, size_t len, BOOL work)
{
	WIN32_FIND_DATAW	*d = malloc(sizeof(*d));
	HANDLE			h = INVALID_HANDLE_VALUE;
	size_t			n;

	if (d && len < 32000) {
		wcscpy(path + len, L"\\*");
		h = FindFirstFileW(path, d);
	}
	if (h != INVALID_HANDLE_VALUE) {
		do {
			if (!wcscmp(d->cFileName, L".") || !wcscmp(d->cFileName, L".."))
				continue;
			n = wcslen(d->cFileName);
			path[len] = L'\\';
			wcscpy(path + len + 1, d->cFileName);
			/* never follow a link: its target will be seen at its real place */
			if (d->dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
				continue;
			if (d->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
				walk(v, path, len + 1 + n, work);
			else
				one_file(v, path, work);
		} while (!stop && FindNextFileW(h, d));
		FindClose(h);
	}
	free(d);
}

static void whole_volume(struct volume *v, BOOL work)
{
	WCHAR	*path = malloc(33000 * sizeof(WCHAR));

	if (!path)
		return;
	swprintf(path, 10, L"\\\\?\\%lc:", v->letter);
	walk(v, path, 6, work);
	free(path);
}

static unsigned percent(const struct volume *v)
{
	return v->bytes ? (unsigned)(v->loose * 100 / v->bytes) : 0;
}

static void analyse(struct volume *v)
{
	v->files = v->fragmented = v->fragments = v->bytes = v->loose = 0;
	whole_volume(v, FALSE);
	if (!stop)
		wprintf(T("%lc: %llu files, %llu fragmented (%llu fragments), fragmentation %u%%\n",
			  "%lc: %llu fichiers, %llu fragmentes (%llu fragments), fragmentation %u %%\n"),
			v->letter, v->files, v->fragmented, v->fragments, percent(v));
}

static int defrag_volume(struct volume *v)
{
	if (!read_free(v)) {
		explain(T("free space", "espace libre"), GetLastError());
		return FAILED;
	}
	whole_volume(v, TRUE);
	wprintf(T("%lc: %llu MiB moved, %llu files left as they were\n",
		  "%lc: %llu Mio deplaces, %llu fichiers laisses tels quels\n"),
		v->letter, v->moved >> 20, v->skipped);
	if (!stop)
		analyse(v);
	return 0;
}

static int trim_volume(struct volume *v)
{
	XFSWIN_TRIM	t = { .Length = ~0ULL };
	ULONGLONG	total = 0;
	DWORD		got;

	while (t.Length && !stop) {
		if (!DeviceIoControl(v->h, FSCTL_XFSWIN_TRIM, &t, sizeof(t), &t, sizeof(t), &got,
				     NULL)) {
			explain(L"TRIM", GetLastError());
			return FAILED;
		}
		total += t.Trimmed;
	}
	wprintf(T("%lc: %llu MiB of free space trimmed\n",
		  "%lc: TRIM envoye pour %llu Mio d'espace libre\n"), v->letter, total >> 20);
	return 0;
}

/* -1: the disk does not tell */
static int property(HANDLE h, STORAGE_PROPERTY_ID id)
{
	STORAGE_PROPERTY_QUERY	q = { id, PropertyStandardQuery };
	struct { DWORD version, size; BOOLEAN value; } out = { 0 };	/* both descriptors are the same */
	DWORD			got;

	if (!DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof(q), &out, sizeof(out), &got,
			     NULL) || got < 9)
		return -1;
	return out.value != 0;
}

/*
 * The Windows task runs every week, but only repeats the TRIM of an SSD once a month: the
 * one of deleted files was already sent when they were deleted.
 */
#define TRIM_DATES	L"SOFTWARE\\XFS for Windows\\Trim"
#define TRIM_PERIOD	(30 * 24 * 3600 * 10000000ULL)

static BOOL trimmed_lately(const WCHAR *serial)
{
	ULONGLONG	last, now;
	DWORD		size = sizeof(last);

	GetSystemTimeAsFileTime((FILETIME *)&now);
	/* a future date comes from a clock that was set: it does not count */
	return !RegGetValueW(HKEY_LOCAL_MACHINE, TRIM_DATES, serial, RRF_RT_REG_QWORD, NULL, &last,
			     &size) && last <= now && now - last < TRIM_PERIOD;
}

static void remember_trim(const WCHAR *serial)
{
	ULONGLONG	now;

	GetSystemTimeAsFileTime((FILETIME *)&now);
	RegSetKeyValueW(HKEY_LOCAL_MACHINE, TRIM_DATES, serial, REG_QWORD, &now, sizeof(now));
}

/*
 * Only one optimization at a time per physical disk. The name is shared by the drivers that
 * plug into VolFormat: do not change it. Windows releases the lock of a program that was
 * stopped.
 */
#define MAX_DISKS	32

struct turn {
	HANDLE	held[MAX_DISKS];
	DWORD	nr;
};

static void end_turn(struct turn *t)
{
	while (t->nr) {
		ReleaseMutex(t->held[--t->nr]);
		CloseHandle(t->held[t->nr]);
	}
}

static int by_number(const void *a, const void *b)
{
	DWORD	x = ((const DISK_EXTENT *)a)->DiskNumber, y = ((const DISK_EXTENT *)b)->DiskNumber;

	return (x > y) - (x < y);
}

static DWORD take(struct turn *t, const WCHAR *name)
{
	HANDLE	h;
	DWORD	r;

	if (t->nr == MAX_DISKS)
		return ERROR_TOO_MANY_NAMES;
	h = CreateMutexW(NULL, FALSE, name);
	if (!h)
		return GetLastError() == ERROR_ACCESS_DENIED ? ERROR_BUSY : GetLastError();
	r = WaitForSingleObject(h, 0);
	if (r == WAIT_OBJECT_0 || r == WAIT_ABANDONED) {
		t->held[t->nr++] = h;
		return 0;
	}
	r = r == WAIT_TIMEOUT ? ERROR_BUSY : GetLastError();
	CloseHandle(h);
	return r;
}

/*
 * 0, or the error: ERROR_BUSY if one of the disks is taken. *disk: number of the only disk
 * of the volume, or -1. Encryption programs give no disk for some volumes, such as one kept
 * in a file: all of these share one turn.
 */
static DWORD take_turn(HANDLE volume, struct turn *t, LONG *disk)
{
	union {
		VOLUME_DISK_EXTENTS	e;
		BYTE			room[sizeof(VOLUME_DISK_EXTENTS) + MAX_DISKS * sizeof(DISK_EXTENT)];
	}	d;
	WCHAR	name[64];
	DWORD	i, r = 0, got;

	t->nr = 0;
	*disk = -1;
	if (!DeviceIoControl(volume, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, NULL, 0, &d, sizeof(d), &got,
			     NULL)) {
		if (GetLastError() != ERROR_INVALID_FUNCTION && GetLastError() != ERROR_NOT_SUPPORTED)
			return GetLastError();
		return take(t, L"Global\\VolFormatOptimize-NoDisk");
	}
	/* same order for all, and each disk only once */
	qsort(d.e.Extents, d.e.NumberOfDiskExtents, sizeof(DISK_EXTENT), by_number);
	for (i = 0; i < d.e.NumberOfDiskExtents && !r; i++) {
		if (i && d.e.Extents[i].DiskNumber == d.e.Extents[i - 1].DiskNumber)
			continue;
		swprintf(name, 64, L"Global\\VolFormatOptimize-Disk%lu", d.e.Extents[i].DiskNumber);
		r = take(t, name);
	}
	if (r)
		end_turn(t);
	else if (t->nr == 1)
		*disk = d.e.Extents[0].DiskNumber;
	return r;
}

/*
 * VeraCrypt answers that a TRIM is done, even when its options tell it to drop it: they are
 * the only way to know. Bit 0x80: "Allow TRIM operation for non-system SSD partition/drive".
 */
static BOOL dropped_by_veracrypt(WCHAR letter)
{
	WCHAR	drive[] = { letter, L':', 0 }, dev[300];
	DWORD	options = 0, len = sizeof(options);

	if (!QueryDosDeviceW(drive, dev, 300) || _wcsnicmp(dev, L"\\Device\\VeraCrypt", 17))
		return FALSE;
	RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\veracrypt",
		     L"VeraCryptConfig", RRF_RT_REG_DWORD, NULL, &options, &len);
	return !(options & 0x80);
}

/* An encrypted volume may not say whether the disk under it is a hard disk: ask the disk. */
static int disk_seeks(LONG disk)
{
	WCHAR	name[40];
	HANDLE	h;
	int	seek;

	if (disk < 0)
		return -1;
	swprintf(name, 40, L"\\\\.\\PhysicalDrive%ld", disk);
	h = CreateFileW(name, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
	if (h == INVALID_HANDLE_VALUE)
		return -1;
	seek = property(h, StorageDeviceSeekPenaltyProperty);
	CloseHandle(h);
	return seek;
}

static int one_volume(WCHAR letter, WCHAR action)
{
	struct volume	v = { .letter = letter };
	WCHAR		root[] = { letter, L':', L'\\', 0 }, dev[] = { L'\\', L'\\', L'.', L'\\', letter, L':', 0 };
	WCHAR		fs[32] = L"", serial[9];
	DWORD		spc = 0, bps = 0, a, b, id = 0, flags = 0;
	struct turn	turn = { .nr = 0 };
	LONG		disk = -1;
	int		seek, trim, code = 0;

	if (!GetVolumeInformationW(root, NULL, 0, &id, NULL, &flags, fs, 32) || wcscmp(fs, L"XFS")) {
		fwprintf(stderr, T("%lc: is not an XFS volume.\n", "%lc: n'est pas un volume XFS.\n"), letter);
		return NOT_XFS;
	}
	if ((flags & FILE_READ_ONLY_VOLUME) && action != L'A') {
		explain(dev, ERROR_WRITE_PROTECT);
		return scheduled ? 0 : FAILED;
	}
	swprintf(serial, 9, L"%08lx", id);
	GetDiskFreeSpaceW(root, &spc, &bps, &a, &b);
	v.cluster = (LONGLONG)spc * bps;
	v.h = CreateFileW(dev, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
			  OPEN_EXISTING, 0, NULL);
	if (v.h == INVALID_HANDLE_VALUE || !v.cluster) {
		explain(dev, GetLastError());
		if (v.h != INVALID_HANDLE_VALUE)
			CloseHandle(v.h);
		return NO_ACCESS;
	}
	a = action == L'A' ? 0 : take_turn(v.h, &turn, &disk);
	if (a) {
		if (a == ERROR_BUSY)
			fwprintf(stderr, T("%lc: the disk is already being optimized.\n",
					   "%lc: le disque est deja en cours d'optimisation.\n"), letter);
		else
			explain(dev, a);
		CloseHandle(v.h);
		if (a != ERROR_BUSY)
			return FAILED;
		return scheduled ? 0 : BUSY;	/* the task will come back */
	}
	seek = property(v.h, StorageDeviceSeekPenaltyProperty);
	if (seek < 0)
		seek = disk_seeks(disk);
	trim = property(v.h, StorageDeviceTrimProperty);
	if (trim == 1 && dropped_by_veracrypt(letter)) {
		trim = 0;
		if (action != L'A' && action != L'D')
			wprintf(T("%lc: VeraCrypt drops TRIM. To accept it: Settings > Performance/Driver Configuration\n",
				  "%lc: VeraCrypt ignore TRIM. Pour l'accepter : Parametres > Performance / Configuration du pilote\n"), letter);
		if (action == L'L')
			code = FAILED;
	}
	if (verbose)
		wprintf(L"%lc: seek penalty %d, TRIM %d\n", letter, seek, trim);
	if (action == L'O') {
		/*
		 * Like Windows: a hard disk is defragmented, even if it accepts TRIM.
		 * Without seek time, the order of the pieces changes nothing: TRIM only.
		 */
		if (seek != 1 && trim == 1 && scheduled && trimmed_lately(serial)) {
			wprintf(T("%lc: already trimmed less than a month ago\n",
				  "%lc: TRIM deja fait il y a moins d'un mois\n"), letter);
		} else if (seek != 1 && trim == 1) {
			code = trim_volume(&v);
			if (!code && !stop)
				remember_trim(serial);
		}
		if (seek == 1) {
			analyse(&v);
			if (percent(&v) >= NEEDS_DEFRAG)
				code = defrag_volume(&v);
		}
		if (trim != 1 && seek != 1)
			wprintf(T("%lc: nothing to do for this kind of disk\n",
				  "%lc: rien a faire pour ce type de disque\n"), letter);
	} else if (action == L'L') {
		if (!code)
			code = trim_volume(&v);
	} else {
		analyse(&v);
		if (action == L'D' && !stop && v.fragmented) {
			code = defrag_volume(&v);
			/* asked for by name, and nothing could be moved: not a success */
			if (!code && !v.moved && v.skipped)
				code = FAILED;
		}
	}
	end_turn(&turn);
	CloseHandle(v.h);
	free(v.free);
	return stop ? STOPPED : code;
}

int wmain(int argc, wchar_t **argv)
{
	WCHAR	action = L'O', letter = 0, root[] = L"A:\\", fs[32];
	BOOL	all = FALSE, bad = FALSE;
	int	i, r, code = 0;

	french = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_FRENCH;
	for (i = 1; i < argc; i++) {
		WCHAR	*s = argv[i], c = (WCHAR)towupper(s[0] ? s[1] : 0);

		if ((s[0] == L'/' || s[0] == L'-') && c && !s[2]) {
			if (wcschr(L"ADLO", c))
				action = c;
			else if (c == L'C')
				all = TRUE;
			else if (c == L'V')
				verbose = TRUE;
			else if (c == L'S')
				scheduled = TRUE;
			else if (c == L'B')	/* scheduled task: lowest disk and processor priority */
				SetPriorityClass(GetCurrentProcess(), PROCESS_MODE_BACKGROUND_BEGIN);
			else
				bad = TRUE;
		} else if (iswalpha(s[0]) && s[1] == L':' && (!s[2] || (s[2] == L'\\' && !s[3]))) {
			letter = (WCHAR)towupper(s[0]);
		} else {
			bad = TRUE;
		}
	}
	if (bad || (!letter && !all)) {
		fputws(T("xfsdefrag X: | /C  [/O | /A | /D | /L] [/B] [/S] [/V]\n"
			 "  /C  every fixed XFS volume\n"
			 "  /O  what suits the disk: TRIM (SSD), or defragmentation if needed (HDD); default\n"
			 "  /A  analyse only    /D  defragment    /L  TRIM free space\n"
			 "  /B  background priority    /S  scheduled: TRIM at most monthly    /V  details\n",
			 "xfsdefrag X: | /C  [/O | /A | /D | /L] [/B] [/S] [/V]\n"
			 "  /C  tous les volumes XFS fixes\n"
			 "  /O  selon le disque : TRIM (SSD), ou defragmentation si besoin (HDD) ; par defaut\n"
			 "  /A  analyser    /D  defragmenter    /L  TRIM de l'espace libre\n"
			 "  /B  priorite d'arriere-plan    /S  tache planifiee : TRIM une fois par mois    /V  details\n"), stderr);
		return BAD_USAGE;
	}
	SetConsoleCtrlHandler(on_break, TRUE);
	if (!all)
		return one_volume(letter, action);
	for (; root[0] <= L'Z' && !stop; root[0]++) {
		if (GetDriveTypeW(root) != DRIVE_FIXED ||
		    !GetVolumeInformationW(root, NULL, 0, NULL, NULL, NULL, fs, 32) || wcscmp(fs, L"XFS"))
			continue;
		r = one_volume(root[0], action);
		if (r)
			code = r;
	}
	return stop ? STOPPED : code;
}
