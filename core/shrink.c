// SPDX-License-Identifier: GPL-2.0
/*
 * Empties the part of a volume that will be cut: Linux can't do it. What stays is an ordinary
 * volume, with fewer groups.
 *
 * Nothing is allocated any more in the part to be cut ("out", journal.c). Then files, one piece at
 * a time, move to the part that stays: their blocks, and their inodes, which change number. Each
 * step is a whole batch of the journal: a power cut leaves a sound volume of the old size. The size
 * only changes in resize.c, once everything is out.
 */
#include "xfs_log_recover.h"
#include "replay.h"
#include "disk.h"
#include "vol.h"
#include "xfs_ag_resv.h"
#include "xfs_alloc_btree.h"
#include "xfs_attr_leaf.h"
#include "xfs_bmap_btree.h"
#include "xfs_ialloc.h"
#include "xfs_ialloc_btree.h"
#include "xfs_refcount.h"
#include "xfs_refcount_btree.h"
#include "xfs_rmap.h"
#include "xfs_rmap_btree.h"
#include "xfs_trans_space.h"
#include "shrink.h"

#define COPY_BYTES	(1U << 20)
#define STEP_BYTES	(8U << 20)	/* per call: the caller holds locks */
#define STEP_INODES	200
#define MAX_PASSES	12
#define MAX_NAMES	1000		/* of one file: they change in one batch */
#define MAX_KNOWN	(1U << 20)	/* names kept in memory */
#define HASH		1024U
#define LOG_CHUNK	(256U << 10)
#ifndef XFS_IGET_CREATE
#define XFS_IGET_CREATE	1		/* libxfs_priv.h */
#endif

struct place {				/* a name of a file that has several */
	struct place	*next;
	xfs_ino_t	ino, dir;
	unsigned int	len;
	char		name[];
};

struct copy {				/* shared blocks, and their first copy */
	struct copy	*next;
	xfs_fsblock_t	from, to;
	xfs_extlen_t	len;
	xfs_ino_t	ino;
	xfs_fileoff_t	off;
};

/* --- What must be emptied --- */

/* A chunk of inodes goes as a whole: also those next to the part to be cut. */
static bool
ino_is_out(
	struct xc_vol		*vol,
	xfs_ino_t		ino)
{
	struct xfs_mount	*mp = &vol->mp;
	xfs_agblock_t		bno = XFS_INO_TO_AGBNO(mp, ino), n = M_IGEO(mp)->ialloc_blks;

	return journal_is_out(&vol->journal, XFS_INO_TO_AGNO(mp, ino),
			      bno < n ? 0 : bno - (n - 1), 2 * n - 1, false);
}

/* Part of these blocks that is out: *skip blocks after the start, and its length. */
static xfs_extlen_t
part_out(
	struct xc_vol		*vol,
	xfs_fsblock_t		fsb,
	xfs_extlen_t		len,
	xfs_extlen_t		*skip)
{
	struct xfs_mount	*mp = &vol->mp;
	struct journal		*j = &vol->journal;
	xfs_agnumber_t		agno = XFS_FSB_TO_AGNO(mp, fsb);
	xfs_agblock_t		bno = XFS_FSB_TO_AGBNO(mp, fsb), start, end;
	int			i;

	*skip = 0;
	if (j->gone && agno >= j->gone)
		return len;
	for (i = 0; i < XC_MAX_OUT; i++) {
		start = max(bno, j->out[i].start);
		end = min(bno + len, j->out[i].end);
		if (j->out[i].agno != agno || start >= end)
			continue;
		*skip = start - bno;
		return end - start;
	}
	return 0;
}

/* Free blocks of this part of a group. */
static int
free_between(
	struct xfs_mount	*mp,
	xfs_agnumber_t		agno,
	xfs_agblock_t		start,
	xfs_agblock_t		end,
	xfs_extlen_t		*sum)
{
	struct xfs_perag	*pag = libxfs_perag_get(mp, agno);
	struct xfs_btree_cur	*cur;
	struct xfs_buf		*agbp;
	xfs_agblock_t		bno;
	xfs_extlen_t		len;
	int			found, error;

	*sum = 0;
	error = libxfs_alloc_read_agf(pag, NULL, 0, &agbp);
	if (error)
		goto put;
	cur = xfs_allocbt_init_cursor(mp, NULL, agbp, pag, XFS_BTNUM_BNO);
	error = xfs_alloc_lookup_le(cur, start, 0, &found);
	if (!error && !found)
		error = xfs_alloc_lookup_ge(cur, 0, 0, &found);
	while (!error && found) {
		error = xfs_alloc_get_rec(cur, &bno, &len, &found);
		if (error || !found || bno >= end)
			break;
		if (bno + len > start)
			*sum += min(bno + len, end) - max(bno, start);
		error = xfs_btree_increment(cur, 0, &found);
	}
	libxfs_btree_del_cursor(cur, error);
	libxfs_buf_relse(agbp);
put:
	libxfs_perag_put(pag);
	return error;
}

/* Counts again the free blocks that nobody can use. */
static int
count_out(
	struct xc_vol		*vol)
{
	struct xfs_mount	*mp = &vol->mp;
	struct journal		*j = &vol->journal;
	struct xc_out		*o;
	struct xfs_perag	*pag;
	xfs_agnumber_t		agno;
	int64_t			total = 0;
	int			error = 0;

	for (o = j->out; !error && o < j->out + XC_MAX_OUT; o++) {
		if (o->start >= o->end)
			continue;
		error = free_between(mp, o->agno, o->start, o->end, &o->free);
		total += o->free;
	}
	for (agno = j->gone; !error && agno && agno < mp->m_sb.sb_agcount; agno++) {
		pag = libxfs_perag_get(mp, agno);
		total += pag->pagf_freeblks;
		libxfs_perag_put(pag);
	}
	if (!error) {
		mp->m_withheld += total - j->out_free;
		j->out_free = total;
	}
	return error;
}

/* --- Btrees: move a block --- */

static int
ptr_place(
	struct xfs_btree_cur	*cur,
	const union xfs_btree_ptr *ptr,
	xfs_fsblock_t		*fsb)
{
	struct xfs_mount	*mp = cur->bc_mp;

	if (cur->bc_flags & XFS_BTREE_LONG_PTRS) {
		*fsb = be64_to_cpu(ptr->l);
		return libxfs_verify_fsbno(mp, *fsb) ? 0 : -EFSCORRUPTED;
	}
	if (be32_to_cpu(ptr->s) >= cur->bc_ag.pag->block_count)
		return -EFSCORRUPTED;
	*fsb = XFS_AGB_TO_FSB(mp, cur->bc_ag.pag->pag_agno, be32_to_cpu(ptr->s));
	return 0;
}

static int
read_block(
	struct xfs_btree_cur	*cur,
	const union xfs_btree_ptr *ptr,
	struct xfs_buf		**bpp)
{
	struct xfs_mount	*mp = cur->bc_mp;
	xfs_fsblock_t		fsb;
	int			error = ptr_place(cur, ptr, &fsb);

	if (error)
		return error;
	return libxfs_trans_read_buf(mp, cur->bc_tp, mp->m_ddev_targp, XFS_FSB_TO_DADDR(mp, fsb),
				     mp->m_bsize, 0, bpp, cur->bc_ops->buf_ops);
}

/* The neighbour of block on this side now has this one beside it. */
static int
relink(
	struct xfs_btree_cur	*cur,
	struct xfs_btree_block	*block,
	const union xfs_btree_ptr *new,
	int			side)
{
	union xfs_btree_ptr	ptr;
	struct xfs_buf		*bp;
	int			back = side == XFS_BB_LEFTSIB ? XFS_BB_RIGHTSIB : XFS_BB_LEFTSIB;
	int			error;

	xfs_btree_get_sibling(cur, block, &ptr, side);
	if (xfs_btree_ptr_is_null(cur, &ptr))
		return 0;
	error = read_block(cur, &ptr, &bp);
	if (error)
		return error;
	xfs_btree_set_sibling(cur, XFS_BUF_TO_BLOCK(bp), new, back);
	xfs_btree_log_block(cur, bp, back);
	return 0;
}

/* *ptr becomes the new place; the caller writes it where it comes from. */
static int
move_btree_block(
	struct xfs_btree_cur	*cur,
	union xfs_btree_ptr	*ptr)
{
	struct xfs_mount	*mp = cur->bc_mp;
	struct xfs_buf		*bp, *nbp;
	struct xfs_btree_block	*block;
	union xfs_btree_ptr	new;
	xfs_fsblock_t		fsb;
	int			stat, error;

	error = read_block(cur, ptr, &bp);
	if (error)
		return error;
	error = cur->bc_ops->alloc_block(cur, ptr, &new, &stat);
	cur->bc_tp->t_highest_agno = NULLAGNUMBER;	/* only one lock here: no order to keep */
	if (error)
		return error;
	if (!stat)
		return -ENOSPC;
	error = ptr_place(cur, &new, &fsb);
	if (error)
		return error;
	error = libxfs_trans_get_buf(cur->bc_tp, mp->m_ddev_targp, XFS_FSB_TO_DADDR(mp, fsb),
				     mp->m_bsize, 0, &nbp);
	if (error)
		return error;
	nbp->b_ops = bp->b_ops;
	memcpy(nbp->b_addr, bp->b_addr, mp->m_sb.sb_blocksize);
	block = XFS_BUF_TO_BLOCK(nbp);
	if (cur->bc_flags & XFS_BTREE_LONG_PTRS)
		block->bb_u.l.bb_blkno = cpu_to_be64(xfs_buf_daddr(nbp));
	else
		block->bb_u.s.bb_blkno = cpu_to_be64(xfs_buf_daddr(nbp));
	libxfs_trans_log_buf(cur->bc_tp, nbp, 0, mp->m_sb.sb_blocksize - 1);
	error = relink(cur, block, &new, XFS_BB_LEFTSIB);
	if (!error)
		error = relink(cur, block, &new, XFS_BB_RIGHTSIB);
	if (!error)
		error = cur->bc_ops->free_block(cur, bp);
	if (error)
		return error;
	libxfs_trans_binval(cur->bc_tp, bp);
	/* in a block, a short one has another just after it */
	if (cur->bc_flags & XFS_BTREE_LONG_PTRS)
		ptr->l = new.l;
	else
		ptr->s = new.s;
	return 0;
}

/*
 * Walks a whole tree. *left: how many blocks may be moved; what remains is their count. With zero,
 * returns 1 if some block is out.
 */
