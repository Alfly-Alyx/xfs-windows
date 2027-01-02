// SPDX-License-Identifier: GPL-2.0
/*
 * Changes to a volume. Taken from xfs_inode.c (Linux 6.6), Copyright (c) 2000-2006 Silicon
 * Graphics, Inc., without the locks: one operation at a time.
 */
#include "xfs_log_recover.h"
#include "replay.h"
#include "disk.h"
#include "vol.h"
#include "xfs_refcount.h"
#include "xfs_refcount_btree.h"

/* nonzero ili_lock_flags: the transaction does not keep the inode after its end. */
#define LOCKED	1
#define NAME(name, len, type)	{ (const unsigned char *)(name), (len), (type) }

static uint8_t
ftype_of(
	struct xfs_inode	*ip)
{
	return libxfs_mode_to_ftype(VFS_I(ip)->i_mode);
}

/* After an error, the modified buffers are worthless. */
int
xc_op_done(
	struct xc_vol		*vol,
	bool			dirty,
	int			error)
{
	/* the disk refused the journal: what is in memory is right, and can still be read */
	if (error && dirty && !(vol->journal.refused && error == vol->journal.error))
		xc_kill_vol(vol);
	else if (!error && vol->journal.error)
		error = vol->journal.error;
	return error;
}

int
xc_op_cancel(
	struct xc_vol		*vol,
	struct xfs_trans	*tp,
	int			error)
{
	bool			dirty = tp->t_flags & XFS_TRANS_DIRTY;

	xc_checked(vol, error);		/* a dirty transaction does not come back */
	libxfs_trans_cancel(tp);
	return xc_op_done(vol, dirty, error);
}

/* A medium batch, at an operation boundary. */
int
xc_op_finish(
	struct xc_vol		*vol)
{
	return xc_op_done(vol, true, replay_do_step(&vol->mp, false));
}

int
xc_log_counters(
	struct xc_vol		*vol)
{
	struct xfs_trans	*tp;
	int			error;

	error = libxfs_trans_alloc(&vol->mp, &M_RES(&vol->mp)->tr_sb, 0, 0, 0,
			&tp);
	if (error)
		return error;
	libxfs_log_sb(tp);
	return libxfs_trans_commit(tp);
}

/* The inode has no name any more: put it first in its list in the AGI. */
static int
unlink_inode(
	struct xfs_trans	*tp,
	struct xfs_inode	*ip)
{
	struct xfs_mount	*mp = ip->i_mount;
	xfs_agino_t		agino = XFS_INO_TO_AGINO(mp, ip->i_ino);
	int			bucket = agino % XFS_AGI_UNLINKED_BUCKETS;
	int			offset = offsetof(struct xfs_agi, agi_unlinked) +
					sizeof(xfs_agino_t) * bucket;
	struct xfs_perag	*pag;
	struct xfs_buf		*agibp;
	struct xfs_agi		*agi;
	int			error;

	pag = libxfs_perag_get(mp, XFS_INO_TO_AGNO(mp, ip->i_ino));
	error = libxfs_read_agi(pag, tp, &agibp);
	libxfs_perag_put(pag);
	if (error)
		return error;
	agi = agibp->b_addr;
	ip->i_next_unlinked = be32_to_cpu(agi->agi_unlinked[bucket]);
	agi->agi_unlinked[bucket] = cpu_to_be32(agino);
	libxfs_trans_log_buf(tp, agibp, offset,
			offset + sizeof(xfs_agino_t) - 1);
	libxfs_trans_log_inode(tp, ip, XFS_ILOG_CORE);
	return 0;
}

static int
drop_link(
	struct xfs_trans	*tp,
	struct xfs_inode	*ip)
{
	if (VFS_I(ip)->i_nlink == 0)
		return -EFSCORRUPTED;
	VFS_I(ip)->i_nlink--;
	libxfs_trans_ichgtime(tp, ip, XFS_ICHGTIME_CHG);
	libxfs_trans_log_inode(tp, ip, XFS_ILOG_CORE);
	return VFS_I(ip)->i_nlink ? 0 : unlink_inode(tp, ip);
}

static void
bump_link(
	struct xfs_trans	*tp,
	struct xfs_inode	*ip)
{
	inc_nlink(VFS_I(ip));
	libxfs_trans_log_inode(tp, ip, XFS_ILOG_CORE);
}

/* Free the inode and its blocks, if it has no name any more. */
static int
inactivate(
	struct xfs_inode	*ip)
{
	struct xfs_mount	*mp = ip->i_mount;
	struct xfs_perag	*pag;
	int			error;

	if (VFS_I(ip)->i_nlink)
		return 0;
	pag = libxfs_perag_get(mp, XFS_INO_TO_AGNO(mp, ip->i_ino));
	error = replay_inactive(pag, ip, XFS_INO_TO_AGINO(mp, ip->i_ino) %
				XFS_AGI_UNLINKED_BUCKETS);
	libxfs_perag_put(pag);
	return error;
}

static NOINLINE int
do_create(
	struct xc_inode		*xdir,
	const char		*str,
	unsigned int		len,
	uint32_t		mode,
	const struct xc_owner	*owner,
	struct xc_inode		**ipp)
{
	struct xfs_inode	*dp = XI(xdir), *ip = NULL;
	struct xfs_mount	*mp = dp->i_mount;
	struct xc_vol		*vol = VOL(xdir);
	struct xfs_name		name = NAME(str, len, libxfs_mode_to_ftype(mode));
	struct cred		cr = { owner->uid, owner->gid, 0 };
	struct fsxattr		fsx = { 0 };
	bool			is_dir = S_ISDIR(mode);
	struct xfs_trans	*tp;
	uint			res;
	int			error;

