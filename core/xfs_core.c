// SPDX-License-Identifier: GPL-2.0
#include "xfs_log_recover.h"
#include "replay.h"
#include "dir_shim.h"
#include "disk.h"
#include "vol.h"
#include "xfs_ag_resv.h"

#define SB_BYTES	XFS_MAX_SECTORSIZE
#define CACHE_BUCKETS	256		/* 8 buffers per bucket on average */

/* Outside the errno values: EUCLEAN is already EFSCORRUPTED. */
#define ENOTXFS		2000
#define EDIRTYLOG	2001

static struct libxfs_init	global;
static dev_t			next_dev = 1;

int xc_readdir_linux(struct xfs_inode *dp, struct dir_context *ctx);

/*
 * libxfs calls exit() when it can't go on (out of memory, false condition). Control then
 * returns to the current public function; its volume is abandoned: neither accessed nor
 * freed, since its state is unknown.
 */
char			xc_panic_buf[256] __attribute__((aligned(16)));
extern char		*progname;

/*
 * Not __builtin_setjmp: clang saves a wrong rbp with it in functions that have SEH data
 * (64-bit Windows). Registers to preserve on Windows: rbx, rbp, rdi, rsi, r12 to r15, rsp,
 * xmm6 to xmm15.
 */
void xc_longjmp(void *buf) __attribute__((noreturn));
__asm__(
"	.text\n"
"	.globl xc_setjmp\n"
"xc_setjmp:\n"
"	movq (%rsp), %rax\n"		/* return address */
"	leaq 8(%rsp), %rdx\n"		/* rsp after the return */
"	movq %rax, 0(%rcx)\n"
"	movq %rdx, 8(%rcx)\n"
"	movq %rbx, 16(%rcx)\n"
"	movq %rbp, 24(%rcx)\n"
"	movq %rdi, 32(%rcx)\n"
"	movq %rsi, 40(%rcx)\n"
"	movq %r12, 48(%rcx)\n"
"	movq %r13, 56(%rcx)\n"
"	movq %r14, 64(%rcx)\n"
"	movq %r15, 72(%rcx)\n"
"	movaps %xmm6, 80(%rcx)\n"
"	movaps %xmm7, 96(%rcx)\n"
"	movaps %xmm8, 112(%rcx)\n"
"	movaps %xmm9, 128(%rcx)\n"
"	movaps %xmm10, 144(%rcx)\n"
"	movaps %xmm11, 160(%rcx)\n"
"	movaps %xmm12, 176(%rcx)\n"
"	movaps %xmm13, 192(%rcx)\n"
"	movaps %xmm14, 208(%rcx)\n"
"	movaps %xmm15, 224(%rcx)\n"
"	xorl %eax, %eax\n"
"	ret\n"
"	.globl xc_longjmp\n"
"xc_longjmp:\n"
"	movq 16(%rcx), %rbx\n"
"	movq 24(%rcx), %rbp\n"
"	movq 32(%rcx), %rdi\n"
"	movq 40(%rcx), %rsi\n"
"	movq 48(%rcx), %r12\n"
"	movq 56(%rcx), %r13\n"
"	movq 64(%rcx), %r14\n"
"	movq 72(%rcx), %r15\n"
"	movaps 80(%rcx), %xmm6\n"
"	movaps 96(%rcx), %xmm7\n"
"	movaps 112(%rcx), %xmm8\n"
"	movaps 128(%rcx), %xmm9\n"
"	movaps 144(%rcx), %xmm10\n"
"	movaps 160(%rcx), %xmm11\n"
"	movaps 176(%rcx), %xmm12\n"
"	movaps 192(%rcx), %xmm13\n"
"	movaps 208(%rcx), %xmm14\n"
"	movaps 224(%rcx), %xmm15\n"
"	movl $1, %eax\n"
"	movq 8(%rcx), %rsp\n"
"	jmpq *0(%rcx)\n"
);

void
xc_panic(void)
{
	xc_longjmp(xc_panic_buf);
}

