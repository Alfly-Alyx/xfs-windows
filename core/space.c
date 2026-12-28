// SPDX-License-Identifier: GPL-2.0
/* Free space and moving of blocks, for TRIM and defragmentation. */
#include "xfs_log_recover.h"
#include "replay.h"
#include "disk.h"
#include "vol.h"
#include "xfs_ag_resv.h"
#include "xfs_refcount.h"

static int
next_in_ag(
	struct xfs_perag	*pag,
	xfs_agblock_t		from,
	xfs_agblock_t		*start,
	xfs_extlen_t		*len)
{
	struct xfs_mount	*mp = pag->pag_mount;
	struct xfs_btree_cur	*cur;
	struct xfs_buf		*agbp;
	int			found, error;

	*len = 0;
	error = libxfs_alloc_read_agf(pag, NULL, 0, &agbp);
	if (error)
		return error;
	cur = xfs_allocbt_init_cursor(mp, NULL, agbp, pag, XFS_BTNUM_BNO);
	/* the part that contains from, otherwise the next one */
	error = xfs_alloc_lookup_le(cur, from, 0, &found);
	if (!error && !found)
		error = xfs_alloc_lookup_ge(cur, 0, 0, &found);
	while (!error && found) {
		error = xfs_alloc_get_rec(cur, start, len, &found);
		if (error || !found || *start + *len > from)
			break;
		*len = 0;
		error = xfs_btree_increment(cur, 0, &found);
	}
	libxfs_btree_del_cursor(cur, error);
	libxfs_buf_relse(agbp);
	if (*len && *start < from) {
		*len -= from - *start;
		*start = from;
	}
	return error;
}

static NOINLINE int
do_next_free(
	struct xc_vol		*vol,
	uint64_t		*off,
	uint64_t		*len)
{
	struct xfs_mount	*mp = &vol->mp;
	xfs_daddr_t		daddr = BTOBB(*off);
	struct xfs_perag	*pag;
	xfs_agnumber_t		agno;
	xfs_agblock_t		from, start = 0;
	xfs_extlen_t		count;
	int			error;

	*len = 0;
	if (daddr >= (xfs_daddr_t)XFS_FSB_TO_BB(mp, mp->m_sb.sb_dblocks))
		return 0;
	from = xfs_daddr_to_agbno(mp, daddr + mp->m_bsize - 1);
	agno = xfs_daddr_to_agno(mp, daddr + mp->m_bsize - 1);
	for (; agno < mp->m_sb.sb_agcount; agno++, from = 0) {
		pag = libxfs_perag_get(mp, agno);
		error = next_in_ag(pag, from, &start, &count);
		libxfs_perag_put(pag);
		if (error)
			return error;
		if (count) {
			*off = BBTOB(XFS_AGB_TO_DADDR(mp, agno, start));
			*len = XFS_FSB_TO_B(mp, count);
			return 0;
		}
	}
	return 0;
}

/* Give exactly these blocks to a part of the file, in place of its own. */
static int
move_piece(
	struct xfs_trans	*tp,
	struct xfs_inode	*ip,
	xfs_fileoff_t		first,
	xfs_filblks_t		count,
	xfs_fsblock_t		target)
{
	struct xfs_mount	*mp = ip->i_mount;
	struct xfs_alloc_arg	args = {
		.tp		= tp,
		.mp		= mp,
		.minlen		= count,
		.maxlen		= count,
		.prod		= 1,
		.alignment	= 1,
		.oinfo		= XFS_RMAP_OINFO_SKIP_UPDATE,	/* done below */
		.resv		= XFS_AG_RESV_NONE,
	};
	bool			full;
	int			complete, error;

	args.pag = libxfs_perag_get(mp, XFS_FSB_TO_AGNO(mp, target));
	error = xfs_alloc_vextent_exact_bno(&args, target);
	/* the rest of this group is kept for its trees */
	full = args.pag->pagf_freeblks + args.pag->pagf_flcount <
		count + xfs_ag_resv_needed(args.pag, XFS_AG_RESV_NONE) +
		xfs_alloc_min_freelist(mp, args.pag);
	libxfs_perag_put(args.pag);
	if (error)
		return error;
	if (args.fsbno != target)
		return full ? -ENOSPC : -EEXIST;	/* or taken in the meantime */
	error = libxfs_bunmapi(tp, ip, first, count, 0, 1, &complete);
	if (error)
		return error;
	if (!complete)
		return -EFSCORRUPTED;
	return xfs_bmapi_remap(tp, ip, first, count, target, 0);
}

static NOINLINE int
do_move(
	struct xc_inode		*xip,
	uint64_t		off,
	uint64_t		len,
	uint64_t		disk)
{
	struct xfs_inode	*ip = XI(xip);
	struct xfs_mount	*mp = ip->i_mount;
	struct xc_vol		*vol = VOL(xip);
	xfs_fileoff_t		first = XFS_B_TO_FSBT(mp, off);
	xfs_fileoff_t		end = first + XFS_B_TO_FSBT(mp, len);
	xfs_fsblock_t		target = XFS_DADDR_TO_FSB(mp, BTOBB(disk));
	struct xfs_bmbt_irec	map;
	struct xfs_trans	*tp;
	int			nr, error;

	if (ip->i_diflags & (XFS_DIFLAG_IMMUTABLE | XFS_DIFLAG_APPEND))
		return -EPERM;
	if (!S_ISREG(VFS_I(ip)->i_mode) || !len || (disk | off | len) & mp->m_blockmask)
		return -EINVAL;
	while (first < end) {
		nr = 1;
		error = libxfs_bmapi_read(ip, first, end - first, &map, &nr, 0);
		if (error)
			return error;
		if (nr != 1 || map.br_startoff != first || !map.br_blockcount)
			return -EFSCORRUPTED;
		if (map.br_startblock == HOLESTARTBLOCK || map.br_state != XFS_EXT_NORM)
			return -EINVAL;
		error = libxfs_trans_alloc(mp, &M_RES(mp)->tr_write,
				XFS_DIOSTRAT_SPACE_RES(mp, map.br_blockcount) +
				XFS_EXTENTADD_SPACE_RES(mp, XFS_DATA_FORK), 0, 0, &tp);
		if (error)
			return error;
		libxfs_trans_ijoin(tp, ip, 0);
		error = move_piece(tp, ip, first, map.br_blockcount, target);
		if (error)
			return xc_op_cancel(vol, tp, error);
		libxfs_trans_log_inode(tp, ip, XFS_ILOG_CORE);
		error = xc_op_done(vol, true, libxfs_trans_commit(tp));
		if (error)
			return error;
		first += map.br_blockcount;
		target += map.br_blockcount;
	}
	vol->journal.fresh = true;
	return xc_op_finish(vol);
}

int
xc_next_free(
	struct xc_vol		*vol,
	uint64_t		*off,
	uint64_t		*len)
{
	return GUARD(vol, do_next_free(vol, off, len));
}

int
xc_move(
	struct xc_inode		*ip,
	uint64_t		off,
	uint64_t		len,
	uint64_t		disk)
{
	return CHANGE(VOL(ip), do_move(ip, off, len, disk));
}

unsigned int
xc_freed(
	struct xc_vol		*vol,
	struct xc_range		*list)
{
	unsigned int		nr = vol->journal.nr_ranges;

	memcpy(list, vol->journal.ranges, nr * sizeof(*list));
	vol->journal.nr_ranges = 0;
	return nr;
}
