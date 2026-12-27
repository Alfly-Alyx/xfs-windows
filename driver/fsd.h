/* SPDX-License-Identifier: GPL-2.0 */
/*
 * openxfs.sys : systeme de fichiers XFS pour Windows x64.
 *
 * Ordre des verrous : global.lock, vcb->lock, fcb->resource, fcb->paging,
 * fcb->map_lock, verrou du coeur. L'emplacement des blocs d'un fichier est garde
 * dans le FCB : lire, ou ecrire par-dessus des blocs existants, ne demande que
 * map_lock. Une ecriture de page ne prend que map_lock et le verrou du coeur, et
 * personne n'attend le cache en les tenant.
 */
#ifndef OPENXFS_FSD_H
#define OPENXFS_FSD_H

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wpragma-pack"
#include <ntifs.h>
#include <ntdddisk.h>
#include <ntddstor.h>
#include <mountmgr.h>
#include <mountdev.h>
#pragma clang diagnostic pop
#include "xfs_core.h"

/* une fonction, et non une lecture directe : tests/fsd la remplace */
NTKERNELAPI VOID NTAPI KeQuerySystemTimePrecise(PLARGE_INTEGER time);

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
	LONGLONG	disk;		/* ou XC_HOLE, ou DELAYED */
};

/* Partie ecrite dans le cache : place comptee, blocs pas encore choisis. */
#define DELAYED		(XC_HOLE - 1)

enum fcb_kind { FCB_VOLUME, FCB_DIR, FCB_FILE, FCB_LINK, FCB_OTHER };

struct vcb;

/* Un des noms d'un fichier, tant qu'il est ouvert par ce nom. */
struct name {
	LIST_ENTRY		link;		/* fcb->names */
	LONG			refs, handles;
	BOOLEAN			deleting;	/* a la fermeture de la derniere poignee */
	uint64_t		parent;
	UNICODE_STRING		path;		/* noms tels qu'ils sont sur le disque */
	ULONG			len;		/* dernier nom, en octets ; racine : 0 */
	char			utf8[XC_NAME_MAX];
};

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
	LIST_ENTRY		names;
	struct xc_inode		*ip;		/* NULL : volume ferme, ou supprime */
	struct xc_stat		st;		/* vue de Windows : cache compris */
	ULONG			tag;		/* FCB_LINK */
	ULONGLONG		disk_size;	/* taille connue du coeur */
	ERESOURCE		map_lock;	/* protege tout ce qui suit */
	struct extent		*map;		/* memoire paginee, sans trou */
	ULONG			nr_map, max_map;
	BOOLEAN			mapped;
	BOOLEAN			trimmed;	/* aucun bloc apres la fin */
	BOOLEAN			new_times;	/* dates de st a enregistrer */
	BOOLEAN			deleted;
};

struct ccb {
	struct name		*name;		/* NULL : volume */
	struct fcb		*fcb;
	LIST_ENTRY		closing;	/* global.closes */
	BOOLEAN			delete_on_close, wrote, keep_mtime;
	UNICODE_STRING		pattern;	/* recherche en cours, en majuscules */
	BOOLEAN			started, single, eof;
	uint64_t		pos;
};

struct dirindex;

#define VCB_LOCKED	1	/* FSCTL_LOCK_VOLUME */
#define VCB_DISMOUNTED	2
#define VCB_REWRITTEN	4	/* ecrit par un outil de formatage */
#define VCB_LOST	8	/* disque parti ou change : ne plus rien ecrire */
#define VCB_HOTPLUG	16	/* disque qu'on peut arracher : ecrire sans attendre */

