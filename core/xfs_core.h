/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Lecture d'un volume XFS avec libxfs. Le meme code sert dans le driver et,
 * pour les essais, dans un programme ordinaire (tests/core_dump.c).
 *
 * L'appelant garantit qu'une seule fonction s'execute a la fois, sauf
 * mention contraire. Les erreurs sont negatives ; xc_error() les classe.
 */
#ifndef OPENXFS_CORE_H
#define OPENXFS_CORE_H

#include <stdint.h>

#define XC_NAME_MAX	255	/* octets, sans zero final */
#define XC_LINK_MAX	1024
#define XC_HOLE		(-1LL)

enum xc_error {
	XC_OK,
	XC_NOT_XFS,		/* un autre systeme de fichiers, ou aucun */
	XC_DIRTY,		/* journal que le coeur ne sait pas rejouer */
	XC_UNSUPPORTED,
	XC_CORRUPT,
	XC_IO,
	XC_NO_MEMORY,
	XC_NOT_FOUND,
	XC_INVALID,
	XC_NO_SPACE,
	XC_EXISTS,
	XC_NOT_EMPTY,
	XC_READ_ONLY,
	XC_TOO_BIG,
};
enum xc_error xc_error(int error);

struct xc_vol;
struct xc_inode;

struct xc_info {
	uint8_t		uuid[16];
	char		label[13];
	uint32_t	block_size;
	uint32_t	sector_size;
	uint64_t	total_blocks;
	uint64_t	free_blocks;
	uint64_t	root_ino;
};

struct xc_time {
	int64_t		sec;		/* depuis 1970, UTC */
	uint32_t	nsec;
};

struct xc_stat {
	uint64_t	ino;
	uint32_t	mode;		/* valeurs de Linux */
	uint32_t	nlink;
	uint32_t	uid, gid;
	uint64_t	size;
	uint64_t	allocated;	/* octets occupes, attributs compris */
	struct xc_time	atime, mtime, ctime;
	struct xc_time	crtime;		/* nul en v4 */
	int		shared;		/* blocs peut-etre communs a un autre fichier */
};

#define XC_IFMT		0170000
#define XC_IFREG	0100000
#define XC_IFDIR	0040000
#define XC_IFLNK	0120000

/* Une seule fois par chargement : libxfs garde des listes statiques. */
int xc_init(void);
void xc_exit(void);

/* Volume a lire. read() renvoie 0 si les len octets ont ete lus. */
struct xc_disk {
	int		(*read)(void *ctx, void *buf, uint32_t len, uint64_t off);
	void		*ctx;
	uint64_t	size;		/* octets */
	/* Volume modifiable ; NULL : lecture seule. 0 : reussi. */
	int		(*write)(void *ctx, const void *buf, uint32_t len, uint64_t off);
	int		(*flush)(void *ctx);	/* vider le cache du disque */
};

/*
 * Rien n'est ecrit sur le disque : si le journal est a rejouer, il l'est en
 * memoire, et *replayed est mis a 1.
 */
int xc_mount(const struct xc_disk *disk, struct xc_vol **volp, int *replayed);
/* Erreur : le volume est abandonne, le prochain montage rejouera le journal. */
int xc_umount(struct xc_vol *vol);
void xc_get_info(struct xc_vol *vol, struct xc_info *info);

int xc_iget(struct xc_vol *vol, uint64_t ino, struct xc_inode **ipp);
void xc_iput(struct xc_inode *ip);
void xc_getattr(struct xc_inode *ip, struct xc_stat *st);

/*
 * Position sur le volume de l'octet `off` du fichier, ou XC_HOLE si cette
 * partie se lit comme des zeros. *len : longueur contigue, de 1 a len.
 */
int xc_map(struct xc_inode *ip, uint64_t off, uint64_t *len, int64_t *disk);

int xc_lookup(struct xc_inode *dir, const char *name, unsigned int len,
		uint64_t *ino);

/*
 * Appelle emit() pour chaque entree a partir de *pos, "." et ".." compris.
 * Si emit() renvoie 0, l'entree n'est pas consommee et xc_readdir() rend la
 * main. *pos vaut 0 au debut ; *eof est mis a 1 apres la derniere entree.
 */
typedef int (*xc_emit_t)(void *ctx, const char *name, unsigned int len,
		uint64_t ino, uint64_t pos);
