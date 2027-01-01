// SPDX-License-Identifier: GPL-2.0
/*
 * Changes the size of a mounted volume; what must leave the end first is in shrink.c. Taken from xfs_fsops.c (Linux
 * 6.6), Copyright (c) 2000-2005 Silicon Graphics, Inc.
 */
#include "xfs_log_recover.h"
#include "replay.h"
#include "disk.h"
#include "vol.h"
#include "shrink.h"
#include "xfs_ag.h"
#include "xfs_ag_resv.h"
#include "xfs_ialloc.h"
#include "xfs_trans_space.h"

void libxfs_trans_mod_sb(struct xfs_trans *tp, uint field, int64_t delta);

/* Copies of the superblock at the start of the groups first to end - 1. */
int
xc_write_supers(
	struct xc_vol		*vol,
	uint32_t		first,
	uint32_t		end)
{
	struct xfs_mount	*mp = &vol->mp;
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
 * The copies of the superblock follow it, as when Linux grows a volume: after a power cut, some
 * can be late. The one of the second group is written last, on its own: if it is right, all are.
 */
int
xc_write_copies(
	struct xc_vol		*vol,
	uint32_t		end)
{
	int			fd = vol->xi.data.fd, error;

	error = xc_write_supers(vol, 2, end);
	if (!error)
		error = xc_disk_sync(fd);
	if (!error)
		error = xc_disk_flush(fd);
	return error ? error : xc_write_supers(vol, 1, 2);
}

/* At the mount: a resize was cut. xfs_repair believes the copies when most of them agree. */
int
xc_check_copies(
	struct xc_vol		*vol)
{
	struct xfs_mount	*mp = &vol->mp;
	struct xfs_sb		*sb = &mp->m_sb;
	struct xfs_dsb		*copy;
	bool			late;
	int			error = 0;

	if (sb->sb_agcount < 2)
		return 0;
	copy = malloc(sb->sb_sectsize);
	if (!copy)
		return -ENOMEM;
	if (pread(vol->xi.data.fd, copy, sb->sb_sectsize,
		  BBTOB(XFS_AG_DADDR(mp, 1, XFS_SB_DADDR))) != sb->sb_sectsize)
		error = -EIO;
	/* anything else that is wrong there is for xfs_repair */
	late = !error && copy->sb_magicnum == cpu_to_be32(XFS_SB_MAGIC) &&
		!memcmp(&copy->sb_uuid, &sb->sb_uuid, sizeof(sb->sb_uuid)) &&
		(be64_to_cpu(copy->sb_dblocks) != sb->sb_dblocks ||
		 be32_to_cpu(copy->sb_agcount) != sb->sb_agcount ||
		 be64_to_cpu(copy->sb_logstart) != sb->sb_logstart);
	free(copy);
	return late ? xc_write_copies(vol, sb->sb_agcount) : error;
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
		error = xc_write_supers(vol, old, count);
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
		if (!error && rest) {
			/* only the last group can be short: it still is, if it has to be read again */
			sb->sb_dblocks = blocks - delta;
			sb->sb_agcount = old;
			error = xfs_ag_extend_space(pag, tp, rest);
			sb->sb_dblocks = blocks;
			sb->sb_agcount = count;
		}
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
		error = journal_commit(&vol->journal);
	if (!error)
		error = xc_write_copies(vol, old);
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
xc_set_size(
	struct xc_vol		*vol,
	uint64_t		bytes,
	uint64_t		disk)
{
	xc_disk_resize(vol->xi.data.fd, disk);
	return do_resize(vol, bytes);
}

/*
 * The last groups leave; they are empty. Linux can't replay that: the journal is ended cleanly, and
 * one sector, the superblock, changes everything.
 */
int
xc_drop_groups(
	struct xc_vol		*vol,
	uint32_t		count)
{
	struct xfs_mount	*mp = &vol->mp;
	struct journal		*j = &vol->journal;
	struct xfs_sb		*sb = &mp->m_sb;
	xfs_agnumber_t		old = sb->sb_agcount, agno;
	xfs_rfsblock_t		blocks = count * (xfs_rfsblock_t)sb->sb_agblocks;
	struct xfs_perag	*pag;
	int			fd = vol->xi.data.fd, error;

	error = xc_log_counters(vol);
	if (!error)
		error = journal_stop(j);
	if (error)
		return xc_op_done(vol, true, error);
	for (agno = count; agno < old; agno++) {
		pag = libxfs_perag_get(mp, agno);
		xfs_ag_resv_free(pag);
		sb->sb_fdblocks -= pag->pagf_freeblks + pag->pagf_flcount + pag->pagf_btreeblks;
		sb->sb_icount -= pag->pagi_count;
		sb->sb_ifree -= pag->pagi_freecount;
		libxfs_perag_put(pag);
	}
	libxfs_bcache_forget(mp->m_ddev_targp, XFS_AGB_TO_DADDR(mp, count, 0),
			     XFS_FSB_TO_BB(mp, sb->sb_dblocks - blocks), 1U << mp->m_blkbb_log);
	xfs_free_perag_from(mp, count);
	sb->sb_dblocks = blocks;
	sb->sb_agcount = count;
	mp->m_maxagi = min(mp->m_maxagi, count);
	mp->m_alloc_set_aside = xfs_alloc_set_aside(mp);
	error = xc_write_supers(vol, 0, 1);
	if (!error)
		error = xc_disk_sync(fd);
	if (!error)
		error = xc_disk_flush(fd);
	if (!error)
		error = xc_write_copies(vol, count);
	if (!error)
		error = xc_disk_sync(fd);
	j->on = true;
	return xc_op_done(vol, true, error);
}

static NOINLINE int
do_grow(
	struct xc_vol		*vol,
	uint64_t		bytes,
	uint64_t		disk)
{
	if (bytes < XFS_FSB_TO_B(&vol->mp, vol->mp.m_sb.sb_dblocks) || bytes > disk)
		return -EINVAL;
	if (vol->shrink)
		return -EBUSY;
	return xc_set_size(vol, bytes, disk);
}

int
xc_grow(
	struct xc_vol		*vol,
	uint64_t		bytes,
	uint64_t		disk)
{
	return CHANGE(vol, do_grow(vol, bytes, disk));
}

/* --- The smallest size --- */

/*
 * What is used, with the room that each group keeps for its trees, and a margin: the files must
 * find a place, not always in one piece. The groups that will leave free their own trees.
 */
static NOINLINE int
do_smallest(
	struct xc_vol		*vol,
	uint64_t		*bytes)
{
	struct xfs_mount	*mp = &vol->mp;
	struct xfs_sb		*sb = &mp->m_sb;
	uint64_t		used = sb->sb_dblocks - min(sb->sb_fdblocks, sb->sb_dblocks), all;
	uint64_t		per_group = 0, need, least = 2ULL * sb->sb_agblocks, log_end;
	struct xfs_perag	*pag;
	xfs_agnumber_t		agno;

	for_each_perag(mp, agno, pag)
		per_group = max(per_group, (uint64_t)pag->pag_meta_resv.ar_reserved +
				pag->pag_rmapbt_resv.ar_orig_reserved + 64);
	all = sb->sb_dblocks;
	need = used + used / 50 + XFS_B_TO_FSB(mp, 16 << 20);
	need += ((need + sb->sb_agblocks - 1) / sb->sb_agblocks) * per_group;
	log_end = XFS_FSB_TO_AGNO(mp, sb->sb_logstart) * (uint64_t)sb->sb_agblocks +
		XFS_FSB_TO_AGBNO(mp, sb->sb_logstart) + sb->sb_logblocks;
	if (sb->sb_logstart && log_end > max(need, least)) {
		if (sb->sb_logblocks + per_group + 256 > sb->sb_agblocks)
			need = log_end + per_group;	/* no other group can take it */
		else if (sb->sb_logblocks > sb->sb_agblocks / 2)
			/* nearly a whole group, the files in the others */
			need = max(need, roundup_64(need - sb->sb_logblocks, sb->sb_agblocks) +
					sb->sb_agblocks);
		else
			need += sb->sb_logblocks / 4;
	}
	need = max(need, least);
	*bytes = XFS_FSB_TO_B(mp, min(need, all));
	return 0;
}

int
xc_smallest(
	struct xc_vol		*vol,
	uint64_t		*bytes)
{
	return READ(vol, do_smallest(vol, bytes));
}

void
xc_shrink_end(
	struct xc_vol		*vol)
{
	xc_shrink_forget(vol);
}