	if (!S_ISDIR(mode) && !S_ISREG(mode))
		return -EINVAL;
	if (is_dir && VFS_I(dp)->i_nlink >= XFS_MAXLINK)
		return -EMLINK;
	res = is_dir ? XFS_MKDIR_SPACE_RES(mp, len) : XFS_CREATE_SPACE_RES(mp, len);
	error = libxfs_trans_alloc(mp, is_dir ? &M_RES(mp)->tr_mkdir :
			&M_RES(mp)->tr_create, res, 0, 0, &tp);
	if (error)
		return error;
	error = libxfs_dir_ialloc(&tp, dp, mode, is_dir ? 2 : 1, 0, &cr, &fsx, &ip);
	if (error)
		return xc_op_cancel(vol, tp, error);
	libxfs_trans_ijoin(tp, dp, 0);
	error = libxfs_dir_createname(tp, dp, &name, ip->i_ino, res);
	if (error)
		goto out;
	libxfs_trans_ichgtime(tp, dp, XFS_ICHGTIME_MOD | XFS_ICHGTIME_CHG);
	libxfs_trans_log_inode(tp, dp, XFS_ILOG_CORE);
	if (is_dir) {
		error = libxfs_dir_init(tp, ip, dp);
		if (error)
			goto out;
		bump_link(tp, dp);
	}
	error = xc_op_done(vol, true, libxfs_trans_commit(tp));
	if (!error)
		error = xc_op_finish(vol);
	if (!error)
		*ipp = (struct xc_inode *)ip;
	return error;
out:
	return xc_op_cancel(vol, tp, error);
}

static NOINLINE int
do_remove(
	struct xc_inode		*xdir,
	const char		*str,
	unsigned int		len)
{
	struct xfs_inode	*dp = XI(xdir), *ip;
	struct xfs_mount	*mp = dp->i_mount;
	struct xc_vol		*vol = VOL(xdir);
	struct xfs_name		name = NAME(str, len, XFS_DIR3_FT_UNKNOWN);
	struct xfs_trans	*tp;
	bool			is_dir;
	xfs_ino_t		ino;
	int			error;

	error = libxfs_dir_lookup(NULL, dp, &name, &ino, NULL);
	if (error)
		return error;
	error = libxfs_iget(mp, NULL, ino, 0, &ip);
	if (error)
		return error;
	is_dir = S_ISDIR(VFS_I(ip)->i_mode);
	if (is_dir && (VFS_I(ip)->i_nlink != 2 || !xfs_dir_isempty(ip))) {
		error = -ENOTEMPTY;
		goto out;
	}
	error = libxfs_trans_alloc(mp, &M_RES(mp)->tr_remove,
			XFS_REMOVE_SPACE_RES(mp), 0, XFS_TRANS_RESERVE, &tp);
	if (error)
		goto out;
	libxfs_trans_ijoin(tp, dp, 0);
	libxfs_trans_ijoin(tp, ip, 0);
	if (is_dir) {
		error = drop_link(tp, dp);		/* ".." of ip */
		if (!error)
			error = drop_link(tp, ip);	/* "." */
	} else {
		libxfs_trans_log_inode(tp, dp, XFS_ILOG_CORE);
	}
	if (!error)
		error = drop_link(tp, ip);
	if (!error)
		error = xfs_dir_removename(tp, dp, &name, ip->i_ino,
				XFS_REMOVE_SPACE_RES(mp));
	if (error) {
		error = xc_op_cancel(vol, tp, error);
		goto out;
	}
	libxfs_trans_ichgtime(tp, dp, XFS_ICHGTIME_MOD | XFS_ICHGTIME_CHG);
	libxfs_trans_log_inode(tp, dp, XFS_ILOG_CORE);
	error = libxfs_trans_commit(tp);
	if (!error)
		error = inactivate(ip);
	error = xc_op_done(vol, true, error);
	if (!error)
		error = xc_op_finish(vol);
out:
	if (!vol->dead)
		libxfs_irele(ip);
	return error;
}

/*
 * Is the directory dp inside ip, or ip itself? The move would cut both from the root: Linux
 * checks this before xfs_rename(). From parent to parent, whatever the paths say.
 */
static int
check_not_below(
	struct xfs_inode	*dp,
	struct xfs_inode	*ip)
{
	struct xfs_mount	*mp = dp->i_mount;
	struct xfs_name		dotdot = NAME("..", 2, XFS_DIR3_FT_DIR);
	struct xfs_inode	*dir = dp, *up;
	xfs_ino_t		ino = dp->i_ino;
	uint32_t		depth;
	int			error = 0;

	for (depth = 0; ino != mp->m_sb.sb_rootino; depth++) {
		if (ino == ip->i_ino) {
			error = -EACCES;
			break;
		}
		error = libxfs_dir_lookup(NULL, dir, &dotdot, &ino, NULL);
		if (error == -ENOENT || (!error && depth > 1000000))
			error = -EFSCORRUPTED;
		if (!error)
			error = libxfs_iget(mp, NULL, ino, 0, &up);
		if (error)
			break;
		if (dir != dp)
			libxfs_irele(dir);
		dir = up;
	}
	if (dir != dp && !VOL(dp)->dead)
		libxfs_irele(dir);
	return error;
}

