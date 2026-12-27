// SPDX-License-Identifier: GPL-2.0
/*
 * xfs_replay : rejoue le journal d'une image XFS qui n'a pas ete demontee,
 * comme Linux le fait au montage.
 */
#include "xfs_log_recover.h"
#include <fcntl.h>
#include "replay.h"

extern char	*progname;
bool		replay_readonly = true;

static struct libxfs_init	xi;

static void
usage(void)
{
	fprintf(stderr,
"Utilisation : xfs_replay [-n] image\n"
"  -n  indiquer seulement si le journal doit etre rejoue\n"
"Fichiers image seulement. Faire une copie de l'image avant le rejeu.\n"
"Code de retour : 0 journal propre ou rejoue, 1 erreur,\n"
"                 2 journal a rejouer (avec -n).\n");
	exit(1);
}

void
replay_assert_failed(
	const char	*expr,
	const char	*file,
	int		line)
{
	fprintf(stderr, "%s: %s:%d: condition fausse : %s\n", progname, file,
			line, expr);
	exit(1);
}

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

/* Lire et verifier le superbloc, puis refuser ce que l'outil ne sait pas faire. */
static int
read_super(
	struct xfs_sb		*sb)
{
	char			*buf = memalign(4096, XFS_MAX_SECTORSIZE);
	struct xfs_dsb		*dsb = (struct xfs_dsb *)buf;
	const char		*why = NULL;
	unsigned int		sectsize;

	if (!buf || pread(xi.data.fd, buf, XFS_MAX_SECTORSIZE, 0) !=
			XFS_MAX_SECTORSIZE) {
		fprintf(stderr, "%s: lecture du superbloc impossible\n",
				progname);
		goto bad;
	}
	if (dsb->sb_magicnum != cpu_to_be32(XFS_SB_MAGIC)) {
		fprintf(stderr, "%s: ce n'est pas une image XFS\n", progname);
		goto bad;
	}
	libxfs_sb_from_disk(sb, dsb);
	sectsize = sb->sb_sectsize;

	if (XFS_SB_VERSION_NUM(sb) != XFS_SB_VERSION_5)
		why = "ancien format XFS v4";
	else if (sectsize < XFS_MIN_SECTORSIZE ||
		 sectsize > XFS_MAX_SECTORSIZE ||
		 !libxfs_verify_cksum(buf, sectsize, XFS_SB_CRC_OFF))
		why = "superbloc abime, lancer xfs_repair";
	else if (sb->sb_inprogress)
		why = "formatage inacheve";
	else if (xfs_sb_has_incompat_feature(sb, XFS_SB_FEAT_INCOMPAT_UNKNOWN) ||
		 xfs_sb_has_ro_compat_feature(sb, XFS_SB_FEAT_RO_COMPAT_UNKNOWN))
		why = "fonctions XFS plus recentes que cet outil";
	else if (xfs_sb_has_incompat_feature(sb,
				XFS_SB_FEAT_INCOMPAT_NEEDSREPAIR))
		why = "volume marque a reparer, lancer xfs_repair";
	else if (sb->sb_features_log_incompat)
		why = "journal avec attributs etendus journalises";
	else if (sb->sb_logstart == 0)
		why = "journal externe";
	else if (sb->sb_rblocks || sb->sb_rextents)
		why = "section temps reel";
	else if (sb->sb_qflags || (sb->sb_versionnum & XFS_SB_VERSION_QUOTABIT))
		why = "quotas";
	if (why) {
		fprintf(stderr, "%s: non pris en charge : %s\n", progname, why);
		goto bad;
	}
	free(buf);
	return 0;
bad:
	free(buf);
	return -EINVAL;
}

static struct xfs_mount *
mount_image(
	struct xfs_mount	*mp)
{
	struct xfs_sb		sb;
	struct xfs_buf		*bp;

	if (read_super(&sb))
		return NULL;
	memset(mp, 0, sizeof(*mp));
	if (!libxfs_mount(mp, &sb, &xi, 0))
		return NULL;

	/* Verification complete du superbloc par libxfs. */
	if (libxfs_buf_read(mp->m_ddev_targp, XFS_SB_DADDR,
			XFS_FSS_TO_BB(mp, 1), 0, &bp, &xfs_sb_buf_ops)) {
		fprintf(stderr, "%s: superbloc invalide\n", progname);
		return NULL;
	}
	libxfs_buf_relse(bp);
	return mp;
}