/* The journal contradicts itself, or the metadata. */
static bool		assert_failed;

void
replay_assert_failed(
	const char		*expr,
	const char		*file,
	int			line)
{
	fprintf(stderr, "%s: %s:%d: condition fausse : %s\n", progname, file,
			line, expr);
	assert_failed = true;
	xc_panic();
}

int
xc_kill_vol(
	struct xc_vol		*vol)
{
	if (assert_failed)
		xc_disk_damaged(vol->xi.data.fd);
	assert_failed = false;
	vol->dead = true;
	xc_disk_kill(vol->xi.data.fd);
	return xc_no_memory ? -ENOMEM : -EIO;
}

int
xc_checked(
	struct xc_vol		*vol,
	int			error)
{
	if (xc_error(error) == XC_CORRUPT)
		xc_disk_damaged(vol->xi.data.fd);
	return error;
}

enum xc_error
xc_error(
	int			error)
{
	switch (-error) {
	case 0:			return XC_OK;
	case ENOTXFS:		return XC_NOT_XFS;
	case EDIRTYLOG:		return XC_DIRTY;
	case EOPNOTSUPP:	return XC_UNSUPPORTED;
	case EFSCORRUPTED:
	case EFSBADCRC:		return XC_CORRUPT;
	case ENOMEM:		return XC_NO_MEMORY;
	case ENOENT:		return XC_NOT_FOUND;
	case EINVAL:
	case ENOTDIR:		return XC_INVALID;
	case ENOSPC:		return XC_NO_SPACE;
	case EEXIST:		return XC_EXISTS;
	case ENOTEMPTY:		return XC_NOT_EMPTY;
	case EROFS:		return XC_READ_ONLY;
	case EPERM:		return XC_DENIED;
	case EBUSY:		return XC_BUSY;
	case EFBIG:
	case EMLINK:		return XC_TOO_BIG;
	default:		return XC_IO;
	}
}

int
xc_init(void)
{
	progname = "xfsfsd";
	libxfs_bhash_size = CACHE_BUCKETS;
	if (xc_setjmp(xc_panic_buf))
		return -ENOMEM;
	return libxfs_init(&global) ? 0 : -ENOMEM;
}

void
xc_exit(void)
{
	libxfs_destroy(&global);
}

/* Refuse everything that libxfs_mount() assumes to be checked already. */
static int
check_super(
	const struct xfs_dsb	*dsb,
	uint64_t		size,
	struct xfs_sb		*sb)
{
	if (dsb->sb_magicnum != cpu_to_be32(XFS_SB_MAGIC))
		return -ENOTXFS;
	libxfs_sb_from_disk(sb, (struct xfs_dsb *)dsb);

	if (sb->sb_sectsize < XFS_MIN_SECTORSIZE ||
	    sb->sb_sectsize > XFS_MAX_SECTORSIZE ||
	    sb->sb_blocksize < XFS_MIN_BLOCKSIZE ||
	    sb->sb_blocksize > XFS_MAX_BLOCKSIZE ||
	    sb->sb_blocksize != 1U << (sb->sb_blocklog & 31) ||
	    sb->sb_agcount == 0 || sb->sb_inprogress)
		return -EFSCORRUPTED;
	if (sb->sb_dblocks > size / sb->sb_blocksize)
		return -EOPNOTSUPP;	/* cut, or a part of a RAID */
	if (!xfs_sb_good_version(sb) ||
	    !(sb->sb_versionnum & XFS_SB_VERSION_NLINKBIT) ||
	    !(sb->sb_versionnum & XFS_SB_VERSION_DIRV2BIT))
		return -EOPNOTSUPP;
	if (xfs_sb_is_v5(sb) &&
	    xfs_sb_has_incompat_feature(sb, XFS_SB_FEAT_INCOMPAT_UNKNOWN))
		return -EOPNOTSUPP;
	/* a repair was started and not finished */
	if (xfs_sb_is_v5(sb) &&
	    xfs_sb_has_incompat_feature(sb, XFS_SB_FEAT_INCOMPAT_NEEDSREPAIR))
		return -EFSCORRUPTED;
	/* external journal, realtime section */
	if (sb->sb_logstart == 0 || sb->sb_rblocks || sb->sb_rextents)
		return -EOPNOTSUPP;
	return 0;
}