/* xfs_rename(), without exchange or whiteout. */
static NOINLINE int
do_rename(
	struct xc_inode		*xfrom,
	const char		*str,
	unsigned int		len,
	struct xc_inode		*xto,
	const char		*newstr,
	unsigned int		newlen)
{
	struct xfs_inode	*sdp = XI(xfrom), *tdp = XI(xto), *ip, *tip = NULL;
	struct xfs_mount	*mp = sdp->i_mount;
	struct xc_vol		*vol = VOL(xfrom);
	struct xfs_name		name = NAME(str, len, XFS_DIR3_FT_UNKNOWN);
	struct xfs_name		newname = NAME(newstr, newlen, XFS_DIR3_FT_UNKNOWN);
	struct xfs_trans	*tp;
	xfs_ino_t		ino, tino;
	uint			res;
	bool			is_dir, new_parent;
	int			error;

	/* The same directory can come as two copies: keep only one. */
	if (tdp->i_ino == sdp->i_ino)
		tdp = sdp;
	new_parent = tdp != sdp;
	error = libxfs_dir_lookup(NULL, sdp, &name, &ino, NULL);
	if (error)
		return error;
	error = libxfs_dir_lookup(NULL, tdp, &newname, &tino, NULL);
	if (error == -ENOENT)
		tino = NULLFSINO;
	else if (error)
		return error;
	if (tino == ino)
		return 0;		/* two names of the same file */
	error = libxfs_iget(mp, NULL, ino, 0, &ip);
	if (error)
		return error;
	is_dir = S_ISDIR(VFS_I(ip)->i_mode);
	name.type = newname.type = ftype_of(ip);
	if (is_dir && new_parent) {
		error = check_not_below(tdp, ip);
		if (error)
			goto out;
	}
	if (tino != NULLFSINO) {
		error = libxfs_iget(mp, NULL, tino, 0, &tip);
		if (error)
			goto out;
		if (is_dir != !!S_ISDIR(VFS_I(tip)->i_mode)) {
			error = is_dir ? -ENOTDIR : -EISDIR;
			goto out;
		}
		if (is_dir && (VFS_I(tip)->i_nlink != 2 || !xfs_dir_isempty(tip))) {
			error = -ENOTEMPTY;
			goto out;
		}
	}

	res = XFS_RENAME_SPACE_RES(mp, newlen);
	error = libxfs_trans_alloc(mp, &M_RES(mp)->tr_rename, res, 0, 0, &tp);
	if (error)
		goto out;
	/* Without a declared lock, libxfs would only keep two of them from one step to the next. */
	libxfs_trans_ijoin(tp, sdp, LOCKED);
	if (new_parent)
		libxfs_trans_ijoin(tp, tdp, LOCKED);
	libxfs_trans_ijoin(tp, ip, LOCKED);
	if (tip)
		libxfs_trans_ijoin(tp, tip, LOCKED);

	if (!tip) {
		error = libxfs_dir_createname(tp, tdp, &newname, ip->i_ino, res);
		if (error)
			goto cancel;
		if (new_parent && is_dir)
			bump_link(tp, tdp);
	} else {
		error = libxfs_dir_replace(tp, tdp, &newname, ip->i_ino, res);
		if (error)
			goto cancel;
		error = drop_link(tp, tip);
		if (!error && is_dir)
			error = drop_link(tp, tip);		/* "." */
		if (error)
			goto cancel;
	}
	libxfs_trans_ichgtime(tp, tdp, XFS_ICHGTIME_MOD | XFS_ICHGTIME_CHG);

	if (new_parent && is_dir) {
		struct xfs_name	dotdot = { (const unsigned char *)"..", 2,
					   XFS_DIR3_FT_DIR };

		error = libxfs_dir_replace(tp, ip, &dotdot, tdp->i_ino, res);
		if (error)
			goto cancel;
	}
	libxfs_trans_ichgtime(tp, ip, XFS_ICHGTIME_CHG);
	libxfs_trans_log_inode(tp, ip, XFS_ILOG_CORE);
	if (is_dir && (new_parent || tip)) {
		error = drop_link(tp, sdp);
		if (error)
			goto cancel;
	}
	error = xfs_dir_removename(tp, sdp, &name, ip->i_ino, res);
	if (error)
		goto cancel;
	libxfs_trans_ichgtime(tp, sdp, XFS_ICHGTIME_MOD | XFS_ICHGTIME_CHG);
	libxfs_trans_log_inode(tp, sdp, XFS_ILOG_CORE);
	libxfs_trans_log_inode(tp, tdp, XFS_ILOG_CORE);
	error = libxfs_trans_commit(tp);
	if (!error && tip)
		error = inactivate(tip);
	error = xc_op_done(vol, true, error);
	if (!error)
		error = xc_op_finish(vol);
	goto out;
cancel:
	error = xc_op_cancel(vol, tp, error);
out:
	if (!vol->dead) {
		libxfs_irele(ip);
		if (tip)
			libxfs_irele(tip);
	}
	return error;
}