/* Comme xlog_alloc_log() dans Linux. */
static void
init_log(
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

static int
die(
	const char		*what,
	int			error)
{
	fprintf(stderr, "%s: echec : %s (%s)\n", progname, what,
			error == -EFSCORRUPTED ? "metadonnees corrompues" :
			strerror(-error));
	return 1;
}

/*
 * Tout est rejoue sur le disque. Le superbloc est ecrit, puis le journal vide
 * en dernier : tant qu'il ne l'est pas, le volume reste marque « a rejouer ».
 */
static int
finish(
	struct xfs_mount	*mp,
	struct list_head	*intents,
	int			cycle)
{
	struct xfs_trans	*tp;
	struct xfs_perag	*pag;
	xfs_agnumber_t		agno;
	struct replay_count	nr;
	unsigned int		nr_unlinked;
	int			error;

	/* Les compteurs du superbloc ne sont pas journalises a chaque fois. */
	error = libxfs_initialize_perag_data(mp, mp->m_sb.sb_agcount);
	if (error)
		return die("lecture des groupes d'allocation", error);

	error = replay_process_intents(mp, intents, &nr);
	if (error)
		return die("operations inachevees", error);

	error = replay_process_unlinked(mp, &nr_unlinked);
	if (error)
		return die("fichiers supprimes", error);

	if (xfs_has_reflink(mp)) {
		for (agno = 0; agno < mp->m_sb.sb_agcount; agno++) {
			pag = libxfs_perag_get(mp, agno);
			error = xfs_refcount_recover_cow_leftovers(mp, pag);
			libxfs_perag_put(pag);
			if (error)
				return die("blocs de copie sur ecriture",
						error);
		}
	}

	error = libxfs_initialize_perag_data(mp, mp->m_sb.sb_agcount);
	if (error)
		return die("compteurs du superbloc", error);
	error = libxfs_trans_alloc(mp, &M_RES(mp)->tr_sb, 0, 0, 0, &tp);
	if (error)
		return die("superbloc", error);
	libxfs_log_sb(tp);
	error = libxfs_trans_commit(tp);
	if (error)
		return die("superbloc", error);

	error = libxfs_flush_mount(mp);
	if (error)
		return die("ecriture des metadonnees", error);

	error = libxfs_log_clear(mp->m_logdev_targp, NULL,
			XFS_FSB_TO_DADDR(mp, mp->m_sb.sb_logstart),
			XFS_FSB_TO_BB(mp, mp->m_sb.sb_logblocks),
			&mp->m_sb.sb_uuid, xfs_has_logv2(mp) ? 2 : 1,
			mp->m_sb.sb_logsunit, XLOG_FMT, cycle, true);
	if (error)
		return die("vidage du journal", error);
	error = libxfs_umount(mp);
	if (error)
		return die("ecriture du journal", error);

	printf("Journal rejoue. Operations inachevees terminees : %u "
	       "(liberation %u, rmap %u, references %u, blocs %u). "
	       "Fichiers supprimes liberes : %u.\n",
	       nr.free + nr.rmap + nr.refcount + nr.bmap,
	       nr.free, nr.rmap, nr.refcount, nr.bmap, nr_unlinked);
	return 0;
}

int
main(
	int			argc,
	char			**argv)
{
	static struct xfs_mount	mount;
	struct xfs_mount	*mp;
	struct xlog		log;
	struct list_head	intents;
	xfs_daddr_t		head_blk, tail_blk;
	bool			check_only = false;
	int			cycle;
	int			error;
	int			c;

	progname = "xfs_replay";
	while ((c = getopt(argc, argv, "n")) != EOF) {
		if (c != 'n')
			usage();
		check_only = true;
	}
	if (optind != argc - 1)
		usage();

	xi.data.name = argv[optind];
	xi.data.isfile = 1;
	xi.flags = check_only ? LIBXFS_ISREADONLY : LIBXFS_EXCLUSIVELY;
	if (!libxfs_init(&xi)) {
		fprintf(stderr, "%s: ouverture impossible : %s\n", progname,
				argv[optind]);
		return 1;
	}
	mp = mount_image(&mount);
	if (!mp)
		return 1;

	/* Premier passage sans rien ecrire : l'image propre reste intacte. */
	init_log(&log, mp);
	error = xlog_replay_locate(&log, &head_blk, &tail_blk);
	if (error)
		return die("journal illisible", error);
	if (head_blk == tail_blk) {
		printf("Journal propre : rien a rejouer.\n");
		return 0;
	}
	if (XFS_LSN_CMP(mp->m_sb.sb_lsn,
			replay_lsn(log.l_curr_cycle, log.l_curr_block)) > 0) {
		fprintf(stderr,
"%s: superbloc plus recent que le journal, lancer xfs_repair\n", progname);
		return 1;
	}
	if (check_only) {
		printf("Journal a rejouer : blocs %lld a %lld.\n",
				(long long)tail_blk, (long long)head_blk);
		return 2;
	}

	replay_readonly = false;
	init_log(&log, mp);
	error = xlog_replay_locate(&log, &head_blk, &tail_blk);
	if (!error)
		error = xlog_replay_items(&log, head_blk, tail_blk);
	if (error)
		return die("rejeu du journal", error);
	cycle = log.l_curr_cycle + 1;
	INIT_LIST_HEAD(&intents);
	list_splice_init(&log.l_intents, &intents);

	/* Le journal a pu modifier le superbloc : tout relire. */
	error = libxfs_umount(mp);
	if (error)
		return die("ecriture des metadonnees", error);
	mp = mount_image(&mount);
	if (!mp)
		return 1;
	return finish(mp, &intents, cycle);
}
