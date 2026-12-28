// SPDX-License-Identifier: GPL-2.0
/*
 * Study, not to be merged: changes the size of a mounted volume. Taken from xfs_fsops.c (Linux
 * 6.6), Copyright (c) 2000-2005 Silicon Graphics, Inc.
 */
#include "xfs_log_recover.h"
#include "replay.h"
#include "disk.h"
#include "vol.h"
#include "xfs_ag.h"
#include "xfs_ag_resv.h"
#include "xfs_ialloc.h"
#include "xfs_trans_space.h"

void libxfs_trans_mod_sb(struct xfs_trans *tp, uint field, int64_t delta);

/* Copies of the superblock at the start of the groups first to end - 1. */
static int
write_supers(
	struct xfs_mount	*mp,
	xfs_agnumber_t		first,
	xfs_agnumber_t		end)
{
	struct xfs_buf		*bp;
	int			error = 0;
	LIST_HEAD		(list);

	for (; !error && first < end; first++) {
		error = xfs_buf_get(mp->m_ddev_targp, XFS_AG_DADDR(mp, first, XFS_SB_DADDR),
				    XFS_FSS_TO_BB(mp, 1), &bp);
		if (error)
			break;
		bp->b_ops = &xfs_sb_buf_ops;
		memset(bp->b_addr, 0, BBTOB(bp->b_length));
		xfs_sb_to_disk(bp->b_addr, &mp->m_sb);
		xfs_buf_delwri_queue(bp, &list);
		xfs_buf_relse(bp);
		error = xfs_buf_delwri_submit(&list);
	}
	return error;
}

/*
 * The new groups are out of the volume until its superblock changes: written in their place, not
 * in the journal. A replay by Linux refuses blocks past the end of the volume.
 */
static int
new_groups(
	struct xc_vol		*vol,
	struct aghdr_init_data	*id,
	xfs_agnumber_t		old,
	xfs_agnumber_t		count,
	xfs_rfsblock_t		blocks)
{
	struct xfs_mount	*mp = &vol->mp;
	int			fd = vol->xi.data.fd, error = 0;

	vol->journal.on = false;
	INIT_LIST_HEAD(&id->buffer_list);
	for (id->agno = old; !error && id->agno < count; id->agno++) {
		id->agsize = id->agno == count - 1 ?
			blocks - id->agno * (xfs_rfsblock_t)mp->m_sb.sb_agblocks :
			mp->m_sb.sb_agblocks;
		error = xfs_ag_init_headers(mp, id);
		if (error)
			xfs_buf_delwri_cancel(&id->buffer_list);
		else
			error = xfs_buf_delwri_submit(&id->buffer_list);
	}
	if (!error)
		error = write_supers(mp, old, count);
	if (!error)
		error = xc_disk_sync(fd);
	if (!error)
		error = xc_disk_flush(fd);
	vol->journal.on = true;
	return error;
}