/* Full verification by libxfs, before trusting the geometry. */
static int
read_super(
	struct xc_vol		*vol,
	uint64_t		size,
	struct xfs_sb		*sb)
{
	struct xfs_buf		*bp;
	int			error;

	libxfs_buftarg_init(&vol->mp, &vol->xi);
	/* No writes: unknown "read-only" features are accepted. */
	error = -libxfs_buf_read_uncached(vol->mp.m_ddev_targp, XFS_SB_DADDR,
			BTOBB(SB_BYTES), 0, &bp, NULL);
	if (error)
		return -error;
	error = check_super(bp->b_addr, size, sb);
	libxfs_buf_relse(bp);
	if (error)
		return error;

	vol->mp.m_sb = *sb;	/* the check converts blocks to bytes */
	error = libxfs_buf_read_uncached(vol->mp.m_ddev_targp, XFS_SB_DADDR,
			BTOBB(sb->sb_sectsize), 0, &bp, &xfs_sb_buf_ops);
	if (error)
		return error;
	libxfs_buf_relse(bp);
	return 0;
}

static void
free_targets(
	struct xfs_mount	*mp)
{
	kmem_free(mp->m_rtdev_targp);
	kmem_free(mp->m_ddev_targp);
	mp->m_rtdev_targp = NULL;
	mp->m_ddev_targp = mp->m_logdev_targp = NULL;
}

/* Mount the superblock that is on the disk, or already replayed in memory. */
static int
mount_super(
	struct xc_vol		*vol,
	uint64_t		size)
{
	struct xfs_sb		sb;
	int			error;

	memset(&vol->mp, 0, sizeof(vol->mp));
	error = read_super(vol, size, &sb);
	free_targets(&vol->mp);
	if (error)
		return error;
	memset(&vol->mp, 0, sizeof(vol->mp));
	if (!libxfs_mount(&vol->mp, &sb, &vol->xi, 0)) {
		/* read error on the last block: nothing else to free */
		libxfs_bcache_purge();
		kmem_free(vol->mp.m_attr_geo);
		kmem_free(vol->mp.m_dir_geo);
		free_targets(&vol->mp);
		return -EIO;
	}
	/* forgotten by xfsprogs: place of the attributes when the inode is full */
	M_IGEO(&vol->mp)->attr_fork_offset = xfs_bmap_compute_attr_offset(&vol->mp);
	return 0;
}

/* Like Linux, no mount without a root: nothing is written to a volume this damaged. */
static int
check_root(
	struct xfs_mount	*mp)
{
	struct xfs_inode	*ip;
	int			error;

	error = libxfs_iget(mp, NULL, mp->m_sb.sb_rootino, 0, &ip);
	if (error)
		return error;
	if (!S_ISDIR(VFS_I(ip)->i_mode))
		error = -EFSCORRUPTED;
	libxfs_irele(ip);
	return error;
}

/*
 * Like xfs_fs_reserve_ag_blocks() of Linux: each allocation group keeps the room that its
 * trees may need. Without it, freeing a file can fail on a nearly full disk, too late to go
 * back.
 */
static int
reserve_blocks(
	struct xc_vol		*vol)
{
	struct xfs_mount	*mp = &vol->mp;
	struct xfs_perag	*pag;
	xfs_agnumber_t		agno;
	int			error;

	mp->m_withhold = true;
	/* true in xfsprogs, which reserves nothing: the tree of free inodes would not use its part */
	mp->m_finobt_nores = false;
	for_each_perag(mp, agno, pag) {
		error = libxfs_ag_resv_init(pag, NULL);
		if (error && error != -ENOSPC) {
			xfs_perag_rele(pag);
			return error;
		}
	}
	return 0;
}

