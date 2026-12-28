// SPDX-License-Identifier: GPL-2.0
/*
 * Puts the parts of the volume that can't be written in a file that nobody can change. Runs
 * inside mkfs, after the creation of the root directory: an XFS volume never exists without it.
 */
#include "libxfs.h"
#include "areas.h"

void __real_parse_proto(struct xfs_mount *mp, struct fsxattr *fsx, char **pp, int slashes);
void __wrap_parse_proto(struct xfs_mount *mp, struct fsxattr *fsx, char **pp, int slashes);

static void check(int error)
{
	if (error) {
		fprintf(stderr, "reserved areas: %d\n", error);
		exit(1);
	}
}

/* exactly these blocks, never written */
static void take(struct xfs_mount *mp, struct xfs_inode *ip, xfs_fileoff_t at, xfs_fsblock_t first,
		 xfs_extlen_t count)
{
	struct xfs_alloc_arg	args = {
		.mp		= mp,
		.minlen		= count,
		.maxlen		= count,
		.prod		= 1,
		.alignment	= 1,
		.oinfo		= XFS_RMAP_OINFO_SKIP_UPDATE,	/* done by xfs_bmapi_remap() */
		.resv		= XFS_AG_RESV_NONE,
	};
	struct xfs_trans	*tp;

	check(-libxfs_trans_alloc_rollable(mp, count + XFS_EXTENTADD_SPACE_RES(mp, XFS_DATA_FORK), &tp));
	libxfs_trans_ijoin(tp, ip, 0);
	args.tp = tp;
	args.pag = libxfs_perag_get(mp, XFS_FSB_TO_AGNO(mp, first));
	check(-xfs_alloc_vextent_exact_bno(&args, first));
	libxfs_perag_put(args.pag);
	check(args.fsbno == first ? 0 : EEXIST);
	check(-xfs_bmapi_remap(tp, ip, at, count, first, XFS_BMAPI_PREALLOC));
	ip->i_disk_size = XFS_FSB_TO_B(mp, at + count);
	libxfs_trans_log_inode(tp, ip, XFS_ILOG_CORE);
	check(-libxfs_trans_commit(tp));
}

void __wrap_parse_proto(struct xfs_mount *mp, struct fsxattr *fsx, char **pp, int slashes)
{
	struct xfs_name		name = { (const unsigned char *)AREAS_FILE, sizeof(AREAS_FILE) - 1,
					 XFS_DIR3_FT_REG_FILE };
	struct xfs_da_args	hidden = { .geo = mp->m_attr_geo, .whichfork = XFS_ATTR_FORK,
					   .name = (const unsigned char *)"DOSATTRIB", .namelen = 9,
					   .value = "0x6", .valuelen = 3 };
	struct cred		creds = { 0 };
	struct xfs_inode	*root, *ip;
	struct xfs_trans	*tp;
	xfs_fileoff_t		at = 0;
	xfs_fsblock_t		first;
	uint64_t		start, end;
	uint			i, res = XFS_DIRENTER_SPACE_RES(mp, name.len);

	__real_parse_proto(mp, fsx, pp, slashes);
	if (!areas.nr)
		return;
	check(-libxfs_trans_alloc_rollable(mp, res + XFS_IALLOC_SPACE_RES(mp), &tp));
	check(-libxfs_iget(mp, tp, mp->m_sb.sb_rootino, 0, &root));
	check(-libxfs_dir_ialloc(&tp, root, S_IFREG | 0400, 1, 0, &creds, fsx, &ip));
	libxfs_trans_ijoin(tp, root, 0);
	check(-libxfs_dir_createname(tp, root, &name, ip->i_ino, res));
	libxfs_trans_log_inode(tp, root, XFS_ILOG_CORE);
	libxfs_trans_log_inode(tp, ip, XFS_ILOG_CORE);
	check(-libxfs_trans_commit(tp));

	hidden.dp = ip;
	check(-libxfs_attr_set(&hidden));
	for (i = 0; i < areas.nr; i++) {
		start = areas.a[i].off >> mp->m_sb.sb_blocklog;
		end = (areas.a[i].off + areas.a[i].len + mp->m_sb.sb_blocksize - 1) >> mp->m_sb.sb_blocklog;
		first = XFS_AGB_TO_FSB(mp, start / mp->m_sb.sb_agblocks, start % mp->m_sb.sb_agblocks);
		take(mp, ip, at, first, end - start);
		at += end - start;
	}
	check(-libxfs_trans_alloc_rollable(mp, 0, &tp));
	libxfs_trans_ijoin(tp, ip, 0);
	ip->i_diflags |= XFS_DIFLAG_IMMUTABLE | XFS_DIFLAG_NODUMP | XFS_DIFLAG_NODEFRAG;
	libxfs_trans_log_inode(tp, ip, XFS_ILOG_CORE);
	check(-libxfs_trans_commit(tp));
	libxfs_irele(ip);
	libxfs_irele(root);
}