int xc_readdir(struct xc_inode *dir, uint64_t *pos, int *eof, xc_emit_t emit,
		void *ctx);

/* buf : XC_LINK_MAX + 1 octets, termine par un zero */
int xc_readlink(struct xc_inode *ip, char *buf);

/*
 * Modifications, si struct xc_disk a une fonction write. Elles restent en
 * memoire jusqu'a xc_commit(), ou jusqu'a ce que le lot devienne gros : une
 * coupure laisse alors le volume tel qu'apres un lot entier. Une erreur en
 * cours d'operation abandonne le volume, dont le disque reste coherent.
 */
int xc_writable(struct xc_vol *vol);
int xc_commit(struct xc_vol *vol);

struct xc_owner {
	uint32_t	uid, gid;
};
/* mode : type (fichier, dossier) et droits. *ipp : a rendre par xc_iput(). */
int xc_create(struct xc_inode *dir, const char *name, unsigned int len,
		uint32_t mode, const struct xc_owner *owner,
		struct xc_inode **ipp);
/* Fichier, lien ou dossier vide ; ses blocs sont rendus avec son dernier nom. */
int xc_remove(struct xc_inode *dir, const char *name, unsigned int len);
/* La cible existante est remplacee, si elle est du meme genre. */
int xc_rename(struct xc_inode *from, const char *name, unsigned int len,
		struct xc_inode *to, const char *newname, unsigned int newlen);
/*
 * Donner des blocs a cette partie du fichier, dont l'appelant ecrit aussitot
 * tout le contenu (xc_map() dit ou), avant tout autre appel de modification.
 * La taille grandit si besoin. Des blocs partages avec un autre fichier sont
 * remplaces par des neufs : l'appelant lit d'abord ce qu'il veut en garder.
 * Ni xc_allocate() ni xc_truncate() ne touchent aux dates : voir xc_setattr().
 */
int xc_allocate(struct xc_inode *ip, uint64_t off, uint64_t len);
int xc_truncate(struct xc_inode *ip, uint64_t size);

int xc_symlink(struct xc_inode *dir, const char *name, unsigned int len,
		const char *target, const struct xc_owner *owner,
		struct xc_inode **ipp);
/* Un nom de plus pour un fichier ou un lien. */
int xc_link(struct xc_inode *ip, struct xc_inode *dir, const char *name,
		unsigned int len);

#define XC_SET_MODE	1	/* droits seulement */
#define XC_SET_ATIME	2
#define XC_SET_MTIME	4
#define XC_SET_CTIME	8
#define XC_SET_CRTIME	16
int xc_set_label(struct xc_vol *vol, const char *label);	/* 12 octets au plus */
int xc_setattr(struct xc_inode *ip, const struct xc_stat *st, unsigned int what);

/*
 * xc_iget() rend chaque fois une copie. Apres une modification faite par une
 * autre copie du meme inode, relire celle-ci avant de s'en servir.
 */
int xc_refresh(struct xc_inode *ip);

/* Attributs etendus « user. » ; *len : place, puis taille. buf NULL : retirer. */
int xc_getxattr(struct xc_inode *ip, const char *name, void *buf,
		unsigned int *len);
int xc_setxattr(struct xc_inode *ip, const char *name, const void *buf,
		unsigned int len);

/* --- Espace libre et deplacements --- */

/* Premiere partie libre a partir de *off (octets du volume) ; *len nul : aucune. */
int xc_next_free(struct xc_vol *vol, uint64_t *off, uint64_t *len);

/*
 * Mettre cette partie du fichier, d'un seul tenant, a la position disk du volume.
 * Ces blocs doivent etre libres depuis un lot deja journalise, et l'appelant y a
 * copie le contenu. Trou ou blocs reserves : XC_INVALID ; place prise : XC_EXISTS.
 */
int xc_move(struct xc_inode *ip, uint64_t off, uint64_t len, uint64_t disk);

struct xc_range {
	uint64_t	off, len;
};
#define XC_MAX_FREED	256
/*
 * Parties rendues depuis le dernier appel ; list a XC_MAX_FREED places. Elles ont
 * pu etre reprises, et ne sont libres sur le disque qu'apres xc_commit().
 */
unsigned int xc_freed(struct xc_vol *vol, struct xc_range *list);

#endif
