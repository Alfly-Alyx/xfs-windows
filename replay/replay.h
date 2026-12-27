/* SPDX-License-Identifier: GPL-2.0 */
#ifndef __REPLAY_H__
#define __REPLAY_H__

/* Operations terminees, par type */
struct replay_count {
	unsigned int	free;		/* liberation de blocs (EFI) */
	unsigned int	rmap;		/* correspondance inverse (RUI) */
	unsigned int	refcount;	/* compteurs de references (CUI) */
	unsigned int	bmap;		/* blocs d'un fichier (BUI) */
};

/* intents.c : operations differees trouvees sans leur fin dans le journal */
int replay_process_intents(struct xfs_mount *mp, struct list_head *intents,
		struct replay_count *count);

/* inactive.c : fichiers supprimes mais encore ouverts lors de l'arret */
int replay_process_unlinked(struct xfs_mount *mp, unsigned int *count);

/* engine.c */
const char *replay_unsupported(const struct xfs_sb *sb);
void replay_init_log(struct xlog *log, struct xfs_mount *mp);
int replay_finish(struct xfs_mount *mp, struct list_head *intents,
		struct replay_count *nr, unsigned int *nr_unlinked,
		const char **what);

#endif /* __REPLAY_H__ */