/*
 * Are the blocks of this part of the file shared? *len is reduced to a part that is, or is
 * not, as a whole.
 */
int
xc_part_shared(
	struct xfs_trans	*tp,
	struct xfs_inode	*ip,
	xfs_fileoff_t		first,
	xfs_filblks_t		*len,
	bool			*shared)
{
	struct xfs_mount	*mp = ip->i_mount;
	struct xfs_bmbt_irec	map;
	struct xfs_btree_cur	*cur;
	struct xfs_perag	*pag;
	struct xfs_buf		*agbp;
	xfs_agblock_t		start, found;
	xfs_extlen_t		count;
	int			nr = 1, error;

	*shared = false;
	error = libxfs_bmapi_read(ip, first, *len, &map, &nr, 0);
	if (error)
		return error;
	if (nr != 1 || map.br_startoff != first || !map.br_blockcount)
		return -EFSCORRUPTED;
	*len = map.br_blockcount;
	if (map.br_startblock == HOLESTARTBLOCK)
		return 0;
	start = XFS_FSB_TO_AGBNO(mp, map.br_startblock);
	pag = libxfs_perag_get(mp, XFS_FSB_TO_AGNO(mp, map.br_startblock));
	error = libxfs_alloc_read_agf(pag, tp, 0, &agbp);
	if (!error) {
		cur = libxfs_refcountbt_init_cursor(mp, tp, agbp, pag);
		error = xfs_refcount_find_shared(cur, start, *len, &found, &count,
				false);
		libxfs_btree_del_cursor(cur, error);
		libxfs_trans_brelse(tp, agbp);
	}
	libxfs_perag_put(pag);
	if (error || found == NULLAGBLOCK)
		return error;
	*shared = found == start;
	*len = *shared ? count : found - start;
	return 0;
}

static NOINLINE int
do_is_shared(
	struct xc_inode		*xip,
	uint64_t		off,
	uint64_t		len)
{
	struct xfs_inode	*ip = XI(xip);
	struct xfs_mount	*mp = ip->i_mount;
	xfs_fileoff_t		first = XFS_B_TO_FSBT(mp, off);
	xfs_fileoff_t		end = XFS_B_TO_FSB(mp, off + len);
	xfs_filblks_t		count;
	bool			shared = false;
	int			error;

	if (!xfs_is_reflink_inode(ip))
		return 0;
	for (; first < end && !shared; first += count) {
		count = end - first;
		error = xc_part_shared(NULL, ip, first, &count, &shared);
		if (error)
			return error;
	}
	return shared;
}

static NOINLINE int
do_allocate(
	struct xc_inode		*xip,
	uint64_t		off,
	uint64_t		len)
{
	struct xfs_inode	*ip = XI(xip);
	struct xfs_mount	*mp = ip->i_mount;
	struct xc_vol		*vol = VOL(xip);
	struct xfs_bmbt_irec	map;
	struct xfs_trans	*tp;
	xfs_fileoff_t		first, end;
	xfs_filblks_t		count;
	bool			shared;
	int			nr, error;

	if (!S_ISREG(VFS_I(ip)->i_mode))
		return -EINVAL;
	if (!len || off + len < off ||
	    off + len > XFS_FSB_TO_B(mp, (uint64_t)XFS_MAX_FILEOFF))
		return -EFBIG;

	/*
	 * The caller writes to these blocks before the batch is journaled. If another file
	 * has just freed them, a power cut would give it back blocks with changed content:
	 * write the journal first.
	 */
	if (vol->journal.freed) {
		error = journal_commit(&vol->journal);
		if (error)
			return xc_op_done(vol, true, error);
	}
	first = XFS_B_TO_FSBT(mp, off);
	end = XFS_B_TO_FSB(mp, off + len);
	while (first < end) {
		error = libxfs_trans_alloc(mp, &M_RES(mp)->tr_write,
				XFS_DIOSTRAT_SPACE_RES(mp, end - first) +
				(xfs_is_reflink_inode(ip) ?
				 XFS_EXTENTADD_SPACE_RES(mp, XFS_DATA_FORK) : 0),
				0, 0, &tp);
		if (error)
			return error;
		libxfs_trans_ijoin(tp, ip, 0);
		count = min_t(xfs_filblks_t, end - first, XFS_MAX_BMBT_EXTLEN);
		error = 0;
		if (xfs_is_reflink_inode(ip)) {
			error = xc_part_shared(tp, ip, first, &count, &shared);
			/* the other file keeps these blocks; take others */
			if (!error && shared)
				error = libxfs_bunmapi(tp, ip, first, count, 0,
						1, &nr);
			if (!error && shared && !nr)
				error = -EFSCORRUPTED;
		}
		nr = 1;
		if (!error)
			error = libxfs_bmapi_write(tp, ip, first, count, 0, 0,
					&map, &nr);
		if (!error && nr == 0)
			error = -ENOSPC;
		if (error)
			return xc_op_cancel(vol, tp, error);
		first = map.br_startoff + map.br_blockcount;
		if (first >= end && off + len > (uint64_t)ip->i_disk_size)
			ip->i_disk_size = off + len;
		libxfs_trans_log_inode(tp, ip, XFS_ILOG_CORE);
		error = xc_op_done(vol, true, libxfs_trans_commit(tp));
		if (error)
			return error;
	}
	vol->journal.fresh = true;
	return 0;	/* no batch here: the content is not written yet */
}

