// SPDX-License-Identifier: GPL-2.0
/*
 * uxfs.dll : verification d'un volume XFS pour chkdsk, voir uxfs.h.
 *
 * Le chkdsk de Windows ne charge pas cette DLL : il voit un disque XFS comme RAW
 * et charge uraw.dll, qu'openXFS n'installe pas et ne modifie jamais.
 */
#include <stdio.h>
#include <string.h>
#include <windows.h>
#include <winioctl.h>
#include "uxfs.h"
#include "volume_name.h"

#define T(en, fr)	(PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_FRENCH ? fr : en)
#define MAX_PATH_CHARS	600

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

static void say(const char *text)
{
	DWORD	n;

	WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), text, (DWORD)strlen(text), &n, NULL);
	WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), "\r\n", 2, &n, NULL);
}

/* Chemin accepte par CreateFile, sans \ a la fin : le volume, pas sa racine. */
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

static BOOL control(HANDLE h, DWORD code, PVOID out, DWORD len)
{
	DWORD	n;

	return DeviceIoControl(h, code, NULL, 0, out, len, &n, NULL);
}

/* Lit le premier secteur : est-ce un superbloc XFS ? */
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

/* Lance xfs_check.exe avec ces seules poignees. */
static DWORD run(HANDLE volume, ULONGLONG size, DWORD sector, DWORD flags, DWORD *code)
{
	STARTUPINFOEXW		si = { .StartupInfo.cb = sizeof(si) };
	PROCESS_INFORMATION	pi;
	HANDLE			list[4], std;
	WCHAR			exe[MAX_PATH_CHARS], line[MAX_PATH_CHARS + 200], name[200], *slash;
	SIZE_T			room = 0;
	DWORD			error = 0, n = 0, i;
	const DWORD		ids[3] = { STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE };
	HANDLE			*slots[3] = { &si.StartupInfo.hStdInput, &si.StartupInfo.hStdOutput,
					      &si.StartupInfo.hStdError };

	if (!GetModuleFileNameW(self, exe, MAX_PATH_CHARS) || !(slash = wcsrchr(exe, L'\\')) ||
	    slash - exe + 20 > MAX_PATH_CHARS)
		return ERROR_FILE_NOT_FOUND;
	wcscpy(slash + 1, L"xfs_check.exe");
	_snwprintf(name, 200, L"" VOLUME_NAME, (unsigned long long)(ULONG_PTR)volume, size,
		   (unsigned)sector, (unsigned)!!(flags & XFSCHECK_FIX));
	_snwprintf(line, MAX_PATH_CHARS + 200, L"\"%ls\" %ls%ls\"%ls\"", exe,
		   flags & XFSCHECK_FIX ? L"-e " : L"-n ", flags & XFSCHECK_VERBOSE ? L"-v " : L"", name);

	list[n++] = volume;
	si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
	for (i = 0; i < 3; i++) {
		std = GetStdHandle(ids[i]);
		if (std && std != INVALID_HANDLE_VALUE &&
		    DuplicateHandle(GetCurrentProcess(), std, GetCurrentProcess(), slots[i], 0, TRUE,
				    DUPLICATE_SAME_ACCESS))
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
		    !CreateProcessW(exe, line, NULL, NULL, TRUE, EXTENDED_STARTUPINFO_PRESENT, NULL,
				    NULL, &si.StartupInfo, &pi))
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
	BOOL			fix = flags & XFSCHECK_FIX, locked, ok;
	DWORD			error, code = ~0U;
	HANDLE			h;

	/* d'abord en lecture seule : ce volume est peut-etre d'un autre type */
	h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
	if (h == INVALID_HANDLE_VALUE)
		return GetLastError();
	if (!control(h, IOCTL_DISK_GET_DRIVE_GEOMETRY, &geometry, sizeof(geometry)))
		error = GetLastError();
	else if (!is_xfs(h, geometry.BytesPerSector, &ok))
		error = ok ? ERROR_UNRECOGNIZED_VOLUME : GetLastError();
	else
		error = 0;
	CloseHandle(h);
	if (error)
		return error;

	/* l'ecriture sert aussi, sans /f, a enregistrer ce que le cache garde */
	h = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
			OPEN_EXISTING, 0, NULL);
	if (h == INVALID_HANDLE_VALUE)
		return GetLastError();
	FlushFileBuffers(h);
	locked = control(h, FSCTL_LOCK_VOLUME, NULL, 0);
	if (!locked && (flags & XFSCHECK_DISMOUNT)) {
		control(h, FSCTL_DISMOUNT_VOLUME, NULL, 0);
		locked = control(h, FSCTL_LOCK_VOLUME, NULL, 0);
	}
	if (!locked && fix) {
		say(T("The volume is in use by another process. Nothing was changed.",
		      "Le volume est utilise par un autre programme. Rien n'a ete modifie."));
		error = ERROR_DRIVE_LOCKED;
	} else if (!control(h, IOCTL_DISK_GET_LENGTH_INFO, &length, sizeof(length))) {
		error = GetLastError();
	} else if (!is_xfs(h, geometry.BytesPerSector, &ok)) {
		error = ERROR_UNRECOGNIZED_VOLUME;	/* change entre-temps */
	} else {
		if (!locked)
			say(T("The volume is in use: errors reported below may be false.",
			      "Volume en cours d'utilisation : des erreurs signalees peuvent etre fausses."));
		/* sans /f, xfs_check.exe refuse toute ecriture */
		error = run(h, length.Length.QuadPart - length.Length.QuadPart % geometry.BytesPerSector,
			    geometry.BytesPerSector, flags, &code);
	}
	if (locked) {
		/* le driver relira tout apres une reparation */
		if (fix)
			control(h, FSCTL_DISMOUNT_VOLUME, NULL, 0);
		control(h, FSCTL_UNLOCK_VOLUME, NULL, 0);
	}
	CloseHandle(h);
	if (error)
		return error;
	/* codes de xfs_repair ; 4, avec -e : problemes repares */
	if (code == 0)
		*status = XFSCHECK_OK;
	else if (code == 4)
		*status = XFSCHECK_FIXED;
	else if (code == 2)
		say(T("The journal must be replayed first: connect the disk so that openXFS mounts it, then try again.",
		      "Le journal doit d'abord etre rejoue : brancher le disque pour qu'openXFS le monte, puis recommencer."));
	return 0;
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
	SetLastError(error);
	return !error;
}

BOOL WINAPI ChkdskEx(const UXFS_STRING *volume, PVOID message, BOOLEAN fix,
		     const UXFS_CHKDSK_OPTIONS *options, PULONG status)
{
	WCHAR	name[MAX_PATH_CHARS];
	DWORD	flags = fix ? XFSCHECK_FIX : 0;

	(void)message;
	if (status)
		*status = XFSCHECK_FAILED;
	if (!volume || !volume->Buffer || volume->Length >= sizeof(name)) {
		SetLastError(ERROR_INVALID_PARAMETER);
		return FALSE;
	}
	memcpy(name, volume->Buffer, volume->Length);
	name[volume->Length / sizeof(WCHAR)] = 0;
	if (options && (options->Flags & 0x1))
		flags |= XFSCHECK_VERBOSE;
	if (options && (options->Flags & 0x100))
		flags |= XFSCHECK_DISMOUNT;
	return XfsCheckVolume(name, flags, status);
}
