// SPDX-License-Identifier: GPL-2.0
/*
 * xfs_replay: replays the journal of an XFS image that was not unmounted, as Linux does when
 * mounting.
 */
#include "xfs_log_recover.h"
#include <fcntl.h>
#include "replay.h"

extern char	*progname;
static struct libxfs_init	xi;

static void
usage(void)
{
	fprintf(stderr,
"Usage: xfs_replay [-n] image\n"
"  -n  only tell whether the journal must be replayed\n"
"Image files only. Make a copy of the image before the replay.\n"
"Exit code: 0 journal clean or replayed, 1 error,\n"
"           2 journal to be replayed (with -n).\n");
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

/* Read and check the superblock, then refuse what the tool can't do. */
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
		fprintf(stderr, "%s: can't read the superblock\n",
				progname);
		goto bad;
	}
	if (dsb->sb_magicnum != cpu_to_be32(XFS_SB_MAGIC)) {
		fprintf(stderr, "%s: this is not an XFS image\n", progname);
		goto bad;
	}
	libxfs_sb_from_disk(sb, dsb);
	sectsize = sb->sb_sectsize;

	if (XFS_SB_VERSION_NUM(sb) != XFS_SB_VERSION_5)
		why = replay_unsupported(sb);
	else if (sectsize < XFS_MIN_SECTORSIZE ||
		 sectsize > XFS_MAX_SECTORSIZE ||
		 !libxfs_verify_cksum(buf, sectsize, XFS_SB_CRC_OFF))
		why = "damaged superblock, run xfs_repair";
	else if (sb->sb_inprogress)
		why = "formatage inacheve";
	else
		why = replay_unsupported(sb);
	if (why) {
		fprintf(stderr, "%s: not supported: %s\n", progname, why);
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

	/* Full verification of the superblock by libxfs. */
	if (libxfs_buf_read(mp->m_ddev_targp, XFS_SB_DADDR,
			XFS_FSS_TO_BB(mp, 1), 0, &bp, &xfs_sb_buf_ops)) {
		fprintf(stderr, "%s: invalid superblock\n", progname);
		return NULL;
	}
	libxfs_buf_relse(bp);
	return mp;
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
 * Everything is replayed on the disk. The superblock is written, then the empty journal
 * last: until then, the volume stays marked "to be replayed".
 */
static int
finish(
	struct xfs_mount	*mp,
	struct list_head	*intents,
	int			cycle)
{
	struct replay_count	nr;
	const char		*what;
	unsigned int		nr_unlinked;
	int			error;

	error = replay_finish(mp, intents, &nr, &nr_unlinked, &what);
	if (error)
		return die(what, error);

	error = libxfs_log_clear(mp->m_logdev_targp, NULL,
			XFS_FSB_TO_DADDR(mp, mp->m_sb.sb_logstart),
			XFS_FSB_TO_BB(mp, mp->m_sb.sb_logblocks),
			&mp->m_sb.sb_uuid, xfs_has_logv2(mp) ? 2 : 1,
			mp->m_sb.sb_logsunit, XLOG_FMT, cycle, true);
	if (error)
		return die("emptying the journal", error);
	error = libxfs_umount(mp);
	if (error)
		return die("writing the journal", error);

	printf("Journal replayed. Unfinished operations completed: %u "
	       "(freeing %u, rmap %u, references %u, blocks %u). "
	       "Deleted files freed: %u.\n",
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
		fprintf(stderr, "%s: can't open: %s\n", progname,
				argv[optind]);
		return 1;
	}
	mp = mount_image(&mount);
	if (!mp)
		return 1;

	/* First pass without writing anything: a clean image stays intact. */
	replay_init_log(&log, mp);
	error = xlog_replay_locate(&log, &head_blk, &tail_blk);
	if (error)
		return die("unreadable journal", error);
	if (head_blk == tail_blk) {
		printf("Clean journal: nothing to replay.\n");
		return 0;
	}
	if (XFS_LSN_CMP(mp->m_sb.sb_lsn,
			replay_lsn(log.l_curr_cycle, log.l_curr_block)) > 0) {
		fprintf(stderr,
"%s: superblock newer than the journal, run xfs_repair\n", progname);
		return 1;
	}
	if (check_only) {
		printf("Journal to be replayed: blocks %lld to %lld.\n",
				(long long)tail_blk, (long long)head_blk);
		return 2;
	}

	replay_readonly = false;
	replay_init_log(&log, mp);
	error = xlog_replay_locate(&log, &head_blk, &tail_blk);
	if (!error)
		error = xlog_replay_items(&log, head_blk, tail_blk);
	if (error)
		return die("replaying the journal", error);
	cycle = log.l_curr_cycle + 1;
	INIT_LIST_HEAD(&intents);
	list_splice_init(&log.l_intents, &intents);

	/* The journal may have changed the superblock: read everything again. */
	error = libxfs_umount(mp);
	if (error)
		return die("writing the metadata", error);
	mp = mount_image(&mount);
	if (!mp)
		return 1;
	return finish(mp, &intents, cycle);
}
