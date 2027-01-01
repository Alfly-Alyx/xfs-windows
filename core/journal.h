/* SPDX-License-Identifier: GPL-2.0 */
#ifndef XFSWIN_CORE_JOURNAL_H
#define XFSWIN_CORE_JOURNAL_H

/*
 * Writing the XFS journal (include xfs_log_recover.h before).
 *
 * libxfs changes its buffers in memory. journal_commit() writes all those of the current
 * batch to the journal, in a single checkpoint, flushes the disk cache, and only then writes
 * them to their place. After a power cut, the replay of Linux or of core/ thus finds the
 * volume as it was after a whole batch. Since the deferred operations of libxfs are finished
 * before the end of the batch, the journal does not need their intents (EFI, RUI...).
 */
#include "xfs_core.h"

struct logged;

#define XC_MAX_OUT	2
#define FEW_BLOCKS	64		/* what the trees of a group can ask for at once */
struct xc_out {
	xfs_agnumber_t	agno;
	xfs_agblock_t	start, end;	/* zero end: not used */
	xfs_agblock_t	trees;		/* the group's own blocks can stay before this one */
	xfs_extlen_t	free;		/* blocks that are free there */
};

struct journal {
	struct xlog	log;		/* l_curr_cycle, l_curr_block: the head */
	struct xfs_mount *mp;
	int		fd;
	bool		on;
	int		error;		/* first error: nothing more is written */
	bool		written;	/* l_prev_block: a record of this mount */
	bool		refused;	/* by the disk, between two operations: still readable */
	uint32_t	tid;
	xfs_lsn_t	tail;		/* 0: everything is in its place */
	xfs_lsn_t	old_tail;	/* see journal_start() */
	struct logged	**table;	/* buffers present in the active journal */
	bool		freed;		/* the current batch frees blocks */
	bool		fresh;		/* it allocates some, already filled by the caller */
	bool		hold_start;	/* see journal_hold_start() */
	/* freed since the last xc_freed(), best effort; for TRIM */
	struct xc_range	ranges[XC_MAX_FREED];
	unsigned int	nr_ranges;
	struct xc_range	held[XC_MAX_HELD];	/* see xc_hold() */
	unsigned int	nr_held;
	/* what shrink.c empties: nothing is allocated there any more */
	xfs_agnumber_t	gone;		/* the first group to be removed; zero: none */
	struct xc_out	out[XC_MAX_OUT];
	int64_t		out_free;	/* free blocks there, as counted in m_withheld */
	const void	*new_super;	/* see journal_begin_new() */
	uint32_t	super_size;
	uint32_t	nr_dirty;	/* to be journaled in this batch */
	uint64_t	dirty_bytes;
	uint64_t	cached_bytes;	/* at most, changed and still only in the cache of libxfs */
	struct xfs_buf_log_item	item;	/* gives the LSN to the buffers */
};

/*
 * log: positioned by xlog_replay_locate(). Zero old_tail: all the rest is already on the
 * disk. Otherwise, the start of the old journal: the first batch will contain everything its
 * replay changes, and will replace it at once. If there is no room, journal_commit() returns
 * -ENOSPC without having written anything.
 */
int journal_start(struct journal *j, const struct xlog *log, int fd,
		xfs_lsn_t old_tail);
/* The xfs_mount structure has just been made again. */
void journal_remounted(struct journal *j);
/* What libxfs changed so far joins the batch. */
void journal_gather(struct journal *j);
int journal_commit(struct journal *j);
/* Commits, then a replay starts after everything that is already written. */
int journal_empty(struct journal *j);
/* Clean end: the next mount will have nothing to replay. */
int journal_stop(struct journal *j);
void journal_free(struct journal *j);
/*
 * on: the start of the disk, superblock included, is not written to its place any more; each batch
 * has it again in the journal, so a replay finds it. off: it is written now.
 */
int journal_hold_start(struct journal *j, bool on);
/*
 * A new place for the journal, already formatted, with this cycle, for used sectors. After
 * journal_end_old(), the old one is clean; the changes that libxfs made since the last commit must
 * hold in one batch, the first of the new one. super: the first sector that makes it count.
 */
int journal_end_old(struct journal *j);
int journal_begin_new(struct journal *j, xfs_daddr_t start, int cycle, int used,
		const void *super, uint32_t size);
bool journal_is_out(const struct journal *j, xfs_agnumber_t agno, xfs_agblock_t bno,
		xfs_extlen_t len, bool trees);
/* False: another system wrote the journal since our last record. */
bool journal_ours(struct journal *j);
void journal_remember_free(struct journal *j, uint64_t off, uint64_t len);
/* Blocks of this group that xc_hold() keeps. */
xfs_extlen_t journal_held(struct xfs_mount *mp, xfs_agnumber_t agno);

/* Provided by xfs_core.c: journal of the volume, or NULL. */
struct journal *journal_of(struct xfs_mount *mp);

#endif