static int
walk_btree(
	struct xc_vol		*vol,
	struct xfs_btree_cur	*cur,
	int			*left)
{
	struct xfs_mount	*mp = &vol->mp;
	bool			in_inode = cur->bc_flags & XFS_BTREE_ROOT_IN_INODE;
	struct xfs_btree_block	*block;
	struct xfs_buf		*bp;
	union xfs_btree_ptr	first = {}, next, *ptr;
	xfs_fsblock_t		fsb;
	int			level, i, limit = *left, error;

	cur->bc_ops->init_ptr_from_cur(cur, &first);
	if (!in_inode) {
		error = ptr_place(cur, &first, &fsb);
		if (error)
			return error;
		if (journal_is_out(&vol->journal, XFS_FSB_TO_AGNO(mp, fsb),
				   XFS_FSB_TO_AGBNO(mp, fsb), 1, !in_inode)) {
			if (!limit)
				return 1;
			error = move_btree_block(cur, &first);
			if (error)
				return error;
			cur->bc_ops->set_root(cur, &first, 0);
			if (!--*left)
				return 0;
		}
	}
	/* the pointers of each level, from the root down */
	for (level = cur->bc_nlevels - 1; level > 0; level--) {
		next = first;
		for (bool leftmost = true; ; leftmost = false) {
			bp = NULL;
			if (in_inode && level == cur->bc_nlevels - 1) {
				block = xfs_btree_get_block(cur, level, &bp);
			} else {
				error = read_block(cur, &next, &bp);
				if (error)
					return error;
				block = XFS_BUF_TO_BLOCK(bp);
			}
			if (xfs_btree_get_level(block) != level || !xfs_btree_get_numrecs(block))
				return -EFSCORRUPTED;
			for (i = 1; i <= xfs_btree_get_numrecs(block); i++) {
				ptr = xfs_btree_ptr_addr(cur, i, block);
				error = ptr_place(cur, ptr, &fsb);
				if (error)
					return error;
				if (!journal_is_out(&vol->journal, XFS_FSB_TO_AGNO(mp, fsb),
						    XFS_FSB_TO_AGBNO(mp, fsb), 1, !in_inode))
					continue;
				if (!limit) {
					if (bp)
						libxfs_trans_brelse(cur->bc_tp, bp);
					return 1;
				}
				error = move_btree_block(cur, ptr);
				if (error)
					return error;
				if (bp)
					libxfs_trans_log_buf(cur->bc_tp, bp, 0,
							     mp->m_sb.sb_blocksize - 1);
				else
					libxfs_trans_log_inode(cur->bc_tp, cur->bc_ino.ip,
							xfs_ilog_fbroot(cur->bc_ino.whichfork));
				if (!--*left)
					return 0;
			}
			if (leftmost)
				first = *xfs_btree_ptr_addr(cur, 1, block);
			xfs_btree_get_sibling(cur, block, &next, XFS_BB_RIGHTSIB);
			if (bp)
				libxfs_trans_brelse(cur->bc_tp, bp);
			if (!bp || xfs_btree_ptr_is_null(cur, &next))
				break;
		}
	}
	return 0;
}

/* The map of a file: is some block of its tree out? */
static int
map_tree_out(
	struct xc_vol		*vol,
	struct xfs_inode	*ip,
	int			fork)
{
	struct xfs_ifork	*ifp = xfs_ifork_ptr(ip, fork);
	struct xfs_btree_cur	*cur;
	int			none = 0, error;

	if (!ifp || ifp->if_format != XFS_DINODE_FMT_BTREE)
		return 0;
	cur = xfs_bmbt_init_cursor(&vol->mp, NULL, ip, fork);
	error = walk_btree(vol, cur, &none);
	libxfs_btree_del_cursor(cur, error < 0 ? error : 0);
	return error;
}

/* End of a transaction: without room, what it has prepared is right and is kept. */
static int
end_trans(
	struct xc_vol		*vol,
	struct xfs_trans	*tp,
	int			error,
	bool			half)
{
	int			error2;

	if (error == -ENOSPC && !half) {
		error2 = xc_op_done(vol, true, libxfs_trans_commit(tp));
		return error2 ? error2 : error;
	}
	if (error)
		return xc_op_cancel(vol, tp, error);
	return xc_op_done(vol, true, libxfs_trans_commit(tp));
}

#define MAP_BLOCKS	16

static int
move_map_tree(
	struct xc_vol		*vol,
	struct xfs_inode	*ip,
	int			fork)
{
	struct xfs_mount	*mp = &vol->mp;
	struct xfs_trans	*tp;
	struct xfs_btree_cur	*cur;
	int			left = MAP_BLOCKS, error;

	error = libxfs_trans_alloc(mp, &M_RES(mp)->tr_write, 2 * MAP_BLOCKS, 0, 0, &tp);
	if (error)
		return error;
	libxfs_trans_ijoin(tp, ip, 0);
	cur = xfs_bmbt_init_cursor(mp, tp, ip, fork);
	error = walk_btree(vol, cur, &left);
	cur->bc_ino.allocated = 0;
	libxfs_btree_del_cursor(cur, error);
	/* no room for the first one: nothing is changed; for another one: neither, in that block */
	return end_trans(vol, tp, error, false);
}

/* --- Content of files --- */

static int
raw_read(
	struct xc_vol		*vol,
	void			*buf,
	xfs_fsblock_t		fsb,
	xfs_extlen_t		count)
{
	struct xfs_mount	*mp = &vol->mp;
	size_t			len = XFS_FSB_TO_B(mp, count);

	return pread(vol->xi.data.fd, buf, len, BBTOB(XFS_FSB_TO_DADDR(mp, fsb))) ==
			(ssize_t)len ? 0 : -EIO;
}

static int
raw_write(
	struct xc_vol		*vol,
	const void		*buf,
	xfs_fsblock_t		fsb,
	xfs_extlen_t		count)
{
	struct xfs_mount	*mp = &vol->mp;

	return xc_disk_write(vol->xi.data.fd, buf, XFS_FSB_TO_B(mp, count),
			     BBTOB(XFS_FSB_TO_DADDR(mp, fsb)));
}

/* With no buffer for the target: compares the two. Returns 1 if they differ. */
static int
copy_blocks(
	struct xc_vol		*vol,
	xfs_fsblock_t		from,
	xfs_fsblock_t		to,
	xfs_extlen_t		count,
	bool			compare)
{
	uint32_t		size = COPY_BYTES;
	uint8_t			*buf, *other;
	xfs_extlen_t		most, n;
	int			error = 0;

	/* Windows may have no such piece left, and what has begun must end */
	while (!(buf = malloc(compare ? 2 * size : size)) && size > XFS_MAX_BLOCKSIZE)
		size /= 2;
	if (!buf)
		return -ENOMEM;
	other = buf + size;
	most = size >> vol->mp.m_sb.sb_blocklog;
	for (; !error && count; from += n, to += n, count -= n) {
		n = min(count, most);
		error = raw_read(vol, buf, from, n);
		if (error)
			break;
		if (!compare) {
			error = raw_write(vol, buf, to, n);
			continue;
		}
		error = raw_read(vol, other, to, n);
		if (!error && memcmp(buf, other, XFS_FSB_TO_B(&vol->mp, n)))
			error = 1;
	}
	free(buf);
	return error;
}

/* The old blocks leave this part of the file; new ones, already filled, take their place. */
static int
replace_blocks(
	struct xfs_trans	*tp,
	struct xfs_inode	*ip,
	int			fork,
	struct xfs_bmbt_irec	*map,		/* the new ones */
	bool			share)
{
	int			flags = fork == XFS_ATTR_FORK ? XFS_BMAPI_ATTRFORK : 0;
	int			done = 0, error;

	error = libxfs_bunmapi(tp, ip, map->br_startoff, map->br_blockcount,
			flags | (S_ISREG(VFS_I(ip)->i_mode) ? 0 : XFS_BMAPI_METADATA),
			map->br_blockcount, &done);
	if (!error && !done)
		error = -EFSCORRUPTED;
	if (!error && share)
		xfs_refcount_increase_extent(tp, map);
	if (!error)
		error = xfs_bmapi_remap(tp, ip, map->br_startoff, map->br_blockcount,
				map->br_startblock, flags |
				(map->br_state == XFS_EXT_UNWRITTEN ? XFS_BMAPI_PREALLOC : 0));
	if (!error)
		libxfs_trans_log_inode(tp, ip, XFS_ILOG_CORE);
	return error;
}

/* From least to *len blocks, in the part that stays. */
static int
new_blocks(
	struct xfs_trans	*tp,
	struct xfs_inode	*ip,
	xfs_extlen_t		least,
	xfs_extlen_t		*len,
	xfs_fsblock_t		*fsb)
{
	struct xfs_mount	*mp = ip->i_mount;
	struct xfs_alloc_arg	args = {
		.tp		= tp,
		.mp		= mp,
		.minlen		= least,
		.maxlen		= *len,
		.prod		= 1,
		.alignment	= 1,
		.minleft	= 8,			/* for the map of the file */
		.oinfo		= XFS_RMAP_OINFO_SKIP_UPDATE,	/* see replace_blocks() */
		.resv		= XFS_AG_RESV_NONE,
	};
	int			error;

	error = xfs_alloc_vextent_start_ag(&args, XFS_INO_TO_FSB(mp, ip->i_ino));
	tp->t_highest_agno = NULLAGNUMBER;
	if (error)
		return error;
	if (args.fsbno == NULLFSBLOCK)
		return -ENOSPC;
	*fsb = args.fsbno;
	*len = args.len;
	return 0;
}

/*
 * These shared blocks already have a copy: it can be shared in their place, if the file that has it
 * did not change it since.
 */
static int
find_copy(
	struct xc_shrink	*s,
	struct xfs_bmbt_irec	*map,
	xfs_fsblock_t		*to)
{
	struct xc_vol		*vol = s->vol;
	struct copy		*c;
	struct xfs_inode	*ip;
	struct xfs_bmbt_irec	now;
	xfs_extlen_t		skip;
	int			nr = 1, error;

	for (c = s->copies[map->br_startblock / 1024 % HASH]; c; c = c->next)
		if (map->br_startblock >= c->from && map->br_startblock < c->from + c->len)
			break;
	if (!c)
		return 0;
	skip = map->br_startblock - c->from;
	error = libxfs_iget(&vol->mp, NULL, c->ino, 0, &ip);
	if (error)
		return 0;
	if (S_ISREG(VFS_I(ip)->i_mode) && xfs_is_reflink_inode(ip) &&
	    !libxfs_bmapi_read(ip, c->off + skip, 1, &now, &nr, XFS_BMAPI_ENTIRE) && nr == 1 &&
	    now.br_startblock != HOLESTARTBLOCK && now.br_state == XFS_EXT_NORM &&
	    now.br_startblock + (c->off + skip - now.br_startoff) == c->to + skip) {
		*to = c->to + skip;
		map->br_blockcount = min(min(map->br_blockcount, (xfs_filblks_t)c->len - skip),
			now.br_startoff + now.br_blockcount - (c->off + skip));
		error = copy_blocks(vol, map->br_startblock, *to, map->br_blockcount, true);
	} else {
		error = 1;
	}
	libxfs_irele(ip);
	return error < 0 ? error : !error;
}

/* Not remembered for lack of memory: the next file only gets blocks of its own. */
static void
note_copy(
	struct xc_shrink	*s,
	const struct xfs_bmbt_irec *old,
	xfs_fsblock_t		to,
	xfs_ino_t		ino)
{
	xfs_extlen_t		at, len;
	struct copy		*c;

	/* cut at each multiple of 1024 blocks: one place to look at */
	for (at = 0; at < old->br_blockcount; at += len) {
		len = min_t(xfs_filblks_t, old->br_blockcount - at,
			    1024 - (old->br_startblock + at) % 1024);
		c = malloc(sizeof(*c));
		if (!c)
			return;
		c->from = old->br_startblock + at;
		c->to = to + at;
		c->len = len;
		c->ino = ino;
		c->off = old->br_startoff + at;
		c->next = s->copies[c->from / 1024 % HASH];
		s->copies[c->from / 1024 % HASH] = c;
	}
}

