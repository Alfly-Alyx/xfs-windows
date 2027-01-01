/* SPDX-License-Identifier: GPL-2.0 */
#ifndef __REPLAY_H__
#define __REPLAY_H__

/* Finished operations, by type */
struct replay_count {
	unsigned int	free;		/* freeing of blocks (EFI) */
	unsigned int	rmap;		/* reverse mapping (RUI) */
	unsigned int	refcount;	/* reference counts (CUI) */
	unsigned int	bmap;		/* blocks of a file (BUI) */
};

/* intents.c: deferred operations found in the journal without their end */
int replay_process_intents(struct xfs_mount *mp, struct list_head *intents,
		struct replay_count *count);

/* inactive.c: files deleted but still open at the time of the shutdown */
int replay_process_unlinked(struct xfs_mount *mp, unsigned int *count);

/* Remove from this file the blocks starting at first. */
int replay_itruncate(struct xfs_trans **tpp, struct xfs_inode *ip,
		int whichfork, xfs_fileoff_t first);
/* Free an inode without a name, first in its list in the AGI. */
int replay_inactive(struct xfs_perag *pag, struct xfs_inode *ip, int bucket);

/* engine.c */
/*
 * Called when the metadata is consistent, together with what a next replay could finish: the
 * journal of the driver ends a batch there. NULL: nothing to do. force: at this point, a
 * batch must end even if it is small.
 */
extern int (*replay_step)(struct xfs_mount *mp, bool force);
static inline int replay_do_step(struct xfs_mount *mp, bool force)
{
	return replay_step ? replay_step(mp, force) : 0;
}
const char *replay_unsupported(const struct xfs_sb *sb);
void replay_init_log(struct xlog *log, struct xfs_mount *mp);
int replay_finish(struct xfs_mount *mp, struct list_head *intents,
		struct replay_count *nr, unsigned int *nr_unlinked,
		const char **what);

/* Only the inode, already empty. Negative bucket: it is in no list. */
int replay_ifree(struct xfs_perag *pag, struct xfs_inode *ip, int bucket);

#endif /* __REPLAY_H__ */