/*
 * Replay the journal as Linux does when mounting, in memory. If the volume is writable, the
 * result is the first batch of the journal: a power cut while it is written leaves no
 * half-replayed block. If the journal has no room for it (direct), it is written to its
 * place, as Linux does.
 */
static int
replay_in_memory(
	struct xc_vol		*vol,
	struct xlog		*log,
	uint64_t		size,
	bool			*mounted)
{
	struct xfs_mount	*mp = &vol->mp;
	struct replay_count	nr;
	struct list_head	intents;
	const char		*what;
	struct journal		*j = &vol->journal;
	int			fd = vol->xi.data.fd;
	struct xlog		head;
	xfs_daddr_t		head_blk, tail_blk;
	unsigned int		nr_unlinked;
	int			error;

	replay_readonly = false;
	replay_init_log(log, mp);
	error = xlog_replay_locate(log, &head_blk, &tail_blk);
	if (error)
		return error;
	head = *log;
	if (vol->writable) {
		/* the leftovers erased after the end of the journal, before writing there */
		error = xc_disk_sync(fd);
		if (!error)
			error = xc_disk_flush(fd);
		if (!error && !vol->direct)
			error = journal_start(j, &head, fd,
					atomic64_read(&log->l_tail_lsn));
		if (error)
			return error;
	}
	error = xlog_replay_items(log, head_blk, tail_blk);
	if (error)
		return error;
	INIT_LIST_HEAD(&intents);
	list_splice_init(&log->l_intents, &intents);

	/* The journal may have changed the superblock: read everything again. */
	*mounted = false;
	error = libxfs_umount(mp);
	if (error)
		return error;
	error = mount_super(vol, size);
	if (error)
		return error;
	*mounted = true;
	journal_remounted(j);
	if (vol->writable && vol->direct) {
		error = xc_disk_sync(fd);
		if (!error)
			error = xc_disk_flush(fd);
		if (!error)
			error = journal_start(j, &head, fd, 0);
		if (error)
			return error;
	}
	if (vol->writable) {
		error = reserve_blocks(vol);
		if (error)
			return error;
	}
	error = check_root(mp);
	if (error)
		return error;
	error = replay_finish(mp, &intents, &nr, &nr_unlinked, &what);
	if (!error)
		error = journal_commit(&vol->journal);
	return error || !vol->writable ? error : xc_check_copies(vol);
}

/* Journal already empty: continue after its end. */
static int
start_clean(
	struct xc_vol		*vol,
	struct xlog		*log)
{
	xfs_daddr_t		head_blk, tail_blk;
	int			fd = vol->xi.data.fd, error;

	replay_readonly = false;
	replay_init_log(log, &vol->mp);
	error = xlog_replay_locate(log, &head_blk, &tail_blk);
	if (!error)
		error = libxfs_initialize_perag_data(&vol->mp,
						     vol->mp.m_sb.sb_agcount);
	if (!error)
		error = xc_disk_sync(fd);
	if (!error)
		error = xc_disk_flush(fd);
	if (!error)
		error = journal_start(&vol->journal, log, fd, 0);
	if (!error)
		error = reserve_blocks(vol);
	return error ? error : xc_check_copies(vol);
}

struct journal *
journal_of(
	struct xfs_mount	*mp)
{
	return mp ? &container_of(mp, struct xc_vol, mp)->journal : NULL;
}

static void *
owner_of(
	struct xfs_mount	*mp)
{
	return container_of(mp, struct xc_vol, mp);
}