/* One piece of an ordinary file. map: old place, all of it out; its length can be reduced. */
static int
move_data(
	struct xc_shrink	*s,
	struct xfs_inode	*ip,
	struct xfs_bmbt_irec	*map)
{
	struct xc_vol		*vol = s->vol;
	struct xfs_mount	*mp = &vol->mp;
	struct xfs_bmbt_irec	new;
	struct xfs_trans	*tp;
	xfs_filblks_t		part;
	xfs_extlen_t		len;
	bool			shared = false, written = map->br_state == XFS_EXT_NORM;
	int			known = 0, error;

	if (written && xfs_is_reflink_inode(ip)) {
		part = map->br_blockcount;
		error = xc_part_shared(NULL, ip, map->br_startoff, &part, &shared);
		if (error)
			return error;
		map->br_blockcount = min(part, map->br_blockcount);
	}
	new = *map;
	/* also if they are not shared any more: the other files have left */
	if (written && xfs_is_reflink_inode(ip)) {
		known = find_copy(s, &new, &new.br_startblock);
		if (known < 0)
			return known;
	}
	error = libxfs_trans_alloc(mp, &M_RES(mp)->tr_write,
			XFS_DIOSTRAT_SPACE_RES(mp, known ? 0 : map->br_blockcount) +
			XFS_EXTENTADD_SPACE_RES(mp, XFS_DATA_FORK), 0, 0, &tp);
	if (error)
		return error;
	libxfs_trans_ijoin(tp, ip, 0);
	if (!known) {
		len = map->br_blockcount;
		error = new_blocks(tp, ip, 1, &len, &new.br_startblock);
		if (error)
			return end_trans(vol, tp, error, false);
		new.br_blockcount = len;
		if (written)
			error = copy_blocks(vol, map->br_startblock, new.br_startblock, len, false);
		if (error)
			return xc_op_cancel(vol, tp, error);
	}
	map->br_blockcount = new.br_blockcount;
	error = replace_blocks(tp, ip, XFS_DATA_FORK, &new, known);
	error = end_trans(vol, tp, error, true);
	if (!error && shared && !known)
		note_copy(s, map, new.br_startblock, ip->i_ino);
	if (!error && written && !known)
		vol->journal.fresh = true;
	return error;
}

/* --- Directories, attributes, long symbolic links: each block says where it is --- */

static const struct xfs_buf_ops *
place_block(
	uint8_t			*block,
	xfs_daddr_t		daddr,
	xfs_ino_t		owner)
{
	struct xfs_dir3_blk_hdr	*d = (void *)block;
	struct xfs_da3_blkinfo	*a = (void *)block;
	struct xfs_attr3_rmt_hdr *r = (void *)block;
	struct xfs_dsymlink_hdr	*l = (void *)block;

	switch (be32_to_cpu(d->magic)) {
	case XFS_DIR3_BLOCK_MAGIC:
	case XFS_DIR3_DATA_MAGIC:
	case XFS_DIR3_FREE_MAGIC:
		d->blkno = cpu_to_be64(daddr);
		d->owner = cpu_to_be64(owner);
		return d->magic == cpu_to_be32(XFS_DIR3_BLOCK_MAGIC) ? &xfs_dir3_block_buf_ops :
			d->magic == cpu_to_be32(XFS_DIR3_DATA_MAGIC) ? &xfs_dir3_data_buf_ops :
			&xfs_dir3_free_buf_ops;
	case XFS_ATTR3_RMT_MAGIC:
		r->rm_blkno = cpu_to_be64(daddr);
		r->rm_owner = cpu_to_be64(owner);
		return &xfs_attr3_rmt_buf_ops;
	case XFS_SYMLINK_MAGIC:
		l->sl_blkno = cpu_to_be64(daddr);
		l->sl_owner = cpu_to_be64(owner);
		return &xfs_symlink_buf_ops;
	}
	a->blkno = cpu_to_be64(daddr);
	a->owner = cpu_to_be64(owner);
	switch (be16_to_cpu(a->hdr.magic)) {
	case XFS_DA3_NODE_MAGIC:	return &xfs_da3_node_buf_ops;
	case XFS_DIR3_LEAF1_MAGIC:	return &xfs_dir3_leaf1_buf_ops;
	case XFS_DIR3_LEAFN_MAGIC:	return &xfs_dir3_leafn_buf_ops;
	case XFS_ATTR3_LEAF_MAGIC:	return &xfs_attr3_leaf_buf_ops;
	}
	return NULL;
}

/* Blocks that only make sense together: one buffer. */
static xfs_filblks_t
unit_of(
	struct xfs_inode	*ip,
	int			fork,
	const struct xfs_bmbt_irec *map)
{
	if (fork == XFS_ATTR_FORK)
		return 1;
	return S_ISDIR(VFS_I(ip)->i_mode) ? ip->i_mount->m_dir_geo->fsbcount : map->br_blockcount;
}

/*
 * The unit that contains this block of the file: the same place, or a new one (move), with the
 * number of the inode that has it now. *next: the block of the file after it.
 */
static int
redo_unit(
	struct xc_vol		*vol,
	struct xfs_inode	*ip,
	int			fork,
	const struct xfs_bmbt_irec *map,
	bool			move,
	xfs_fileoff_t		*next)
{
	struct xfs_mount	*mp = &vol->mp;
	struct xfs_buf_map	maps[16];
	struct xfs_bmbt_irec	got, new = { .br_state = XFS_EXT_NORM };
	const struct xfs_buf_ops *ops;
	struct xfs_trans	*tp = NULL;
	struct xfs_buf		*bp;
	xfs_filblks_t		unit = unit_of(ip, fork, map), at;
	xfs_extlen_t		len = unit;
	uint8_t			*data;
	int			nmaps = 0, nr, error;

	new.br_startoff = map->br_startoff / unit * unit;
	if (S_ISLNK(VFS_I(ip)->i_mode) && fork == XFS_DATA_FORK)
		new.br_startoff = map->br_startoff;
	new.br_blockcount = unit;
	*next = new.br_startoff + unit;
	if (XFS_FSB_TO_B(mp, unit) > XFS_MAX_BLOCKSIZE)
		return -EFBIG;
	data = malloc(XFS_FSB_TO_B(mp, unit));
	if (!data)
		return -ENOMEM;

	/* one place for the reads: what the cache of libxfs holds goes there first */
	journal_gather(&vol->journal);
	error = vol->journal.error;
	for (at = 0; !error && at < unit; at += got.br_blockcount) {
		nr = 1;
		error = libxfs_bmapi_read(ip, new.br_startoff + at, unit - at, &got, &nr,
				fork == XFS_ATTR_FORK ? XFS_BMAPI_ATTRFORK : 0);
		if (!error && (nr != 1 || !got.br_blockcount || nmaps == ARRAY_SIZE(maps) ||
			       got.br_startblock == HOLESTARTBLOCK))
			error = -EFSCORRUPTED;
		if (error)
			break;
		maps[nmaps].bm_bn = XFS_FSB_TO_DADDR(mp, got.br_startblock);
		maps[nmaps++].bm_len = XFS_FSB_TO_BB(mp, got.br_blockcount);
		error = raw_read(vol, data + XFS_FSB_TO_B(mp, at), got.br_startblock,
				 got.br_blockcount);
	}
	/*
	 * A long attribute has one buffer for several blocks: once journaled, nothing is lost if a
	 * part of them goes.
	 */
	if (!error && ((struct xfs_attr3_rmt_hdr *)data)->rm_magic == cpu_to_be32(XFS_ATTR3_RMT_MAGIC)) {
		error = xc_op_done(vol, true, journal_commit(&vol->journal));
		if (!error)
			libxfs_bcache_forget(mp->m_ddev_targp, maps[0].bm_bn, maps[0].bm_len,
					     XFS_FSB_TO_BB(mp, 1));
	}
	if (!error)
		error = libxfs_trans_alloc(mp, &M_RES(mp)->tr_write, XFS_DIOSTRAT_SPACE_RES(mp, unit) +
				XFS_EXTENTADD_SPACE_RES(mp, fork), 0, 0, &tp);
	if (error)
		goto out;
	libxfs_trans_ijoin(tp, ip, 0);
	if (move) {
		error = new_blocks(tp, ip, unit, &len, &new.br_startblock);
		if (error) {
			error = end_trans(vol, tp, error, false);
			goto out;
		}
		maps[0].bm_bn = XFS_FSB_TO_DADDR(mp, new.br_startblock);
		maps[0].bm_len = XFS_FSB_TO_BB(mp, unit);
		nmaps = 1;
	}
	ops = place_block(data, maps[0].bm_bn, ip->i_ino);
	error = ops ? 0 : -EFSCORRUPTED;
	if (!error && move)
		error = replace_blocks(tp, ip, fork, &new, false);
	if (!error)
		error = libxfs_trans_get_buf_map(tp, mp->m_ddev_targp, maps, nmaps, 0, &bp);
	if (!error) {
		bp->b_ops = ops;
		memcpy(bp->b_addr, data, XFS_FSB_TO_B(mp, unit));
		libxfs_trans_log_buf(tp, bp, 0, XFS_FSB_TO_B(mp, unit) - 1);
	}
	error = end_trans(vol, tp, error, true);
	/* a long attribute is read again with another length */
	if (!error && ops == &xfs_attr3_rmt_buf_ops) {
		journal_gather(&vol->journal);
		libxfs_bcache_forget(mp->m_ddev_targp, maps[0].bm_bn, maps[0].bm_len,
				     XFS_FSB_TO_BB(mp, 1));
	}
out:
	free(data);
	return error;
}

/* --- One file --- */

/* First piece that is out, from *off. 1: found, and map is only that part. */
static int
next_out(
	struct xc_vol		*vol,
	struct xfs_inode	*ip,
	int			fork,
	xfs_fileoff_t		off,
	struct xfs_bmbt_irec	*map)
{
	struct xfs_ifork	*ifp = xfs_ifork_ptr(ip, fork);
	struct xfs_iext_cursor	icur;
	xfs_extlen_t		skip, len;
	xfs_filblks_t		cut;
	int			error;

	if (!ifp || (ifp->if_format != XFS_DINODE_FMT_EXTENTS &&
		     ifp->if_format != XFS_DINODE_FMT_BTREE))
		return 0;
	error = libxfs_iread_extents(NULL, ip, fork);
	if (error)
		return error;
	if (!xfs_iext_lookup_extent(ip, ifp, off, &icur, map))
		return 0;
	do {
		if (map->br_startoff < off) {
			cut = off - map->br_startoff;
			map->br_startoff += cut;
			map->br_startblock += cut;
			map->br_blockcount -= cut;
		}
		len = part_out(vol, map->br_startblock, map->br_blockcount, &skip);
		if (len) {
			map->br_startoff += skip;
			map->br_startblock += skip;
			map->br_blockcount = len;
			return 1;
		}
	} while (xfs_iext_next_extent(ifp, &icur, map));
	return 0;
}

static int
blocks_out(
	struct xc_vol		*vol,
	struct xfs_inode	*ip)
{
	struct xfs_bmbt_irec	map;
	int			fork, found;

	for (fork = XFS_DATA_FORK; fork <= XFS_ATTR_FORK; fork++) {
		found = next_out(vol, ip, fork, 0, &map);
		if (!found)
			found = map_tree_out(vol, ip, fork);
		if (found)
			return found;
	}
	return 0;
}

