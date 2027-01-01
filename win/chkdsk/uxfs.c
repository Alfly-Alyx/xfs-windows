// SPDX-License-Identifier: GPL-2.0
/*
 * uxfs.dll: check of an XFS volume for chkdsk, see uxfs.h.
 *
 * The chkdsk of Windows sees an XFS disk as RAW and loads uraw.dll. The one of VolFormat
 * finds this DLL in the registry; XFS for Windows never installs nor changes uraw.dll.
 *
 * The repair window of Windows loads System32\uxfs.dll, in dllhost.exe: no console, and this
 * code must never end the process.
 */
#include <stdio.h>
#include <string.h>
#include <windows.h>
#include <winioctl.h>
#include "uxfs.h"
#include "volume_name.h"
#include "../../core/other_system.h"
#include "../../driver/xfsfsd_ioctl.h"

#define T(en, fr)	(PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_FRENCH ? fr : en)
#define MAX_PATH_CHARS	600
#define SETTINGS	L"SOFTWARE\\XFS for Windows"	/* win/registry/xfs-windows.reg */
#define EVENT_SOURCE	L"XFS for Windows"

static HMODULE	self;

BOOL WINAPI DllMain(HINSTANCE dll, DWORD reason, LPVOID reserved)
{
	(void)reserved;
	if (reason == DLL_PROCESS_ATTACH) {
		self = dll;
		DisableThreadLibraryCalls(dll);
	}
	return TRUE;
}

/* NULL without a console */
static HANDLE standard(DWORD id)
{
	HANDLE	h = GetStdHandle(id);

	return h == INVALID_HANDLE_VALUE ? NULL : h;
}

static void say(const char *text)
{
	HANDLE	out = standard(STD_OUTPUT_HANDLE);
	DWORD	n;

	if (out) {
		WriteFile(out, text, (DWORD)strlen(text), &n, NULL);
		WriteFile(out, "\r\n", 2, &n, NULL);
	}
}

/* Application log of Windows, like chkdsk: the only trace of a repair without a console. */
static void record(WORD type, PCWSTR volume, const char *text)
{
	WCHAR	line[MAX_PATH_CHARS + 400];
	PCWSTR	lines = line;
	HANDLE	log = RegisterEventSourceW(NULL, EVENT_SOURCE);

	if (!log)
		return;
	_snwprintf(line, MAX_PATH_CHARS + 400, L"%ls: %hs", volume, text);
	line[MAX_PATH_CHARS + 399] = 0;
	ReportEventW(log, type, 0, 1, NULL, 1, 0, &lines, NULL);
	DeregisterEventSource(log);
}

/* Path accepted by CreateFile, without a final \: the volume, not its root. */
static BOOL device_path(PCWSTR name, WCHAR *out)
{
	PCWSTR	prefix = L"";
	size_t	n = wcslen(name);

	if (!wcsncmp(name, L"\\??\\", 4) || !wcsncmp(name, L"\\DosDevices\\", 12)) {
		name += name[1] == L'?' ? 4 : 12;
		n = wcslen(name);
		prefix = L"\\\\?\\";
	} else if (!_wcsnicmp(name, L"\\Device\\", 8)) {
		prefix = L"\\\\?\\GLOBALROOT";
	} else if (n >= 2 && name[1] == L':') {
		prefix = L"\\\\.\\";
	} else if (wcsncmp(name, L"\\\\?\\", 4) && wcsncmp(name, L"\\\\.\\", 4)) {
		return FALSE;
	}
	if (!n || wcslen(prefix) + n >= MAX_PATH_CHARS)
		return FALSE;
	wcscpy(out, prefix);
	wcscat(out, name);
	n = wcslen(out);
	if (out[n - 1] == L'\\')
		out[n - 1] = 0;
	return TRUE;
}

/* A question without an answer, for lack of memory, is not a "no": nothing may be repaired then. */
static BOOL	no_memory;

static BOOL answered(BOOL ok)
{
	DWORD	error = ok ? 0 : GetLastError();

	if (error == ERROR_NOT_ENOUGH_MEMORY || error == ERROR_OUTOFMEMORY ||
	    error == ERROR_NO_SYSTEM_RESOURCES || error == ERROR_COMMITMENT_LIMIT)
		no_memory = TRUE;
	return ok;
}

