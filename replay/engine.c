// SPDX-License-Identifier: GPL-2.0
/*
 * Moteur du rejeu, commun a xfs_replay.exe et au coeur du driver : ce que le
 * code de Linux attend autour de lui, et les etapes qui suivent le rejeu.
 */
#include "xfs_log_recover.h"
#include "replay.h"

bool		replay_readonly = true;
int		(*replay_step)(struct xfs_mount *mp, bool force);

int
replay_rw_log(
	struct xfs_buftarg	*targ,
	xfs_daddr_t		daddr,
	unsigned int		count,
	char			*data,
	enum req_op		op)
{
	off64_t			off = (off64_t)daddr << BBSHIFT;
	ssize_t			ret;

	if (op == REQ_OP_WRITE) {
		if (replay_readonly)
			return -EROFS;
		ret = pwrite(targ->bt_bdev_fd, data, count, off);
	} else {
		ret = pread(targ->bt_bdev_fd, data, count, off);
	}
	return ret == (ssize_t)count ? 0 : -EIO;
}

/* Repris de xfs_log.c (Linux 6.6). */
__le32
xlog_cksum(
	struct xlog		*log,
	struct xlog_rec_header	*rhead,
	char			*dp,
	int			size)
{
	uint32_t		crc;

	crc = xfs_start_cksum_update((char *)rhead,
			sizeof(struct xlog_rec_header),
			offsetof(struct xlog_rec_header, h_crc));
	if (xfs_has_logv2(log->l_mp)) {
		union xlog_in_core2	*xhdr = (union xlog_in_core2 *)rhead;
		int			xheads;
		int			i;

		xheads = DIV_ROUND_UP(size, XLOG_HEADER_CYCLE_SIZE);
		for (i = 1; i < xheads; i++)
			crc = crc32c(crc, &xhdr[i].hic_xheader,
					sizeof(struct xlog_rec_ext_header));
	}
	crc = crc32c(crc, dp, size);
	return xfs_end_cksum(crc);
}

/* Repris de xfs_buf_item.c (Linux 6.6). */
bool
xfs_buf_log_check_iovec(
	struct xfs_log_iovec		*iovec)
{
	struct xfs_buf_log_format	*blfp = iovec->i_addr;

	if (offsetof(struct xfs_buf_log_format, blf_data_map) > iovec->i_len)
		return false;
	return (char *)&blfp->blf_data_map[blfp->blf_map_size] <=
	       (char *)iovec->i_addr + iovec->i_len;
}

/* Repris de xfs_inode_item.c (Linux 6.6). */
int
xfs_inode_item_format_convert(
	struct xfs_log_iovec		*buf,
	struct xfs_inode_log_format	*in_f)
{
	struct xfs_inode_log_format_32	*in_f32 = buf->i_addr;

	if (buf->i_len != sizeof(*in_f32)) {
		XFS_ERROR_REPORT(__func__, XFS_ERRLEVEL_LOW, NULL);
		return -EFSCORRUPTED;
	}
	in_f->ilf_type = in_f32->ilf_type;
	in_f->ilf_size = in_f32->ilf_size;
	in_f->ilf_fields = in_f32->ilf_fields;
	in_f->ilf_asize = in_f32->ilf_asize;
	in_f->ilf_dsize = in_f32->ilf_dsize;
	in_f->ilf_ino = in_f32->ilf_ino;
	memcpy(&in_f->ilf_u, &in_f32->ilf_u, sizeof(in_f->ilf_u));
	in_f->ilf_blkno = in_f32->ilf_blkno;
	in_f->ilf_len = in_f32->ilf_len;
	in_f->ilf_boffset = in_f32->ilf_boffset;
	return 0;
}

struct xfs_inode *
replay_inode_alloc(
	struct xfs_mount	*mp,
	xfs_ino_t		ino)
{
	struct xfs_inode	*ip = kmem_cache_zalloc(xfs_inode_cache, 0);

	VFS_I(ip)->i_count = 1;
	ip->i_ino = ino;
	ip->i_mount = mp;
	ip->i_af.if_format = XFS_DINODE_FMT_EXTENTS;
	spin_lock_init(&VFS_I(ip)->i_lock);
	return ip;
}

void
replay_inode_free(
	struct xfs_inode	*ip)
{
	libxfs_irele(ip);
}

