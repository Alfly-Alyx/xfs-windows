/* SPDX-License-Identifier: GPL-2.0 */
/*
 * xfsfsd.sys: XFS filesystem for Windows x64.
 *
 * Lock order: global.lock, vcb->lock, fcb->resource, fcb->paging, fcb->map_lock, core lock.
 * The location of the blocks of a file is kept in the FCB: reading, or writing over existing
 * blocks, only takes map_lock. A paging write only takes map_lock and the core lock, and
 * nobody waits for the cache while holding them.
 */
#ifndef XFSWIN_FSD_H
#define XFSWIN_FSD_H

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wpragma-pack"
#include <ntifs.h>
#include <ntdddisk.h>
#include <ntddstor.h>
#include <ntddvol.h>
#include <mountmgr.h>
#include <mountdev.h>
#include <ntiologc.h>
#pragma clang diagnostic pop
#include "xfs_core.h"

/* a function, and not a direct read: tests/fsd replaces it */
NTKERNELAPI VOID NTAPI KeQuerySystemTimePrecise(PLARGE_INTEGER time);

/* The headers are not those of Microsoft: check what matters. */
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
#define NAME_CHARS	XC_NAME_MAX	/* a byte gives at most one character */

struct extent {
	ULONGLONG	off;		/* in the file */
	ULONGLONG	len;
	LONGLONG	disk;		/* or XC_HOLE, or DELAYED */
};

/* Part written to the cache: space is counted, blocks are not chosen yet. */
#define DELAYED		(XC_HOLE - 1)

enum fcb_kind { FCB_VOLUME, FCB_DIR, FCB_FILE, FCB_LINK, FCB_OTHER };

struct vcb;

/* One of the names of a file, as long as it is open by that name. */
struct name {
	LIST_ENTRY		link;		/* fcb->names */
	LONG			refs, handles;
	BOOLEAN			deleting;	/* when the last handle is closed */
	uint64_t		parent;
	UNICODE_STRING		path;		/* names as they are on the disk */
	ULONG			len;		/* last name, in bytes; root: 0 */
	char			utf8[XC_NAME_MAX];
};

struct fcb {
	FSRTL_ADVANCED_FCB_HEADER header;	/* first: read by Windows */
	SECTION_OBJECT_POINTERS	section;
	ERESOURCE		resource, paging;
	FAST_MUTEX		mutex;
	PFILE_LOCK		lock;		/* allocated by Windows: its size varies */
	SHARE_ACCESS		share;
	enum fcb_kind		kind;
	ULONG			attributes;
	struct vcb		*vcb;
	LIST_ENTRY		link;		/* vcb->fcbs */
	LIST_ENTRY		same;		/* vcb->by_ino[]: same hash */
	LONG			opens;		/* file objects */
	LONG			handles;	/* without IRP_MJ_CLEANUP */
	LIST_ENTRY		names;
	struct xc_inode		*ip;		/* NULL: volume closed, or deleted */
	struct xc_stat		st;		/* as Windows sees it: cache included */
	ULONG			tag;		/* FCB_LINK */
	ULONGLONG		disk_size;	/* size known to the core */
	ERESOURCE		map_lock;	/* protects everything below */
	struct extent		*map;		/* paged memory, without gaps */
	ULONG			nr_map, max_map;
	BOOLEAN			mapped;
	BOOLEAN			trimmed;	/* no block after the end */
	BOOLEAN			new_times;	/* dates in st to be saved */
	BOOLEAN			deleted;
	BOOLEAN			waiting;	/* data for flush_waiting() */
	LONG64			copies;		/* see reserve_copies(); under resource */
	BOOLEAN			told_lost;	/* since the last write by a program */
	FAST_MUTEX		lost_lock;	/* protects what follows */
	NTSTATUS		lost;		/* the disk refused what the cache wrote... */
	ULONGLONG		lost_from, lost_to;	/* ...here, and it was not written since */
	BOOLEAN			lost_said;	/* to the user: a program that asks must still know */
	ULONG			refusals;	/* how many, for flush_range() */
	BOOLEAN			pinned;		/* BitLocker keeps something there: don't move it */
};

struct ccb {
	struct name		*name;		/* NULL: volume */
	struct fcb		*fcb;
	LIST_ENTRY		closing;	/* global.closes */
	BOOLEAN			delete_on_close, wrote, keep_mtime;
	UNICODE_STRING		pattern;	/* current search, in upper case */
	BOOLEAN			started, single, eof;
	BOOLEAN			trimmed;	/* see trim_by_windows() */
	BOOLEAN			no_links;	/* not shown by this search */
	uint64_t		pos;
};

