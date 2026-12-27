/* SPDX-License-Identifier: GPL-2.0 */
/*
 * openxfs.sys : systeme de fichiers XFS en lecture seule pour Windows x64.
 *
 * Ordre des verrous : global.lock, vcb->lock, fcb->resource, verrou du coeur.
 * Le contenu des fichiers se lit sans le verrou du coeur : l'emplacement des
 * blocs est garde dans le FCB depuis l'ouverture. Une lecture de page ne peut
 * donc pas attendre une operation qui l'attend elle-meme.
 */
#ifndef OPENXFS_FSD_H
#define OPENXFS_FSD_H

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wpragma-pack"
#include <ntifs.h>
#include <ntdddisk.h>
#include <mountmgr.h>
#include <mountdev.h>
#pragma clang diagnostic pop
#include "xfs_core.h"

/* Les en-tetes ne sont pas ceux de Microsoft : verifier ce qui compte. */
#ifndef MdlMappingNoExecute
#define MdlMappingNoExecute	0x40000000
#endif

C_ASSERT(sizeof(FILE_OBJECT) == 0xd8);
C_ASSERT(sizeof(IRP) == 0xd0);
C_ASSERT(sizeof(IO_STACK_LOCATION) == 0x48);
C_ASSERT(FIELD_OFFSET(DEVICE_OBJECT, DeviceObjectExtension) == 0x138);
C_ASSERT(sizeof(DRIVER_OBJECT) == 0x150);
C_ASSERT(sizeof(VPB) == 0x60);
C_ASSERT(sizeof(ERESOURCE) == 0x68);
C_ASSERT(sizeof(MDL) == 0x30);
C_ASSERT(sizeof(KEVENT) == 0x18);
C_ASSERT(sizeof(FAST_MUTEX) == 0x38);
C_ASSERT(FIELD_OFFSET(FSRTL_COMMON_FCB_HEADER, AllocationSize) == 0x18);
C_ASSERT(FIELD_OFFSET(FSRTL_ADVANCED_FCB_HEADER, FilterContexts) == 0x38);

#define TAG_FSD		'dSFX'
#define NAME_CHARS	XC_NAME_MAX	/* un octet donne au plus un caractere */

struct extent {
	ULONGLONG	off;		/* dans le fichier */
	ULONGLONG	len;
	LONGLONG	disk;		/* ou XC_HOLE */
};

enum fcb_kind { FCB_VOLUME, FCB_DIR, FCB_FILE, FCB_LINK, FCB_OTHER };

struct vcb;

struct fcb {
	FSRTL_ADVANCED_FCB_HEADER header;	/* en premier : lu par Windows */
	SECTION_OBJECT_POINTERS	section;
	ERESOURCE		resource, paging;
	FAST_MUTEX		mutex;
	PFILE_LOCK		lock;		/* alloue par Windows : sa taille varie */
	SHARE_ACCESS		share;
	enum fcb_kind		kind;
	ULONG			attributes;
	struct vcb		*vcb;
	LIST_ENTRY		link;		/* vcb->fcbs */
	LONG			opens;		/* objets fichier */
	LONG			handles;	/* sans IRP_MJ_CLEANUP */
	struct xc_inode		*ip;
	struct xc_stat		st;
	struct extent		*map;		/* memoire paginee */
	ULONG			nr_map;
	BOOLEAN			mapped;
};

struct ccb {
	UNICODE_STRING		path;		/* noms tels qu'ils sont sur le disque */
	UNICODE_STRING		pattern;	/* recherche en cours, en majuscules */
	BOOLEAN			started, single, eof;
	uint64_t		pos;
};

struct dirindex;

#define VCB_LOCKED	1	/* FSCTL_LOCK_VOLUME */
#define VCB_DISMOUNTED	2
#define VCB_REWRITTEN	4	/* ecrit par un outil de formatage */

struct vcb {				/* extension du peripherique de volume */
	struct fcb	volume;			/* ouverture du volume lui-meme */
	PDEVICE_OBJECT	device, target;
	PVPB		vpb, spare_vpb;
	ERESOURCE	lock;
	ULONG		flags;
	LONG		opens, handles;
	PFILE_OBJECT	locker;
	LIST_ENTRY	fcbs;
	LIST_ENTRY	notify;
	PNOTIFY_SYNC	notify_sync;
	ULONG		sector;			/* octets par secteur du disque */
	ULONGLONG	size;
	struct xc_vol	*vol;			/* NULL si bad */
	struct xc_info	info;
	NTSTATUS	bad;			/* volume XFS illisible */
	PVOID		super;			/* premier secteur, pour verifier */
	struct dirindex	*indexes;		/* sous le verrou du coeur */
};

struct global {
	PDRIVER_OBJECT	driver;
	PDEVICE_OBJECT	device;			/* \Xfs */
	ERESOURCE	lock;
	ERESOURCE	core;
	CACHE_MANAGER_CALLBACKS cache;
	FAST_IO_DISPATCH fast_io;
	PVOID		pnp;
};
extern struct global global;

