// SPDX-License-Identifier: GPL-2.0
/*
 * Where the time goes: only with "make STATS=1", for tests/vm/profile.ps1. Totals since the start,
 * written every second to the registry key of the driver: count, microseconds.
 */
#include "fsd.h"

#ifdef XFSWIN_STATS
static struct {
	volatile LONG64	count, time;
} total[STAT_COUNT];

ULONGLONG
stat_now(void)
{
	LARGE_INTEGER	now;

	KeQuerySystemTimePrecise(&now);
	return now.QuadPart;
}

void
stat_add(ULONG what, ULONGLONG since)
{
	InterlockedIncrement64(&total[what].count);
	InterlockedAdd64(&total[what].time, stat_now() - since);
}

void
stat_save(void)
{
	ULONGLONG	out[STAT_COUNT * 2];
	ULONG		i;

	for (i = 0; i < STAT_COUNT; i++) {
		out[i * 2] = total[i].count;
		out[i * 2 + 1] = total[i].time / 10;
	}
	RtlWriteRegistryValue(RTL_REGISTRY_SERVICES, L"xfsfsd", L"Stats", REG_BINARY, out,
			      sizeof(out));
}
#endif
