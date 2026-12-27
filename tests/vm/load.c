// SPDX-License-Identifier: GPL-2.0
/* load.exe service: loads a driver and prints the exact code of the kernel. */
#include <windows.h>
#include <winternl.h>
#include <stdio.h>

NTSTATUS NTAPI NtLoadDriver(PUNICODE_STRING);
NTSTATUS NTAPI RtlAdjustPrivilege(ULONG, BOOLEAN, BOOLEAN, PBOOLEAN);

int wmain(int argc, wchar_t **argv)
{
	wchar_t		path[200];
	UNICODE_STRING	name;
	BOOLEAN		old;
	NTSTATUS	status;

	if (argc < 2)
		return 2;
	RtlAdjustPrivilege(10, TRUE, FALSE, &old);	/* SeLoadDriverPrivilege */
	swprintf(path, 200, L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\%ls", argv[1]);
	RtlInitUnicodeString(&name, path);
	status = NtLoadDriver(&name);
	printf("0x%08lx\n", (unsigned long)status);
	return status != 0;
}