#define FCB(file)	((struct fcb *)(file)->FsContext)
#define CCB(file)	((struct ccb *)(file)->FsContext2)
#define SP(irp)		IoGetCurrentIrpStackLocation(irp)

PVOID	fsd_alloc(SIZE_T size);			/* pagine, a zero */
void	fsd_free(PVOID p);

/* core_call.c : fn s'execute seule, sur une pile agrandie */
NTSTATUS core_run(void (*fn)(void *), void *arg);
NTSTATUS core_status(int error);

/* disk.c */
NTSTATUS disk_read(PDEVICE_OBJECT dev, ULONG sector, PVOID buf, ULONG len, ULONGLONG off);
NTSTATUS disk_mdl(PDEVICE_OBJECT dev, UCHAR major, PMDL mdl, ULONG skip, ULONG len,
		ULONGLONG off, ULONG_PTR *done);
NTSTATUS disk_ioctl(PDEVICE_OBJECT dev, ULONG code, PVOID in, ULONG in_len, PVOID out,
		ULONG out_len);
NTSTATUS lock_user_buffer(PIRP irp, ULONG len, LOCK_OPERATION op);

/* names.c */
ULONG	name_to_utf16(const char *name, ULONG len, WCHAR *out);
LONG	name_to_utf8(const WCHAR *name, ULONG chars, char *out);	/* -1 : invalide */
struct lookup {
	struct vcb		*vcb;
	struct xc_inode		*dir;
	uint64_t		dir_ino;
	const WCHAR		*name;		/* un seul nom */
	ULONG			chars;
	BOOLEAN			exact;
	uint64_t		ino;		/* resultat */
	WCHAR			found[NAME_CHARS];
	ULONG			found_chars;
};
int	lookup_name(struct lookup *l);		/* dans core_run */
void	free_indexes(struct vcb *vcb);		/* dans core_run */

/* info.c */
ULONG	attributes_of(struct vcb *vcb, struct xc_inode *ip, const struct xc_stat *st,
		uint64_t parent);		/* dans core_run */
LARGE_INTEGER nt_time(const struct xc_time *t);
ULONGLONG file_size(const struct xc_stat *st);
ULONGLONG file_allocated(const struct xc_stat *st);
void	fill_basic(const struct xc_stat *st, ULONG attributes, FILE_BASIC_INFORMATION *b);

NTSTATUS read_link(struct xc_inode *ip, char *link);	/* XC_LINK_MAX + 1 octets */
#define REPARSE_MAX	(FIELD_OFFSET(REPARSE_DATA_BUFFER, \
			SymbolicLinkReparseBuffer.PathBuffer) + 4 * XC_LINK_MAX)
ULONG	fill_reparse(const char *link, REPARSE_DATA_BUFFER *r);	/* taille */

/* volume.c : dans les trois premieres, vcb->lock est exclusif */
NTSTATUS init_fcb(struct fcb *fcb, struct vcb *vcb, enum fcb_kind kind);
void	put_fcb(struct fcb *fcb);		/* rend un fcb->opens */
struct fcb *find_fcb(struct vcb *vcb, uint64_t ino);
NTSTATUS check_volume(struct vcb *vcb);
void	dismount(struct vcb *vcb);		/* vcb->lock exclusif */
BOOLEAN	try_delete_vcb(struct vcb *vcb, LONG busy);
void	unlock_volume(struct vcb *vcb);

/* automount.c */
void	automount_start(void);

/*
 * Une fonction par IRP. Si *sent est mis a TRUE, l'IRP est en attente ou deja
 * parti ailleurs : ne plus y toucher, rendre seulement le resultat.
 */
typedef NTSTATUS handler_t(PDEVICE_OBJECT dev, PIRP irp, BOOLEAN *sent);
handler_t fsd_create, fsd_cleanup, fsd_close, fsd_read, fsd_write, fsd_directory,
	fsd_query_info, fsd_set_info, fsd_query_volume, fsd_fsctl, fsd_lock, fsd_pnp;

BOOLEAN NTAPI fast_check(PFILE_OBJECT file, PLARGE_INTEGER off, ULONG len, BOOLEAN wait,
		ULONG key, BOOLEAN reading, PIO_STATUS_BLOCK ios, PDEVICE_OBJECT dev);
BOOLEAN NTAPI fast_basic(PFILE_OBJECT file, BOOLEAN wait, PFILE_BASIC_INFORMATION buf,
		PIO_STATUS_BLOCK ios, PDEVICE_OBJECT dev);
BOOLEAN NTAPI fast_standard(PFILE_OBJECT file, BOOLEAN wait, PFILE_STANDARD_INFORMATION buf,
		PIO_STATUS_BLOCK ios, PDEVICE_OBJECT dev);
BOOLEAN NTAPI fast_network(PFILE_OBJECT file, BOOLEAN wait, PFILE_NETWORK_OPEN_INFORMATION buf,
		PIO_STATUS_BLOCK ios, PDEVICE_OBJECT dev);
BOOLEAN NTAPI cache_acquire(PVOID context, BOOLEAN wait);
VOID NTAPI cache_release(PVOID context);

#endif
