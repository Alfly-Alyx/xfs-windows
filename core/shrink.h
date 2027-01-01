/* SPDX-License-Identifier: GPL-2.0 */
/* Internal to the core: a shrink in progress (shrink.c). */
#ifndef XFSWIN_CORE_SHRINK_H
#define XFSWIN_CORE_SHRINK_H

struct place;
struct copy;

enum shrink_phase {
	SHRINK_FILES,		/* their inodes, then their blocks */
	SHRINK_TREES,		/* those of the groups themselves */
	SHRINK_LOG,		/* the journal gets a new place */
	SHRINK_READY,
};

struct xc_shrink {
	struct xc_vol		*vol;
	void			(*changed)(void *, uint64_t, uint64_t);
	void			*ctx;
	xfs_agnumber_t		count;		/* groups that stay */
	xfs_agblock_t		cut;		/* and blocks of the last one */
	xfs_extlen_t		keep;		/* free blocks that it needs */
	uint64_t		maxicount;
	enum shrink_phase	phase;
	unsigned int		tries;
	xfs_ino_t		fixed[33];	/* files that can't move */
	unsigned int		nr_fixed;
	/* going through the volume; as many times as something moved */
	unsigned int		passes;
	bool			moved;
	xfs_ino_t		next;
	xfs_ino_t		*todo;		/* those that just moved */
	unsigned int		nr_todo, max_todo;
	xfs_ino_t		file, dir;	/* the current ones */
	uint64_t		pos;
	struct place		*found;
	struct place		*places[1024];
	unsigned int		nr_places;
	struct place		**names;	/* of the next inode to move */
	unsigned int		nr_names;
	struct copy		*copies[1024];
	/* the new journal */
	unsigned int		formatted, last;	/* sectors of 512 bytes */
	unsigned int		cycle;
};

/* trans.c: free blocks that nothing may take, kept for the writes in the cache of Windows */
int64_t xfs_trans_promised(struct xfs_mount *mp);

#endif
