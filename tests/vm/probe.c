// SPDX-License-Identifier: GPL-2.0
/* Driver minimal, pour distinguer un refus du fichier d'une erreur du code. */
#include <ntddk.h>
NTSTATUS NTAPI DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry);
void *volatile self = (void *)&self;	/* une adresse a deplacer */
NTSTATUS NTAPI DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry)
{
	if (!self)
		return STATUS_UNSUCCESSFUL;
	UNREFERENCED_PARAMETER(driver);
	UNREFERENCED_PARAMETER(registry);
	DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "probe\n");
	return STATUS_DEVICE_NOT_READY;
}
