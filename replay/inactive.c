// SPDX-License-Identifier: GPL-2.0
/*
 * Freeing the files that were deleted but still open at the time of the shutdown.
 *
 * Linux chains them from the AGI ("unlinked lists") and frees them at the next mount. Taken
 * from Linux 6.6: xfs_inode.c and xfs_log_recover.c.
 * Copyright (c) 2000-2006 Silicon Graphics, Inc.
 */
#include "replay.h"

#define XFS_ITRUNC_MAX_EXTENTS	2

/* Free all the blocks of a part of the file (xfs_itruncate_extents). */
int
replay_itruncate(
	struct xfs_trans	**tpp,
	struct xfs_inode	*ip,
	int			whichfork,
	xfs_fileoff_t		first)
{
	struct xfs_trans	*tp = *tpp;
	xfs_filblks_t		unmap_len = XFS_MAX_FILEOFF - first + 1;
	int			flags = xfs_bmapi_aflag(whichfork);
	int			error = 0;

	while (unmap_len > 0) {
		error = __xfs_bunmapi(tp, ip, first, &unmap_len, flags,
				XFS_ITRUNC_MAX_EXTENTS);
		if (error)
			goto out;
		error = libxfs_defer_finish(&tp);
		if (!error)
			error = replay_do_step(ip->i_mount, false);
		if (error)
			goto out;
	}
	if (whichfork == XFS_DATA_FORK && first == 0)
		ip->i_diflags2 &= ~XFS_DIFLAG2_REFLINK;
	libxfs_trans_log_inode(tp, ip, XFS_ILOG_CORE);
out:
	*tpp = tp;
	return error;
}

static int
replay_inactive_truncate(
	struct xfs_inode	*ip)
{
	struct xfs_mount	*mp = ip->i_mount;
	struct xfs_trans	*tp;
	int			error;

	error = libxfs_trans_alloc(mp, &M_RES(mp)->tr_itruncate, 0, 0, 0, &tp);
	if (error)
		return error;
	libxfs_trans_ijoin(tp, ip, 0);
	ip->i_disk_size = 0;
	libxfs_trans_log_inode(tp, ip, XFS_ILOG_CORE);

	error = replay_itruncate(&tp, ip, XFS_DATA_FORK, 0);
	if (error) {
		libxfs_trans_cancel(tp);
		return error;
	}
	return libxfs_trans_commit(tp);
}

/*
 * Free all the blocks of extended attributes. Linux first walks their tree to invalidate its
 * buffers; here the cache holds none, or the journal forgets them (on_free). Not reading the tree also allows freeing an inode that
 * the shutdown caught during this step, a case where Linux 6.18 gives up and leaves the
 * inode to xfs_repair.
 */
static int
replay_inactive_attr(
	struct xfs_inode	*ip)
{
	struct xfs_mount	*mp = ip->i_mount;
	struct xfs_trans	*tp;
	int			error;

	error = libxfs_trans_alloc(mp, &M_RES(mp)->tr_attrinval, 0, 0, 0, &tp);
	if (error)
		return error;
	libxfs_trans_ijoin(tp, ip, 0);
	if (ip->i_af.if_nextents > 0) {
		error = replay_itruncate(&tp, ip, XFS_ATTR_FORK, 0);
		if (error) {
			libxfs_trans_cancel(tp);
			return error;
		}
	}
	xfs_attr_fork_remove(ip, tp);
	return libxfs_trans_commit(tp);
}

/* The inode chunk is returned to the free space: never write it again. */
static int
replay_ifree_cluster(
	struct xfs_trans	*tp,
	struct xfs_mount	*mp,
	struct xfs_icluster	*xic)
{
	struct xfs_ino_geometry	*igeo = M_IGEO(mp);
	xfs_ino_t		inum = xic->first_ino;
	int			nbufs = igeo->ialloc_blks / igeo->blocks_per_cluster;
	struct xfs_buf		*bp;
	int			ioffset;
	int			error;
	int			j;

	for (j = 0; j < nbufs; j++, inum += igeo->inodes_per_cluster) {
		ioffset = inum - xic->first_ino;
		if ((xic->alloc & XFS_INOBT_MASK(ioffset)) == 0)
			continue;
		error = libxfs_trans_get_buf(tp, mp->m_ddev_targp,
				XFS_AGB_TO_DADDR(mp, XFS_INO_TO_AGNO(mp, inum),
						XFS_INO_TO_AGBNO(mp, inum)),
				mp->m_bsize * igeo->blocks_per_cluster, 0, &bp);
		if (error)
			return error;
		libxfs_trans_binval(tp, bp);
	}
	return 0;
}

