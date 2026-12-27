// SPDX-License-Identifier: GPL-2.0
/* uxfs_test.exe dll volume [f] [v] [x] : appelle ChkdskEx comme un module chkdsk. */
#include <stdio.h>
#include <windows.h>
#include "../win/chkdsk/uxfs.h"

int wmain(int argc, wchar_t **argv)
{
	UXFS_CHKDSK_OPTIONS	options = { sizeof(options), 0 };
	WCHAR			name[300];
	UXFS_STRING		volume;
	ULONG			status = 99;
	BOOLEAN			fix = FALSE;
	BOOL			ok;
	HMODULE			dll;
	BOOL (WINAPI *check)(const UXFS_STRING *, PVOID, BOOLEAN, const UXFS_CHKDSK_OPTIONS *, PULONG);
	int			i;

	if (argc < 3)
		return 2;
	for (i = 3; i < argc; i++) {
		if (argv[i][0] == L'f')
			fix = TRUE;
		else if (argv[i][0] == L'v')
			options.Flags |= 0x1;
		else if (argv[i][0] == L'x')
			options.Flags |= 0x100;
	}
	dll = LoadLibraryW(argv[1]);
	check = dll ? (void *)GetProcAddress(dll, "ChkdskEx") : NULL;
	if (!check) {
		printf("DLL : %lu\n", GetLastError());
		return 2;
	}
	_snwprintf(name, 300, L"\\??\\%ls", argv[2]);
	volume.Buffer = name;
	volume.Length = volume.MaximumLength = (USHORT)(wcslen(name) * sizeof(WCHAR));
	SetLastError(0);
	ok = check(&volume, NULL, fix, &options, &status);
	printf("ChkdskEx %d etat %lu erreur %lu\n", ok, status, ok ? 0 : GetLastError());
	return 0;
}
