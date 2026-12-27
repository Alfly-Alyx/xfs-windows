/* SPDX-License-Identifier: GPL-2.0 */
#ifndef OPENXFS_CORE_JOURNAL_H
#define OPENXFS_CORE_JOURNAL_H

/*
 * Ecriture du journal XFS (inclure xfs_log_recover.h avant).
 *
 * libxfs modifie ses tampons en memoire. journal_commit() ecrit tous ceux du lot
 * en cours dans le journal, en un seul point de controle, vide le cache du
 * disque, puis seulement les ecrit a leur place. Apres une coupure, le rejeu de
 * Linux ou de core/ retrouve donc le volume tel qu'apres un lot entier. Les
 * operations differees de libxfs etant finies avant la fin du lot, le journal
 * n'a pas besoin de leurs intentions (EFI, RUI...).
 */
#include "xfs_core.h"

struct logged;

struct journal {
	struct xlog	log;		/* l_curr_cycle, l_curr_block : la tete */
	struct xfs_mount *mp;
	int		fd;
	bool		on;
	int		error;		/* premiere erreur : plus rien n'est ecrit */
	uint32_t	tid;
	xfs_lsn_t	tail;		/* 0 : tout est a sa place */
	xfs_lsn_t	old_tail;	/* voir journal_start() */
	struct logged	**table;	/* tampons presents dans le journal actif */
	bool		freed;		/* le lot en cours rend des blocs */
	bool		fresh;		/* il en donne, deja remplis par l'appelant */
	/* rendus depuis le dernier xc_freed(), au mieux ; pour TRIM */
	struct xc_range	ranges[XC_MAX_FREED];
	unsigned int	nr_ranges;
	uint32_t	nr_dirty;	/* a journaliser dans ce lot */
	uint64_t	dirty_bytes;
	struct xfs_buf_log_item	item;	/* donne le LSN aux tampons */
};

/*
 * log : place par xlog_replay_locate(). old_tail nul : tout le reste est deja sur
 * le disque. Sinon, debut de l'ancien journal : le premier lot contiendra tout ce
 * que son rejeu modifie, et le remplacera d'un coup. S'il n'y a pas la place,
 * journal_commit() rend -ENOSPC sans rien avoir ecrit.
 */
int journal_start(struct journal *j, const struct xlog *log, int fd,
		xfs_lsn_t old_tail);
/* La structure xfs_mount vient d'etre refaite. */
void journal_remounted(struct journal *j);
int journal_commit(struct journal *j);
/* Fin propre : le prochain montage n'aura rien a rejouer. */
int journal_stop(struct journal *j);
void journal_free(struct journal *j);

/* Fourni par xfs_core.c : journal du volume, ou NULL. */
struct journal *journal_of(struct xfs_mount *mp);

#endif
