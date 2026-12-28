// SPDX-License-Identifier: GPL-2.0
/*
 * uxfs_test.exe dll volume [f] [v] [x] [s]: calls ChkdskEx like a chkdsk module.
 *	s: without a console, like the repair window of Windows
 * uxfs_test.exe fmifs X: asks fmifs.dll for a repair, like this window. It loads
 *	System32\uxfs.dll by itself.
 * uxfs_test.exe device X: \Device\HarddiskVolume5
 * uxfs_test.exe state X: what a program without administrator rights can know
 */
#include <stdio.h>
#include <windows.h>
#include <winioctl.h>
#include "../win/chkdsk/uxfs.h"

static BOOL	ended;

static BOOLEAN WINAPI progress(int command, ULONG action, PVOID data)
{
	if (command == 0xb) {
		ended = TRUE;
		printf("fmifs fin %d\n", data ? *(BOOLEAN *)data : -1);
	} else if (command) {
		printf("fmifs message %d (%lu)\n", command, action);
	}
	fflush(stdout);
	return TRUE;
}

static int through_windows(const wchar_t *volume)
{
	void		(WINAPI *chkdsk)(PCWSTR root, PCWSTR format, BOOLEAN fix,
					 VOLCHK_OPTIONS *options, PVOID callback);
	struct {
		VOLCHK_OPTIONS	known;
		UCHAR		more[64];
	}		options = { { 1, 1, 0 } };
	WCHAR		root[8];

	chkdsk = (void *)GetProcAddress(LoadLibraryW(L"fmifs.dll"), "ChkdskEx");
	if (!chkdsk) {
		printf("fmifs : %lu\n", GetLastError());
		return 2;
	}
	_snwprintf(root, 8, L"%lc:\\", volume[0]);
	chkdsk(root, L"XFS", TRUE, &options.known, progress);
	printf("fmifs %s, uxfs.dll %s\n", ended ? "termine" : "sans fin",
	       GetModuleHandleW(L"uxfs.dll") ? "chargee" : "dechargee");
	return 0;
}

static int state(const wchar_t *volume)
{
	WCHAR	name[16], type[32] = L"";
	DWORD	dirty = 99, n, error = 0;
	HANDLE	h;

	_snwprintf(name, 16, L"%lc:\\", volume[0]);
	if (!GetVolumeInformationW(name, NULL, 0, NULL, NULL, NULL, type, 32))
		error = GetLastError();
	printf("GetVolumeInformation '%ls' erreur %lu ; ", type, error);
	_snwprintf(name, 16, L"\\\\.\\%lc:", volume[0]);
	/* with less, Windows opens the disk without the driver */
	h = CreateFileW(name, SYNCHRONIZE | FILE_TRAVERSE | FILE_READ_ATTRIBUTES,
			FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
	error = 0;
	if (h == INVALID_HANDLE_VALUE ||
	    !DeviceIoControl(h, FSCTL_IS_VOLUME_DIRTY, NULL, 0, &dirty, sizeof(dirty), &n, NULL))
		error = GetLastError();
	printf("sans droit : etat %lu erreur %lu\n", dirty, error);
	return 0;
}

int wmain(int argc, wchar_t **argv)
{
	VOLCHK_OPTIONS		options = { 0 };
	WCHAR			name[300];
	VOLCHK_STRING		volume = { 0 };
	ULONG			status = 99;
	BOOLEAN			fix = FALSE;
	BOOL			ok, silent = FALSE;
	HANDLE			out = GetStdHandle(STD_OUTPUT_HANDLE);
	HMODULE			dll;
	VOLCHK_FUNCTION		check;
	DWORD			error;
	int			i;

	if (argc < 3)
		return 2;
	if (!wcscmp(argv[1], L"state"))
		return state(argv[2]);
	if (!wcscmp(argv[1], L"device")) {
		argv[2][1] = 0;
		QueryDosDeviceW(wcscat(wcscpy(name, argv[2]), L":"), name + 8, 290);
		return !printf("%ls\n", name + 8);
	}
	if (!wcscmp(argv[1], L"fmifs"))
		return through_windows(argv[2]);
	for (i = 3; i < argc; i++) {
		if (argv[i][0] == L'f')
			fix = TRUE;
		else if (argv[i][0] == L'v')
			options.Flags |= 0x1;
		else if (argv[i][0] == L'x')
			options.Flags |= 0x100;
		else if (argv[i][0] == L's')
			silent = TRUE;
	}
	dll = LoadLibraryW(argv[1]);
	check = dll ? (void *)GetProcAddress(dll, "ChkdskEx") : NULL;
	if (!check) {
		printf("DLL : %lu\n", GetLastError());
		return 2;
	}
	_snwprintf(name, 300, L"\\??\\%ls", argv[2]);
	volume.String = name;
	if (silent) {
		FreeConsole();
		SetStdHandle(STD_INPUT_HANDLE, NULL);
		SetStdHandle(STD_OUTPUT_HANDLE, NULL);
		SetStdHandle(STD_ERROR_HANDLE, NULL);
	}
	SetLastError(0);
	ok = check(&volume, NULL, fix, &options, &status);
	error = ok ? 0 : GetLastError();
	SetStdHandle(STD_OUTPUT_HANDLE, out);
	printf("ChkdskEx %d etat %lu erreur %lu\n", ok, status, error);
	return 0;
}