/* Up to STEP_BYTES. *from and *end: the part of the content that moved. */
static int
move_blocks(
	struct xc_shrink	*s,
	struct xfs_inode	*ip,
	xfs_fileoff_t		*from,
	xfs_fileoff_t		*end)
{
	struct xc_vol		*vol = s->vol;
	struct xfs_mount	*mp = &vol->mp;
	struct xfs_bmbt_irec	map;
	xfs_fileoff_t		off = 0;
	xfs_extlen_t		left = STEP_BYTES >> mp->m_sb.sb_blocklog;
	int			fork, pieces = XC_SHRINK_PIECES, found, error = 0;

	*from = *end = 0;
	/* the copies go to blocks that must be free since a batch that is on the disk */
	if (vol->journal.freed) {
		error = xc_op_done(vol, true, journal_commit(&vol->journal));
		if (error)
			return error;
	}
	for (fork = XFS_DATA_FORK; fork <= XFS_ATTR_FORK; fork++, off = 0) {
		while (left && pieces--) {
			found = next_out(vol, ip, fork, off, &map);
			if (found < 0)
				return found;
			if (!found)
				break;
			if (S_ISREG(VFS_I(ip)->i_mode) && fork == XFS_DATA_FORK) {
				map.br_blockcount = min_t(xfs_filblks_t, map.br_blockcount, left);
				error = move_data(s, ip, &map);
				if (error)
					return error;
				if (*end == 0)
					*from = map.br_startoff;
				off = *end = map.br_startoff + map.br_blockcount;
				left -= map.br_blockcount;
			} else {
				error = redo_unit(vol, ip, fork, &map, true, &off);
				if (error)
					return error;
			}
		}
		if (!left || pieces <= 0)
			break;
		found = map_tree_out(vol, ip, fork);
		if (found > 0)
			found = move_map_tree(vol, ip, fork);
		if (found < 0)
			return found;
	}
	return xc_op_finish(vol);
}

/* --- An inode changes number --- */

/* The blocks of the map say which inode they belong to. */
static int
own_map_tree(
	struct xc_vol		*vol,
	struct xfs_inode	*ip,
	int			fork,
	xfs_ino_t		old)
{
	struct xfs_mount	*mp = &vol->mp;
	struct xfs_ifork	*ifp = xfs_ifork_ptr(ip, fork);
	struct xfs_btree_cur	*cur;
	struct xfs_btree_block	*block;
	struct xfs_owner_info	before, after;
	struct xfs_perag	*pag;
	struct xfs_trans	*tp;
	struct xfs_buf		*bp, *agbp;
	union xfs_btree_ptr	first, next;
	xfs_fsblock_t		fsb;
	bool			more = true;
	int			level, error = 0;

	if (!ifp || ifp->if_format != XFS_DINODE_FMT_BTREE)
		return 0;
	xfs_rmap_ino_bmbt_owner(&before, old, fork);
	xfs_rmap_ino_bmbt_owner(&after, ip->i_ino, fork);
	level = be16_to_cpu(ifp->if_broot->bb_level) - 1;
	cur = xfs_bmbt_init_cursor(mp, NULL, ip, fork);
	block = xfs_btree_get_block(cur, level + 1, &bp);
	first = *xfs_btree_ptr_addr(cur, 1, block);
	/* the root is in the inode: its pointers are also those of siblings */
	for (; !error && level >= 0; level--) {
		next = first;
		for (more = true; !error && more; ) {
			error = libxfs_trans_alloc(mp, &M_RES(mp)->tr_write, 0, 0,
						   XFS_TRANS_RESERVE, &tp);
			if (error)
				break;
			cur->bc_tp = tp;
			error = ptr_place(cur, &next, &fsb);
			if (!error)
				error = read_block(cur, &next, &bp);
			if (error) {
				error = xc_op_cancel(vol, tp, error);
				break;
			}
			block = XFS_BUF_TO_BLOCK(bp);
			if (level && be64_to_cpu(next.l) == be64_to_cpu(first.l))
				first = *xfs_btree_ptr_addr(cur, 1, block);
			xfs_btree_get_sibling(cur, block, &next, XFS_BB_RIGHTSIB);
			more = !xfs_btree_ptr_is_null(cur, &next);
			block->bb_u.l.bb_owner = cpu_to_be64(ip->i_ino);
			libxfs_trans_log_buf(tp, bp, 0, mp->m_sb.sb_blocksize - 1);
			if (xfs_has_rmapbt(mp)) {
				pag = libxfs_perag_get(mp, XFS_FSB_TO_AGNO(mp, fsb));
				error = xfs_free_extent_fix_freelist(tp, pag, &agbp);
				if (!error)
					error = xfs_rmap_free(tp, agbp, pag,
						XFS_FSB_TO_AGBNO(mp, fsb), 1, &before);
				if (!error)
					error = xfs_rmap_alloc(tp, agbp, pag,
						XFS_FSB_TO_AGBNO(mp, fsb), 1, &after);
				libxfs_perag_put(pag);
			}
			error = end_trans(vol, tp, error, true);
		}
	}
	cur->bc_tp = NULL;
	if (!vol->dead)
		libxfs_btree_del_cursor(cur, 0);
	return error;
}

/* And so do the reverse map, and the blocks of directories, links and attributes. */
static int
own_extents(
	struct xc_vol		*vol,
	struct xfs_inode	*ip,
	int			fork,
	xfs_ino_t		old)
{
	struct xfs_mount	*mp = &vol->mp;
	struct xfs_ifork	*ifp = xfs_ifork_ptr(ip, fork);
	struct xfs_iext_cursor	icur;
	struct xfs_bmbt_irec	map;
	struct xfs_trans	*tp = NULL;
	xfs_fileoff_t		off;
	xfs_ino_t		ino = ip->i_ino;
	int			n = 0, error = 0;
	bool			more;

	if (!ifp || (ifp->if_format != XFS_DINODE_FMT_EXTENTS &&
		     ifp->if_format != XFS_DINODE_FMT_BTREE))
		return 0;
	more = xfs_iext_lookup_extent(ip, ifp, 0, &icur, &map);
	while (xfs_has_rmapbt(mp) && more && !error) {
		if (!tp)
			error = libxfs_trans_alloc(mp, &M_RES(mp)->tr_write, 0, 0,
						   XFS_TRANS_RESERVE, &tp);
		if (error)
			return error;
		ip->i_ino = old;		/* only read by the first call */
		xfs_rmap_unmap_extent(tp, ip, fork, &map);
		ip->i_ino = ino;
		xfs_rmap_map_extent(tp, ip, fork, &map);
		more = xfs_iext_next_extent(ifp, &icur, &map);
		if (++n % 16 == 0 || !more) {
			error = end_trans(vol, tp, 0, true);
			tp = NULL;
		}
	}
	if (error || (S_ISREG(VFS_I(ip)->i_mode) && fork == XFS_DATA_FORK))
		return error;
	for (off = 0; !error && xfs_iext_lookup_extent(ip, ifp, off, &icur, &map); ) {
		if (map.br_startoff < off)
			map.br_startoff = off;
		error = redo_unit(vol, ip, fork, &map, false, &off);
	}
	return error;
}

static int
fork_flags(
	struct xfs_inode	*ip,
	int			fork)
{
	struct xfs_ifork	*ifp = xfs_ifork_ptr(ip, fork);

	if (!ifp)
		return 0;
	switch (ifp->if_format) {
	case XFS_DINODE_FMT_DEV:	return XFS_ILOG_DEV;
	case XFS_DINODE_FMT_LOCAL:	return xfs_ilog_fdata(fork);
	case XFS_DINODE_FMT_EXTENTS:	return xfs_ilog_fext(fork);
	default:			return xfs_ilog_fbroot(fork);
	}
}

/* The new inode takes everything from ip, which keeps nothing. */
static int
take_inode(
	struct xc_vol		*vol,
	struct xfs_inode	*ip,
	xfs_ino_t		near,
	struct xfs_inode	**newp)
{
	struct xfs_mount	*mp = &vol->mp;
	struct xfs_inode	*nip, blank;
	struct xfs_trans	*tp;
	xfs_ino_t		ino;
	int			error;

	error = libxfs_trans_alloc(mp, &M_RES(mp)->tr_create, XFS_IALLOC_SPACE_RES(mp), 0, 0, &tp);
	if (error)
		return error;
	error = xfs_dialloc(&tp, near, VFS_I(ip)->i_mode, &ino);
	if (error)
		return end_trans(vol, tp, error, false);
	error = libxfs_iget(mp, tp, ino, XFS_IGET_CREATE, &nip);
	if (error)
		return xc_op_cancel(vol, tp, error);
	/* an inode without blocks nor content, as when it is freed */
	blank = *nip;
	*nip = *ip;
	nip->i_node = blank.i_node;
	nip->i_ino = ino;
	nip->i_imap = blank.i_imap;
	nip->i_itemp = NULL;
	blank.i_node = ip->i_node;
	blank.i_ino = ip->i_ino;
	blank.i_imap = ip->i_imap;
	blank.i_itemp = NULL;
	blank.i_vnode.i_mode = VFS_I(ip)->i_mode & ~S_IFMT;
	blank.i_vnode.i_mode |= S_IFREG;
	blank.i_vnode.i_nlink = 0;
	blank.i_vnode.i_count = VFS_I(ip)->i_count;
	blank.i_vnode.i_generation = VFS_I(ip)->i_generation;
	blank.i_df.if_format = XFS_DINODE_FMT_EXTENTS;
	blank.i_next_unlinked = NULLAGINO;
	*ip = blank;
	libxfs_trans_ijoin(tp, nip, 0);
	libxfs_trans_log_inode(tp, nip, XFS_ILOG_CORE | fork_flags(nip, XFS_DATA_FORK) |
			       (xfs_inode_has_attr_fork(nip) ? fork_flags(nip, XFS_ATTR_FORK) : 0));
	error = end_trans(vol, tp, 0, true);
	*newp = nip;
	return error;
}

static int
point_to(
	struct xc_shrink	*s,
	xfs_ino_t		dir,
	const char		*str,
	unsigned int		len,
	uint8_t			type,
	xfs_ino_t		ino)
{
	struct xc_vol		*vol = s->vol;
	struct xfs_mount	*mp = &vol->mp;
	struct xfs_name		name = { (const unsigned char *)str, len, type };
	struct xfs_inode	*dp;
	struct xfs_trans	*tp;
	uint			res = XFS_DIRENTER_SPACE_RES(mp, len);
	int			error;

	error = libxfs_iget(mp, NULL, dir, 0, &dp);
	if (error)
		return error;
	/* "." is not written in a directory that holds in its inode */
	if (len == 1 && *str == '.' && dp->i_df.if_format == XFS_DINODE_FMT_LOCAL)
		goto out;
	error = libxfs_trans_alloc(mp, &M_RES(mp)->tr_rename, res, 0, XFS_TRANS_RESERVE, &tp);
	if (error)
		goto out;
	libxfs_trans_ijoin(tp, dp, 0);
	error = libxfs_dir_replace(tp, dp, &name, ino, res);
	if (!error)
		libxfs_trans_log_inode(tp, dp, XFS_ILOG_CORE);
	error = end_trans(vol, tp, error, true);
	if (!error && s->changed)
		s->changed(s->ctx, dir, dir);
out:
	if (!vol->dead)
		libxfs_irele(dp);
	return error;
}

struct dirs {
	xfs_ino_t	*ino;
	unsigned int	nr, max;
	bool		failed;
	struct xc_vol	*vol;
};