static BOOL control(HANDLE h, DWORD code, PVOID out, DWORD len)
{
	DWORD	n;

	return answered(DeviceIoControl(h, code, NULL, 0, out, len, &n, NULL));
}

/* Reads the first sector: is it an XFS superblock? */
static BOOL is_xfs(HANDLE h, DWORD sector, BOOL *ok)
{
	OVERLAPPED	start = { 0 };
	BYTE		*buf = VirtualAlloc(NULL, sector, MEM_COMMIT, PAGE_READWRITE);
	DWORD		got = 0, block;
	BOOL		yes = FALSE;

	*ok = buf && ReadFile(h, buf, sector, &got, &start) && got == sector;
	if (*ok) {
		block = (DWORD)buf[4] << 24 | buf[5] << 16 | buf[6] << 8 | buf[7];
		yes = !memcmp(buf, "XFSB", 4) && block >= 512 && block <= 65536 && !(block & (block - 1));
	}
	if (buf)
		VirtualFree(buf, 0, MEM_RELEASE);
	return yes;
}

static int read_part(void *ctx, void *buf, uint32_t len, uint64_t off)
{
	OVERLAPPED	start = { .Offset = (DWORD)off, .OffsetHigh = (DWORD)(off >> 32) };
	DWORD		got = 0;

	return !answered(ReadFile(ctx, buf, len, &got, &start)) || got != len;
}

/* Only an old XFS superblock is left: a repair would destroy the real content. */
static BOOL is_replaced(HANDLE h)
{
	GET_LENGTH_INFORMATION	length;
	BYTE			*buf = VirtualAlloc(NULL, OTHER_SIZE, MEM_COMMIT, PAGE_READWRITE);
	DWORD			state, n;
	const char		*name = NULL;
	char			text[200];

	if (answered(buf != NULL) && control(h, IOCTL_DISK_GET_LENGTH_INFO, &length, sizeof(length)))
		/* suspect: the driver did not mount it */
		name = other_system(read_part, h, buf, length.Length.QuadPart,
				    !DeviceIoControl(h, FSCTL_IS_VOLUME_DIRTY, NULL, 0, &state,
						     sizeof(state), &n, NULL));
	if (buf)
		VirtualFree(buf, 0, MEM_RELEASE);
	if (name) {
		snprintf(text, sizeof(text), T("This disk is used by %s, only an old XFS header is left. Nothing was changed.",
			 "Ce disque est utilise par %s, il ne reste qu'un ancien en-tete XFS. Rien n'a ete modifie."), name);
		say(text);
	}
	return name != NULL;
}

/* The partition was made smaller than XFS, or this disk is a part of a RAID: not a damage to repair. */
static BOOL is_cut(HANDLE h, DWORD sector)
{
	GET_LENGTH_INFORMATION	length;
	BYTE			*buf = VirtualAlloc(NULL, sector, MEM_COMMIT, PAGE_READWRITE);
	ULONGLONG		blocks = 0;
	BOOL			cut = FALSE;
	int			i;

	if (answered(buf != NULL) && !read_part(h, buf, sector, 0) &&
	    control(h, IOCTL_DISK_GET_LENGTH_INFO, &length, sizeof(length))) {
		for (i = 8; i < 16; i++)
			blocks = blocks << 8 | buf[i];
		cut = blocks > (ULONGLONG)length.Length.QuadPart / ((DWORD)buf[4] << 24 | buf[5] << 16 | buf[6] << 8 | buf[7]);
	}
	if (buf)
		VirtualFree(buf, 0, MEM_RELEASE);
	if (cut)
		say(T("This partition is smaller than its XFS volume. Nothing was changed: give the partition its size back.",
		      "Cette partition est plus petite que son volume XFS. Rien n'a ete modifie : redonnez sa taille a la partition."));
	return cut;
}

/* Does the driver say that the volume is damaged? No, if the driver is missing. */
static BOOL is_damaged(HANDLE h)
{
	DWORD	state = 0, n;

	return DeviceIoControl(h, FSCTL_IS_VOLUME_DIRTY, NULL, 0, &state, sizeof(state), &n, NULL) &&
	       n == sizeof(state) && (state & VOLUME_IS_DIRTY);
}