struct dirindex;
struct crypt;

#define VCB_LOCKED	1	/* FSCTL_LOCK_VOLUME */
#define VCB_DISMOUNTED	2
#define VCB_REWRITTEN	4	/* written by a format tool */
#define VCB_LOST	8	/* disk gone or changed: write nothing any more */
#define VCB_HOTPLUG	16	/* disk that can be unplugged: write without waiting */

struct vcb {				/* extension of the volume device */
	struct fcb	volume;			/* open of the volume itself */
	PDEVICE_OBJECT	device, target;
	EX_RUNDOWN_REF	disk_use;		/* transfers in progress; see vol_read() */
	PVPB		vpb, spare_vpb;
	PIRP		spare_irp;		/* see spare_io() */
	PMDL		spare_mdl;
	KEVENT		spare_free;
	BOOLEAN		has_spare;
	BOOLEAN		no_memory;		/* something about the disk could not be asked */
	ERESOURCE	lock;
	ULONG		flags;
	LONG		opens, handles;
	BOOLEAN		removable;		/* see media_kept() */
	ULONG		media;
	LONG64		media_seen;
	PFILE_OBJECT	locker;
	LIST_ENTRY	link;			/* global.vcbs */
	LIST_ENTRY	fcbs;
	PLIST_ENTRY	by_ino;			/* the same ones, by inode number */
	LIST_ENTRY	notify;
	PNOTIFY_SYNC	notify_sync;
	ULONG		sector;			/* bytes per sector of the disk */
	ULONGLONG	size;
	struct xc_vol	*vol;			/* NULL if bad */
	struct xc_info	info;
	NTSTATUS	bad;			/* unreadable XFS volume */
	BOOLEAN		writable;
	BOOLEAN		has_trim, trim_on_delete;
	BOOLEAN		turns;			/* a hard disk, as far as Windows knows */
	BOOLEAN		freed;			/* blocks to tell the disk about */
	BOOLEAN		trimming;		/* it is being told; under the core lock */
	KEVENT		trim_idle;		/* it is not */
	BOOLEAN		dirty;			/* changes to be journaled */
	BOOLEAN		waiting;		/* some file is */
	BOOLEAN		closing;		/* see dismount() */
	BOOLEAN		starved;		/* a write of the cache found no memory for 5 s */
	BOOLEAN		damaged;		/* needs a repair; until the next mount */
	LONG		told, logged;		/* Windows knows that it is damaged */
	LONG		alerted;		/* alert.c, or already damaged at the mount */
	LONG		told_lost;		/* and that the journal could not be written */
	BOOLEAN		suspect;		/* see write_result() */
	BOOLEAN		unsaved;		/* dismounted before everything was written */
	LONG		announced;		/* Windows knows that it is mounted */
	volatile LONG64	reserved;		/* blocks promised to the DELAYED parts, and held */
	volatile LONG64	held;			/* blocks that a TRIM in progress keeps */
	PUCHAR		super;			/* first sector, and room to compare it with the disk */
	struct xc_range	areas[4];		/* parts that BitLocker keeps for itself */
	ULONG		nr_areas;
	ULONGLONG	coded;			/* it says that it has encrypted up to there */
	BOOLEAN		exposed;		/* and that XFS could use: never written */
	BOOLEAN		masked;			/* the first sector has a mask; see mask.c */
	PFILE_OBJECT	mask_owner;
	struct crypt	*crypt;			/* XFS inside LUKS: read-only */
	struct dirindex	*indexes;		/* under the core lock */
	BOOLEAN		shrinking;		/* resize.c: no TRIM; under the core lock */
	ULONGLONG	shrink_to;		/* ready for this size, in bytes; vcb->lock */
	ULONGLONG	proven;			/* BitLocker, if any, encrypts up to there; see grow_later() */
	ULONGLONG	grow_to;		/* waiting for that, */
	LARGE_INTEGER	grow_since;
	ULONG		grow_turn;
	ULONG		trim_turn;
};

