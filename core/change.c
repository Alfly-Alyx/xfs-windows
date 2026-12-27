// SPDX-License-Identifier: GPL-2.0
/*
 * Modifications d'un volume. Repris de xfs_inode.c (Linux 6.6), Copyright (c)
 * 2000-2006 Silicon Graphics, Inc., sans les verrous : une operation a la fois.
 */
#include "xfs_log_recover.h"
#include "replay.h"
#include "disk.h"
#include "vol.h"

/* ili_lock_flags non nul : la transaction ne garde pas l'inode apres sa fin. */
#define LOCKED	1
#define NAME(name, len, type)	{ (const unsigned char *)(name), (len), (type) }

static uint8_t
ftype_of(
	struct xfs_inode	*ip)
{
	return libxfs_mode_to_ftype(VFS_I(ip)->i_mode);
}

/* Apres une erreur, les tampons modifies ne valent plus rien. */
static int
done(
	struct xc_vol		*vol,
	bool			dirty,
	int			error)
{
	if (error && dirty)
		xc_kill_vol(vol);
	else if (!error && vol->journal.error)
		error = vol->journal.error;
	return error;
}

static int
cancel(
	struct xc_vol		*vol,
	struct xfs_trans	*tp,
	int			error)
{
	bool			dirty = tp->t_flags & XFS_TRANS_DIRTY;

	libxfs_trans_cancel(tp);
	return done(vol, dirty, error);
}

/* Un lot moyen, a une frontiere d'operation. */
static int
finish(
	struct xc_vol		*vol)
{
	return done(vol, true, replay_do_step(&vol->mp, false));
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

/* L'inode n'a plus de nom : le mettre en tete de sa liste dans l'AGI. */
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

/* Rendre l'inode et ses blocs, s'il n'a plus de nom. */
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
		return cancel(vol, tp, error);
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
	error = done(vol, true, libxfs_trans_commit(tp));
	if (!error)
		error = finish(vol);
	if (!error)
		*ipp = (struct xc_inode *)ip;
	return error;
out:
	return cancel(vol, tp, error);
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
		error = drop_link(tp, dp);		/* ".." de ip */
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
		error = cancel(vol, tp, error);
		goto out;
	}
	libxfs_trans_ichgtime(tp, dp, XFS_ICHGTIME_MOD | XFS_ICHGTIME_CHG);
	libxfs_trans_log_inode(tp, dp, XFS_ILOG_CORE);
	error = libxfs_trans_commit(tp);
	if (!error)
		error = inactivate(ip);
	error = done(vol, true, error);
	if (!error)
		error = finish(vol);
out:
	if (!vol->dead)
		libxfs_irele(ip);
	return error;
}

/* xfs_rename(), sans echange ni « whiteout ». */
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

	/* Le meme dossier peut arriver sous deux copies : n'en garder qu'une. */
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
		return 0;		/* deux noms du meme fichier */
	error = libxfs_iget(mp, NULL, ino, 0, &ip);
	if (error)
		return error;
	is_dir = S_ISDIR(VFS_I(ip)->i_mode);
	name.type = newname.type = ftype_of(ip);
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
	/* Sans verrou declare, libxfs n'en garderait que deux d'une etape a l'autre. */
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
	error = done(vol, true, error);
	if (!error)
		error = finish(vol);
	goto out;
cancel:
	error = cancel(vol, tp, error);
out:
	if (!vol->dead) {
		libxfs_irele(ip);
		if (tip)
			libxfs_irele(tip);
	}
	return error;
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
	int			nr, error;

	if (!S_ISREG(VFS_I(ip)->i_mode))
		return -EINVAL;
	if (!len || off + len < off ||
	    off + len > XFS_FSB_TO_B(mp, (uint64_t)XFS_MAX_FILEOFF))
		return -EFBIG;
	if (xfs_is_reflink_inode(ip))
		return -EOPNOTSUPP;	/* il faudrait copier les blocs partages */

	/*
	 * L'appelant ecrit dans ces blocs avant que le lot soit journalise. S'ils
	 * viennent d'etre rendus par un autre fichier, une coupure rendrait a
	 * celui-ci des blocs au contenu change : journaliser d'abord.
	 */
	if (vol->journal.freed) {
		error = journal_commit(&vol->journal);
		if (error)
			return done(vol, true, error);
	}
	first = XFS_B_TO_FSBT(mp, off);
	end = XFS_B_TO_FSB(mp, off + len);
	while (first < end) {
		error = libxfs_trans_alloc(mp, &M_RES(mp)->tr_write,
				XFS_DIOSTRAT_SPACE_RES(mp, end - first), 0, 0, &tp);
		if (error)
			return error;
		libxfs_trans_ijoin(tp, ip, 0);
		nr = 1;
		error = libxfs_bmapi_write(tp, ip, first,
				min_t(xfs_filblks_t, end - first,
				      XFS_MAX_BMBT_EXTLEN), 0, 0, &map, &nr);
		if (!error && nr == 0)
			error = -ENOSPC;
		if (error)
			return cancel(vol, tp, error);
		first = map.br_startoff + map.br_blockcount;
		if (first >= end && off + len > (uint64_t)ip->i_disk_size)
			ip->i_disk_size = off + len;
		libxfs_trans_ichgtime(tp, ip, XFS_ICHGTIME_MOD | XFS_ICHGTIME_CHG);
		libxfs_trans_log_inode(tp, ip, XFS_ILOG_CORE);
		error = done(vol, true, libxfs_trans_commit(tp));
		if (error)
			return error;
	}
	return 0;	/* pas de lot ici : le contenu n'est pas encore ecrit */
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
	libxfs_trans_ichgtime(tp, ip, XFS_ICHGTIME_MOD | XFS_ICHGTIME_CHG);
	libxfs_trans_log_inode(tp, ip, XFS_ILOG_CORE);
	error = replay_itruncate(&tp, ip, XFS_DATA_FORK, XFS_B_TO_FSB(mp, size));
	if (error)
		return cancel(vol, tp, error);
	error = done(vol, true, libxfs_trans_commit(tp));
	return error ? error : finish(vol);
}

/* --- Fonctions publiques --- */

#define CHANGE(vol, call) \
	(!(vol)->journal.on ? ((vol)->dead ? -EIO : -EROFS) : GUARD(vol, call))

int
xc_writable(
	struct xc_vol		*vol)
{
	return !vol->dead && vol->journal.on;
}

int
xc_commit(
	struct xc_vol		*vol)
{
	return CHANGE(vol, done(vol, true, journal_commit(&vol->journal)));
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
	return CHANGE(VOL(dir), do_create(dir, name, len, mode, owner, ipp));
}

int
xc_remove(
	struct xc_inode		*dir,
	const char		*name,
	unsigned int		len)
{
	return CHANGE(VOL(dir), do_remove(dir, name, len));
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
	return CHANGE(VOL(from), do_rename(from, name, len, to, newname, newlen));
}

int
xc_allocate(
	struct xc_inode		*ip,
	uint64_t		off,
	uint64_t		len)
{
	return CHANGE(VOL(ip), do_allocate(ip, off, len));
}

int
xc_truncate(
	struct xc_inode		*ip,
	uint64_t		size)
{
	return CHANGE(VOL(ip), do_truncate(ip, size));
}