/* See replay.h: finish the batch when it becomes large. */
static int
step(
	struct xfs_mount	*mp,
	bool			force)
{
	struct journal		*j = journal_of(mp);

	if (!j->on)
		return 0;
	/* no memory left to hold more changes: these ones leave it */
	if (!force && HAS_MEMORY(XC_TO_KEEP)) {
		/* gathering walks the whole cache: not after each operation */
		if (BTOBB(j->dirty_bytes + j->cached_bytes) < j->log.l_logBBsize / 16)
			return j->error;
		journal_gather(j);
		if (BTOBB(j->dirty_bytes) < j->log.l_logBBsize / 16)
			return j->error;
	}
	return journal_commit(j);
}

static NOINLINE int
do_mount(
	struct xc_vol		*vol,
	uint64_t		size,
	int			*replayed)
{
	struct xfs_mount	*mp = &vol->mp;
	struct xlog		log;
	xfs_daddr_t		head_blk, tail_blk;
	bool			mounted;
	int			error;

	error = mount_super(vol, size);
	if (error)
		return error;
	mounted = true;

	/* Writing requires understanding everything on the volume. */
	if (vol->writable && replay_unsupported(&mp->m_sb))
		vol->writable = false;

	/* A journal that is not empty: the metadata on the disk is stale. */
	replay_readonly = true;
	replay_init_log(&log, mp);
	error = xlog_replay_locate(&log, &head_blk, &tail_blk);
	if (!error && head_blk != tail_blk) {
		if (replay_unsupported(&mp->m_sb))
			error = -EDIRTYLOG;
		else if (XFS_LSN_CMP(mp->m_sb.sb_lsn, replay_lsn(
				log.l_curr_cycle, log.l_curr_block)) > 0)
			error = -EFSCORRUPTED;
		else
			error = replay_in_memory(vol, &log, size, &mounted);
		*replayed = !error;
	} else if (!error) {
		error = check_root(mp);
		if (!error && vol->writable)
			error = start_clean(vol, &log);
	}
	if (error && mounted)
		libxfs_umount(mp);
	return error;
}

void			(*xc_free_owned)(void *owner);
int			(*xc_can_begin)(enum xc_need need);
bool			xc_no_memory;
uint64_t		xc_commit_needs;

/*
 * The disk is gone, or an operation stopped in the middle: nothing can be taken apart in order.
 * Everything that was taken for this volume is freed at once.
 */
static void
abandon(
	struct xc_vol		*vol)
{
	if (!xc_free_owned)
		return;			/* a program: it ends soon */
	libxfs_bcache_drop(vol->xi.data.dev);
	xc_disk_close(vol->xi.data.fd);
	xc_free_owned(vol);
	free(vol);
	libxfs_owner = NULL;
	libxfs_bcache_free();
}

static int
try_mount(
	const struct xc_disk	*disk,
	bool			direct,
	struct xc_vol		**volp,
	int			*replayed,
	bool			*log_full)
{
	struct xc_vol		*vol;
	int			fd, error;

	*replayed = 0;
	libxfs_owner = NULL;
	libxfs_owner_of = owner_of;
	fd = xc_disk_open(disk);
	if (fd < 0)
		return fd;
	vol = calloc(1, sizeof(*vol));
	if (!vol) {
		xc_disk_close(fd);
		return -ENOMEM;
	}
	vol->xi.data.fd = fd;
	vol->xi.data.dev = next_dev++;
	vol->xi.data.size = disk->size >> BBSHIFT;
	vol->xi.data.bsize = BBSIZE;
	vol->writable = disk->write != NULL;
	vol->direct = direct;
	replay_step = step;

	error = GUARD(vol, do_mount(vol, disk->size, replayed));
	if (error) {
		if (!vol->dead) {
			*log_full = vol->journal.error == -ENOSPC;
			journal_free(&vol->journal);
			xc_disk_close(fd);
			free(vol);
			libxfs_bcache_free();
		} else {
			abandon(vol);
		}
		return error;
	}
	*volp = vol;
	return 0;
}

int
xc_mount(
	const struct xc_disk	*disk,
	struct xc_vol		**volp,
	int			*replayed)
{
	bool			log_full = false;
	int			error;

	error = try_mount(disk, false, volp, replayed, &log_full);
	if (error && log_full)
		error = try_mount(disk, true, volp, replayed, &log_full);
	return error;
}