static NOINLINE int
do_take_back(
	struct xc_inode		*xip,
	uint64_t		off,
	uint64_t		len,
	uint64_t		size)
{
	struct xfs_inode	*ip = XI(xip);
	struct xfs_mount	*mp = ip->i_mount;
	struct xc_vol		*vol = VOL(xip);
	xfs_fileoff_t		first = XFS_B_TO_FSBT(mp, off);
	xfs_filblks_t		count = XFS_B_TO_FSB(mp, len);
	bool			freed = vol->journal.freed;
	struct xfs_trans	*tp;
	int			done, error;

	do {
		error = libxfs_trans_alloc(mp, &M_RES(mp)->tr_write,
				XFS_DIOSTRAT_SPACE_RES(mp, 0), 0,
				XFS_TRANS_RESERVE, &tp);
		if (error)
			return error;
		libxfs_trans_ijoin(tp, ip, 0);
		done = 1;
		if (count)
			error = libxfs_bunmapi(tp, ip, first, count, 0, 2, &done);
		if (error)
			return xc_op_cancel(vol, tp, error);
		if (size < (uint64_t)ip->i_disk_size)
			ip->i_disk_size = size;
		libxfs_trans_log_inode(tp, ip, XFS_ILOG_CORE);
		error = xc_op_done(vol, true, libxfs_trans_commit(tp));
	} while (!error && !done);
	/* these blocks were free in the last batch already: others can take them right away */
	vol->journal.freed = freed;
	return error;
}

static NOINLINE int
do_truncate(
	struct xc_inode		*xip,
	uint64_t		size)
{
	struct xfs_inode	*ip = XI(xip);
	struct xfs_mount	*mp = ip->i_mount;
	struct xc_vol		*vol = VOL(xip);
	struct xfs_trans	*tp;
	int			error;

	if (!S_ISREG(VFS_I(ip)->i_mode))
		return -EINVAL;
	if (size > XFS_FSB_TO_B(mp, (uint64_t)XFS_MAX_FILEOFF))
		return -EFBIG;
	error = libxfs_trans_alloc(mp, &M_RES(mp)->tr_itruncate, 0, 0,
			XFS_TRANS_RESERVE, &tp);
	if (error)
		return error;
	libxfs_trans_ijoin(tp, ip, 0);
	ip->i_disk_size = size;
	libxfs_trans_log_inode(tp, ip, XFS_ILOG_CORE);
	error = replay_itruncate(&tp, ip, XFS_DATA_FORK, XFS_B_TO_FSB(mp, size));
	if (error)
		return xc_op_cancel(vol, tp, error);
	error = xc_op_done(vol, true, libxfs_trans_commit(tp));
	return error ? error : xc_op_finish(vol);
}

/* xfs_symlink_write_target() of Linux */
static int
write_target(
	struct xfs_trans	*tp,
	struct xfs_inode	*ip,
	const char		*target,
	int			len,
	uint			res)
{
	struct xfs_mount	*mp = tp->t_mountp;
	struct xfs_bmbt_irec	map[XFS_SYMLINK_MAPS];
	struct xfs_buf		*bp;
	char			*to;
	int			nr = XFS_SYMLINK_MAPS, i, offset = 0, n, error;

	ip->i_disk_size = len;
	if (len <= xfs_inode_data_fork_size(ip)) {
		libxfs_init_local_fork(ip, XFS_DATA_FORK, target, len);
		ip->i_df.if_format = XFS_DINODE_FMT_LOCAL;
		libxfs_trans_log_inode(tp, ip, XFS_ILOG_DDATA | XFS_ILOG_CORE);
		return 0;
	}
	error = libxfs_bmapi_write(tp, ip, 0, libxfs_symlink_blocks(mp, len),
			XFS_BMAPI_METADATA, res, map, &nr);
	if (error)
		return error;
	libxfs_trans_log_inode(tp, ip, XFS_ILOG_CORE);
	for (i = 0; i < nr && len; i++) {
		n = XFS_FSB_TO_B(mp, map[i].br_blockcount);
		error = libxfs_trans_get_buf(tp, mp->m_ddev_targp,
				XFS_FSB_TO_DADDR(mp, map[i].br_startblock),
				BTOBB(n), 0, &bp);
		if (error)
			return error;
		bp->b_ops = &xfs_symlink_buf_ops;
		n = min(XFS_SYMLINK_BUF_SPACE(mp, n), len);
		to = bp->b_addr;
		to += xfs_symlink_hdr_set(mp, ip->i_ino, offset, n, bp);
		memcpy(to, target + offset, n);
		libxfs_trans_log_buf(tp, bp, 0,
				(to + n - 1) - (char *)bp->b_addr);
		offset += n;
		len -= n;
	}
	return len ? -ENOSPC : 0;
}

static NOINLINE int
do_symlink(
	struct xc_inode		*xdir,
	const char		*str,
	unsigned int		len,
	const char		*target,
	const struct xc_owner	*owner,
	struct xc_inode		**ipp)
{
	struct xfs_inode	*dp = XI(xdir), *ip = NULL;
	struct xfs_mount	*mp = dp->i_mount;
	struct xc_vol		*vol = VOL(xdir);
	struct xfs_name		name = NAME(str, len, XFS_DIR3_FT_SYMLINK);
	struct cred		cr = { owner->uid, owner->gid, 0 };
	struct fsxattr		fsx = { 0 };
	size_t			size = strlen(target);
	struct xfs_trans	*tp;
	uint			res;
	int			error;

