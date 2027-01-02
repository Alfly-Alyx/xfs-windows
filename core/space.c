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

#define TIGHT	(64ULL << 20)	/* above, no need to count: nobody moves that much at once */

static NOINLINE int
do_next_movable(
	struct xc_vol		*vol,
	uint64_t		*off,
	uint64_t		*len,
	struct xc_room		*room)
{
	struct xfs_mount	*mp = &vol->mp;
	struct xfs_perag	*pag;
	xfs_agblock_t		from, start, at;
	xfs_agnumber_t		agno;
	xfs_extlen_t		count;
	uint64_t		have, kept;
	int			error;

	for (;;) {
		error = do_next_free(vol, off, len);
		if (error || !*len)
			return error;
		agno = xfs_daddr_to_agno(mp, BTOBB(*off));
		if (!room->known || room->agno != agno) {
			pag = libxfs_perag_get(mp, agno);
			have = pag->pagf_freeblks + pag->pagf_flcount;
			kept = xfs_ag_resv_needed(pag, XFS_AG_RESV_NONE) + xfs_alloc_min_freelist(mp, pag);
			room->left = have > kept ? have - kept : 0;
			/* what this group showed before */
			from = xfs_daddr_to_agbno(mp, BTOBB(*off));
			for (at = 0; !error && room->left && room->left < XFS_B_TO_FSBT(mp, TIGHT); at = start + count) {
				error = next_in_ag(pag, at, &start, &count);
				if (error || !count || start >= from)
					break;
				count = min(count, from - start);
				room->left -= min(room->left, (uint64_t)count);
			}
			libxfs_perag_put(pag);
			if (error)
				return error;
			room->known = 1;
			room->agno = agno;
		}
		if (room->left >= XFS_B_TO_FSBT(mp, TIGHT))
			return 0;
		if (room->left) {
			*len = min(*len, (uint64_t)XFS_FSB_TO_B(mp, room->left));
			room->left -= XFS_B_TO_FSBT(mp, *len);
			return 0;
		}
		if (agno + 1 >= mp->m_sb.sb_agcount) {
			*len = 0;
			return 0;
		}
		*off = BBTOB(XFS_AGB_TO_DADDR(mp, agno + 1, 0));
	}
}

/* Give exactly these blocks to a part of the file, in place of its own. */
static int
move_piece(
	struct xfs_trans	*tp,
	struct xfs_inode	*ip,
	xfs_fileoff_t		first,
	xfs_filblks_t		count,
	xfs_fsblock_t		target,
	bool			*taken)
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
	*taken = true;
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
	bool			taken;
	int			nr, error, error2;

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
		taken = false;
		error = move_piece(tp, ip, first, map.br_blockcount, target, &taken);
		if ((error == -EEXIST || error == -ENOSPC) && !taken) {
			/* its group first took a few blocks for its trees, these ones perhaps: that is right */
			error2 = xc_op_done(vol, true, libxfs_trans_commit(tp));
			return error2 ? error2 : error;
		}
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
	return READ(vol, do_next_free(vol, off, len));
}