static NOINLINE int
do_umount(
	struct xc_vol		*vol)
{
	int			error = 0;

	xc_shrink_forget(vol);
	if (vol->journal.refused)
		return -EIO;
	if (vol->journal.on) {
		error = xc_log_counters(vol);
		if (!error)
			error = journal_stop(&vol->journal);
		if (error)
			return error;	/* the next mount will replay */
	}
	libxfs_umount(&vol->mp);
	return 0;
}

int
xc_umount(
	struct xc_vol		*vol)
{
	int			error = GUARD(vol, do_umount(vol));

	if (error) {
		if (!vol->dead)
			xc_kill_vol(vol);
		abandon(vol);
		return error;
	}
	journal_free(&vol->journal);
	xc_disk_close(vol->xi.data.fd);
	free(vol);
	libxfs_bcache_free();	/* kept to be used again, until here */
	return 0;
}

void
xc_get_info(
	struct xc_vol		*vol,
	struct xc_info		*info)
{
	const struct xfs_sb	*sb = &vol->mp.m_sb;
	int64_t			hidden = 0;

	if (vol->mp.m_withhold)
		hidden = vol->mp.m_withheld + vol->mp.m_alloc_set_aside;
	memset(info, 0, sizeof(*info));
	memcpy(info->uuid, &sb->sb_uuid, sizeof(info->uuid));
	memcpy(info->label, sb->sb_fname, sizeof(sb->sb_fname));
	info->block_size = sb->sb_blocksize;
	info->sector_size = sb->sb_sectsize;
	info->total_blocks = sb->sb_dblocks - sb->sb_logblocks;
	info->size = (uint64_t)sb->sb_dblocks << sb->sb_blocklog;
	info->free_blocks = sb->sb_fdblocks < info->total_blocks ?
			sb->sb_fdblocks : info->total_blocks;
	info->free_blocks -= hidden < (int64_t)info->free_blocks ?
			hidden : (int64_t)info->free_blocks;
	info->root_ino = sb->sb_rootino;
}

static NOINLINE int
do_iget(
	struct xc_vol		*vol,
	uint64_t		ino,
	struct xc_inode		**ipp)
{
	struct xfs_inode	*ip;
	int			error;

	error = libxfs_iget(&vol->mp, NULL, ino, 0, &ip);
	if (error)
		return error;
	if (!VFS_I(ip)->i_mode || !VFS_I(ip)->i_nlink) {
		libxfs_irele(ip);
		return -ENOENT;
	}
	*ipp = (struct xc_inode *)ip;
	return 0;
}

static NOINLINE int
do_iput(
	struct xc_inode		*ip)
{
	libxfs_irele(XI(ip));
	return 0;
}

static void
get_time(
	struct xc_time		*to,
	const struct timespec64	*from)
{
	to->sec = from->tv_sec;
	to->nsec = from->tv_nsec;
}

void
xc_getattr(
	struct xc_inode		*xip,
	struct xc_stat		*st)
{
	struct xfs_inode	*ip = XI(xip);
	struct inode		*inode = VFS_I(ip);
	struct timespec64	ctime = inode_get_ctime(inode);

	memset(st, 0, sizeof(*st));
	st->ino = ip->i_ino;
	st->mode = inode->i_mode;
	st->nlink = inode->i_nlink;
	st->uid = inode->i_uid;
	st->gid = inode->i_gid;
	st->size = ip->i_disk_size;
	st->allocated = XFS_FSB_TO_B(ip->i_mount, ip->i_nblocks);
	get_time(&st->atime, &inode->i_atime);
	get_time(&st->mtime, &inode->i_mtime);
	get_time(&st->ctime, &ctime);
	if (xfs_has_v3inodes(ip->i_mount))
		get_time(&st->crtime, &ip->i_crtime);
	st->shared = xfs_is_reflink_inode(ip);
	st->fixed = !!(ip->i_diflags & (XFS_DIFLAG_IMMUTABLE | XFS_DIFLAG_APPEND));
}