struct vcb {				/* extension du peripherique de volume */
	struct fcb	volume;			/* ouverture du volume lui-meme */
	PDEVICE_OBJECT	device, target;
	PVPB		vpb, spare_vpb;
	ERESOURCE	lock;
	ULONG		flags;
	LONG		opens, handles;
	PFILE_OBJECT	locker;
	LIST_ENTRY	link;			/* global.vcbs */
	LIST_ENTRY	fcbs;
	LIST_ENTRY	notify;
	PNOTIFY_SYNC	notify_sync;
	ULONG		sector;			/* octets par secteur du disque */
	ULONGLONG	size;
	struct xc_vol	*vol;			/* NULL si bad */
	struct xc_info	info;
	NTSTATUS	bad;			/* volume XFS illisible */
	BOOLEAN		writable;
	BOOLEAN		has_trim, trim_on_delete;
	BOOLEAN		dirty;			/* modifications a journaliser */
	volatile LONG64	reserved;		/* blocs promis aux parties DELAYED */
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
	LIST_ENTRY	vcbs;			/* sous global.lock */
	LIST_ENTRY	closes;
	FAST_MUTEX	closes_lock;
	KEVENT		wake;
	BOOLEAN		read_only;
	BOOLEAN		no_trim;		/* reglage de Windows, commun a NTFS */
};
extern struct global global;

#define FCB(file)	((struct fcb *)(file)->FsContext)
#define CCB(file)	((struct ccb *)(file)->FsContext2)
#define SP(irp)		IoGetCurrentIrpStackLocation(irp)
#define ROUND_UP(x, unit)	(((ULONGLONG)(x) + (unit) - 1) & ~((ULONGLONG)(unit) - 1))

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
NTSTATUS disk_write(PDEVICE_OBJECT dev, PVOID buf, ULONG len, ULONGLONG off);
NTSTATUS disk_flush(PDEVICE_OBJECT dev);
NTSTATUS lock_user_buffer(PIRP irp, ULONG len, LOCK_OPERATION op);

/* names.c */
ULONG	name_to_utf16(const char *name, ULONG len, WCHAR *out);
LONG	name_to_utf8(const WCHAR *name, ULONG chars, char *out);	/* -1 : invalide */
BOOLEAN	same_name(const WCHAR *a, const WCHAR *b, ULONG chars);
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
/* Un nom vient d'etre ajoute au dossier, ou retire. Dans core_run. */
void	index_add(struct vcb *vcb, uint64_t dir, const char *name, ULONG len, uint64_t ino);
void	index_remove(struct vcb *vcb, uint64_t dir, const char *name, ULONG len);

/* info.c */
ULONG	attributes_of(struct vcb *vcb, struct xc_inode *ip, const struct xc_stat *st,
		uint64_t parent, ULONG *tag);	/* dans core_run */
LARGE_INTEGER nt_time(const struct xc_time *t);
void	from_nt_time(LONGLONG nt, struct xc_time *t);
void	time_now(struct xc_time *t);
ULONGLONG file_size(const struct xc_stat *st);
ULONGLONG file_allocated(const struct xc_stat *st);
void	fill_basic(const struct xc_stat *st, ULONG attributes, FILE_BASIC_INFORMATION *b);

/* link.c */
#define REPARSE_MAX	(FIELD_OFFSET(REPARSE_DATA_BUFFER, \
			SymbolicLinkReparseBuffer.PathBuffer) + 4 * XC_LINK_MAX)
/* Dans core_run. r : REPARSE_MAX octets a zero. */
int	read_reparse(struct xc_inode *ip, REPARSE_DATA_BUFFER *r, ULONG *size);
NTSTATUS set_reparse(struct vcb *vcb, PFILE_OBJECT file, const REPARSE_DATA_BUFFER *r,
		ULONG len);
NTSTATUS delete_reparse(struct vcb *vcb, PFILE_OBJECT file, ULONG tag);

/* map.c : emplacement des blocs. map_lock exclusif, sauf find_extent (partage). */
struct extent *find_extent(struct fcb *fcb, ULONGLONG pos);
NTSTATUS map_set(struct fcb *fcb, ULONGLONG off, ULONGLONG len, LONGLONG disk);
/* Lire l'emplacement de [off, end[, aligne sur les blocs. Dans core_run. */
NTSTATUS map_load(struct fcb *fcb, struct xc_inode *ip, ULONGLONG off, ULONGLONG end);
/* Oublier tout ce qui suit off, aligne sur les blocs. */
void	map_cut(struct fcb *fcb, ULONGLONG off);