/* The directories in this one: their ".." changes. */
static int
add_dir(
	void		*ctx,
	const char	*name,
	unsigned int	len,
	uint64_t	ino,
	uint64_t	pos)
{
	struct dirs		*d = ctx;
	struct xfs_inode	*ip;
	xfs_ino_t		*more;
	bool			is_dir;

	if (len <= 2 && !memcmp(name, "..", len))
		return 1;
	if (libxfs_iget(&d->vol->mp, NULL, ino, 0, &ip)) {
		d->failed = true;
		return 0;
	}
	is_dir = S_ISDIR(VFS_I(ip)->i_mode);
	libxfs_irele(ip);
	if (!is_dir)
		return 1;
	if (d->nr == d->max) {
		more = realloc(d->ino, (d->max * 2 + 64) * sizeof(*more));
		if (!more) {
			d->failed = true;
			return 0;
		}
		d->ino = more;
		d->max = d->max * 2 + 64;
	}
	d->ino[d->nr++] = ino;
	return 1;
}

/* Everything in one batch: the journal must have room for it. */
static int
check_batch(
	struct xc_vol		*vol,
	struct xfs_inode	*ip,
	unsigned int		names)
{
	struct xfs_mount	*mp = &vol->mp;
	struct xfs_btree_cur	*cur;
	xfs_extlen_t		n = 0;
	uint64_t		blocks = 0, bytes;
	int			fork, error = 0;

	for (fork = XFS_DATA_FORK; !error && fork <= XFS_ATTR_FORK; fork++) {
		struct xfs_ifork	*ifp = xfs_ifork_ptr(ip, fork);

		if (!ifp || ifp->if_format == XFS_DINODE_FMT_LOCAL ||
		    ifp->if_format == XFS_DINODE_FMT_DEV)
			continue;
		error = libxfs_iread_extents(NULL, ip, fork);
		if (error)
			break;
		if (xfs_has_rmapbt(mp))
			blocks += ifp->if_nextents / 16;
		if (ifp->if_format == XFS_DINODE_FMT_BTREE && S_ISREG(VFS_I(ip)->i_mode) &&
		    fork == XFS_DATA_FORK) {
			cur = xfs_bmbt_init_cursor(mp, NULL, ip, fork);
			error = xfs_btree_count_blocks(cur, &n);
			libxfs_btree_del_cursor(cur, error);
			blocks += n;
		}
	}
	if (error)
		return error;
	if (!S_ISREG(VFS_I(ip)->i_mode))
		blocks += ip->i_nblocks;
	bytes = XFS_FSB_TO_B(mp, blocks) + (uint64_t)names *
		(mp->m_dir_geo->blksize + M_IGEO(mp)->inode_cluster_size) + (256 << 10);
	if (bytes > BBTOB((uint64_t)vol->journal.log.l_logBBsize) / 4)
		return -EFBIG;
	return xc_op_done(vol, true, journal_commit(&vol->journal));
}

/* The room must be there before the first change: there is no way back. */
static int
check_room(
	struct xc_vol		*vol,
	unsigned int		blocks)
{
	struct xfs_mount	*mp = &vol->mp;
	struct xfs_trans	*tp;
	int			error;

	error = libxfs_trans_alloc(mp, &M_RES(mp)->tr_create, blocks, 0, 0, &tp);
	if (!error)
		libxfs_trans_cancel(tp);
	return error;
}

static int
move_inode(
	struct xc_shrink	*s,
	xfs_ino_t		old,
	struct place		**names,
	unsigned int		nr,
	xfs_ino_t		*newp)
{
	struct xc_vol		*vol = s->vol;
	struct xfs_mount	*mp = &vol->mp;
	struct dirs		dirs = { .vol = vol };
	struct xfs_inode	*ip, *nip = NULL;
	struct xfs_perag	*pag;
	uint64_t		pos = 0;
	unsigned int		i;
	uint8_t			type;
	int			fork, eof = 0, error;

	error = libxfs_iget(mp, NULL, old, 0, &ip);
	if (error)
		return error;
	type = libxfs_mode_to_ftype(VFS_I(ip)->i_mode);
	if (type == XFS_DIR3_FT_DIR) {
		error = xc_do_readdir((struct xc_inode *)ip, &pos, &eof, add_dir, &dirs);
		if (!error && (dirs.failed || !eof))
			error = -ENOMEM;
	}
	if (!error)
		error = check_batch(vol, ip, nr + dirs.nr);
	if (!error)
		error = check_room(vol, 64 + 2 * (nr + dirs.nr) + XFS_IALLOC_SPACE_RES(mp));
	if (!error)
		error = take_inode(vol, ip, names[0]->dir, &nip);
	if (error)
		goto out;

	/* from here on, an error abandons the volume: the disk still has the last batch */
	*newp = nip->i_ino;
	for (fork = XFS_DATA_FORK; !error && fork <= XFS_ATTR_FORK; fork++) {
		error = own_map_tree(vol, nip, fork, old);
		if (!error)
			error = own_extents(vol, nip, fork, old);
	}
	for (i = 0; !error && i < nr; i++)
		error = point_to(s, names[i]->dir, names[i]->name, names[i]->len, type, *newp);
	if (!error && type == XFS_DIR3_FT_DIR)
		error = point_to(s, *newp, ".", 1, type, *newp);
	for (i = 0; !error && i < dirs.nr; i++)
		error = point_to(s, dirs.ino[i], "..", 2, type, *newp);
	if (!error) {
		pag = libxfs_perag_get(mp, XFS_INO_TO_AGNO(mp, old));
		error = replay_ifree(pag, ip, -1);
		libxfs_perag_put(pag);
	}
	error = xc_op_done(vol, true, error);
	if (!error)
		error = xc_op_finish(vol);
out:
	free(dirs.ino);
	if (!vol->dead) {
		libxfs_irele(ip);
		if (nip)
			libxfs_irele(nip);
	}
	return error;
}

/* --- Going through the volume --- */

/* The first inode in use from *ino. */
static int
next_inode(
	struct xfs_mount	*mp,
	xfs_ino_t		*ino)
{
	xfs_agnumber_t		agno = XFS_INO_TO_AGNO(mp, *ino);
	xfs_agino_t		agino = XFS_INO_TO_AGINO(mp, *ino);
	struct xfs_inobt_rec_incore rec;
	struct xfs_btree_cur	*cur;
	struct xfs_perag	*pag;
	struct xfs_buf		*agbp;
	int			found, i, hit = -1, error;

	for (; agno < mp->m_sb.sb_agcount; agno++, agino = 0) {
		pag = libxfs_perag_get(mp, agno);
		error = xfs_ialloc_read_agi(pag, NULL, &agbp);
		if (error) {
			libxfs_perag_put(pag);
			return error;
		}
		cur = xfs_inobt_init_cursor(pag, NULL, agbp, XFS_BTNUM_INO);
		error = xfs_inobt_lookup(cur, agino, XFS_LOOKUP_LE, &found);
		if (!error && !found)
			error = xfs_inobt_lookup(cur, 0, XFS_LOOKUP_GE, &found);
		while (!error && found && hit < 0) {
			error = xfs_inobt_get_rec(cur, &rec, &found);
			if (error || !found)
				break;
			for (i = 0; i < XFS_INODES_PER_CHUNK && hit < 0; i++)
				if (rec.ir_startino + i >= agino && !(rec.ir_free & XFS_INOBT_MASK(i)))
					hit = i;
			if (hit < 0)
				error = xfs_btree_increment(cur, 0, &found);
		}
		libxfs_btree_del_cursor(cur, error);
		libxfs_buf_relse(agbp);
		libxfs_perag_put(pag);
		if (error)
			return error;
		if (hit >= 0) {
			*ino = XFS_AGINO_TO_INO(mp, agno, rec.ir_startino + hit);
			return 0;
		}
	}
	return -ENOENT;
}

struct seek {
	struct xc_shrink	*s;
	bool			failed;
};

static struct place *
new_place(
	xfs_ino_t		ino,
	xfs_ino_t		dir,
	const char		*name,
	unsigned int		len)
{
	struct place		*p = malloc(sizeof(*p) + len + 1);

	if (p) {
		p->next = NULL;
		p->ino = ino;
		p->dir = dir;
		p->len = len;
		memcpy(p->name, name, len);
		p->name[len] = 0;
	}
	return p;
}

/* Stops at the first name whose inode is out. */
static int
seek_name(
	void		*ctx,
	const char	*name,
	unsigned int	len,
	uint64_t	ino,
	uint64_t	pos)
{
	struct seek		*k = ctx;

	if ((len <= 2 && !memcmp(name, "..", len)) || !ino_is_out(k->s->vol, ino))
		return 1;
	k->s->found = new_place(ino, k->s->dir, name, len);
	k->failed = !k->s->found;
	return 0;
}

static int
push(
	struct xc_shrink	*s,
	xfs_ino_t		ino)
{
	xfs_ino_t		*more;

	if (s->nr_todo == s->max_todo) {
		more = realloc(s->todo, (s->max_todo * 2 + 256) * sizeof(*more));
		if (!more)
			return -ENOMEM;
		s->todo = more;
		s->max_todo = s->max_todo * 2 + 256;
	}
	s->todo[s->nr_todo++] = ino;
	return 0;
}

static void
free_places(
	struct xc_shrink	*s)
{
	struct place		*p;
	unsigned int		i;

	for (i = 0; i < HASH; i++) {
		while ((p = s->places[i])) {
			s->places[i] = p->next;
			free(p);
		}
	}
	s->nr_places = 0;
	free(s->found);
	s->found = NULL;
}

static void
start_pass(
	struct xc_shrink	*s)
{
	free_places(s);
	s->next = s->file = s->dir = 0;
	s->nr_todo = 0;
	s->moved = false;
}

/*
 * The names of a file with several: 1 once all of them are known. They are then out of the list,
 * in s->names.
 */
static int
gather_names(
	struct xc_shrink	*s,
	unsigned int		nlink)
{
	struct place		**at = &s->places[s->found->ino % HASH], **p, *q;
	unsigned int		n = 0;

	for (q = *at; q; q = q->next) {
		if (q->ino != s->found->ino)
			continue;
		if (q->dir == s->found->dir && q->len == s->found->len &&
		    !memcmp(q->name, s->found->name, q->len)) {
			free(s->found);		/* the directory was read again */
			s->found = NULL;
			return 0;
		}
		n++;
	}
	if (nlink > MAX_NAMES)
		return -EFBIG;
	if (n + 1 < nlink) {
		if (s->nr_places == MAX_KNOWN)
			return -ENOMEM;
		s->nr_places++;
		s->found->next = *at;
		*at = s->found;
		s->found = NULL;
		return 0;
	}
	s->names = malloc((n + 1) * sizeof(*s->names));
	if (!s->names)
		return -ENOMEM;
	s->names[0] = s->found;
	s->nr_names = 1;
	for (p = at; (q = *p); ) {
		if (q->ino != s->found->ino) {
			p = &q->next;
			continue;
		}
		*p = q->next;
		s->nr_places--;
		s->names[s->nr_names++] = q;
	}
	s->found = NULL;
	return 1;
}

static void
drop_names(
	struct xc_shrink	*s)
{
	while (s->nr_names)
		free(s->names[--s->nr_names]);
	free(s->names);
	s->names = NULL;
}

/* A name was found: can its inode move now? */
static int
look_at_found(
	struct xc_shrink	*s)
{
	struct xfs_inode	*ip;
	unsigned int		nlink;
	int			error;