static NOINLINE int
do_map(
	struct xc_inode		*xip,
	uint64_t		off,
	uint64_t		*len,
	int64_t			*disk)
{
	struct xfs_inode	*ip = XI(xip);
	struct xfs_mount	*mp = ip->i_mount;
	struct xfs_bmbt_irec	map;
	xfs_fileoff_t		first = XFS_B_TO_FSBT(mp, off);
	xfs_fileoff_t		end = XFS_B_TO_FSB(mp, off + *len);
	uint32_t		skip = off & mp->m_blockmask;
	uint64_t		bytes;
	int			nmaps = 1;
	int			error;

	if (!S_ISREG(VFS_I(ip)->i_mode) || !*len)
		return -EINVAL;
	if (XFS_IS_REALTIME_INODE(ip))
		return -EOPNOTSUPP;
	error = libxfs_bmapi_read(ip, first, end - first, &map, &nmaps, 0);
	if (error)
		return error;
	if (nmaps != 1 || map.br_startoff != first || !map.br_blockcount)
		return -EFSCORRUPTED;

	if (map.br_startblock == HOLESTARTBLOCK ||
	    map.br_state == XFS_EXT_UNWRITTEN) {
		*disk = XC_HOLE;
	} else {
		if (!libxfs_verify_fsbext(mp, map.br_startblock,
				map.br_blockcount))
			return -EFSCORRUPTED;
		*disk = LIBXFS_BBTOOFF64(XFS_FSB_TO_DADDR(mp,
				map.br_startblock)) + skip;
	}
	bytes = XFS_FSB_TO_B(mp, map.br_blockcount) - skip;
	if (*len > bytes)
		*len = bytes;
	return 0;
}

static NOINLINE int
do_lookup(
	struct xc_inode		*dir,
	const char		*name,
	unsigned int		len,
	uint64_t		*ino)
{
	struct xfs_name		xname = {
		.name	= (const unsigned char *)name,
		.len	= len,
	};
	xfs_ino_t		found;
	int			error;

	if (!S_ISDIR(VFS_I(XI(dir))->i_mode))
		return -ENOTDIR;
	if (!len || len > XC_NAME_MAX)
		return -ENOENT;
	error = libxfs_dir_lookup(NULL, XI(dir), &xname, &found, NULL);
	if (!error)
		*ino = found;
	return error;
}

struct readdir {
	struct dir_context	dc;
	xc_emit_t		emit;
	void			*ctx;
	bool			stopped;
};

static bool
emit_one(
	struct dir_context	*dc,
	const char		*name,
	int			len,
	loff_t			pos,
	uint64_t		ino,
	unsigned int		type)
{
	struct readdir		*rd = container_of(dc, struct readdir, dc);

	rd->stopped = !rd->emit(rd->ctx, name, len, ino, pos);
	return !rd->stopped;
}

NOINLINE int
xc_do_readdir(
	struct xc_inode		*dir,
	uint64_t		*pos,
	int			*eof,
	xc_emit_t		emit,
	void			*ctx)
{
	struct readdir		rd = {
		.dc	= { .actor = emit_one, .pos = *pos },
		.emit	= emit,
		.ctx	= ctx,
	};
	int			error;

	if (!S_ISDIR(VFS_I(XI(dir))->i_mode))
		return -ENOTDIR;
	error = xc_readdir_linux(XI(dir), &rd.dc);
	*pos = rd.dc.pos;
	*eof = !error && !rd.stopped;
	return error;
}

