// SPDX-License-Identifier: GPL-2.0
/* uxfs_test.exe dll volume [f] [v] [x]: calls ChkdskEx like a chkdsk module. */
#include <stdio.h>
#include <windows.h>
#include "../win/chkdsk/uxfs.h"

int wmain(int argc, wchar_t **argv)
{
	VOLCHK_OPTIONS		options = { 0 };
	WCHAR			name[300];
	VOLCHK_STRING		volume = { 0 };
	ULONG			status = 99;
	BOOLEAN			fix = FALSE;
	BOOL			ok;
	HMODULE			dll;
	VOLCHK_FUNCTION		check;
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
	volume.String = name;
	SetLastError(0);
	ok = check(&volume, NULL, fix, &options, &status);
	printf("ChkdskEx %d etat %lu erreur %lu\n", ok, status, ok ? 0 : GetLastError());
	return 0;
}