	if (!size || size >= XFS_SYMLINK_MAXLEN)
		return -EINVAL;
	res = XFS_SYMLINK_SPACE_RES(mp, len, libxfs_symlink_blocks(mp, size));
	error = libxfs_trans_alloc(mp, &M_RES(mp)->tr_symlink, res, 0, 0, &tp);
	if (error)
		return error;
	error = libxfs_dir_ialloc(&tp, dp, S_IFLNK | 0777, 1, 0, &cr, &fsx, &ip);
	if (error)
		return xc_op_cancel(vol, tp, error);
	libxfs_trans_ijoin(tp, dp, 0);
	error = write_target(tp, ip, target, size, res);
	if (!error)
		error = libxfs_dir_createname(tp, dp, &name, ip->i_ino, res);
	if (error)
		return xc_op_cancel(vol, tp, error);
	libxfs_trans_ichgtime(tp, dp, XFS_ICHGTIME_MOD | XFS_ICHGTIME_CHG);
	libxfs_trans_log_inode(tp, dp, XFS_ILOG_CORE);
	error = xc_op_done(vol, true, libxfs_trans_commit(tp));
	if (!error)
		error = xc_op_finish(vol);
	if (!error)
		*ipp = (struct xc_inode *)ip;
	return error;
}

/* Room for any new name with its target and its attributes; nothing is changed. */
static NOINLINE int
do_has_room(
	struct xc_inode		*xdir,
	unsigned int		len)
{
	struct xfs_mount	*mp = XI(xdir)->i_mount;
	struct xfs_trans	*tp;
	int			error;

	error = libxfs_trans_alloc(mp, &M_RES(mp)->tr_symlink, XFS_MKDIR_SPACE_RES(mp, len) +
			XFS_SYMLINK_SPACE_RES(mp, len, libxfs_symlink_blocks(mp, XFS_SYMLINK_MAXLEN)) +
			XFS_DAENTER_SPACE_RES(mp, XFS_ATTR_FORK), 0, 0, &tp);
	if (!error)
		libxfs_trans_cancel(tp);
	return error;
}

static NOINLINE int
do_link(
	struct xc_inode		*xip,
	struct xc_inode		*xdir,
	const char		*str,
	unsigned int		len)
{
	struct xfs_inode	*dp = XI(xdir), *ip = XI(xip);
	struct xfs_mount	*mp = dp->i_mount;
	struct xc_vol		*vol = VOL(xdir);
	struct xfs_name		name = NAME(str, len, ftype_of(ip));
	struct xfs_trans	*tp;
	uint			res = XFS_LINK_SPACE_RES(mp, len);
	int			error;

	if (S_ISDIR(VFS_I(ip)->i_mode))
		return -EPERM;
	if (VFS_I(ip)->i_nlink >= XFS_MAXLINK)
		return -EMLINK;
	error = libxfs_trans_alloc(mp, &M_RES(mp)->tr_link, res, 0, 0, &tp);
	if (error)
		return error;
	libxfs_trans_ijoin(tp, dp, 0);
	libxfs_trans_ijoin(tp, ip, 0);
	error = libxfs_dir_createname(tp, dp, &name, ip->i_ino, res);
	if (error)
		return xc_op_cancel(vol, tp, error);
	libxfs_trans_ichgtime(tp, dp, XFS_ICHGTIME_MOD | XFS_ICHGTIME_CHG);
	libxfs_trans_log_inode(tp, dp, XFS_ILOG_CORE);
	libxfs_trans_ichgtime(tp, ip, XFS_ICHGTIME_CHG);
	bump_link(tp, ip);
	error = xc_op_done(vol, true, libxfs_trans_commit(tp));
	return error ? error : xc_op_finish(vol);
}

static void
set_time(
	struct timespec64	*to,
	const struct xc_time	*from)
{
	to->tv_sec = from->sec;
	to->tv_nsec = from->nsec;
}

static NOINLINE int
do_setattr(
	struct xc_inode		*xip,
	const struct xc_stat	*st,
	unsigned int		what)
{
	struct xfs_inode	*ip = XI(xip);
	struct xfs_mount	*mp = ip->i_mount;
	struct inode		*inode = VFS_I(ip);
	struct xc_vol		*vol = VOL(xip);
	struct timespec64	t;
	struct xfs_trans	*tp;
	int			error;

	error = libxfs_trans_alloc(mp, &M_RES(mp)->tr_ichange, 0, 0, 0, &tp);
	if (error)
		return error;
	libxfs_trans_ijoin(tp, ip, 0);
	libxfs_trans_ichgtime(tp, ip, XFS_ICHGTIME_CHG);
	if (what & XC_SET_MODE)
		inode->i_mode = (inode->i_mode & S_IFMT) | (st->mode & 07777);
	if (what & XC_SET_ATIME)
		set_time(&inode->i_atime, &st->atime);
	if (what & XC_SET_MTIME)
		set_time(&inode->i_mtime, &st->mtime);
	if (what & XC_SET_CTIME) {
		set_time(&t, &st->ctime);
		inode_set_ctime_to_ts(inode, t);
	}
	if ((what & XC_SET_CRTIME) && xfs_has_v3inodes(mp))
		set_time(&ip->i_crtime, &st->crtime);
	libxfs_trans_log_inode(tp, ip, XFS_ILOG_CORE);
	error = xc_op_done(vol, true, libxfs_trans_commit(tp));
	return error ? error : xc_op_finish(vol);
}

