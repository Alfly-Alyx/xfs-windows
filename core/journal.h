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
	/* freed since the last xc_freed(), best effort; for TRIM */
	struct xc_range	ranges[XC_MAX_FREED];
	unsigned int	nr_ranges;
	struct xc_range	held[XC_MAX_HELD];	/* see xc_hold() */
	unsigned int	nr_held;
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
/* Clean end: the next mount will have nothing to replay. */
int journal_stop(struct journal *j);
void journal_free(struct journal *j);
/* False: another system wrote the journal since our last record. */
bool journal_ours(struct journal *j);
/* Blocks of this group that xc_hold() keeps. */
xfs_extlen_t journal_held(struct xfs_mount *mp, xfs_agnumber_t agno);

/* Provided by xfs_core.c: journal of the volume, or NULL. */
struct journal *journal_of(struct xfs_mount *mp);

#endif