/* xfs_check.exe is next to this DLL, or, for the copy in System32, in InstallDir. */
static BOOL find_program(WCHAR *exe)
{
	static const WCHAR	name[] = L"\\xfs_check.exe";
	const DWORD		max = MAX_PATH_CHARS - sizeof(name) / sizeof(*name);
	DWORD			n = GetModuleFileNameW(self, exe, max), len = max * sizeof(WCHAR);
	WCHAR			*slash;

	if (n && n < max && (slash = wcsrchr(exe, L'\\'))) {
		wcscpy(slash, name);
		if (GetFileAttributesW(exe) != INVALID_FILE_ATTRIBUTES)
			return TRUE;
	}
	if (RegGetValueW(HKEY_LOCAL_MACHINE, SETTINGS, L"InstallDir", RRF_RT_REG_SZ, NULL, exe, &len))
		return FALSE;
	wcscat(exe, name);
	return TRUE;
}

/* Starts xfs_check.exe with these handles only. */
static DWORD run(HANDLE volume, ULONGLONG size, DWORD sector, DWORD flags, BOOL drop_journal,
		 DWORD *code)
{
	STARTUPINFOEXW		si = { .StartupInfo.cb = sizeof(si) };
	PROCESS_INFORMATION	pi;
	SECURITY_ATTRIBUTES	inherit = { sizeof(inherit), NULL, TRUE };
	HANDLE			list[4], std;
	WCHAR			exe[MAX_PATH_CHARS], line[MAX_PATH_CHARS + 200], name[200];
	SIZE_T			room = 0;
	DWORD			error = 0, n = 0, i;
	const DWORD		ids[3] = { STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE };
	HANDLE			*slots[3] = { &si.StartupInfo.hStdInput, &si.StartupInfo.hStdOutput,
					      &si.StartupInfo.hStdError };

	if (!find_program(exe))
		return ERROR_FILE_NOT_FOUND;
	_snwprintf(name, 200, L"" VOLUME_NAME, (unsigned long long)(ULONG_PTR)volume, size,
		   (unsigned)sector, (unsigned)!!(flags & XFSCHECK_FIX));
	_snwprintf(line, MAX_PATH_CHARS + 200, L"\"%ls\" %ls%ls%ls\"%ls\"", exe,
		   flags & XFSCHECK_FIX ? L"-e " : L"-n ", drop_journal ? L"-L " : L"",
		   flags & XFSCHECK_VERBOSE ? L"-v " : L"", name);

	list[n++] = volume;
	si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
	for (i = 0; i < 3; i++) {
		std = standard(ids[i]);
		if (!std || !DuplicateHandle(GetCurrentProcess(), std, GetCurrentProcess(), slots[i], 0,
					     TRUE, DUPLICATE_SAME_ACCESS)) {
			*slots[i] = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE,
						FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
						OPEN_EXISTING, 0, NULL);
			if (*slots[i] == INVALID_HANDLE_VALUE) {
				*slots[i] = NULL;
				continue;
			}
		}
		list[n++] = *slots[i];
	}
	InitializeProcThreadAttributeList(NULL, 1, 0, &room);
	si.lpAttributeList = HeapAlloc(GetProcessHeap(), 0, room);
	if (!si.lpAttributeList) {
		error = ERROR_NOT_ENOUGH_MEMORY;
	} else if (!InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &room)) {
		error = GetLastError();
	} else {
		if (!UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
					       list, n * sizeof(HANDLE), NULL, NULL) ||
		    /* without a console, Windows would open one for it */
		    !CreateProcessW(exe, line, NULL, NULL, TRUE, EXTENDED_STARTUPINFO_PRESENT |
				    (GetConsoleWindow() || standard(STD_OUTPUT_HANDLE) ? 0 : CREATE_NO_WINDOW),
				    NULL, NULL, &si.StartupInfo, &pi))
			error = GetLastError();
		DeleteProcThreadAttributeList(si.lpAttributeList);
	}
	if (si.lpAttributeList)
		HeapFree(GetProcessHeap(), 0, si.lpAttributeList);
	if (!error) {
		WaitForSingleObject(pi.hProcess, INFINITE);
		GetExitCodeProcess(pi.hProcess, code);
		CloseHandle(pi.hThread);
		CloseHandle(pi.hProcess);
	}
	for (i = 1; i < n; i++)
		CloseHandle(list[i]);
	return error;
}