int
xc_next_movable(
	struct xc_vol		*vol,
	uint64_t		*off,
	uint64_t		*len,
	struct xc_room		*room)
{
	return READ(vol, do_next_movable(vol, off, len, room));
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

void
xc_freed_later(
	struct xc_vol		*vol,
	const struct xc_range	*list,
	unsigned int		nr)
{
	for (; vol->journal.on && nr; nr--, list++)
		journal_remember_free(&vol->journal, list->off, list->len);
}

int
xc_same_journal(
	struct xc_vol		*vol)
{
	return journal_ours(&vol->journal);
}

int
xc_has_freed(
	const struct xc_vol	*vol)
{
	return vol->journal.nr_ranges != 0;
}

#define KEPT_BLOCKS	1024U	/* and at least a part of what is free */

uint64_t
xc_hold(
	struct xc_vol		*vol,
	uint64_t		off,
	uint64_t		len)
{
	struct xfs_mount	*mp = &vol->mp;
	struct journal		*j = &vol->journal;
	xfs_agnumber_t		agno = xfs_daddr_to_agno(mp, BTOBB(off));
	struct xfs_perag	*pag;
	uint64_t		free, taken, kept;

	if (j->nr_held == XC_MAX_HELD)
		return 0;
	pag = libxfs_perag_get(mp, agno);
	free = pag->pagf_freeblks;
	libxfs_perag_put(pag);
	/* a small group: a virtual disk only gives back whole pieces, often of 32 MiB */
	kept = XFS_FSB_TO_B(mp, free) < 512ULL << 20 ? free / 8 : free / 2;
	taken = journal_held(mp, agno) + max(kept, (uint64_t)KEPT_BLOCKS);
	len = taken < free ? min(len, (uint64_t)XFS_FSB_TO_B(mp, free - taken)) : 0;
	if (len)
		j->held[j->nr_held++] = (struct xc_range){ off, len };
	return len;
}

void
xc_release(
	struct xc_vol		*vol)
{
	vol->journal.nr_held = 0;
}

/* This part of the volume belongs to the file. */
static int
holds(
	struct xfs_inode	*ip,
	uint64_t		off,
	uint64_t		end)
{
	struct xfs_mount	*mp = ip->i_mount;
	xfs_fileoff_t		at = 0, last = XFS_B_TO_FSB(mp, ip->i_disk_size);
	struct xfs_bmbt_irec	map;
	uint64_t		start;
	int			nr, error;

	while (off < end && at < last) {
		nr = 1;
		error = libxfs_bmapi_read(ip, at, last - at, &map, &nr, 0);
		if (error)
			return error;
		if (nr != 1 || !map.br_blockcount)
			break;
		at = map.br_startoff + map.br_blockcount;
		if (map.br_startblock == HOLESTARTBLOCK || map.br_startblock == DELAYSTARTBLOCK)
			continue;
		start = BBTOB(XFS_FSB_TO_DADDR(mp, map.br_startblock));
		if (off >= start && off < start + XFS_FSB_TO_B(mp, map.br_blockcount)) {
			off = start + XFS_FSB_TO_B(mp, map.br_blockcount);
			at = 0;		/* the end can be in any other piece */
		}
	}
	return off >= end;
}

#define MAX_PARTS	32

struct parts {
	uint64_t	ino[MAX_PARTS];
	unsigned int	nr;
};

static int
add_part(
	void		*ctx,
	const char	*name,
	unsigned int	len,
	uint64_t	ino,
	uint64_t	pos)
{
	struct parts	*p = ctx;

	if (len > 5 && !memcmp(name, "FVE2.", 5)) {
		if (p->nr == MAX_PARTS)
			return 0;
		p->ino[p->nr++] = ino;
	}
	return 1;
}

static NOINLINE int
do_reserved(
	struct xc_inode		**files,
	unsigned int		count,
	const struct xc_range	*list,
	unsigned int		nr)
{
	unsigned int		i;
	int			known = 1;

	for (; nr && known == 1; nr--, list++)
		for (i = 0, known = 0; i < count && !known; i++)
			if (S_ISREG(VFS_I(XI(files[i]))->i_mode))
				known = holds(XI(files[i]), list->off, list->off + list->len);
	return known;
}

int
xc_reserved(
	struct xc_vol		*vol,
	const struct xc_range	*list,
	unsigned int		nr)
{
	static const char	name[] = ".bitlocker-reserved", home[] = "System Volume Information";
	struct xc_info		info;
	struct xc_stat		st;
	struct xc_inode		*root, *dir, *files[MAX_PARTS + 1];
	struct parts		parts = { .nr = 0 };
	unsigned int		count = 0, i;
	uint64_t		ino, pos = 0;
	int			error, eof = 0;

	xc_get_info(vol, &info);
	error = xc_iget(vol, info.root_ino, &root);
	if (error)
		return error;
	/* the file made by the format counts only if nobody can change it */
	if (!xc_lookup(root, name, sizeof(name) - 1, &ino) && !xc_iget(vol, ino, &files[0])) {
		xc_getattr(files[0], &st);
		if (st.fixed)
			count = 1;
		else
			xc_iput(files[0]);
	}
	if (!xc_lookup(root, home, sizeof(home) - 1, &ino) && !xc_iget(vol, ino, &dir)) {
		error = xc_readdir(dir, &pos, &eof, add_part, &parts);
		xc_iput(dir);
	}
	xc_iput(root);
	for (i = 0; !error && i < parts.nr; i++) {
		error = xc_iget(vol, parts.ino[i], &files[count]);
		if (!error)
			count++;
	}
	if (!error)
		error = GUARD(vol, do_reserved(files, count, list, nr));
	for (i = 0; i < count; i++)
		xc_iput(files[i]);
	return error;
}
