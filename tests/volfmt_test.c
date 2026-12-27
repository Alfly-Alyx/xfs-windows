// SPDX-License-Identifier: GPL-2.0
/*
 * Appelle une DLL VolFormat comme VolFormat.exe : chargement, thread separe,
 * dechargement. Le code de sortie est le code d'erreur Win32 de FormatVolume.
 *
 * volfmt_test dll image etiquette bloc drapeaux [annuler a %, -1 des le debut] [repetitions]
 */
#include <stdio.h>
#include <stdlib.h>
#include "volfmt.h"

static ULONG	cancel_at = 1000, last;
static int	backwards;
static const WCHAR *library;

static BOOL CALLBACK progress(PVOID ctx, ULONG percent)
{
	(void)ctx;
	if (percent < last || percent > 100)
		backwards = 1;
	last = percent;
	return percent < cancel_at;
}

static DWORD WINAPI run(LPVOID arg)
{
	HMODULE		dll = LoadLibraryExW(library, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
	VOLFMT_FUNCTION	fn;
	DWORD		rc;

	if (!dll)
		return GetLastError();
	fn = (VOLFMT_FUNCTION)(void *)GetProcAddress(dll, "FormatVolume");
	rc = fn ? fn(arg) : ERROR_PROC_NOT_FOUND;
	FreeLibrary(dll);
	if (GetModuleHandleW(library)) {
		printf("DLL non dechargee\n");
		return ERROR_BUSY;
	}
	return rc;
}

int wmain(int argc, WCHAR **argv)
{
	VOLFMT_REQUEST	req = { .Size = sizeof(req), .FileSystem = L"XFS",
				.Progress = progress };
	DWORD		rc = ERROR_INVALID_PARAMETER;
	int		n = argc > 7 ? _wtoi(argv[7]) : 1;

	if (argc < 6)
		return 1;
	library = argv[1];
	req.Volume = argv[2];
	req.Label = argv[3];
	req.BlockSize = wcstoul(argv[4], NULL, 10);
	req.Flags = wcstoul(argv[5], NULL, 10);
	if (argc > 6 && _wtoi(argv[6]))
		cancel_at = _wtoi(argv[6]) < 0 ? 0 : _wtoi(argv[6]);
	while (n--) {
		HANDLE t;

		last = 0;
		t = CreateThread(NULL, 0, run, &req, 0, NULL);
		WaitForSingleObject(t, INFINITE);
		GetExitCodeThread(t, &rc);
		CloseHandle(t);
		if (rc)
			break;
	}
	printf("code=%lu progression=%lu%s\n", rc, last, backwards ? " RECUL" : "");
	return backwards ? 1 : (int)rc;
}