static DWORD check(PCWSTR path, DWORD flags, ULONG *status)
{
	SECURITY_ATTRIBUTES	inherit = { sizeof(inherit), NULL, TRUE };
	GET_LENGTH_INFORMATION	length;
	DISK_GEOMETRY		geometry;
	BOOL			fix = flags & XFSCHECK_FIX, locked, ok, damaged;
	DWORD			error, allowed, code = ~0U, i;
	HANDLE			h;

	no_memory = FALSE;
	/* read-only first: this volume may be of another type */
	h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
	if (h == INVALID_HANDLE_VALUE)
		return GetLastError();
	if (!control(h, IOCTL_DISK_GET_DRIVE_GEOMETRY, &geometry, sizeof(geometry)))
		error = GetLastError();
	else if (!is_xfs(h, geometry.BytesPerSector, &ok))
		error = ok ? ERROR_UNRECOGNIZED_VOLUME : GetLastError();
	else
		error = is_replaced(h) ? ERROR_UNRECOGNIZED_VOLUME :
			is_cut(h, geometry.BytesPerSector) ? ERROR_NOT_SUPPORTED :
			no_memory ? ERROR_NO_SYSTEM_RESOURCES : 0;
	CloseHandle(h);
	if (error)
		return error;

	/* write access is also needed, without /f, to save what the cache holds */
	h = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
			OPEN_EXISTING, 0, NULL);
	if (h == INVALID_HANDLE_VALUE && !fix)		/* shadow copy, protected disk */
		h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
				OPEN_EXISTING, 0, NULL);
	if (h == INVALID_HANDLE_VALUE)
		return GetLastError();
	allowed = !fix || control(h, FSCTL_XFSWIN_CAN_REPAIR, NULL, 0) ? 0 : GetLastError();
	if (no_memory) {
		CloseHandle(h);
		return ERROR_NO_SYSTEM_RESOURCES;
	}
	if (allowed == ERROR_WRITE_PROTECT) {
		CloseHandle(h);
		say(T("This volume was not formatted for BitLocker, which keeps parts of it: it is read-only. Copy its files, then format it again.",
		      "Ce volume n'a pas ete formate pour BitLocker, qui en garde des parties : il est en lecture seule. Copiez ses fichiers, puis formatez-le a nouveau."));
		return ERROR_WRITE_PROTECT;
	}
	/* and it must not be dismounted: that would lock it */
	if (allowed == ERROR_FILE_ENCRYPTED) {
		CloseHandle(h);
		say(T("This is a LUKS volume: XFS for Windows only reads it, so it can't be repaired here. Without /f, chkdsk checks it.",
		      "C'est un volume LUKS : XFS for Windows ne fait que le lire, il ne peut donc pas etre repare ici. Sans /f, chkdsk le verifie."));
		return ERROR_WRITE_PROTECT;
	}
	FlushFileBuffers(h);
	damaged = is_damaged(h);
	locked = control(h, FSCTL_LOCK_VOLUME, NULL, 0);
	/* the next open mounts the volume again: another program may be faster */
	for (i = 0; !locked && fix && (flags & XFSCHECK_DISMOUNT) && i < 10; i++) {
		control(h, FSCTL_DISMOUNT_VOLUME, NULL, 0);
		CloseHandle(h);
		h = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
				&inherit, OPEN_EXISTING, 0, NULL);
		if (h == INVALID_HANDLE_VALUE)
			return GetLastError();
		locked = control(h, FSCTL_LOCK_VOLUME, NULL, 0);
	}
	if (!locked && fix) {
		say(T("The volume is in use by another process. Nothing was changed.",
		      "Le volume est utilise par un autre programme. Rien n'a ete modifie."));
		error = ERROR_DRIVE_LOCKED;
	} else if (!control(h, IOCTL_DISK_GET_LENGTH_INFO, &length, sizeof(length))) {
		error = GetLastError();
	} else if (!is_xfs(h, geometry.BytesPerSector, &ok)) {
		error = ERROR_UNRECOGNIZED_VOLUME;	/* changed in the meantime */
	} else {
		if (!locked)
			say(T("The volume is in use: errors reported below may be false.",
			      "Volume en cours d'utilisation : des erreurs signalees peuvent etre fausses."));
		/* without /f, xfs_check.exe refuses any write */
		error = run(h, length.Length.QuadPart - length.Length.QuadPart % geometry.BytesPerSector,
			    geometry.BytesPerSector, flags, FALSE, &code);
		/*
		 * The journal is not empty, though the driver mounted the volume just before: it
		 * could not replay it. No other way to get the files back.
		 */
		if (!error && code == 2 && fix && damaged) {
			const char *text = T("The journal can't be replayed. It is erased: the last changes made before the disk was unplugged can be lost.",
					     "Le journal ne peut pas etre rejoue. Il est efface : les dernieres modifications faites avant le debranchement peuvent etre perdues.");

			say(text);
			record(EVENTLOG_WARNING_TYPE, path, text);
			error = run(h, length.Length.QuadPart - length.Length.QuadPart % geometry.BytesPerSector,
				    geometry.BytesPerSector, flags, TRUE, &code);
		}
	}
	if (locked) {
		/* the driver will read everything again after a repair */
		if (fix)
			control(h, FSCTL_DISMOUNT_VOLUME, NULL, 0);
		control(h, FSCTL_UNLOCK_VOLUME, NULL, 0);
	}
	CloseHandle(h);
	if (error)
		return error;
	/* codes of xfs_repair; 4, with -e: problems repaired */
	if (code == 0)
		*status = XFSCHECK_OK;
	else if (code == 4)
		*status = XFSCHECK_FIXED;
	else if (code != 1)		/* 1: defects are left, the check was done */
		error = ERROR_GEN_FAILURE;
	if (code == 2) {
		error = ERROR_NOT_READY;
		say(T("The journal must be replayed first: connect the disk so that XFS for Windows mounts it, then try again.",
		      "Le journal doit d'abord etre rejoue : brancher le disque pour que XFS for Windows le monte, puis recommencer."));
	}
	return error;
}