struct global {
	PDRIVER_OBJECT	driver;
	PDEVICE_OBJECT	device;			/* \Xfs */
	ERESOURCE	lock;
	ERESOURCE	core;
	ERESOURCE	letters;	/* automount.c; taken alone */
	LIST_ENTRY	hidden;
	FAST_MUTEX	arrivals_lock;
	LIST_ENTRY	arrivals;	/* what automount.c has not looked at yet, in order */
	ULONGLONG	resizer_seen;		/* time of the last request of a program of resizer_of() */
	CACHE_MANAGER_CALLBACKS cache;
	FAST_IO_DISPATCH fast_io;
	LIST_ENTRY	vcbs;			/* under global.lock */
	LIST_ENTRY	unlocked;		/* LUKS keys that wait for a mount */
	FAST_MUTEX	unlocked_lock;
	LIST_ENTRY	closes;
	FAST_MUTEX	closes_lock;
	KEVENT		wake;
	NTSTATUS	alerted;	/* what became of the last alert; see alert.c */
	BOOLEAN		read_only;
	BOOLEAN		no_trim;		/* setting of Windows, shared with NTFS */
};
extern struct global global;

#define FCB(file)	((struct fcb *)(file)->FsContext)
#define CCB(file)	((struct ccb *)(file)->FsContext2)
#define SP(irp)		IoGetCurrentIrpStackLocation(irp)
#define ROUND_UP(x, unit)	(((ULONGLONG)(x) + (unit) - 1) & ~((ULONGLONG)(unit) - 1))

/* Kernel variable: without dllimport, the address would never be filled in. */
extern POBJECT_TYPE	*__imp_IoFileObjectType;

PVOID	fsd_alloc(SIZE_T size);			/* paged, zeroed */
void	fsd_free(PVOID p);

/* core_call.c: fn runs alone, on an expanded stack */
NTSTATUS core_run(void (*fn)(void *), void *arg);
void krt_free_owned(void *owner);	/* krt.c */
void krt_begin(void);
int krt_ready(enum xc_need need);
/* In this job, something could not be read for lack of memory. */
BOOLEAN krt_refused(void);
/* In core_run only: Windows or the reserve. */
void *calloc(size_t n, size_t size);
void free(void *p);
NTSTATUS core_status(int error);

/* bitlocker.c */
BOOLEAN	find_areas(struct vcb *vcb);
BOOLEAN	is_bitlocker_file(const UNICODE_STRING *path);
NTSTATUS read_under_bitlocker(struct vcb *vcb, PVOID buf, ULONG len, ULONGLONG off);
NTSTATUS	has_bitlocker(struct vcb *vcb, BOOLEAN *yes);
NTSTATUS	seen(NTSTATUS status, BOOLEAN *no_memory);

/* mask.c */
#define MASK_SIZE	512
struct mask_job {
	struct vcb	*vcb;
	BOOLEAN		on;
	NTSTATUS	status;
};
BOOLEAN	mask_remove(PUCHAR sector);
NTSTATUS mask_read(struct vcb *vcb, PVOID buf, ULONG len, ULONGLONG off);
NTSTATUS mask_write(struct vcb *vcb, PVOID buf, ULONG len, ULONGLONG off);
void	do_mask(void *mask_job);
NTSTATUS mask_fsctl(struct vcb *vcb, PFILE_OBJECT file, PULONG buf, ULONG in_len, ULONG out_len,
		    PULONG_PTR done);
void	mask_cleanup(struct vcb *vcb, PFILE_OBJECT file);

/* luks.c */
struct crypt *luks_claim(PDEVICE_OBJECT device, const UCHAR *first);
NTSTATUS luks_read(struct crypt *c, PDEVICE_OBJECT dev, ULONG sector, PVOID buf, ULONG len,
		   ULONGLONG off);
ULONGLONG luks_length(const struct crypt *c);
void	luks_erase(struct crypt *c);
void	luks_free(struct crypt *c);
void	luks_forget(PFILE_OBJECT owner);
NTSTATUS luks_unlock(PIRP irp, PIO_STACK_LOCATION sp);
NTSTATUS luks_look(PIRP irp, PIO_STACK_LOCATION sp);
struct vcb *mounted_on(PDEVICE_OBJECT device);
void	luks_start(void);

/* disk.c */
void		log_damaged(struct vcb *vcb);
/* alert.c */
void		alert_windows(struct vcb *vcb);
void		tell_lost(struct vcb *vcb, PUNICODE_STRING path);
NTSTATUS disk_read(PDEVICE_OBJECT dev, ULONG sector, PVOID buf, ULONG len, ULONGLONG off);
NTSTATUS disk_mdl(PDEVICE_OBJECT dev, UCHAR major, PMDL mdl, ULONG skip, ULONG len,
		ULONGLONG off, ULONG_PTR *done);
