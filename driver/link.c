// SPDX-License-Identifier: GPL-2.0
/* Liens symboliques, presentes comme ceux de NTFS. */
#include "fsd.h"

struct link_job {
	struct xc_inode	*ip;
	char		*link;
	int		error;
};

static void
do_readlink(void *arg)
{
	struct link_job	*job = arg;

	job->error = xc_readlink(job->ip, job->link);
}

NTSTATUS
read_link(struct xc_inode *ip, char *link)
{
	struct link_job	job = { ip, link, 0 };
	NTSTATUS	status = core_run(do_readlink, &job);

	return NT_SUCCESS(status) ? core_status(job.error) : status;
}

/*
 * r : REPARSE_MAX octets a zero. Une cible absolue de Linux part de la racine
 * du volume : pour Windows c'est encore un lien relatif.
 */
ULONG
fill_reparse(const char *link, REPARSE_DATA_BUFFER *r)
{
	WCHAR		*out = r->SymbolicLinkReparseBuffer.PathBuffer;
	WCHAR		name[NAME_CHARS];
	const char	*end;
	ULONG		n = 0, chars, size;

	if (*link == '/')
		out[n++] = L'\\';
	while (*link) {
		while (*link == '/')
			link++;
		for (end = link; *end && *end != '/'; end++)
			;
		if (end == link)
			break;
		if (end - link > XC_NAME_MAX) {		/* introuvable de toute facon */
			end = link + XC_NAME_MAX;
			while (*end && *end != '/')
				end++;
			chars = name_to_utf16(link, XC_NAME_MAX, name);
		} else {
			chars = name_to_utf16(link, (ULONG)(end - link), name);
		}
		if (n && out[n - 1] != L'\\')
			out[n++] = L'\\';
		RtlCopyMemory(out + n, name, chars * sizeof(WCHAR));
		n += chars;
		link = end;
	}
	size = n * sizeof(WCHAR);
	RtlCopyMemory(out + n, out, size);		/* nom affiche */
	r->ReparseTag = IO_REPARSE_TAG_SYMLINK;
	r->SymbolicLinkReparseBuffer.SubstituteNameOffset = 0;
	r->SymbolicLinkReparseBuffer.SubstituteNameLength = (USHORT)size;
	r->SymbolicLinkReparseBuffer.PrintNameOffset = (USHORT)size;
	r->SymbolicLinkReparseBuffer.PrintNameLength = (USHORT)size;
	r->SymbolicLinkReparseBuffer.Flags = 1;		/* SYMLINK_FLAG_RELATIVE */
	size = FIELD_OFFSET(REPARSE_DATA_BUFFER,
			    SymbolicLinkReparseBuffer.PathBuffer) + 2 * size;
	r->ReparseDataLength = (USHORT)(size - REPARSE_DATA_BUFFER_HEADER_SIZE);
	return size;
}

/*
 * Windows distingue les liens vers un dossier. Suivre le lien ip du dossier
 * parent, dans core_run ; en cas d'echec, ce n'est pas un dossier.
 */
static BOOLEAN
leads_to_dir(struct vcb *vcb, struct xc_inode *ip, uint64_t parent)
{
	struct { char path[2 * XC_LINK_MAX + 8]; char link[XC_LINK_MAX + 1]; } *b;
	struct xc_inode	*dir = NULL, *next;
	struct xc_stat	st;
	uint64_t	ino = parent;
	BOOLEAN		is_dir = FALSE;
	char		*p, *end;
	int		links = 0;
	SIZE_T		rest;

	b = fsd_alloc(sizeof(*b));
	if (!b || xc_readlink(ip, b->path))
		goto out;
	p = b->path;
	for (;;) {
		if (p == b->path && *p == '/')
			ino = vcb->info.root_ino;
		while (*p == '/')
			p++;
		if (!dir && xc_iget(vcb->vol, ino, &dir)) {
			dir = NULL;
			goto out;
		}
		xc_getattr(dir, &st);
		if ((st.mode & XC_IFMT) != XC_IFDIR)
			goto out;
		if (!*p) {
			is_dir = TRUE;
			goto out;
		}
		for (end = p; *end && *end != '/'; end++)
			;
		if (xc_lookup(dir, p, (unsigned int)(end - p), &ino) ||
		    xc_iget(vcb->vol, ino, &next))
			goto out;
		xc_getattr(next, &st);
		if ((st.mode & XC_IFMT) == XC_IFLNK) {
			/* remplacer le nom du lien par sa cible */
			rest = strlen(end) + 1;
			if (++links > 40 || xc_readlink(next, b->link) ||
			    strlen(b->link) + rest > sizeof(b->path)) {
				xc_iput(next);
				goto out;
			}
			xc_iput(next);
			RtlMoveMemory(b->path + strlen(b->link), end, rest);
			RtlCopyMemory(b->path, b->link, strlen(b->link));
			xc_getattr(dir, &st);
			ino = st.ino;
			p = b->path;
			if (*p == '/') {
				xc_iput(dir);
				dir = NULL;
			}
			continue;
		}
		xc_iput(dir);
		dir = next;
		p = end;
		if (p == b->path)	/* nom vide : impossible ici */
			goto out;
	}
out:
	if (dir)
		xc_iput(dir);
	fsd_free(b);
	return is_dir;
}

ULONG
attributes_of(struct vcb *vcb, struct xc_inode *ip, const struct xc_stat *st,
	      uint64_t parent)
{
	ULONG	a = st->mode & 0222 ? 0 : FILE_ATTRIBUTE_READONLY;

	switch (st->mode & XC_IFMT) {
	case XC_IFDIR:
		/* sur un dossier, « lecture seule » a un autre sens pour Windows */
		return FILE_ATTRIBUTE_DIRECTORY;
	case XC_IFREG:
		break;
	case XC_IFLNK:
		a = FILE_ATTRIBUTE_REPARSE_POINT;
		if (leads_to_dir(vcb, ip, parent))
			a |= FILE_ATTRIBUTE_DIRECTORY;
		break;
	default:		/* tube, socket, peripherique */
		a |= FILE_ATTRIBUTE_SYSTEM;
	}
	return a ? a : FILE_ATTRIBUTE_NORMAL;
}
