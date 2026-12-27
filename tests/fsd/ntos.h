/* SPDX-License-Identifier: GPL-2.0 */
/* Faux noyau : juste assez pour appeler openxfs.sys comme le ferait Windows. */
#ifndef NTOS_H
#define NTOS_H

#pragma clang diagnostic ignored "-Wpragma-pack"
#include <ntifs.h>
#include <ntdddisk.h>
#include <mountmgr.h>
#include "host.h"

struct disk {
	DRIVER_OBJECT	driver;
	DEVICE_OBJECT	dev;
	PVPB		vpb;		/* dev.Vpb au depart */
	uint64_t	size;
	ULONG		sector;
	BOOLEAN		gone;		/* disque arrache */
	BOOLEAN		writable, hotplug;
	LONG		refs;
	ULONG		reads, writes;
	uint64_t	written, trimmed;
};

extern struct disk	disk;
extern PDEVICE_OBJECT	fs_device;		/* IoRegisterFileSystem */
extern LONG		held;			/* ressources non rendues */
extern LONG		critical;		/* regions critiques ouvertes */
extern LONG		pools, pools_core;	/* blocs vivants */
extern LONG		devices;		/* volumes crees */
extern LONG		fail_in;		/* n-ieme allocation refusee ; 0 : jamais */
extern BOOLEAN		fail_core;		/* y compris celles du coeur */
extern LONG		letters;		/* lettres de lecteur demandees */
extern PDRIVER_OBJECT	fsd;

void	check(BOOLEAN ok, const char *what);
extern int errors;

/* Un IRP complet vers dev ; rend IoStatus.Status. */
extern BOOLEAN		busy_close;		/* IRP_MJ_CLOSE ne peut pas prendre de verrou */
extern ULONG		reports;		/* changements signales */
extern WCHAR		last_report[600];
/* Ce que le cache garde encore : l'ecrire (une page sur n), rendre les fichiers. */
void	lazy_writer(ULONG n);
/* TRUE : le cache garde ce fichier ferme, il enverra IRP_MJ_CLOSE lui-meme. */
BOOLEAN	cache_keeps(PFILE_OBJECT file, PVPB vpb);
void	drop_vpb(PVPB vpb);
ULONG	rnd(ULONG n);

NTSTATUS send(PDEVICE_OBJECT dev, PIRP irp);
PIRP	new_irp(UCHAR major, UCHAR minor, PFILE_OBJECT file);
void	free_irp(PIRP irp);
void	insert_disk(void);
void	run_work_items(void);
void	announce_volume(void);

#endif