NTSTATUS disk_ioctl(PDEVICE_OBJECT dev, ULONG code, PVOID in, ULONG in_len, PVOID out,
		ULONG out_len);
NTSTATUS vol_buf(struct vcb *vcb, UCHAR major, PVOID buf, ULONG len, ULONGLONG off);
BOOLEAN	spare_init(struct vcb *vcb);	/* requests kept for the lack of memory */
void	spare_free(struct vcb *vcb);
NTSTATUS media_count(struct vcb *vcb, PULONG count);
BOOLEAN	media_kept(struct vcb *vcb);		/* with vcb->disk_use */
BOOLEAN	vol_kept(struct vcb *vcb);
/* The same for the disk of a volume: STATUS_NO_SUCH_DEVICE once it has left. */
NTSTATUS vol_read(struct vcb *vcb, ULONG sector, PVOID buf, ULONG len, ULONGLONG off);
NTSTATUS vol_mdl(struct vcb *vcb, UCHAR major, PMDL mdl, ULONG skip, ULONG len,
		 ULONGLONG off, ULONG_PTR *done);
NTSTATUS vol_ioctl(struct vcb *vcb, ULONG code, PVOID in, ULONG in_len, PVOID out,
		   ULONG out_len);
NTSTATUS vol_write(struct vcb *vcb, PVOID buf, ULONG len, ULONGLONG off);
NTSTATUS vol_flush(struct vcb *vcb);
NTSTATUS write_result(struct vcb *vcb, NTSTATUS status);	/* up to DISPATCH_LEVEL */
NTSTATUS lock_user_buffer(PIRP irp, ULONG len, LOCK_OPERATION op);

/* names.c */
ULONG	name_to_utf16(const char *name, ULONG len, WCHAR *out);
LONG	name_to_utf8(const WCHAR *name, ULONG chars, char *out);	/* -1: invalid */
BOOLEAN	same_name(const WCHAR *a, const WCHAR *b, ULONG chars);
struct lookup {
	struct vcb		*vcb;
	struct xc_inode		*dir;
	uint64_t		dir_ino;
	const WCHAR		*name;		/* one name only */
	ULONG			chars;
	BOOLEAN			exact;
	uint64_t		ino;		/* result */
	WCHAR			found[NAME_CHARS];
	ULONG			found_chars;
};
int	lookup_name(struct lookup *l);		/* in core_run */
void	free_indexes(struct vcb *vcb);		/* in core_run */
/* A name was just added to the directory, or removed. In core_run. */
void	index_add(struct vcb *vcb, uint64_t dir, const char *name, ULONG len, uint64_t ino);
void	index_remove(struct vcb *vcb, uint64_t dir, const char *name, ULONG len);

/* info.c */
ULONG	attributes_of(struct vcb *vcb, struct xc_inode *ip, const struct xc_stat *st,
		uint64_t parent, ULONG *tag);	/* in core_run */
LARGE_INTEGER nt_time(const struct xc_time *t);
void	from_nt_time(LONGLONG nt, struct xc_time *t);
void	time_now(struct xc_time *t);
ULONGLONG file_size(const struct xc_stat *st);
ULONGLONG file_allocated(const struct xc_stat *st);
void	fill_basic(const struct xc_stat *st, ULONG attributes, FILE_BASIC_INFORMATION *b);

/* link.c */
#define REPARSE_MAX	(FIELD_OFFSET(REPARSE_DATA_BUFFER, \
			SymbolicLinkReparseBuffer.PathBuffer) + 4 * XC_LINK_MAX + 64)
/* In core_run. r: REPARSE_MAX zeroed bytes. */
int	read_reparse(struct xc_inode *ip, REPARSE_DATA_BUFFER *r, ULONG *size);
NTSTATUS set_reparse(struct vcb *vcb, PFILE_OBJECT file, const REPARSE_DATA_BUFFER *r,
		ULONG len);
NTSTATUS delete_reparse(struct vcb *vcb, PFILE_OBJECT file, ULONG tag);

/* map.c: location of the blocks. map_lock exclusive, except find_extent (shared). */
struct extent *find_extent(struct fcb *fcb, ULONGLONG pos);
NTSTATUS map_set(struct fcb *fcb, ULONGLONG off, ULONGLONG len, LONGLONG disk);
/* Read the location of [off, end[, aligned to blocks. In core_run. */
NTSTATUS map_load(struct fcb *fcb, struct xc_inode *ip, ULONGLONG off, ULONGLONG end);
/* Forget everything after off, aligned to blocks. */
void	map_cut(struct fcb *fcb, ULONGLONG off);