/* Ce que le rejeu ne sait pas faire ; NULL si le volume lui convient. */
const char *
replay_unsupported(
	const struct xfs_sb	*csb)
{
	struct xfs_sb		*sb = (struct xfs_sb *)csb;

	if (XFS_SB_VERSION_NUM(sb) != XFS_SB_VERSION_5)
		return "ancien format XFS v4";
	if (xfs_sb_has_incompat_feature(sb, XFS_SB_FEAT_INCOMPAT_UNKNOWN) ||
	    xfs_sb_has_ro_compat_feature(sb, XFS_SB_FEAT_RO_COMPAT_UNKNOWN))
		return "fonctions XFS plus recentes que cet outil";
	if (xfs_sb_has_incompat_feature(sb, XFS_SB_FEAT_INCOMPAT_NEEDSREPAIR))
		return "volume marque a reparer, lancer xfs_repair";
	if (sb->sb_features_log_incompat)
		return "journal avec attributs etendus journalises";
	if (sb->sb_logstart == 0)
		return "journal externe";
	if (sb->sb_rblocks || sb->sb_rextents)
		return "section temps reel";
	if (sb->sb_qflags || (sb->sb_versionnum & XFS_SB_VERSION_QUOTABIT))
		return "quotas";
	return NULL;
}

/* Comme xlog_alloc_log() dans Linux. */
void
replay_init_log(
	struct xlog		*log,
	struct xfs_mount	*mp)
{
	struct xfs_sb		*sbp = &mp->m_sb;

	memset(log, 0, sizeof(*log));
	log->l_mp = mp;
	log->l_targ = mp->m_logdev_targp;
	log->l_logBBstart = XFS_FSB_TO_DADDR(mp, sbp->sb_logstart);
	log->l_logBBsize = XFS_FSB_TO_BB(mp, sbp->sb_logblocks);
	log->l_logsize = BBTOB(log->l_logBBsize);
	log->l_iclog_size = max(XLOG_BIG_RECORD_BSIZE, (int)sbp->sb_logsunit);
	log->l_iclog_roundoff = xfs_has_logv2(mp) && sbp->sb_logsunit > 1 ?
			sbp->sb_logsunit : BBSIZE;
	log->l_sectBBsize = 1;
	if (xfs_has_sector(mp))
		log->l_sectBBsize = 1 << (sbp->sb_logsectlog - BBSHIFT);
	log->l_curr_cycle = 1;
	log->l_prev_block = -1;
	xlog_assign_atomic_lsn(&log->l_tail_lsn, 1, 0);
	xlog_assign_atomic_lsn(&log->l_last_sync_lsn, 1, 0);
	INIT_LIST_HEAD(&log->l_intents);
}

/*
 * Apres le rejeu des elements et la relecture du volume : terminer ce que
 * l'arret a laisse en suspens et ecrire le superbloc. Le journal n'est pas
 * vide ici. *what nomme l'etape en cas d'erreur.
 */
int
replay_finish(
	struct xfs_mount	*mp,
	struct list_head	*intents,
	struct replay_count	*nr,
	unsigned int		*nr_unlinked,
	const char		**what)
{
	struct xfs_trans	*tp;
	struct xfs_perag	*pag;
	xfs_agnumber_t		agno;
	int			error;

	/* Les compteurs du superbloc ne sont pas journalises a chaque fois. */
	*what = "lecture des groupes d'allocation";
	error = libxfs_initialize_perag_data(mp, mp->m_sb.sb_agcount);
	if (error)
		return error;

	*what = "operations inachevees";
	error = replay_process_intents(mp, intents, nr);
	if (!error)
		error = replay_do_step(mp, true);
	if (error)
		return error;

	*what = "fichiers supprimes";
	error = replay_process_unlinked(mp, nr_unlinked);
	if (error)
		return error;

	if (xfs_has_reflink(mp)) {
		*what = "blocs de copie sur ecriture";
		for (agno = 0; agno < mp->m_sb.sb_agcount; agno++) {
			pag = libxfs_perag_get(mp, agno);
			error = xfs_refcount_recover_cow_leftovers(mp, pag);
			libxfs_perag_put(pag);
			if (!error)
				error = replay_do_step(mp, false);
			if (error)
				return error;
		}
	}

	*what = "compteurs du superbloc";
	error = libxfs_initialize_perag_data(mp, mp->m_sb.sb_agcount);
	if (error)
		return error;
	*what = "superbloc";
	error = libxfs_trans_alloc(mp, &M_RES(mp)->tr_sb, 0, 0, 0, &tp);
	if (error)
		return error;
	libxfs_log_sb(tp);
	error = libxfs_trans_commit(tp);
	if (error)
		return error;

	*what = "ecriture des metadonnees";
	return libxfs_flush_mount(mp);
}