static NOINLINE int
do_refresh(
	struct xc_inode		*xip,
	xfs_ino_t		ino)
{
	struct xfs_inode	*ip = XI(xip), *now;
	struct xfs_inode	old;
	int			error;

	error = libxfs_iget(ip->i_mount, NULL, ino, 0, &now);
	if (error)
		return error;
	/* swap the contents: the caller keeps its pointer */
	old = *ip;
	*ip = *now;
	*now = old;
	libxfs_irele(now);
	return 0;
}

/* Extended attributes of the "user" namespace */
static NOINLINE int
do_getxattr(
	struct xc_inode		*xip,
	const char		*name,
	void			*buf,
	unsigned int		*len)
{
	struct xfs_inode	*ip = XI(xip);
	struct xfs_da_args	args = {
		.dp		= ip,
		.geo		= ip->i_mount->m_attr_geo,
		.whichfork	= XFS_ATTR_FORK,
		.name		= (const unsigned char *)name,
		.namelen	= strlen(name),
		.value		= buf,
		.valuelen	= *len,
	};
	int			error = libxfs_attr_get(&args);

	*len = args.valuelen;
	return error == -ENOATTR ? -ENOENT : error;
}

static NOINLINE int
do_setxattr(
	struct xc_inode		*xip,
	const char		*name,
	const void		*buf,
	unsigned int		len)
{
	struct xfs_inode	*ip = XI(xip);
	struct xc_vol		*vol = VOL(xip);
	struct xfs_da_args	args = {
		.dp		= ip,
		.geo		= ip->i_mount->m_attr_geo,
		.whichfork	= XFS_ATTR_FORK,
		.name		= (const unsigned char *)name,
		.namelen	= strlen(name),
		.value		= (void *)buf,
		.valuelen	= len,
	};
	int			error;

	vol->mp.m_full = false;
	error = libxfs_attr_set(&args);
	if (error == -ENOATTR)
		return -ENOENT;
	/* no room, and nothing was changed: the volume remains usable */
	if (error == -ENOSPC && vol->mp.m_full)
		return error;
	error = xc_op_done(vol, true, error);
	return error ? error : xc_op_finish(vol);
}

/* --- Public functions --- */

/* "chattr +i" or "chattr +a" on Linux: nothing may change this file or directory. */
static int
fixed(
	struct xc_inode		*ip)
{
	return XI(ip)->i_diflags & (XFS_DIFLAG_IMMUTABLE | XFS_DIFLAG_APPEND) ? -EPERM : 0;
}

/* The file of a name that disappears, or is replaced. */
static NOINLINE int
fixed_name(
	struct xc_inode		*dir,
	const char		*str,
	unsigned int		len)
{
	struct xfs_name		name = NAME(str, len, XFS_DIR3_FT_UNKNOWN);
	struct xfs_inode	*ip;
	xfs_ino_t		ino;
	int			error = fixed(dir);

	if (!error)
		error = libxfs_dir_lookup(NULL, XI(dir), &name, &ino, NULL);
	if (!error)
		error = libxfs_iget(XI(dir)->i_mount, NULL, ino, 0, &ip);
	if (error)
		return error;
	if (ip->i_diflags & (XFS_DIFLAG_IMMUTABLE | XFS_DIFLAG_APPEND))
		error = -EPERM;
	libxfs_irele(ip);
	return error;
}

#define FIRST(check, call)	({ int e_ = (check); e_ ? e_ : (call); })

int
xc_writable(
	struct xc_vol		*vol)
{
	return !vol->dead && vol->journal.on && !vol->journal.refused;
}

int
xc_commit(
	struct xc_vol		*vol)
{
	if (!vol->journal.on || vol->journal.refused)
		return CHANGE(vol, 0);
	/* never refused for lack of memory: each operation leaves what it needs */
	return GUARD(vol, xc_op_done(vol, true, journal_commit(&vol->journal)));
}

int
xc_hold_start(
	struct xc_vol		*vol,
	bool			on)
{
	if (!vol->journal.on || vol->journal.refused)
		return 0;
	return GUARD(vol, xc_op_done(vol, true, journal_hold_start(&vol->journal, on)));
}

static int
do_set_label(
	struct xc_vol		*vol,
	const char		*label)
{
	struct xfs_sb		*sb = &vol->mp.m_sb;
	char			old[sizeof(sb->sb_fname)];
	int			error;

	/* 12 bytes, without a final zero if they are all used */
	memcpy(old, sb->sb_fname, sizeof(old));
	memset(sb->sb_fname, 0, sizeof(old));
	memcpy(sb->sb_fname, label, strnlen(label, sizeof(old)));
	error = xc_op_done(vol, true, xc_log_counters(vol));
	if (error)
		memcpy(sb->sb_fname, old, sizeof(old));
	return error;
}

int
xc_set_label(
	struct xc_vol		*vol,
	const char		*label)
{
	return CHANGE(vol, do_set_label(vol, label));
}