/* Free the inode, which is first in its list in the AGI. */
int
replay_ifree(
	struct xfs_perag	*pag,
	struct xfs_inode	*ip,
	int			bucket)
{
	struct xfs_mount	*mp = ip->i_mount;
	struct xfs_icluster	xic = { 0 };
	struct xfs_trans	*tp;
	struct xfs_buf		*agibp;
	struct xfs_agi		*agi;
	int			offset;
	int			error;

	error = libxfs_trans_alloc(mp, &M_RES(mp)->tr_ifree,
			XFS_IFREE_SPACE_RES(mp), 0, XFS_TRANS_RESERVE, &tp);
	if (error)
		return error;
	libxfs_trans_ijoin(tp, ip, 0);

	error = xfs_difree(tp, pag, ip->i_ino, &xic);
	if (error)
		goto out_cancel;

	if (bucket < 0)
		goto listed;
	error = libxfs_read_agi(pag, tp, &agibp);
	if (error)
		goto out_cancel;
	agi = agibp->b_addr;
	if (be32_to_cpu(agi->agi_unlinked[bucket]) !=
	    XFS_INO_TO_AGINO(mp, ip->i_ino)) {
		error = -EFSCORRUPTED;
		goto out_cancel;
	}
	agi->agi_unlinked[bucket] = cpu_to_be32(ip->i_next_unlinked);
	offset = offsetof(struct xfs_agi, agi_unlinked) +
			sizeof(xfs_agino_t) * bucket;
	libxfs_trans_log_buf(tp, agibp, offset,
			offset + sizeof(xfs_agino_t) - 1);
listed:
	ip->i_next_unlinked = NULLAGINO;

	if (xic.deleted) {
		/* The inode disappears with its chunk: do not write it. */
		error = replay_ifree_cluster(tp, mp, &xic);
		if (error)
			goto out_cancel;
	} else {
		if (ip->i_df.if_format == XFS_DINODE_FMT_LOCAL) {
			kmem_free(ip->i_df.if_u1.if_data);
			ip->i_df.if_u1.if_data = NULL;
			ip->i_df.if_bytes = 0;
		}
		VFS_I(ip)->i_mode = 0;
		ip->i_diflags = 0;
		ip->i_diflags2 = M_IGEO(mp)->new_diflags2;
		ip->i_forkoff = 0;
		ip->i_df.if_format = XFS_DINODE_FMT_EXTENTS;
		VFS_I(ip)->i_generation++;
		libxfs_trans_log_inode(tp, ip, XFS_ILOG_CORE);
	}
	return libxfs_trans_commit(tp);

out_cancel:
	libxfs_trans_cancel(tp);
	return error;
}

int
replay_inactive(
	struct xfs_perag	*pag,
	struct xfs_inode	*ip,
	int			bucket)
{
	umode_t			mode = VFS_I(ip)->i_mode;
	int			error = 0;

	if (mode == 0 || VFS_I(ip)->i_nlink != 0)
		return -EFSCORRUPTED;

	/* A long symbolic link uses blocks, like a file. */
	if ((S_ISREG(mode) || S_ISLNK(mode)) &&
	    ip->i_df.if_format != XFS_DINODE_FMT_LOCAL &&
	    (ip->i_disk_size != 0 || ip->i_df.if_nextents > 0)) {
		VFS_I(ip)->i_mode = (mode & ~S_IFMT) | S_IFREG;
		error = replay_inactive_truncate(ip);
		if (error)
			return error;
	}
	if (xfs_inode_has_attr_fork(ip)) {
		error = replay_inactive_attr(ip);
		if (error)
			return error;
	}
	return replay_ifree(pag, ip, bucket);
}

int
replay_process_unlinked(
	struct xfs_mount	*mp,
	unsigned int		*count)
{
	struct xfs_perag	*pag;
	struct xfs_buf		*agibp;
	struct xfs_inode	*ip;
	xfs_agnumber_t		agno;
	xfs_agino_t		agino;
	int			bucket;
	int			error;

	*count = 0;
	for (agno = 0; agno < mp->m_sb.sb_agcount; agno++) {
		pag = libxfs_perag_get(mp, agno);
		for (bucket = 0; bucket < XFS_AGI_UNLINKED_BUCKETS; bucket++) {
			for (;;) {
				struct xfs_agi	*agi;

				error = libxfs_read_agi(pag, NULL, &agibp);
				if (error)
					goto out;
				agi = agibp->b_addr;
				agino = be32_to_cpu(agi->agi_unlinked[bucket]);
				libxfs_buf_relse(agibp);
				if (agino == NULLAGINO)
					break;

				error = libxfs_iget(mp, NULL,
					XFS_AGINO_TO_INO(mp, agno, agino), 0,
					&ip);
				if (error)
					goto out;
				error = replay_inactive(pag, ip, bucket);
				libxfs_irele(ip);
				if (!error)
					error = replay_do_step(mp, false);
				if (error)
					goto out;
				(*count)++;
			}
		}
		libxfs_perag_put(pag);
	}
	return 0;
out:
	libxfs_perag_put(pag);
	return error;
}
