/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Access to an XFS volume with libxfs. The same code is used in the driver and, for the
 * tests, in an ordinary program (tests/core_dump.c).
 *
 * The caller guarantees that only one function runs at a time, unless noted otherwise.
 * Errors are negative; xc_error() classifies them.
 */
#ifndef XFSWIN_CORE_H
#define XFSWIN_CORE_H

#include <stdbool.h>
#include <stdint.h>

#define XC_NAME_MAX	255	/* bytes, without a final zero */
#define XC_LINK_MAX	1024
#define XC_HOLE		(-1LL)

enum xc_error {
	XC_OK,
	XC_NOT_XFS,		/* another filesystem, or none */
	XC_DIRTY,		/* journal that the core can't replay */
	XC_UNSUPPORTED,
	XC_CORRUPT,
	XC_IO,
	XC_NO_MEMORY,
	XC_NOT_FOUND,
	XC_INVALID,
	XC_NO_SPACE,
	XC_EXISTS,
	XC_NOT_EMPTY,
	XC_READ_ONLY,
	XC_DENIED,		/* file protected by chattr */
	XC_TOO_BIG,
	XC_BUSY,		/* something in the way can't be moved */
};
enum xc_error xc_error(int error);

struct xc_vol;
struct xc_inode;

struct xc_info {
	uint8_t		uuid[16];
	char		label[13];
	uint32_t	block_size;
	uint32_t	sector_size;
	uint64_t	total_blocks;	/* without the journal */
	uint64_t	size;		/* bytes, with it */
	uint64_t	free_blocks;
	uint64_t	root_ino;
};

struct xc_time {
	int64_t		sec;		/* since 1970, UTC */
	uint32_t	nsec;
};

struct xc_stat {
	uint64_t	ino;
	uint32_t	mode;		/* Linux values */
	uint32_t	nlink;
	uint32_t	uid, gid;
	uint64_t	size;
	uint64_t	allocated;	/* bytes in use, attributes included */
	struct xc_time	atime, mtime, ctime;
	struct xc_time	crtime;		/* zero in v4 */
	int		shared;		/* blocks that may be shared with another file */
	int		fixed;		/* chattr +i or +a: every change is refused */
};

#define XC_IFMT		0170000
#define XC_IFREG	0100000
#define XC_IFDIR	0040000
#define XC_IFLNK	0120000

/* Only once per load: libxfs keeps static lists. */
int xc_init(void);
void xc_exit(void);

/* Volume to read. read() returns 0 if the len bytes were read. */
struct xc_disk {
	int		(*read)(void *ctx, void *buf, uint32_t len, uint64_t off);
	void		*ctx;
	uint64_t	size;		/* bytes */
	/* Writable volume; NULL: read-only. 0: success. */
	int		(*write)(void *ctx, const void *buf, uint32_t len, uint64_t off);
	int		(*flush)(void *ctx);	/* flush the disk cache */
	/* The volume is damaged: xfs_repair is needed. Can be NULL, can be called again. */
	void		(*damaged)(void *ctx);
};

/*
 * Nothing is written to the disk: if the journal must be replayed, this is done in memory,
 * and *replayed is set to 1.
 */
int xc_mount(const struct xc_disk *disk, struct xc_vol **volp, int *replayed);
/* Error: the volume is abandoned, the next mount will replay the journal. */
int xc_umount(struct xc_vol *vol);

/* Set by the driver: frees what malloc() gave while libxfs_owner had this value. */
extern void (*xc_free_owned)(void *owner);
/*
 * Set by the driver. 0: too little memory is left for an operation to reach its end, and the
 * functions below return -ENOMEM without having changed anything.
 */
enum xc_need {
	XC_TO_READ,
	XC_TO_CHANGE,
	XC_TO_FINISH,		/* nobody can be told that it failed */
	XC_TO_KEEP,		/* one more change before the next commit */
};
extern int (*xc_can_begin)(enum xc_need need);
/* Memory that the next commit of all volumes will ask for, besides its own buffers. */
extern uint64_t xc_commit_needs;
/* Set by malloc() when it refuses: this is then the error of an abandoned volume. */
extern bool xc_no_memory;
void xc_get_info(struct xc_vol *vol, struct xc_info *info);

int xc_iget(struct xc_vol *vol, uint64_t ino, struct xc_inode **ipp);
void xc_iput(struct xc_inode *ip);
void xc_getattr(struct xc_inode *ip, struct xc_stat *st);

/*
 * Position on the volume of byte `off` of the file, or XC_HOLE if this part reads as zeros.
 * *len: contiguous length, from 1 to len.
 */