static void record_result(PCWSTR path, DWORD error, ULONG status)
{
	char	text[200];

	if (error)
		snprintf(text, sizeof(text), T("The repair could not be done (error %lu).",
			 "La reparation n'a pas pu etre faite (erreur %lu)."), error);
	else
		snprintf(text, sizeof(text), "%s", status == XFSCHECK_OK ?
			 T("No problem was found.", "Aucun probleme n'a ete trouve.") :
			 status == XFSCHECK_FIXED ?
			 T("The problems were repaired. Files without a name are in the lost+found folder.",
			   "Les problemes ont ete repares. Les fichiers sans nom sont dans le dossier lost+found.") :
			 T("Some problems could not be repaired.",
			   "Des problemes n'ont pas pu etre repares."));
	record(error || status == XFSCHECK_FAILED ? EVENTLOG_ERROR_TYPE : EVENTLOG_INFORMATION_TYPE,
	       path, text);
}

BOOL WINAPI XfsCheckVolume(PCWSTR volume, DWORD flags, PULONG status)
{
	WCHAR	path[MAX_PATH_CHARS];
	ULONG	unused;
	DWORD	error;

	if (!status)
		status = &unused;
	*status = XFSCHECK_FAILED;
	error = volume && device_path(volume, path) ? check(path, flags, status) : ERROR_INVALID_PARAMETER;
	if ((flags & XFSCHECK_FIX) && error != ERROR_INVALID_PARAMETER && error != ERROR_UNRECOGNIZED_VOLUME)
		record_result(path, error, *status);
	SetLastError(error);
	return !error;
}

BOOL WINAPI ChkdskEx(PVOLCHK_STRING volume, PVOID message, BOOLEAN fix, PVOLCHK_OPTIONS options,
		     PULONG status)
{
	DWORD	flags = fix ? XFSCHECK_FIX : 0;

	(void)message;
	if (options && (options->Flags & 0x1))
		flags |= XFSCHECK_VERBOSE;
	if (options && (options->Flags & 0x100))
		flags |= XFSCHECK_DISMOUNT;
	return XfsCheckVolume(volume ? volume->String : NULL, flags, status);
}