/* Taken from xfs_readlink_bmap_ilocked(), xfs_symlink.c (Linux 6.6). */
static int
readlink_remote(
	struct xfs_inode	*ip,
	char			*link)
{
	struct xfs_mount	*mp = ip->i_mount;
	struct xfs_bmbt_irec	mval[XFS_SYMLINK_MAPS];
	struct xfs_buf		*bp;
	xfs_daddr_t		d;
	char			*cur_chunk;
	int			pathlen = ip->i_disk_size;
	int			nmaps = XFS_SYMLINK_MAPS;
	int			byte_cnt;
	int			n;
	int			error;
	int			offset = 0;

	error = libxfs_bmapi_read(ip, 0, libxfs_symlink_blocks(mp, pathlen),
			mval, &nmaps, 0);
	if (error)
		return error;

	for (n = 0; n < nmaps && pathlen; n++) {
		if (!libxfs_verify_fsbext(mp, mval[n].br_startblock,
				mval[n].br_blockcount))
			return -EFSCORRUPTED;
		d = XFS_FSB_TO_DADDR(mp, mval[n].br_startblock);
		byte_cnt = XFS_FSB_TO_B(mp, mval[n].br_blockcount);
		error = libxfs_buf_read(mp->m_ddev_targp, d, BTOBB(byte_cnt), 0,
				&bp, &xfs_symlink_buf_ops);
		if (error)
			return error;
		byte_cnt = XFS_SYMLINK_BUF_SPACE(mp, byte_cnt);
		if (pathlen < byte_cnt)
			byte_cnt = pathlen;

		cur_chunk = bp->b_addr;
		if (xfs_has_crc(mp)) {
			if (!libxfs_symlink_hdr_ok(ip->i_ino, offset, byte_cnt,
					bp)) {
				libxfs_buf_relse(bp);
				return -EFSCORRUPTED;
			}
			cur_chunk += sizeof(struct xfs_dsymlink_hdr);
		}
		memcpy(link + offset, cur_chunk, byte_cnt);
		pathlen -= byte_cnt;
		offset += byte_cnt;
		libxfs_buf_relse(bp);
	}
	return pathlen ? -EFSCORRUPTED : 0;
}

static NOINLINE int
do_readlink(
	struct xc_inode		*xip,
	char			*buf)
{
	struct xfs_inode	*ip = XI(xip);
	xfs_fsize_t		len = ip->i_disk_size;
	int			error = 0;

	if (!S_ISLNK(VFS_I(ip)->i_mode))
		return -EINVAL;
	if (len <= 0 || len > XC_LINK_MAX)
		return -EFSCORRUPTED;
	if (ip->i_df.if_format == XFS_DINODE_FMT_LOCAL) {
		if (!ip->i_df.if_u1.if_data || ip->i_df.if_bytes < len)
			return -EFSCORRUPTED;
		memcpy(buf, ip->i_df.if_u1.if_data, len);
	} else {
		error = readlink_remote(ip, buf);
	}
	buf[len] = '\0';
	return error;
}

/* --- Public functions: same parameters, plus the return from xc_panic() --- */

int
xc_iget(
	struct xc_vol		*vol,
	uint64_t		ino,
	struct xc_inode		**ipp)
{
	return READ(vol, do_iget(vol, ino, ipp));
}

int
xc_map(
	struct xc_inode		*xip,
	uint64_t		off,
	uint64_t		*len,
	int64_t			*disk)
{
	return READ(VOL(xip), do_map(xip, off, len, disk));
}

int
xc_lookup(
	struct xc_inode		*dir,
	const char		*name,
	unsigned int		len,
	uint64_t		*ino)
{
	return READ(VOL(dir), do_lookup(dir, name, len, ino));
}

int
xc_readdir(
	struct xc_inode		*dir,
	uint64_t		*pos,
	int			*eof,
	xc_emit_t		emit,
	void			*ctx)
{
	return READ(VOL(dir), xc_do_readdir(dir, pos, eof, emit, ctx));
}

int
xc_readlink(
	struct xc_inode		*xip,
	char			*buf)
{
	return READ(VOL(xip), do_readlink(xip, buf));
}

void
xc_iput(
	struct xc_inode		*ip)
{
	(void)GUARD(VOL(ip), do_iput(ip));
}