/* read.c */
void	start_cache(struct fcb *fcb, PFILE_OBJECT file);	/* fcb->resource exclusive */

/* async.c */
#define MAX_TRANSFER	(1U << 20)
BOOLEAN	start_transfer(struct fcb *fcb, PIRP irp, ULONGLONG off, ULONG len, BOOLEAN writing);

/* write.c */
/* fcb->map_lock shared; the blocks have their place */
NTSTATUS overwrite(struct fcb *fcb, PMDL mdl, ULONGLONG off, ULONG len);
NTSTATUS write_direct(struct fcb *fcb, PMDL mdl, ULONGLONG off, ULONG len);
void	set_sizes(struct fcb *fcb, ULONGLONG size);
/* fcb->resource exclusive */
NTSTATUS set_file_size(struct fcb *fcb, PFILE_OBJECT file, ULONGLONG size, BOOLEAN mapping);
NTSTATUS flush_file(struct fcb *fcb, BOOLEAN asked);
NTSTATUS flush_range(struct fcb *fcb, ULONGLONG off, ULONG len, ULONG refusals);
void tell_lost_file(struct fcb *fcb, PUNICODE_STRING path);
NTSTATUS flush_volume(struct vcb *vcb, BOOLEAN last, BOOLEAN asked);	/* vcb->lock exclusive */
NTSTATUS commit(struct vcb *vcb, BOOLEAN to_disk);
BOOLEAN	map_room(struct fcb *fcb, ULONG nr);	/* that many more parts: map_set() can't fail */
void	refresh_stat(struct fcb *fcb);		/* in core_run */
void	update_free(struct vcb *vcb);		/* in core_run */
LONG64	spare_blocks(struct vcb *vcb);
ULONGLONG free_for_users(struct vcb *vcb);
BOOLEAN	room_for(struct vcb *vcb, LONG64 promised);
BOOLEAN	save_times(struct fcb *fcb);
int	read_for_core(void *ctx, void *buf, uint32_t len, uint64_t off);
int	write_for_core(void *ctx, const void *buf, uint32_t len, uint64_t off);
int	flush_for_core(void *ctx);
NTSTATUS background_start(void);

/* change.c: vcb->lock exclusive */
struct make {			/* create a file or a directory, in core_run */
	struct vcb	*vcb;
	uint64_t	dir;
	const char	*name;
	ULONG		len;
	BOOLEAN		is_dir;
	const char	*target;	/* symbolic link */
	struct xc_inode	*ip;		/* result */
};
int	make_inode(struct make *m);
/* The directory, through its own handle if it is open. In core_run. */
int	get_inode(struct vcb *vcb, uint64_t ino, struct xc_inode **ip, struct fcb **fcb);
void	put_inode(struct xc_inode *ip, struct fcb *fcb);
ULONG	dos_attributes(struct xc_inode *ip);
BOOLEAN	dir_is_fixed(struct vcb *vcb, uint64_t dir);
int	set_dos_attributes(struct xc_inode *ip, struct xc_stat *st, ULONG attributes);
NTSTATUS delete_name(struct fcb *fcb, struct name *name, PFILE_OBJECT file);
void	report(struct vcb *vcb, const UNICODE_STRING *path, ULONG filter, ULONG action);
void	put_name(struct name *name);

BOOLEAN	same_disk(struct vcb *vcb);		/* volume.c, in core_run */

/* volume.c: in the first three, vcb->lock is exclusive */
NTSTATUS init_fcb(struct fcb *fcb, struct vcb *vcb, enum fcb_kind kind);
void uninit_fcb(struct fcb *fcb);
void purge_file(struct fcb *fcb, ULONGLONG from, ULONGLONG size, LONGLONG until);
LONGLONG soon(void);
void	put_fcb(struct fcb *fcb);		/* gives back one fcb->opens */
struct fcb *find_fcb(struct vcb *vcb, uint64_t ino);
void	list_fcb(struct fcb *fcb);
void	unlist_fcb(struct fcb *fcb);
NTSTATUS check_volume(struct vcb *vcb);
BOOLEAN	in_doubt(struct vcb *vcb);
void	dismount(struct vcb *vcb);		/* vcb->lock exclusive */
void	try_delete_vcb(struct vcb *vcb, LONG busy);
void	release_vcb(struct vcb *vcb);
void	delete_unused_vcbs(void);
void	unlock_volume(struct vcb *vcb);
void	finish_close(struct ccb *ccb);		/* create.c, vcb->lock exclusive */

