/* SPDX-License-Identifier: GPL-2.0 */
/* Fake kernel: just enough to call xfsfsd.sys as Windows would. */
#ifndef NTOS_H
#define NTOS_H

#pragma clang diagnostic ignored "-Wpragma-pack"
#include <ntifs.h>
#include <ntdddisk.h>
#include <mountmgr.h>
#include <ntddvol.h>
#include "host.h"

struct disk {
	DRIVER_OBJECT	driver;
	DEVICE_OBJECT	dev;
	PVPB		vpb;		/* dev.Vpb at the start */
	uint64_t	size;
	ULONG		sector;
	BOOLEAN		gone;		/* disk unplugged */
	ULONG		media_count;	/* times it was replaced */
	LONGLONG	later;		/* time passed in an instant */
	BOOLEAN		changed;	/* its medium was replaced: the next request finds out */
	BOOLEAN		writable, hotplug;
	ULONG		broken;		/* the next writes that it refuses */
	ULONG		deaf;		/* the next reads that it refuses */
	ULONG		before;		/* writes accepted before those */
	BOOLEAN		media;		/* with an error of the medium */
	BOOLEAN		flaky;		/* it has refused, and accepted again */
	LONG		refs;
	ULONG		reads, writes;
	ULONG		start_writes;	/* in the first 4096 bytes */
	ULONG		trims;		/* begun */
	uint64_t	written, trimmed;
	uint64_t	log_from, log_to;	/* where the journal is, if a test needs it */
	uint64_t	log_last, log_next;	/* its last record, and the place of the next one */
};

extern struct disk	disk;
extern PDEVICE_OBJECT	fs_device;		/* IoRegisterFileSystem */
extern LONG		held;			/* resources not released */
extern LONG		critical;		/* open critical regions */
extern LONG		pools, pools_core;	/* live blocks */
extern LONGLONG	pool_bytes;
void fatal(const char *what);
void show_pools(int n);
LONG pools_beside_buffers(void);
extern LONG		devices;		/* volumes created */
extern LONG		fail_in;		/* n-th allocation refused; 0: never */
extern LONG		starve;			/* after this many allocations, all are refused; -1: none */
extern ULONG		refused;
extern BOOLEAN		rich;			/* allocations of this program */
extern BOOLEAN		fail_core;		/* including those of the core */
extern BOOLEAN		no_new_letter;		/* mountvol /N */
extern LONG		letters, points, registry;	/* drive letters: requested, held by the mount manager, written */
extern PDRIVER_OBJECT	fsd;

VOID NTAPI my_KeEnterCriticalRegion(VOID);
VOID NTAPI my_KeLeaveCriticalRegion(VOID);
BOOLEAN NTAPI my_ExAcquireResourceExclusiveLite(PERESOURCE r, BOOLEAN w);
VOID FASTCALL my_ExReleaseResourceLite(PERESOURCE r);
void	check(BOOLEAN ok, const char *what);
extern int errors;

/* A complete IRP to dev; returns IoStatus.Status. */
extern BOOLEAN		busy_close;		/* IRP_MJ_CLOSE can't take a lock */
extern LONG		mount_events;		/* FSRTL_VOLUME_MOUNT */
extern KPROCESSOR_MODE	requestor;
extern BOOLEAN		no_privilege;
extern PCALLBACK_FUNCTION power_changed;	/* \Callback\PowerState */
extern LONG		chkdsk_events;		/* FSRTL_VOLUME_NEEDS_CHKDSK */
extern LONG		lost_events, lost_messages;	/* event 50 and its message */
extern WCHAR		lost_name[];
extern LONG		alerts;			/* two for each alert.c */
extern LONG		logged_events;		/* event 55 of the System log */
extern ULONG		reports;		/* reported changes */
extern WCHAR		last_report[600];
/* What the cache still holds: write it (one page out of n), give the files back. */
void	lazy_writer(ULONG n);
ULONG	dirty_pages(void);
extern BOOLEAN	mapping;		/* Windows is creating the section of a file */
extern LONG	stuck;			/* a page is held: so many purges fail */
extern BOOLEAN	cache_forgets;		/* a page that can't be written is not tried again */
void	run_background(void);		/* until it sleeps, or a TRIM lasts */
extern BOOLEAN	trim_lasts;
extern ULONG	slow_trims;		/* during which other operations were done */
extern ULONG	asynchronous;		/* requests that nobody waits for */
/* TRUE: the cache keeps this closed file, it will send IRP_MJ_CLOSE itself. */
BOOLEAN	cache_keeps(PFILE_OBJECT file, PVPB vpb);
void	drop_vpb(PVPB vpb);
ULONG	rnd(ULONG n);

NTSTATUS send(PDEVICE_OBJECT dev, PIRP irp);
PIRP	new_irp(UCHAR major, UCHAR minor, PFILE_OBJECT file);
void	free_irp(PIRP irp);
void	insert_disk(void);
void	run_work_items(void);
void	announce_volume(BOOLEAN hidden, BOOLEAN left);

#endif