static NOINLINE int
do_resize(
	struct xc_vol		*vol,
	uint64_t		bytes)
{
	struct xfs_mount	*mp = &vol->mp;
	struct xfs_sb		*sb = &mp->m_sb;
	xfs_rfsblock_t		blocks = bytes >> sb->sb_blocklog, rest;
	xfs_agnumber_t		count, old = sb->sb_agcount, agno, maxagi;
	struct aghdr_init_data	id = {};
	struct xfs_perag	*pag;
	struct xfs_trans	*tp;
	int64_t			delta;
	int			error;

	rest = blocks % sb->sb_agblocks;
	count = blocks / sb->sb_agblocks;
	if (rest >= XFS_MIN_AG_BLOCKS)
		count++;
	else
		blocks -= rest;
	delta = blocks - sb->sb_dblocks;
	if (!delta)
		return 0;
	/* like Linux: a group can't be removed, and at least two are needed */
	if (count < old || (delta < 0 && count < 2))
		return -EINVAL;

	/* Linux refuses a journal with the size from before, then the new one */
	error = xc_op_done(vol, true, journal_empty(&vol->journal));
	if (error)
		return error;
	pag = xfs_perag_get(mp, old - 1);
	if (delta < 0) {
		/* the room must be free: nothing is changed otherwise */
		error = xfs_trans_alloc(mp, &M_RES(mp)->tr_growdata, -delta, 0, 0, &tp);
		if (error) {
			xfs_perag_put(pag);
			return error;
		}
		error = xfs_ag_shrink_space(pag, &tp, -delta);
		xfs_perag_put(pag);
		if (error == -ENOSPC) {
			/* what the preparation changed is right: keep it */
			error = xfs_trans_commit(tp);
			return error ? xc_op_done(vol, true, error) : -ENOSPC;
		}
		if (error)
			return xc_op_cancel(vol, tp, error);
	} else {
		error = xfs_initialize_perag(mp, count, blocks, &maxagi);
		if (!error)
			error = xfs_ag_resv_free(pag);
		if (!error)
			error = xfs_trans_alloc(mp, &M_RES(mp)->tr_growdata, 0, 0, 0, &tp);
		if (error) {
			xfs_perag_put(pag);
			return xc_op_done(vol, true, error);
		}
		mp->m_maxagi = maxagi;
	}
	sb->sb_dblocks = blocks;
	sb->sb_agcount = count;
	if (delta > 0) {
		error = new_groups(vol, &id, old, count, blocks);
		rest = min_t(xfs_rfsblock_t, blocks, old * (xfs_rfsblock_t)sb->sb_agblocks) -
			(blocks - delta);
		if (!error && rest)
			error = xfs_ag_extend_space(pag, tp, rest);
		xfs_perag_put(pag);
		if (error)
			return xc_op_done(vol, true, error);
		if (id.nfree)
			xfs_trans_mod_sb(tp, XFS_TRANS_SB_FDBLOCKS, id.nfree);
	}
	xfs_log_sb(tp);
	error = xfs_trans_commit(tp);
	if (!error)
		error = xc_log_counters(vol);
	if (!error)
		error = write_supers(mp, 1, old);
	if (!error)
		error = journal_commit(&vol->journal);
	if (error)
		return xc_op_done(vol, true, error);

	if (sb->sb_imax_pct)
		M_IGEO(mp)->maxicount = XFS_FSB_TO_INO(mp,
				sb->sb_dblocks * sb->sb_imax_pct / 100);
	mp->m_alloc_set_aside = xfs_alloc_set_aside(mp);
	for (agno = old - 1; delta > 0 && agno < count; agno++) {
		pag = xfs_perag_get(mp, agno);
		error = xfs_ag_resv_init(pag, NULL);
		xfs_perag_put(pag);
		if (error && error != -ENOSPC)
			return xc_op_done(vol, true, error);
	}
	return 0;
}

int
xc_resize(
	struct xc_vol		*vol,
	uint64_t		bytes,
	uint64_t		disk)
{
	xc_disk_resize(vol->xi.data.fd, disk);
	return CHANGE(vol, do_resize(vol, bytes));
}

/* The smallest size that xc_resize() accepts now. */
static NOINLINE int
do_smallest(
	struct xc_vol		*vol,
	uint64_t		*bytes)
{
	struct xfs_mount	*mp = &vol->mp;
	xfs_agnumber_t		last = mp->m_sb.sb_agcount - 1;
	xfs_rfsblock_t		start = last * (xfs_rfsblock_t)mp->m_sb.sb_agblocks;
	struct xfs_perag	*pag = xfs_perag_get(mp, last);
	struct xfs_buf		*agbp;
	struct xfs_btree_cur	*cur;
	xfs_agblock_t		bno, min = XFS_MIN_AG_BLOCKS;
	xfs_extlen_t		len;
	int			found, error;

	*bytes = XFS_FSB_TO_B(mp, mp->m_sb.sb_dblocks);
	error = xfs_alloc_read_agf(pag, NULL, 0, &agbp);
	if (!error) {
		cur = xfs_allocbt_init_cursor(mp, NULL, agbp, pag, XFS_BTNUM_BNO);
		error = xfs_alloc_lookup_le(cur, pag->block_count, 0, &found);
		if (!error && found)
			error = xfs_alloc_get_rec(cur, &bno, &len, &found);
		if (!error && found && last && bno + len == pag->block_count)
			*bytes = XFS_FSB_TO_B(mp, start + max(bno, min));
		xfs_btree_del_cursor(cur, error);
		xfs_buf_relse(agbp);
	}
	xfs_perag_put(pag);
	return error;
}

int
xc_smallest(
	struct xc_vol		*vol,
	uint64_t		*bytes)
{
	return GUARD(vol, do_smallest(vol, bytes));
}