NTSTATUS load_map(struct fcb *fcb);		/* create.c */

/* space.c */
BOOLEAN	disk_has_trim(PDEVICE_OBJECT dev);
BOOLEAN	disk_turns(PDEVICE_OBJECT dev);
NTSTATUS trim_by_windows(struct vcb *vcb, struct ccb *ccb);
NTSTATUS trim_for_windows(struct vcb *vcb, PIRP irp, PIO_STACK_LOCATION sp, BOOLEAN *mine);
void	trim_freed(struct vcb *vcb);		/* without locks */
NTSTATUS space_fsctl(struct vcb *vcb, PIRP irp, PIO_STACK_LOCATION sp);

/* resize.c */
#ifndef IOCTL_VOLUME_PREPARE_FOR_SHRINK
#define IOCTL_VOLUME_PREPARE_FOR_SHRINK	0x56C05C	/* ntddvol.h: the new size, in bytes */
#endif
enum resizer { RESIZER_NONE, RESIZER_DISKS, RESIZER_DEFRAG, RESIZER_VERACRYPT };
enum resizer program_of(PIRP irp);	/* a program that resizes volumes, */
BOOLEAN	optimizes(PIRP irp);			/* one that optimizes them */
PCWSTR	name_for(PIRP irp);			/* the one of the filesystem */
enum resizer resizer_of(PIRP irp);	/* and that is doing it now: it only knows NTFS */
void	grow_later(struct vcb *vcb);		/* without locks */
NTSTATUS smallest_size(struct vcb *vcb, ULONGLONG *bytes);
NTSTATUS resize_fsctl(struct vcb *vcb, PIRP irp, PIO_STACK_LOCATION sp);

/*
 * Only in the builds of tests/vm (make TRACE=1): what the driver does, on the debug port of
 * QEMU. It works until the machine stops. NULL: a sign of life.
 */
#ifdef XFSWIN_TRACE
static inline void
trace(const char *what, ULONG code)
{
	const char	*c = what ? what : ".";
	int		i;

#define PUT(x)	__asm__ volatile("outb %0, $0xe9" : : "a"((UCHAR)(x)))
	if (what)
		PUT('\n');
	for (; *c; c++)
		PUT(*c);
	if (what)
		PUT(' ');
	for (i = 28; what && i >= 0; i -= 4)
		PUT("0123456789abcdef"[code >> i & 15]);
	if (what)
		PUT(' ');
#undef PUT
}
#else
#define trace(what, code)	((void)0)
#endif

/* stats.c: 0 to 27, the requests of Windows; then: */
enum { STAT_CORE_WAIT = 28, STAT_CORE, STAT_COMMIT, STAT_READ, STAT_WRITE, STAT_FLUSH, STAT_IOCTL,
	STAT_PAGING, STAT_COUNT };
#ifdef XFSWIN_STATS
ULONGLONG stat_now(void);
void	stat_add(ULONG what, ULONGLONG since);
void	stat_save(void);
#define STAT_BEGIN(name)	ULONGLONG name = stat_now()
#define STAT_END(what, name)	stat_add(what, name)
#else
#define STAT_BEGIN(name)	((void)0)
#define STAT_END(what, name)	((void)0)
#define stat_save()		((void)0)
#endif

/* automount.c */
void	automount_start(void);

/*
 * One function per IRP. If *sent is set to TRUE, the IRP is pending or already gone
 * elsewhere: do not touch it any more, only return the result.
 */
typedef NTSTATUS handler_t(PDEVICE_OBJECT dev, PIRP irp, BOOLEAN *sent);
handler_t fsd_create, fsd_cleanup, fsd_close, fsd_read, fsd_write, fsd_directory,
	fsd_query_info, fsd_set_info, fsd_query_volume, fsd_fsctl, fsd_lock, fsd_pnp,
	fsd_set_volume, fsd_flush, fsd_shutdown;

BOOLEAN NTAPI fast_prepare(PFILE_OBJECT file, PLARGE_INTEGER off, ULONG len, ULONG key, PMDL *mdl,
			   PIO_STATUS_BLOCK ios, PDEVICE_OBJECT dev);
BOOLEAN NTAPI fast_written(PFILE_OBJECT file, PLARGE_INTEGER off, PMDL mdl, PDEVICE_OBJECT dev);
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