	error = libxfs_iget(&s->vol->mp, NULL, s->found->ino, 0, &ip);
	if (error)
		return error;
	nlink = S_ISDIR(VFS_I(ip)->i_mode) ? 1 : VFS_I(ip)->i_nlink;
	libxfs_irele(ip);
	return gather_names(s, nlink);
}

/* Do these names still lead there? Others can have changed them since. */
static bool
names_are_right(
	struct xc_shrink	*s)
{
	struct xfs_inode	*dp, *ip;
	struct place		*p;
	unsigned int		i, nlink;
	bool			right = true;
	xfs_ino_t		ino;

	if (libxfs_iget(&s->vol->mp, NULL, s->names[0]->ino, 0, &ip))
		return false;
	nlink = S_ISDIR(VFS_I(ip)->i_mode) ? 1 : VFS_I(ip)->i_nlink;
	right = VFS_I(ip)->i_mode && nlink == s->nr_names;
	libxfs_irele(ip);
	for (i = 0; right && i < s->nr_names; i++) {
		struct xfs_name	name;

		p = s->names[i];
		name = (struct xfs_name){ (const unsigned char *)p->name, p->len, 0 };
		if (libxfs_iget(&s->vol->mp, NULL, p->dir, 0, &dp))
			return false;
		right = S_ISDIR(VFS_I(dp)->i_mode) &&
			!libxfs_dir_lookup(NULL, dp, &name, &ino, NULL) && ino == p->ino;
		libxfs_irele(dp);
	}
	return right;
}

/* The files that must stay where they are: those of BitLocker. */
static bool
is_fixed(
	struct xc_shrink	*s,
	xfs_ino_t		ino)
{
	unsigned int		i;

	for (i = 0; i < s->nr_fixed; i++)
		if (s->fixed[i] == ino)
			return true;
	return false;
}

/* Up to STEP_INODES inodes. *ino: the next file to change; zero: call again. 0: all is done. */
static int
find_file(
	struct xc_shrink	*s,
	uint64_t		*ino)
{
	struct xc_vol		*vol = s->vol;
	struct xfs_mount	*mp = &vol->mp;
	struct seek		k = { s, false };
	struct xfs_inode	*ip;
	int			budget = STEP_INODES, eof, error;

	*ino = 0;
	while (budget-- > 0) {
		if (s->dir) {
			error = libxfs_iget(mp, NULL, s->dir, 0, &ip);
			if (error == -ENOMEM || error == -EIO)
				return error;
			if (error || !S_ISDIR(VFS_I(ip)->i_mode)) {
				s->dir = 0;		/* removed in the meantime */
				s->moved = true;
				if (!error)
					libxfs_irele(ip);
				continue;
			}
			error = xc_do_readdir((struct xc_inode *)ip, &s->pos, &eof, seek_name, &k);
			libxfs_irele(ip);
			if (!error && k.failed)
				error = -ENOMEM;
			if (error)
				return error;
			if (!s->found) {
				if (eof)
					s->dir = 0;
				continue;
			}
			s->pos++;		/* this name was looked at */
			error = is_fixed(s, s->found->ino) ? -EBUSY : look_at_found(s);
			if (error < 0)
				return error;
			if (error) {
				*ino = s->names[0]->ino;
				return 1;
			}
			continue;
		}
		if (s->file) {
			error = libxfs_iget(mp, NULL, s->file, 0, &ip);
			if (error == -ENOMEM || error == -EIO)
				return error;
			if (error || !VFS_I(ip)->i_mode) {
				error = 0;
			} else {
				error = blocks_out(vol, ip);
				if (error > 0 && is_fixed(s, s->file))
					error = -EBUSY;
			}
			if (ip)
				libxfs_irele(ip);
			if (error < 0)
				return error;
			if (error) {
				*ino = s->file;
				return 1;
			}
			s->file = 0;
			continue;
		}
		if (s->nr_todo) {
			s->file = s->todo[--s->nr_todo];
		} else {
			error = next_inode(mp, &s->next);
			if (error == -ENOENT) {
				if (!s->moved)
					return 0;
				if (++s->passes == MAX_PASSES)
					return -EBUSY;
				start_pass(s);
				return 1;
			}
			if (error)
				return error;
			s->file = s->next++;
			/* its parent will move it, and then its content is looked at */
			if (ino_is_out(vol, s->file)) {
				s->file = 0;
				continue;
			}
		}
		error = libxfs_iget(mp, NULL, s->file, 0, &ip);
		if (error)
			return error;
		if (S_ISDIR(VFS_I(ip)->i_mode)) {
			s->dir = s->file;
			s->pos = 0;
		}
		libxfs_irele(ip);
	}
	return 1;
}

/* --- What a group keeps for itself --- */

static struct xfs_btree_cur *
open_group_tree(
	int			which,
	struct xfs_mount	*mp,
	struct xfs_trans	*tp,
	struct xfs_buf		*agf,
	struct xfs_buf		*agi,
	struct xfs_perag	*pag)
{
	switch (which) {
	case 0:	return xfs_allocbt_init_cursor(mp, tp, agf, pag, XFS_BTNUM_BNO);
	case 1:	return xfs_allocbt_init_cursor(mp, tp, agf, pag, XFS_BTNUM_CNT);
	case 2:	return xfs_inobt_init_cursor(pag, tp, agi, XFS_BTNUM_INO);
	case 3:	return xfs_has_finobt(mp) ? xfs_inobt_init_cursor(pag, tp, agi,
							XFS_BTNUM_FINO) : NULL;
	case 4:	return xfs_has_rmapbt(mp) ? libxfs_rmapbt_init_cursor(mp, tp, agf, pag) : NULL;
	case 5:	return xfs_has_reflink(mp) ? libxfs_refcountbt_init_cursor(mp, tp, agf, pag) : NULL;
	}
	return NULL;
}
#define GROUP_TREES	6

/* The blocks that a group keeps ready for its trees. Returns 1 if some went away. */
static int
drain_ready_blocks(
	struct xc_vol		*vol,
	struct xfs_perag	*pag)
{
	struct xfs_mount	*mp = &vol->mp;
	struct xfs_owner_info	oinfo = XFS_RMAP_OINFO_AG;
	struct xfs_trans	*tp;
	struct xfs_buf		*agbp;
	xfs_agblock_t		bno;
	unsigned int		i, n;
	int			freed = 0, error;

	error = libxfs_trans_alloc(mp, &M_RES(mp)->tr_write, 0, 0, XFS_TRANS_RESERVE, &tp);
	if (error)
		return error;
	error = xfs_free_extent_fix_freelist(tp, pag, &agbp);
	n = pag->pagf_flcount;
	for (i = 0; !error && i < n; i++) {
		error = xfs_alloc_get_freelist(pag, tp, agbp, &bno, 0);
		if (!error && bno == NULLAGBLOCK)
			error = -EFSCORRUPTED;
		if (error)
			break;
		/* giving one back can need others: only one at a time */
		if (!freed && journal_is_out(&vol->journal, pag->pag_agno, bno, 1, true)) {
			error = xfs_free_agfl_block(tp, pag->pag_agno, bno, agbp, &oinfo);
			freed = 1;
		} else {
			error = xfs_alloc_put_freelist(pag, tp, agbp, NULL, bno, 0);
		}
	}
	error = end_trans(vol, tp, error, true);
	return error ? error : freed;
}

/* The trees of a group that stays, but loses a part. 1: call again. */
static int
move_group_trees(
	struct xc_vol		*vol,
	xfs_agnumber_t		agno)
{
	struct xfs_mount	*mp = &vol->mp;
	struct xfs_perag	*pag = libxfs_perag_get(mp, agno);
	struct xfs_btree_cur	*cur;
	struct xfs_trans	*tp;
	struct xfs_buf		*agf, *agi;
	int			i, left, again = 0, error;

	error = drain_ready_blocks(vol, pag);
	if (error) {
		libxfs_perag_put(pag);
		return error;
	}
	for (i = 0; !error && i < GROUP_TREES; i++) {
		error = libxfs_trans_alloc(mp, &M_RES(mp)->tr_write, 16, 0, XFS_TRANS_RESERVE, &tp);
		if (error)
			break;
		error = xfs_ialloc_read_agi(pag, tp, &agi);
		if (!error)
			error = xfs_free_extent_fix_freelist(tp, pag, &agf);
		if (!error) {
			cur = open_group_tree(i, mp, tp, agf, agi, pag);
			left = 1;
			if (cur) {
				error = walk_btree(vol, cur, &left);
				libxfs_btree_del_cursor(cur, error);
				if (!left)
					again = 1;
			}
		}
		error = end_trans(vol, tp, error, false);
	}
	libxfs_perag_put(pag);
	if (!error)
		error = xc_op_finish(vol);
	return error ? error : again;
}

/* Is this part of the group free as a whole? 1: yes. */
static int
part_is_free(
	struct xfs_mount	*mp,
	const struct xc_out	*o)
{
	struct xfs_perag	*pag = libxfs_perag_get(mp, o->agno);
	struct xfs_btree_cur	*cur;
	struct xfs_buf		*agbp;
	xfs_agblock_t		bno;
	xfs_extlen_t		len;
	int			found, error;

	error = libxfs_alloc_read_agf(pag, NULL, 0, &agbp);
	if (!error) {
		cur = xfs_allocbt_init_cursor(mp, NULL, agbp, pag, XFS_BTNUM_BNO);
		error = xfs_alloc_lookup_le(cur, o->trees, 0, &found);
		if (!error && found)
			error = xfs_alloc_get_rec(cur, &bno, &len, &found);
		if (!error)
			found = found && bno <= o->trees && bno + len >= o->end;
		libxfs_btree_del_cursor(cur, error);
		libxfs_buf_relse(agbp);
	}
	libxfs_perag_put(pag);
	return error ? error : found;
}

/* Does the group only contain what a new one would? 1: yes. The journal does not count. */
static int
group_is_empty(
	struct xfs_mount	*mp,
	xfs_agnumber_t		agno)
{
	struct xfs_perag	*pag = libxfs_perag_get(mp, agno);
	struct xfs_btree_cur	*cur;
	struct xfs_buf		*agf, *agi;
	struct xfs_agi		*a;
	uint64_t		used;
	xfs_extlen_t		n;
	int			i, same = 0, error;

	error = xfs_ialloc_read_agi(pag, NULL, &agi);
	if (error)
		goto put;
	error = libxfs_alloc_read_agf(pag, NULL, 0, &agf);
	if (error)
		goto put_agi;
	a = agi->b_addr;
	used = 4 * mp->m_sb.sb_sectsize;
	used = XFS_B_TO_FSB(mp, used) + pag->pagf_freeblks + pag->pagf_flcount;
	/* inodes that were freed one by one can still have their blocks */
	used += be32_to_cpu(a->agi_count) / mp->m_sb.sb_inopblock;
	for (i = 0; !error && i < GROUP_TREES; i++) {
		cur = open_group_tree(i, mp, NULL, agf, agi, pag);
		if (!cur)
			continue;
		error = xfs_btree_count_blocks(cur, &n);
		libxfs_btree_del_cursor(cur, error);
		used += n;
	}
	if (XFS_FSB_TO_AGNO(mp, mp->m_sb.sb_logstart) == agno)
		used += mp->m_sb.sb_logblocks;
	same = a->agi_count == a->agi_freecount && used == pag->block_count;
	libxfs_buf_relse(agf);
put_agi:
	libxfs_buf_relse(agi);
put:
	libxfs_perag_put(pag);
	return error ? error : same;
}

/* --- The journal --- */