int xc_map(struct xc_inode *ip, uint64_t off, uint64_t *len, int64_t *disk);

int xc_lookup(struct xc_inode *dir, const char *name, unsigned int len,
		uint64_t *ino);

/*
 * Calls emit() for each entry starting at *pos, "." and ".." included. If emit() returns 0,
 * the entry is not consumed and xc_readdir() returns. *pos is 0 at the start; *eof is set to
 * 1 after the last entry.
 */
typedef int (*xc_emit_t)(void *ctx, const char *name, unsigned int len,
		uint64_t ino, uint64_t pos);
int xc_readdir(struct xc_inode *dir, uint64_t *pos, int *eof, xc_emit_t emit,
		void *ctx);

/* buf: XC_LINK_MAX + 1 bytes, ended by a zero */
int xc_readlink(struct xc_inode *ip, char *buf);

/*
 * Changes, if struct xc_disk has a write function. They stay in memory until xc_commit(), or
 * until the batch becomes large: a power cut then leaves the volume as it was after a whole
 * batch. An error during an operation abandons the volume, whose disk stays consistent.
 */
int xc_writable(struct xc_vol *vol);
int xc_commit(struct xc_vol *vol);
/*
 * on: the start of the disk (superblock, headers of the first group) stays in memory and in the journal,
 * whatever is committed. off: it goes to its place.
 */
int xc_hold_start(struct xc_vol *vol, bool on);

struct xc_owner {
	uint32_t	uid, gid;
};
/* mode: type (file, directory) and rights. *ipp: to be given back with xc_iput(). */
int xc_create(struct xc_inode *dir, const char *name, unsigned int len,
		uint32_t mode, const struct xc_owner *owner,
		struct xc_inode **ipp);
/* File, link or empty directory; its blocks are freed with its last name. */
int xc_remove(struct xc_inode *dir, const char *name, unsigned int len);
/* An existing target is replaced, if it is of the same kind. */
int xc_rename(struct xc_inode *from, const char *name, unsigned int len,
		struct xc_inode *to, const char *newname, unsigned int newlen);
/*
 * Give blocks to this part of the file, whose whole content the caller writes right away
 * (xc_map() tells where), before any other changing call. The size grows if needed. Blocks
 * shared with another file are replaced by new ones: the caller first reads what it wants to
 * keep. Neither xc_allocate() nor xc_truncate() touch the dates: see xc_setattr().
 * promised: blocks of xc_set_promises() that were kept for this very part, or XC_ALL_PROMISED if it
 * already has its place.
 */
#define XC_ALL_PROMISED	(1ULL << 62)
int xc_allocate(struct xc_inode *ip, uint64_t off, uint64_t len, uint64_t promised);
/*
 * *blocks: how many are promised to contents that will be written later. Nothing else takes them,
 * nor margin more, so that these writes find their place on a full volume.
 */
void xc_set_promises(struct xc_vol *vol, const volatile int64_t *blocks, uint64_t margin);
/* 1 if a part of these bytes uses the blocks of another file too: writing there takes new ones */
int xc_is_shared(struct xc_inode *ip, uint64_t off, uint64_t len);
int xc_truncate(struct xc_inode *ip, uint64_t size);
/*
 * After xc_allocate(), before any other changing call: the disk refused the content. This part
 * of the file has no blocks any more, and the size goes back to size if it is larger.
 */
int xc_take_back(struct xc_inode *ip, uint64_t off, uint64_t len, uint64_t size);

int xc_symlink(struct xc_inode *dir, const char *name, unsigned int len,
		const char *target, const struct xc_owner *owner,
		struct xc_inode **ipp);
/* 0 if a file, directory or link with a name of this length can be created. */
int xc_has_room(struct xc_inode *dir, unsigned int len);
/* One more name for a file or a link. */
int xc_link(struct xc_inode *ip, struct xc_inode *dir, const char *name,
		unsigned int len);

#define XC_SET_MODE	1	/* rights only */
#define XC_SET_ATIME	2
#define XC_SET_MTIME	4
#define XC_SET_CTIME	8
#define XC_SET_CRTIME	16
int xc_set_label(struct xc_vol *vol, const char *label);	/* at most 12 bytes */
int xc_setattr(struct xc_inode *ip, const struct xc_stat *st, unsigned int what);

/*
 * xc_iget() returns a copy each time. After a change made through another copy of the same
 * inode, read this one again before using it.
 */
int xc_refresh(struct xc_inode *ip);