int
xc_create(
	struct xc_inode		*dir,
	const char		*name,
	unsigned int		len,
	uint32_t		mode,
	const struct xc_owner	*owner,
	struct xc_inode		**ipp)
{
	return CHANGE(VOL(dir), FIRST(fixed(dir), do_create(dir, name, len, mode, owner, ipp)));
}

int
xc_remove(
	struct xc_inode		*dir,
	const char		*name,
	unsigned int		len)
{
	return CHANGE_FOR(XC_TO_FINISH, VOL(dir), FIRST(fixed_name(dir, name, len), do_remove(dir, name, len)));
}

static int
rename_allowed(
	struct xc_inode		*from,
	const char		*name,
	unsigned int		len,
	struct xc_inode		*to,
	const char		*newname,
	unsigned int		newlen)
{
	int			error = fixed_name(from, name, len);

	if (!error)
		error = fixed_name(to, newname, newlen);
	if (error && error != -ENOENT)
		return error;
	return do_rename(from, name, len, to, newname, newlen);
}

int
xc_rename(
	struct xc_inode		*from,
	const char		*name,
	unsigned int		len,
	struct xc_inode		*to,
	const char		*newname,
	unsigned int		newlen)
{
	return CHANGE(VOL(from), rename_allowed(from, name, len, to, newname, newlen));
}

int
xc_allocate(
	struct xc_inode		*ip,
	uint64_t		off,
	uint64_t		len,
	uint64_t		promised)
{
	int			error;

	VOL(ip)->mp.m_mine = promised;
	error = CHANGE(VOL(ip), FIRST(fixed(ip), do_allocate(ip, off, len)));
	VOL(ip)->mp.m_mine = 0;
	return error;
}

void
xc_set_promises(
	struct xc_vol		*vol,
	const volatile int64_t	*blocks,
	uint64_t		margin)
{
	vol->mp.m_margin = margin;
	vol->mp.m_promised = blocks;
}

int
xc_is_shared(
	struct xc_inode		*ip,
	uint64_t		off,
	uint64_t		len)
{
	return READ(VOL(ip), do_is_shared(ip, off, len));
}

int
xc_take_back(
	struct xc_inode		*ip,
	uint64_t		off,
	uint64_t		len,
	uint64_t		size)
{
	return CHANGE(VOL(ip), FIRST(fixed(ip), do_take_back(ip, off, len, size)));
}

void
xc_forget_growth(
	struct xc_inode		*ip,
	uint64_t		size)
{
	struct xc_vol		*vol = VOL(ip);

	/* in memory only: the next one who opens the file reads its inode there */
	uint64_t		needs = xc_commit_needs;

	if (!vol->dead && vol->journal.refused && HAS_MEMORY(XC_TO_CHANGE))
		(void)GUARD(vol, do_take_back(ip, 0, 0, size));
	xc_commit_needs = needs;	/* this will never be written */
}

int
xc_truncate(
	struct xc_inode		*ip,
	uint64_t		size)
{
	return CHANGE(VOL(ip), FIRST(fixed(ip), do_truncate(ip, size)));
}

int
xc_symlink(
	struct xc_inode		*dir,
	const char		*name,
	unsigned int		len,
	const char		*target,
	const struct xc_owner	*owner,
	struct xc_inode		**ipp)
{
	return CHANGE(VOL(dir), FIRST(fixed(dir),
		      do_symlink(dir, name, len, target, owner, ipp)));
}

int
xc_has_room(
	struct xc_inode		*dir,
	unsigned int		len)
{
	return CHANGE(VOL(dir), do_has_room(dir, len));
}

int
xc_link(
	struct xc_inode		*ip,
	struct xc_inode		*dir,
	const char		*name,
	unsigned int		len)
{
	return CHANGE(VOL(dir), FIRST(fixed(ip), FIRST(fixed(dir), do_link(ip, dir, name, len))));
}

int
xc_setattr(
	struct xc_inode		*ip,
	const struct xc_stat	*st,
	unsigned int		what)
{
	/* reading must not fail because its date can't be noted */
	if (what == XC_SET_ATIME && fixed(ip))
		return 0;
	return CHANGE_FOR(what & ~(XC_SET_ATIME | XC_SET_MTIME | XC_SET_CTIME) ? XC_TO_CHANGE : XC_TO_FINISH,
			VOL(ip), FIRST(fixed(ip), do_setattr(ip, st, what)));
}

int
xc_refresh(
	struct xc_inode		*ip)
{
	return xc_renumber(ip, XI(ip)->i_ino);
}

int
xc_renumber(
	struct xc_inode		*ip,
	uint64_t		ino)
{
	int			error;

	if (!VOL(ip)->dead && !HAS_MEMORY(XC_TO_READ))
		return -ENOMEM;			/* never after a change in the same job */
	error = GUARD(VOL(ip), do_refresh(ip, ino));

	/* what it holds is from before: to write it would undo the change, or reach another file */
	return error ? xc_kill_vol(VOL(ip)) : 0;
}

int
xc_getxattr(
	struct xc_inode		*ip,
	const char		*name,
	void			*buf,
	unsigned int		*len)
{
	return READ(VOL(ip), do_getxattr(ip, name, buf, len));
}

int
xc_setxattr(
	struct xc_inode		*ip,
	const char		*name,
	const void		*buf,
	unsigned int		len)
{
	return CHANGE(VOL(ip), FIRST(fixed(ip), do_setxattr(ip, name, buf, len)));
}