/* A free place for a journal of the same size. 1: found; 0: some files must leave first. */
static int
find_log_place(
	struct xc_shrink	*s,
	struct xc_out		*place)
{
	struct xfs_mount	*mp = &s->vol->mp;
	xfs_extlen_t		want = mp->m_sb.sb_logblocks, len, best = 0, room, must;
	xfs_agnumber_t		agno;
	struct xfs_perag	*pag;
	struct xfs_btree_cur	*cur;
	struct xfs_buf		*agbp;
	xfs_agblock_t		bno, end;
	const xfs_agblock_t	own = mp->m_sb.sb_agblocks - xfs_alloc_ag_max_usable(mp) +
					FEW_BLOCKS;
	xfs_agblock_t		least;
	const struct xc_out	*cut = &s->vol->journal.out[0];
	bool			roomy;
	int			found, error = 0;

	/* never in the first group: xfs_repair deduces the number of the root directory from that */
	for (agno = s->count; !error && --agno > 0; ) {
		pag = libxfs_perag_get(mp, agno);
		error = libxfs_alloc_read_agf(pag, NULL, 0, &agbp);
		if (error) {
			libxfs_perag_put(pag);
			return error;
		}
		end = pag->block_count;
		least = own;
		room = pag->pagf_freeblks;
		must = xfs_ag_resv_needed(pag, XFS_AG_RESV_NONE) + FEW_BLOCKS;
		if (agno == s->count - 1 && cut->end) {
			end = cut->start;
			room -= min(room, cut->free);
			must = s->keep;
			least += must;
		}
		/* what the group keeps for its trees stays possible beside the journal */
		roomy = room >= want + must;
		cur = xfs_allocbt_init_cursor(mp, NULL, agbp, pag, XFS_BTNUM_CNT);
		error = xfs_alloc_lookup_ge(cur, 0, want, &found);
		while (!error && found && roomy) {
			error = xfs_alloc_get_rec(cur, &bno, &len, &found);
			if (error || !found)
				break;
			if (bno < end && min(bno + len, end) - bno >= want) {
				place->agno = agno;
				place->start = place->trees = bno;
				place->end = bno + want;
				libxfs_btree_del_cursor(cur, 0);
				libxfs_buf_relse(agbp);
				libxfs_perag_put(pag);
				return 1;
			}
			error = xfs_btree_increment(cur, 0, &found);
		}
		libxfs_btree_del_cursor(cur, error);
		libxfs_buf_relse(agbp);
		/* otherwise, the end of the group with the most free room */
		if (agno == s->count - 1 && cut->end)
			must = 0;		/* already kept, see cut_group() */
		if (end >= want + least + must && room > best) {
			best = room;
			place->agno = agno;
			place->end = end;
			place->trees = end - want;
			place->start = place->trees - must;
		}
		libxfs_perag_put(pag);
	}
	if (error)
		return error;
	return best ? 0 : -ENOSPC;
}

static char *
next_block(char *p, int off, void *ctx)
{
	return p + off;
}

/* As libxfs_log_clear(), without keeping it all in memory. 0: the end; 1: call again. */
static int
format_log(
	struct xc_shrink	*s)
{
	struct xfs_mount	*mp = &s->vol->mp;
	struct xc_out		*o = &s->vol->journal.out[1];
	uint64_t		base = BBTOB(XFS_AGB_TO_DADDR(mp, o->agno, o->trees));
	uint			length = XFS_FSB_TO_BB(mp, mp->m_sb.sb_logblocks), len, first;
	int			fd = s->vol->xi.data.fd, sunit = mp->m_sb.sb_logsunit, n, error = 0;
	uint			cycle = s->cycle;
	char			*buf = malloc(LOG_CHUNK);

	if (!buf)
		return -ENOMEM;
	first = max(sunit ? (uint)BTOBB(sunit) : 2, 2U);
	for (n = 0; !error && n < 64 && s->formatted < length; n++) {
		memset(buf, 0, LOG_CHUNK);
		if (!s->formatted) {
			len = first;
			libxfs_log_header(buf, &mp->m_sb.sb_uuid, 2, sunit, XLOG_FMT_LINUX_LE,
				xlog_assign_lsn(cycle, 0), xlog_assign_lsn(cycle - 1, length - len),
				next_block, NULL);
		} else {
			len = min(length - s->formatted, (uint)BTOBB(LOG_CHUNK));
			libxfs_log_header(buf, &mp->m_sb.sb_uuid, 2, BBTOB(len), XLOG_FMT_LINUX_LE,
				xlog_assign_lsn(cycle - 1, s->formatted),
				xlog_assign_lsn(cycle - 1, s->formatted - s->last), next_block, NULL);
		}
		error = xc_disk_write(fd, buf, BBTOB(len), base + BBTOB((uint64_t)s->formatted));
		s->last = len;
		s->formatted += len;
	}
	free(buf);
	return error ? error : s->formatted < length;
}

/*
 * The journal that is on the disk is ended, cleanly. The change of place is the first batch of the
 * new one, which counts as soon as the superblock, one sector, points to it.
 */
static int
switch_log(
	struct xc_shrink	*s)
{
	struct xc_vol		*vol = s->vol;
	struct xfs_mount	*mp = &vol->mp;
	struct journal		*j = &vol->journal;
	struct xfs_sb		*sb = &mp->m_sb;
	struct xc_out		place = j->out[1];
	xfs_fsblock_t		to = XFS_AGB_TO_FSB(mp, place.agno, place.trees), from = sb->sb_logstart;
	struct xfs_alloc_arg	args = {
		.mp		= mp,
		.minlen		= sb->sb_logblocks,
		.maxlen		= sb->sb_logblocks,
		.prod		= 1,
		.alignment	= 1,
		.oinfo		= XFS_RMAP_OINFO_LOG,
		.resv		= XFS_AG_RESV_NONE,
	};
	struct xfs_trans	*tp;
	struct xfs_dsb		*dsb;
	int			error;

	error = xc_op_done(vol, true, journal_commit(j));
	if (!error)
		error = xc_disk_flush(vol->xi.data.fd);
	if (error)
		return error;
	/* its place becomes free for a moment, only for it */
	memset(&j->out[1], 0, sizeof(j->out[1]));
	error = count_out(vol);
	if (error)
		return error;
	error = libxfs_trans_alloc(mp, &M_RES(mp)->tr_write, sb->sb_logblocks + 16, 0, 0, &tp);
	if (error) {
		j->out[1] = place;
		return error;
	}
	args.tp = tp;
	args.pag = libxfs_perag_get(mp, place.agno);
	error = xfs_alloc_vextent_exact_bno(&args, to);
	libxfs_perag_put(args.pag);
	tp->t_highest_agno = NULLAGNUMBER;
	if (!error && args.fsbno != to)
		error = -ENOSPC;
	if (error)
		return end_trans(vol, tp, error, false);
	args.pag = libxfs_perag_get(mp, XFS_FSB_TO_AGNO(mp, from));
	error = xfs_free_extent(tp, args.pag, XFS_FSB_TO_AGBNO(mp, from), sb->sb_logblocks,
				&XFS_RMAP_OINFO_LOG, XFS_AG_RESV_NONE);
	libxfs_perag_put(args.pag);
	if (error)
		return xc_op_cancel(vol, tp, error);
	sb->sb_logstart = to;
	libxfs_log_sb(tp);
	error = end_trans(vol, tp, 0, true);
	if (error)
		return error;

	dsb = calloc(1, sb->sb_sectsize);
	if (!dsb)
		return xc_op_done(vol, true, -ENOMEM);
	/* what the disk has now, not what the batch will put there */
	error = journal_end_old(j);
	if (!error && pread(vol->xi.data.fd, dsb, sb->sb_sectsize, 0) != sb->sb_sectsize)
		error = -EIO;
	if (!error) {
		dsb->sb_logstart = cpu_to_be64(to);
		xfs_update_cksum((char *)dsb, sb->sb_sectsize, XFS_SB_CRC_OFF);
		mp->m_logdev_targp = mp->m_ddev_targp;
		error = journal_begin_new(j, XFS_FSB_TO_DADDR(mp, to), s->cycle,
				max(sb->sb_logsunit ? (int)BTOBB(sb->sb_logsunit) : 2, 2), dsb,
				sb->sb_sectsize);
	}
	free(dsb);
	return xc_op_done(vol, true, error);
}

/* --- The whole --- */

/* The files of BitLocker; see xc_reserved(). */
static int
add_fixed(
	void		*ctx,
	const char	*name,
	unsigned int	len,
	uint64_t	ino,
	uint64_t	pos)
{
	struct xc_shrink	*s = ctx;

	if (len > 5 && !memcmp(name, "FVE2.", 5) && s->nr_fixed < ARRAY_SIZE(s->fixed))
		s->fixed[s->nr_fixed++] = ino;
	return 1;
}

static int
find_fixed(
	struct xc_shrink	*s)
{
	struct xfs_mount	*mp = &s->vol->mp;
	struct xfs_name		reserve = { (const unsigned char *)".bitlocker-reserved", 19, 0 };
	struct xfs_name		home = { (const unsigned char *)"System Volume Information", 25, 0 };
	struct xfs_inode	*root, *dp;
	xfs_ino_t		ino;
	uint64_t		pos = 0;
	int			eof, error;

	error = libxfs_iget(mp, NULL, mp->m_sb.sb_rootino, 0, &root);
	if (error)
		return error;
	if (!libxfs_dir_lookup(NULL, root, &reserve, &ino, NULL))
		s->fixed[s->nr_fixed++] = ino;
	if (!libxfs_dir_lookup(NULL, root, &home, &ino, NULL) &&
	    !libxfs_iget(mp, NULL, ino, 0, &dp)) {
		if (S_ISDIR(VFS_I(dp)->i_mode))
			error = xc_do_readdir((struct xc_inode *)dp, &pos, &eof, add_fixed, s);
		libxfs_irele(dp);
	}
	libxfs_irele(root);
	return error;
}

static void
allow_inodes(
	struct xc_shrink	*s,
	bool			allow)
{
	struct xfs_mount	*mp = &s->vol->mp;
	struct journal		*j = &s->vol->journal;
	struct xfs_perag	*pag;
	xfs_agnumber_t		agno;

	for_each_perag(mp, agno, pag) {
		if (allow || !((j->gone && agno >= j->gone) ||
			       (j->out[0].end && j->out[0].agno == agno) ||
			       (j->out[1].end && j->out[1].agno == agno)))
			set_bit(XFS_AGSTATE_ALLOWS_INODES, &pag->pag_opstate);
		else
			clear_bit(XFS_AGSTATE_ALLOWS_INODES, &pag->pag_opstate);
	}
}

/* The number of groups, and what stays of the last one, for this size. */
static int
geometry(
	struct xfs_mount	*mp,
	uint64_t		bytes,
	xfs_agnumber_t		*count,
	xfs_agblock_t		*cut)
{
	struct xfs_sb		*sb = &mp->m_sb;
	xfs_rfsblock_t		blocks = bytes >> sb->sb_blocklog;
	xfs_agblock_t		rest = blocks % sb->sb_agblocks;

	*count = blocks / sb->sb_agblocks;
	*cut = sb->sb_agblocks;
	/* a tiny group would be of no use: this end of the partition stays unused */
	if (rest >= max((xfs_agblock_t)XFS_MIN_AG_BLOCKS, (xfs_agblock_t)XFS_B_TO_FSB(mp, 4 << 20))) {
		(*count)++;
		*cut = rest;
	}
	return *count < 2 || blocks > sb->sb_dblocks ? -EINVAL : 0;
}