/* "user." extended attributes; *len: room, then size. NULL buf: remove. */
int xc_getxattr(struct xc_inode *ip, const char *name, void *buf,
		unsigned int *len);
int xc_setxattr(struct xc_inode *ip, const char *name, const void *buf,
		unsigned int len);

/* --- Size of the volume --- */

/* Larger; disk: size of the partition, in bytes. The new size can be rounded down. */
int xc_grow(struct xc_vol *vol, uint64_t bytes, uint64_t disk);
/* The smallest size that is likely to work now. */
int xc_smallest(struct xc_vol *vol, uint64_t *bytes);

/*
 * Smaller. After xc_shrink_begin(), nothing new goes to the part that will be cut. Then, until
 * xc_shrink_find() returns 0: if it returns 1 and gives a file, xc_shrink_move() changes this file.
 * Other changes can take place between these calls, and a power cut at any time only leaves a volume
 * of the old size. xc_shrink_commit() then changes the size. An error: nothing is lost, and
 * xc_shrink_end() gives up.
 *
 * changed(): another copy of this inode must be read again; inside xc_shrink_move().
 */
struct xc_moved {
	uint64_t	ino, new_ino;	/* the file, and its number from now on */
	uint64_t	off, len;	/* the part of its content that has a new place */
};
#define XC_SHRINK_PIECES	256		/* at most, for each call */
int xc_shrink_begin(struct xc_vol *vol, uint64_t bytes,
		void (*changed)(void *ctx, uint64_t ino, uint64_t new_ino), void *ctx);
int xc_shrink_find(struct xc_vol *vol, uint64_t *ino);
int xc_shrink_move(struct xc_vol *vol, struct xc_moved *moved);
int xc_shrink_commit(struct xc_vol *vol, uint64_t disk);
void xc_shrink_end(struct xc_vol *vol);
/* The same open file, under another number. */
int xc_renumber(struct xc_inode *ip, uint64_t ino);

/*
 * The disk refused the journal, so nothing more is written until the next mount: a file that was
 * getting longer, for a program that is told of the failure, has its old size again.
 */
void xc_forget_growth(struct xc_inode *ip, uint64_t size);

/* --- Free space and moves --- */

/* First free part starting at *off (bytes of the volume); zero *len: none. */
int xc_next_free(struct xc_vol *vol, uint64_t *off, uint64_t *len);
/*
 * The same, but only what xc_move() can give: a nearly full allocation group keeps its last free
 * blocks for its trees. room: zeroed before the first call.
 */
struct xc_room {
	int		known;
	uint32_t	agno;
	uint64_t	left;		/* blocks */
};
int xc_next_movable(struct xc_vol *vol, uint64_t *off, uint64_t *len, struct xc_room *room);

/*
 * Put this part of the file, in one piece, at position disk of the volume. These blocks must
 * have been free since a batch that is already journaled, and the caller has copied the
 * content there. Hole or reserved blocks: XC_INVALID; room taken: XC_EXISTS.
 */
int xc_move(struct xc_inode *ip, uint64_t off, uint64_t len, uint64_t disk);

struct xc_range {
	uint64_t	off, len;
};
#define XC_MAX_FREED	256
/*
 * Parts freed since the last call; list has XC_MAX_FREED entries. They may have been reused,
 * and are only free on the disk after xc_commit().
 */
unsigned int xc_freed(struct xc_vol *vol, struct xc_range *list);
/* Parts that the disk was not told yet: given again by the next xc_freed(). */
void xc_freed_later(struct xc_vol *vol, const struct xc_range *list, unsigned int nr);
int xc_has_freed(const struct xc_vol *vol);

/*
 * After a doubt about the disk. 0: another system changed the volume since our last write, what is
 * in memory is stale.
 */
int xc_same_journal(struct xc_vol *vol);

/*
 * Nobody gets these free blocks until xc_release(), even if the volume changes in the meantime: the
 * disk is going to forget them. Returns the length really held, from off: each allocation group
 * keeps a part of its free blocks for the files. Range given by xc_next_free().
 */
#define XC_MAX_HELD	64
uint64_t xc_hold(struct xc_vol *vol, uint64_t off, uint64_t len);
void xc_release(struct xc_vol *vol);

/*
 * 1 if each of these parts of the volume belongs to the protected file made for them by the
 * format (win/volformat/reserve.c), or to a file of BitLocker itself ("FVE2.*" in "System Volume
 * Information"): XFS will never write there.
 */
int xc_reserved(struct xc_vol *vol, const struct xc_range *list, unsigned int nr);

#endif
