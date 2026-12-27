// SPDX-License-Identifier: GPL-2.0
#include "xfs_core.h"
#include "libxfs.h"
#include "libxlog.h"
#include "dir_shim.h"

#define SB_BYTES	XFS_MAX_SECTORSIZE
#define CACHE_BUCKETS	256		/* 8 tampons par case en moyenne */

/* Hors des valeurs d'errno : EUCLEAN est deja EFSCORRUPTED. */
#define ENOTXFS		2000
#define EDIRTYLOG	2001

struct xc_vol {
	struct xfs_mount	mp;
	struct libxfs_init	xi;
};

/* Un seul type : le coeur ne manipule jamais la structure de l'appelant. */
#define XI(ip)		((struct xfs_inode *)(ip))

static struct libxfs_init	global;
static dev_t			next_dev = 1;

int xc_readdir_linux(struct xfs_inode *dp, struct dir_context *ctx);

/* Le journal n'est que localise ici, jamais rejoue. */
int
xlog_recover_do_trans(
	struct xlog		*log,
	struct xlog_recover	*trans,
	int			pass)
{
	return -EOPNOTSUPP;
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
	case EFSBADCRC:
	case ENOSPC:		return XC_CORRUPT;
	case ENOMEM:		return XC_NO_MEMORY;
	case ENOENT:		return XC_NOT_FOUND;
	case EINVAL:
	case ENOTDIR:		return XC_INVALID;
	default:		return XC_IO;
	}
}

int
xc_init(void)
{
	libxfs_bhash_size = CACHE_BUCKETS;
	return libxfs_init(&global) ? 0 : -ENOMEM;
}

void
xc_exit(void)
{
	libxfs_destroy(&global);
}

/* Refuser tout ce que libxfs_mount() suppose deja verifie. */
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
		return -ENOSPC;		/* volume tronque */
	if (!xfs_sb_good_version(sb) ||
	    !(sb->sb_versionnum & XFS_SB_VERSION_NLINKBIT) ||
	    !(sb->sb_versionnum & XFS_SB_VERSION_DIRV2BIT))
		return -EOPNOTSUPP;
	if (xfs_sb_is_v5(sb) &&
	    (xfs_sb_has_incompat_feature(sb, XFS_SB_FEAT_INCOMPAT_UNKNOWN) ||
	     xfs_sb_has_incompat_feature(sb, XFS_SB_FEAT_INCOMPAT_NEEDSREPAIR)))
		return -EOPNOTSUPP;
	/* journal externe, section temps reel */
	if (sb->sb_logstart == 0 || sb->sb_rblocks || sb->sb_rextents)
		return -EOPNOTSUPP;
	return 0;
}

/* Verification complete par libxfs, avant de croire la geometrie. */
static int
read_super(
	struct xc_vol		*vol,
	uint64_t		size,
	struct xfs_sb		*sb)
{
	struct xfs_buf		*bp;
	int			error;

	libxfs_buftarg_init(&vol->mp, &vol->xi);
	/* Aucune ecriture : les options « lecture seule » inconnues passent. */
	error = -libxfs_buf_read_uncached(vol->mp.m_ddev_targp, XFS_SB_DADDR,
			BTOBB(SB_BYTES), 0, &bp, NULL);
	if (error)
		return -error;
	error = check_super(bp->b_addr, size, sb);
	libxfs_buf_relse(bp);
	if (error)
		return error;

	vol->mp.m_sb = *sb;	/* le controle convertit des blocs en octets */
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

int
xc_mount(
	int			fd,
	uint64_t		size,
	struct xc_vol		**volp)
{
	struct xc_vol		*vol;
	struct xfs_sb		sb;
	struct xlog		log;
	int			error;

	vol = calloc(1, sizeof(*vol));
	if (!vol)
		return -ENOMEM;
	vol->xi.data.fd = fd;
	vol->xi.data.dev = next_dev++;
	vol->xi.data.size = size >> BBSHIFT;
	vol->xi.data.bsize = BBSIZE;

	error = read_super(vol, size, &sb);
	if (error) {
		free_targets(&vol->mp);
		goto out_free;
	}
	if (!libxfs_mount(&vol->mp, &sb, &vol->xi, 0)) {
		/* erreur de lecture du dernier bloc : rien d'autre a liberer */
		libxfs_bcache_purge();
		kmem_free(vol->mp.m_attr_geo);
		kmem_free(vol->mp.m_dir_geo);
		free_targets(&vol->mp);
		error = -EIO;
		goto out_free;
	}

	/* Un journal non vide : les metadonnees sur le disque sont perimees. */
	switch (xlog_is_dirty(&vol->mp, &log)) {
	case 0:
		*volp = vol;
		return 0;
	case 1:
		error = -EDIRTYLOG;
		break;
	default:
		error = -EIO;
	}
	libxfs_umount(&vol->mp);
out_free:
	free(vol);
	return error;
}

void
xc_umount(
	struct xc_vol		*vol)
{
	libxfs_umount(&vol->mp);
	free(vol);
}

void
xc_get_info(
	struct xc_vol		*vol,
	struct xc_info		*info)
{
	const struct xfs_sb	*sb = &vol->mp.m_sb;

	memset(info, 0, sizeof(*info));
	memcpy(info->uuid, &sb->sb_uuid, sizeof(info->uuid));
	memcpy(info->label, sb->sb_fname, sizeof(sb->sb_fname));
	info->block_size = sb->sb_blocksize;
	info->sector_size = sb->sb_sectsize;
	info->total_blocks = sb->sb_dblocks - sb->sb_logblocks;
	info->free_blocks = sb->sb_fdblocks < info->total_blocks ?
			sb->sb_fdblocks : info->total_blocks;
	info->root_ino = sb->sb_rootino;
}

int
xc_iget(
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

void
xc_iput(
	struct xc_inode		*ip)
{
	libxfs_irele(XI(ip));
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
}

int
xc_map(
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

int
xc_lookup(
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

int
xc_readdir(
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

/* Repris de xfs_readlink_bmap_ilocked(), xfs_symlink.c (Linux 6.6). */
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

int
xc_readlink(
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
