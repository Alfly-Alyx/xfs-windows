// SPDX-License-Identifier: GPL-2.0
/*
 * xfsalert: when a user logs on, the driver tells Windows again about the damaged XFS volumes that
 * are already there, and Windows offers to repair them. Started by a scheduled task, as SYSTEM.
 * Windows only listens once Explorer runs, for some seconds. /NOW: without waiting, and the exit code
 * tells what was found: XFS volumes, plus 256 for each one that the driver told Windows about, plus 65536 times
 * the last error of a disk that could not be looked at, or of the alert before this one.
 */
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <winioctl.h>
#include <tlhelp32.h>
#include "../../driver/xfsfsd_ioctl.h"

#define SECOND	10000000ULL
#define READY	(15 * SECOND)		/* after the start of Explorer */

/* Age of the most recent Explorer, or -1. */
static LONGLONG age(void)
{
	PROCESSENTRY32W	p = { .dwSize = sizeof(p) };
	FILETIME	born, x, now;
	ULONGLONG	last = 0, t;
	HANDLE		all = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0), h;
	BOOL		more;

	if (all == INVALID_HANDLE_VALUE)
		return -1;
	for (more = Process32FirstW(all, &p); more; more = Process32NextW(all, &p)) {
		if (lstrcmpiW(p.szExeFile, L"explorer.exe"))
			continue;
		h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, p.th32ProcessID);
		if (!h)
			continue;
		if (GetProcessTimes(h, &born, &x, &x, &x)) {
			t = (ULONGLONG)born.dwHighDateTime << 32 | born.dwLowDateTime;
			if (t > last)
				last = t;
		}
		CloseHandle(h);
	}
	CloseHandle(all);
	GetSystemTimeAsFileTime(&now);
	t = (ULONGLONG)now.dwHighDateTime << 32 | now.dwLowDateTime;
	return !last ? -1 : t > last ? (LONGLONG)(t - last) : 0;
}

int WINAPI wWinMain(HINSTANCE self, HINSTANCE before, PWSTR line, int show)
{
	WCHAR		root[] = L"A:\\", dev[] = L"\\\\.\\A:", fs[32];
	LONGLONG	t;
	HANDLE		h;
	DWORD		n, error = 0, last = 0;
	int		i, found = 0;
	BOOL		at_once;

	(void)self; (void)before; (void)show;
	SetErrorMode(SEM_FAILCRITICALERRORS);
	while (*line == L' ' || *line == L'\t')	/* some remain after the path of the program */
		line++;
	at_once = CompareStringOrdinal(line, min(lstrlenW(line), 4), L"/NOW", 4, TRUE) == CSTR_EQUAL;
	/* a first logon can prepare the account for minutes */
	for (i = 0; !at_once && i < 300; i++) {
		t = age();
		if (t >= (LONGLONG)READY)
			break;
		Sleep(1000);
	}
	for (; root[0] <= L'Z'; root[0]++) {
		n = GetDriveTypeW(root);
		if (n != DRIVE_FIXED && n != DRIVE_REMOVABLE)
			continue;
		if (!GetVolumeInformationW(root, NULL, 0, NULL, NULL, NULL, fs, 32)) {
			error = GetLastError();
			continue;
		}
		if (lstrcmpW(fs, L"XFS"))
			continue;
		found++;
		dev[4] = root[0];
		h = CreateFileW(dev, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
		if (h == INVALID_HANDLE_VALUE)
			continue;
		/* the driver refuses if the volume is healthy */
		if (DeviceIoControl(h, FSCTL_XFSWIN_ALERT, NULL, 0, &last, sizeof(last), &n, NULL)) {
			found += 256;
			if (n && last)
				error = last;
		}
		CloseHandle(h);
	}
	return !at_once ? 0 : (int)(error << 16 | found);
}