/*
 * What stays of the last group must have enough free blocks for its trees. If the files left too
 * few of them, those at the end of this part go too.
 */
static int
cut_group(
	struct xc_shrink	*s)
{
	struct xfs_mount	*mp = &s->vol->mp;
	struct xfs_sb		*sb = &mp->m_sb;
	struct xc_out		*o = &s->vol->journal.out[0];
	struct xfs_perag	*pag = libxfs_perag_get(mp, s->count - 1);
	xfs_agblock_t		start = s->cut, first = 0, last = 0, own;
	uint64_t		asked = pag->pag_meta_resv.ar_asked + pag->pag_rmapbt_resv.ar_asked;
	xfs_extlen_t		n, room;
	int			error = 0;

	if (s->cut >= pag->block_count)
		goto put;
	s->keep = asked * s->cut / pag->block_count + FEW_BLOCKS;
	if (XFS_FSB_TO_AGNO(mp, sb->sb_logstart) == pag->pag_agno) {
		first = XFS_FSB_TO_AGBNO(mp, sb->sb_logstart);
		last = first + sb->sb_logblocks;
		/* it leaves if it is cut */
		if (last > s->cut)
			last = first;
	}
	own = sb->sb_agblocks - xfs_alloc_ag_max_usable(mp);
	for (;;) {
		error = free_between(mp, pag->pag_agno, 0, start, &n);
		if (error)
			goto put;
		room = n + s->cut - start;
		if (first < last && start < last)
			room -= last - max(start, first);
		if (room >= s->keep || start <= own)
			break;
		n = s->keep - room;
		start = start > own + n ? start - n : own;
		if (first < last && start < last && start > first)
			start = first;
	}
	o->agno = pag->pag_agno;
	o->start = start;
	o->trees = s->cut;
	o->end = pag->block_count;
put:
	libxfs_perag_put(pag);
	return error;
}

static NOINLINE int
do_begin(
	struct xc_vol		*vol,
	uint64_t		bytes,
	void			(*changed)(void *, uint64_t, uint64_t),
	void			*ctx)
{
	struct xfs_mount	*mp = &vol->mp;
	struct journal		*j = &vol->journal;
	struct xc_shrink	*s;
	xfs_agnumber_t		count;
	xfs_agblock_t		cut;
	int			error;

	if (vol->shrink)
		return -EBUSY;
	if (mp->m_sb.sb_inopblock > XFS_INODES_PER_CHUNK)
		return -EOPNOTSUPP;
	error = geometry(mp, bytes, &count, &cut);
	if (error)
		return error;
	s = calloc(1, sizeof(*s));
	if (!s)
		return -ENOMEM;
	s->vol = vol;
	s->changed = changed;
	s->ctx = ctx;
	s->count = count;
	s->cut = cut;
	s->maxicount = M_IGEO(mp)->maxicount;
	vol->shrink = s;
	error = find_fixed(s);
	if (error)
		goto fail;
	if (count < mp->m_sb.sb_agcount)
		j->gone = count;
	error = cut_group(s);
	if (!error)
		error = count_out(vol);
	if (error)
		goto fail;
	if ((int64_t)mp->m_sb.sb_fdblocks < mp->m_withheld + xfs_trans_promised(mp) + mp->m_alloc_set_aside) {
		error = -ENOSPC;
		goto fail;
	}
	/* for a time, inodes exist twice */
	M_IGEO(mp)->maxicount = 0;
	allow_inodes(s, false);
	start_pass(s);
	return 0;
fail:
	xc_shrink_forget(vol);
	return error;
}

static bool
log_is_out(
	struct xc_vol		*vol)
{
	struct xfs_mount	*mp = &vol->mp;

	return journal_is_out(&vol->journal, XFS_FSB_TO_AGNO(mp, mp->m_sb.sb_logstart),
			XFS_FSB_TO_AGBNO(mp, mp->m_sb.sb_logstart), mp->m_sb.sb_logblocks, true);
}

static int
step_shrink(
	struct xc_shrink	*s,
	uint64_t		*ino)
{
	struct xc_vol		*vol = s->vol;
	struct xfs_mount	*mp = &vol->mp;
	struct journal		*j = &vol->journal;
	xfs_agnumber_t		agno;
	int			i, error;

	*ino = 0;
	error = count_out(vol);
	if (error)
		return error;
	switch (s->phase) {
	case SHRINK_FILES:
		drop_names(s);
		error = find_file(s, ino);
		if (error)
			return error;
		s->tries = 0;
		s->phase = SHRINK_TREES;
		if (!log_is_out(vol) || j->out[1].end)
			return 1;
		/* the journal leaves before the trees: they can need the room that it takes */
		error = find_log_place(s, &j->out[1]);
		if (error < 0)
			return error;
		allow_inodes(s, false);
		if (!error) {
			s->phase = SHRINK_FILES;
			s->passes = 0;
			start_pass(s);
		}
		return 1;
	case SHRINK_TREES:
		i = j->out[1].end ? 1 : 0;
		if (j->out[i].end) {
			error = move_group_trees(vol, j->out[i].agno);
			if (error) {
				/* many blocks, one at a time; but not for ever */
				if (error > 0 && ++s->tries > 100000)
					error = -EBUSY;
				return error;
			}
			error = part_is_free(mp, &j->out[i]);
			if (error <= 0)
				return error ? error : -EBUSY;
		}
		if (i) {
			s->formatted = 0;
			s->phase = SHRINK_LOG;
			return 1;
		}
		for (agno = s->count; agno < mp->m_sb.sb_agcount; agno++) {
			error = group_is_empty(mp, agno);
			if (error <= 0)
				return error ? error : -EBUSY;
		}
		s->phase = SHRINK_READY;
		return 0;
	case SHRINK_LOG:
		if (!s->formatted) {
			/* these blocks must be free on the disk too */
			error = xc_op_done(vol, true, journal_commit(j));
			if (error)
				return error;
			s->cycle = j->log.l_curr_cycle + 1000;
			if (s->cycle >= XLOG_HEADER_MAGIC_NUM)
				return -EOPNOTSUPP;
		}
		error = format_log(s);
		if (error)
			return error;
		if (j->log.l_curr_cycle >= (int)s->cycle) {
			s->formatted = 0;	/* so many changes since: again */
			return 1;
		}
		error = switch_log(s);
		if (!error)
			error = xc_op_done(vol, true, xc_write_copies(vol, mp->m_sb.sb_agcount));
		if (error)
			return error;
		allow_inodes(s, false);
		s->tries = 0;
		s->phase = SHRINK_TREES;
		return 1;
	default:
		return 0;
	}
}

static NOINLINE int
do_move(
	struct xc_vol		*vol,
	struct xc_moved		*moved)
{
	struct xc_shrink	*s = vol->shrink;
	struct xfs_mount	*mp = &vol->mp;
	struct xfs_inode	*ip;
	xfs_fileoff_t		from, end;
	xfs_ino_t		new;
	int			error;

	memset(moved, 0, sizeof(*moved));
	s->moved = true;
	if (s->names) {
		moved->ino = moved->new_ino = s->names[0]->ino;
		if (!names_are_right(s)) {
			drop_names(s);		/* the next pass will see */
			return 0;
		}
		error = move_inode(s, moved->ino, s->names, s->nr_names, &new);
		drop_names(s);
		if (error)
			return error;
		moved->new_ino = new;
		return push(s, new);
	}
	if (!s->file)
		return -EINVAL;
	moved->ino = moved->new_ino = s->file;
	error = libxfs_iget(mp, NULL, s->file, 0, &ip);
	if (error)
		return error;
	error = move_blocks(s, ip, &from, &end);
	moved->off = XFS_FSB_TO_B(mp, from);
	moved->len = XFS_FSB_TO_B(mp, end - from);
	if (!vol->dead)
		libxfs_irele(ip);
	return error;
}

int
xc_shrink_begin(
	struct xc_vol		*vol,
	uint64_t		bytes,
	void			(*changed)(void *ctx, uint64_t ino, uint64_t new_ino),
	void			*ctx)
{
	return CHANGE(vol, do_begin(vol, bytes, changed, ctx));
}

int
xc_shrink_find(
	struct xc_vol		*vol,
	uint64_t		*ino)
{
	if (!vol->shrink)
		return -EINVAL;
	return CHANGE(vol, step_shrink(vol->shrink, ino));
}

int
xc_shrink_move(
	struct xc_vol		*vol,
	struct xc_moved		*moved)
{
	if (!vol->shrink)
		return -EINVAL;
	return CHANGE(vol, do_move(vol, moved));
}

/* Last: the size. */
static NOINLINE int
do_commit(
	struct xc_vol		*vol,
	uint64_t		disk)
{
	struct xc_shrink	*s = vol->shrink;
	struct xfs_mount	*mp = &vol->mp;
	xfs_agnumber_t		count = s->count, agno;
	xfs_agblock_t		cut = s->cut;
	uint64_t		before = XFS_FSB_TO_B(mp, mp->m_sb.sb_dblocks);
	int			error = 0;

	if (s->phase != SHRINK_READY)
		return -EINVAL;
	/* nothing was allowed to come back since */
	for (agno = count; agno < mp->m_sb.sb_agcount; agno++) {
		error = group_is_empty(mp, agno);
		if (error <= 0)
			return error ? error : -EBUSY;
	}
	if (vol->journal.out[0].end) {
		error = part_is_free(mp, &vol->journal.out[0]);
		if (error <= 0)
			return error ? error : -EBUSY;
	}
	error = 0;
	if (count < mp->m_sb.sb_agcount)
		error = xc_drop_groups(vol, count);
	xc_shrink_forget(vol);
	if (!error)
		error = xc_set_size(vol, XFS_FSB_TO_B(mp,
				(count - 1) * (xfs_rfsblock_t)mp->m_sb.sb_agblocks + cut), disk);
	if (error == -ENOSPC && XFS_FSB_TO_B(mp, mp->m_sb.sb_dblocks) < before) {
		/* refused: the groups that have left come back */
		error = xc_set_size(vol, before, disk);
		if (!error)
			error = -ENOSPC;
	}
	return error;
}

int
xc_shrink_commit(
	struct xc_vol		*vol,
	uint64_t		disk)
{
	if (!vol->shrink)
		return -EINVAL;
	return CHANGE(vol, do_commit(vol, disk));
}

void
xc_shrink_forget(
	struct xc_vol		*vol)
{
	struct xc_shrink	*s = vol->shrink;
	struct xfs_mount	*mp = &vol->mp;
	struct copy		*c;
	unsigned int		i;

	if (!s)
		return;
	drop_names(s);
	free_places(s);
	for (i = 0; i < HASH; i++) {
		while ((c = s->copies[i])) {
			s->copies[i] = c->next;
			free(c);
		}
	}
	free(s->todo);
	mp->m_withheld -= vol->journal.out_free;
	vol->journal.out_free = 0;
	vol->journal.gone = 0;
	memset(vol->journal.out, 0, sizeof(vol->journal.out));
	if (!vol->dead) {
		M_IGEO(mp)->maxicount = mp->m_sb.sb_imax_pct ? XFS_FSB_TO_INO(mp,
				mp->m_sb.sb_dblocks * mp->m_sb.sb_imax_pct / 100) : s->maxicount;
		allow_inodes(s, true);
	}
	vol->shrink = NULL;
	free(s);
}