/* write.c */
NTSTATUS write_direct(struct fcb *fcb, PMDL mdl, ULONGLONG off, ULONG len);
void	set_sizes(struct fcb *fcb, ULONGLONG size);
/* fcb->resource exclusif */
NTSTATUS set_file_size(struct fcb *fcb, PFILE_OBJECT file, ULONGLONG size);
NTSTATUS flush_file(struct fcb *fcb);
NTSTATUS flush_volume(struct vcb *vcb);		/* vcb->lock exclusif */
NTSTATUS commit(struct vcb *vcb, BOOLEAN to_disk);
void	refresh_stat(struct fcb *fcb);		/* dans core_run */
void	update_free(struct vcb *vcb);		/* dans core_run */
void	save_times(struct fcb *fcb);
int	read_for_core(void *ctx, void *buf, uint32_t len, uint64_t off);
int	write_for_core(void *ctx, const void *buf, uint32_t len, uint64_t off);
int	flush_for_core(void *ctx);
NTSTATUS background_start(void);

/* change.c : vcb->lock exclusif */
struct make {			/* creer un fichier ou un dossier, dans core_run */
	struct vcb	*vcb;
	uint64_t	dir;
	const char	*name;
	ULONG		len;
	BOOLEAN		is_dir;
	const char	*target;	/* lien symbolique */
	struct xc_inode	*ip;		/* resultat */
};
int	make_inode(struct make *m);
/* Le dossier, par sa propre poignee s'il est ouvert. Dans core_run. */
int	get_inode(struct vcb *vcb, uint64_t ino, struct xc_inode **ip, struct fcb **fcb);
void	put_inode(struct xc_inode *ip, struct fcb *fcb);
ULONG	dos_attributes(struct xc_inode *ip);
int	set_dos_attributes(struct xc_inode *ip, struct xc_stat *st, ULONG attributes);
NTSTATUS delete_name(struct fcb *fcb, struct name *name, PFILE_OBJECT file);
void	report(struct vcb *vcb, const UNICODE_STRING *path, ULONG filter, ULONG action);
void	put_name(struct name *name);

BOOLEAN	same_disk(struct vcb *vcb);		/* volume.c, dans core_run */

/* volume.c : dans les trois premieres, vcb->lock est exclusif */
NTSTATUS init_fcb(struct fcb *fcb, struct vcb *vcb, enum fcb_kind kind);
void	put_fcb(struct fcb *fcb);		/* rend un fcb->opens */
struct fcb *find_fcb(struct vcb *vcb, uint64_t ino);
NTSTATUS check_volume(struct vcb *vcb);
void	dismount(struct vcb *vcb);		/* vcb->lock exclusif */
BOOLEAN	try_delete_vcb(struct vcb *vcb, LONG busy);
void	unlock_volume(struct vcb *vcb);
void	finish_close(struct ccb *ccb);		/* create.c, vcb->lock exclusif */

NTSTATUS load_map(struct fcb *fcb);		/* create.c */

/* space.c */
BOOLEAN	disk_has_trim(PDEVICE_OBJECT dev);
void	trim_freed(struct vcb *vcb);		/* dans core_run */
NTSTATUS space_fsctl(struct vcb *vcb, PIRP irp, PIO_STACK_LOCATION sp);

/* automount.c */
void	automount_start(void);

/*
 * Une fonction par IRP. Si *sent est mis a TRUE, l'IRP est en attente ou deja
 * parti ailleurs : ne plus y toucher, rendre seulement le resultat.
 */
typedef NTSTATUS handler_t(PDEVICE_OBJECT dev, PIRP irp, BOOLEAN *sent);
handler_t fsd_create, fsd_cleanup, fsd_close, fsd_read, fsd_write, fsd_directory,
	fsd_query_info, fsd_set_info, fsd_query_volume, fsd_fsctl, fsd_lock, fsd_pnp,
	fsd_set_volume, fsd_flush, fsd_shutdown;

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
