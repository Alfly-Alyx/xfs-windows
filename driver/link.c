// SPDX-License-Identifier: GPL-2.0
/* Symbolic links, presented like those of NTFS. */
#include "fsd.h"

/*
 * What an XFS link can't express (junction, drive letter, link to a missing directory) is
 * kept next to it, for Windows, in an extended attribute: this structure, then the name and
 * the display name, in UTF-8, each one ended by a zero.
 */
#define LINK_XATTR	"xfsfsd.reparse"
#define EXTRA_MAX	2048

struct extra {
	UCHAR	version;		/* 1; 2: usual_print() is the display name; 3: no name, XFS has it */
	UCHAR	is_dir;
	USHORT	flags;			/* SYMLINK_FLAG_RELATIVE */
	ULONG	tag;
	char	names[];
};

static struct extra *
read_extra(struct xc_inode *ip)
{
	unsigned int	len = EXTRA_MAX;
	struct extra	*x = calloc(1, EXTRA_MAX + 2);	/* two zeros at the end */

	if (!x)
		return NULL;
	if (xc_getxattr(ip, LINK_XATTR, x, &len) || len <= sizeof(*x) ||
	    len > EXTRA_MAX || !x->version || x->version > 3) {
		free(x);
		return NULL;
	}
	RtlZeroMemory((PUCHAR)x + len, EXTRA_MAX + 2 - len);
	return x;
}

/* Name, then display name, starting at out. Returns the total size. */
static ULONG
set_names(REPARSE_DATA_BUFFER *r, WCHAR *out, ULONG first, ULONG second)
{
	/* both structures start with the same four fields */
	r->SymbolicLinkReparseBuffer.SubstituteNameOffset = 0;
	r->SymbolicLinkReparseBuffer.SubstituteNameLength = (USHORT)first;
	r->SymbolicLinkReparseBuffer.PrintNameLength = (USHORT)second;
	if (r->ReparseTag == IO_REPARSE_TAG_MOUNT_POINT) {
		/* here, each name ends with a zero */
		r->SymbolicLinkReparseBuffer.PrintNameOffset = (USHORT)(first + 2);
		first += 2;
		second += 2;
	} else {
		r->SymbolicLinkReparseBuffer.PrintNameOffset = (USHORT)first;
	}
	first += (ULONG)((PUCHAR)out - (PUCHAR)r) + second;
	r->ReparseDataLength = (USHORT)(first - REPARSE_DATA_BUFFER_HEADER_SIZE);
	return first;
}

/* The usual display name: the same one, without "\??\". */
static const char *
usual_print(const char *name)
{
	return strncmp(name, "\\??\\", 4) ? name : name + 4;
}

#define NAME_ROOM	(2 * XC_LINK_MAX + 16)	/* two of them fit in REPARSE_MAX */

static ULONG
fill_extra(const struct extra *x, REPARSE_DATA_BUFFER *r)
{
	BOOLEAN		junction = x->tag == IO_REPARSE_TAG_MOUNT_POINT;
	WCHAR		*out = junction ? r->MountPointReparseBuffer.PathBuffer :
					r->SymbolicLinkReparseBuffer.PathBuffer;
	ULONG		first = 0, second = 0, len = (ULONG)strlen(x->names);
	const char	*print = x->version == 2 ? usual_print(x->names) : x->names + len + 1;

	r->ReparseTag = x->tag;
	if (!junction)
		r->SymbolicLinkReparseBuffer.Flags = x->flags;
	RtlUTF8ToUnicodeN(out, NAME_ROOM, &first, x->names, len);
	RtlUTF8ToUnicodeN((PWCH)((PUCHAR)out + first + (junction ? 2 : 0)), NAME_ROOM,
			  &second, print, (ULONG)strlen(print));
	return set_names(r, out, first, second);
}

/*
 * r: REPARSE_MAX zeroed bytes. An absolute target of Linux starts at the root of the volume:
 * for Windows this is still a relative link.
 */
static ULONG
fill_reparse(const char *link, REPARSE_DATA_BUFFER *r)
{
	WCHAR		*out = r->SymbolicLinkReparseBuffer.PathBuffer;
	const char	*end;
	ULONG		n = 0, size;

	if (*link == '/')
		out[n++] = L'\\';
	while (*link) {
		while (*link == '/')
			link++;
		for (end = link; *end && *end != '/'; end++)
			;
		if (end == link)
			break;
		if (n && out[n - 1] != L'\\')
			out[n++] = L'\\';
		n += name_to_utf16(link, (ULONG)(end - link), out + n);
		link = end;
	}
	size = n * sizeof(WCHAR);
	RtlCopyMemory(out + n, out, size);		/* display name */
	r->ReparseTag = IO_REPARSE_TAG_SYMLINK;
	r->SymbolicLinkReparseBuffer.Flags = 1;		/* SYMLINK_FLAG_RELATIVE */
	return set_names(r, out, size, size);
}

int
read_reparse(struct xc_inode *ip, REPARSE_DATA_BUFFER *r, ULONG *size)
{
	struct extra	*x = read_extra(ip);
	char		*link;
	int		error;

	if (!x && krt_refused())
		return -ENOMEM;
	if (x && x->version != 3) {
		*size = fill_extra(x, r);
		free(x);
		return 0;
	}
	free(x);
	link = calloc(1, XC_LINK_MAX + 1);
	if (!link)
		return -ENOMEM;
	error = xc_readlink(ip, link);
	if (!error)
		*size = fill_reparse(link, r);
	free(link);
	return error;
}

/*
 * Windows tells links to a directory apart. Follow the link ip of the directory parent, in
 * core_run; on failure, it is not a directory.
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

	b = calloc(1, sizeof(*b));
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
			/* replace the name of the link by its target */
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
		if (p == b->path)	/* empty name: impossible here */
			goto out;
	}
out:
	if (dir)
		xc_iput(dir);
	free(b);
	return is_dir;
}

ULONG
attributes_of(struct vcb *vcb, struct xc_inode *ip, const struct xc_stat *st,
	      uint64_t parent, ULONG *tag)
{
	struct extra	*x;
	ULONG		a = st->mode & 0222 && !st->fixed ? 0 : FILE_ATTRIBUTE_READONLY;

	*tag = 0;
	switch (st->mode & XC_IFMT) {
	case XC_IFDIR:
		/* on a directory, "read-only" has another meaning for Windows */
		return FILE_ATTRIBUTE_DIRECTORY | dos_attributes(ip);
	case XC_IFREG:
		a |= dos_attributes(ip);
		break;
	case XC_IFLNK:
		a = FILE_ATTRIBUTE_REPARSE_POINT;
		*tag = IO_REPARSE_TAG_SYMLINK;
		x = read_extra(ip);
		if (x)
			*tag = x->tag;
		if (x ? x->is_dir : leads_to_dir(vcb, ip, parent))
			a |= FILE_ATTRIBUTE_DIRECTORY;
		free(x);
		break;
	default:		/* pipe, socket, device */
		a |= FILE_ATTRIBUTE_SYSTEM;
	}
	return a ? a : FILE_ATTRIBUTE_NORMAL;
}

/* --- Create a link: Windows first creates an empty file or directory --- */

struct swap_job {
	struct vcb	*vcb;
	struct fcb	*fcb;
	struct name	*name;
	struct make	make;
	struct extra	*extra;		/* to be kept if XFS is not enough; or NULL */
	ULONG		extra_len;
	REPARSE_DATA_BUFFER *check;	/* REPARSE_MAX zeroed bytes */
	int		error;
};

/* Put another inode under the same name, and in the same FCB. */
static void
do_swap(void *arg)
{
	struct swap_job		*job = arg;
	struct fcb		*fcb = job->fcb, *dir_fcb;
	struct vcb		*vcb = job->vcb;
	struct xc_inode		*dir;
	struct xc_stat		st;
	ULONG			size, need;
	REPARSE_DATA_BUFFER	*r = job->check;
	struct extra		*x = job->extra;

	job->error = get_inode(vcb, job->name->parent, &dir, &dir_fcb);
	if (job->error)
		return;
	vcb->dirty = TRUE;
	/* on a full disk, keep what is there; a directory that is not empty also stays */
	job->error = xc_has_room(dir, job->name->len);
	if (!job->error)
		job->error = xc_remove(dir, job->name->utf8, job->name->len);
	if (!job->error)
		index_remove(vcb, job->name->parent, job->name->utf8, job->name->len);
	put_inode(dir, dir_fcb);
	if (job->error)
		return;
	xc_iput(fcb->ip);
	fcb->ip = NULL;
	job->error = make_inode(&job->make);
	if (job->error)
		return;
	fcb->ip = job->make.ip;
	xc_getattr(fcb->ip, &st);

	if (x) {
		/* does the XFS link, read back, already say everything? */
		size = fill_reparse(job->make.target, r);
		need = x->tag != IO_REPARSE_TAG_SYMLINK || !x->flags ||
		       x->is_dir != leads_to_dir(vcb, fcb->ip, job->name->parent);
		if (!need && x->version != 3) {
			REPARSE_DATA_BUFFER	*full = (PVOID)((PUCHAR)r + REPARSE_MAX);

			need = fill_extra(x, full) != size ||
			       RtlCompareMemory(full, r, size) != size;
		}
		if (need)
			job->error = xc_setxattr(fcb->ip, LINK_XATTR, x, job->extra_len);
	}
	unlist_fcb(fcb);		/* another inode number */
	fcb->st = st;
	list_fcb(fcb);
	fcb->new_times = FALSE;
	fcb->kind = job->make.target ? FCB_LINK : job->make.is_dir ? FCB_DIR : FCB_FILE;
	refresh_stat(fcb);
	fcb->attributes = attributes_of(vcb, fcb->ip, &fcb->st, job->name->parent,
					&fcb->tag);
}

static NTSTATUS
swap_inode(struct swap_job *job, PFILE_OBJECT file)
{
	struct vcb	*vcb = job->vcb;
	struct fcb	*fcb = FCB(file);
	NTSTATUS	status;

	job->fcb = fcb;
	job->name = CCB(file)->name;
	job->make.vcb = vcb;
	ExAcquireResourceExclusiveLite(&vcb->lock, TRUE);
	if (vcb->flags & (VCB_DISMOUNTED | VCB_LOCKED)) {
		status = STATUS_VOLUME_DISMOUNTED;
	} else if (!fcb->ip || fcb->deleted || job->name->deleting) {
		status = STATUS_FILE_DELETED;
	} else if (!job->name->len || (fcb->kind != FCB_DIR && fcb->st.nlink != 1)) {
		status = STATUS_ACCESS_DENIED;
	} else if (job->make.target && fcb->kind == FCB_FILE &&
		   fcb->header.FileSize.QuadPart) {
		status = STATUS_IO_REPARSE_DATA_INVALID;
	} else {
		if (job->extra)
			job->extra->is_dir = !!(fcb->attributes & FILE_ATTRIBUTE_DIRECTORY);
		job->make.is_dir = !!(fcb->attributes & FILE_ATTRIBUTE_DIRECTORY);
		job->make.dir = job->name->parent;
		job->make.name = job->name->utf8;
		job->make.len = job->name->len;
		status = core_run(do_swap, job);
		if (NT_SUCCESS(status))
			status = core_status(job->error);
		fcb->header.IsFastIoPossible = fcb->kind == FCB_FILE ?
				FastIoIsPossible : FastIoIsNotPossible;
		if (!fcb->ip) {			/* the old one no longer exists */
			fcb->deleted = TRUE;
			unlist_fcb(fcb);
		}
		if (NT_SUCCESS(status))
			report(vcb, &job->name->path, FILE_NOTIFY_CHANGE_ATTRIBUTES,
			       FILE_ACTION_MODIFIED);
	}
	ExReleaseResourceLite(&vcb->lock);
	return status;
}

/*
 * Target for Linux. A Windows path on this volume becomes a path from its root; on another
 * one, "D:/directory", which leads nowhere on Linux.
 */
static NTSTATUS
to_unix(const WCHAR *path, ULONG chars, BOOLEAN relative, const UNICODE_STRING *own,
	char *out)
{
	ULONG	i = 0, end, n = 0, mine = own->Length / sizeof(WCHAR);
	char	utf8[NAME_CHARS * 3];
	LONG	len;

	if (!relative) {
		if (chars < 4 || path[0] != L'\\' || path[1] != L'?' || path[2] != L'?' ||
		    path[3] != L'\\')
			return STATUS_IO_REPARSE_DATA_INVALID;
		path += 4;
		chars -= 4;
		if (mine && mine <= chars && same_name(path, own->Buffer, mine) &&
		    (mine == chars || path[mine] == L'\\')) {
			i = mine;
			out[n++] = '/';
		}
	} else if (chars && path[0] == L'\\') {
		out[n++] = '/';
	}
	while (i < chars) {
		if (path[i] == L'\\') {
			i++;
			continue;
		}
		for (end = i; end < chars && path[end] != L'\\'; end++)
			;
		if (end - i > NAME_CHARS)
			return STATUS_NAME_TOO_LONG;
		len = name_to_utf8(path + i, end - i, utf8);
		if (len <= 0)
			return STATUS_IO_REPARSE_DATA_INVALID;
		if (n + 1 + len >= XC_LINK_MAX)
			return STATUS_NAME_TOO_LONG;
		if (n && out[n - 1] != '/')
			out[n++] = '/';
		RtlCopyMemory(out + n, utf8, len);
		n += len;
		i = end;
	}
	if (!n)
		return STATUS_IO_REPARSE_DATA_INVALID;
	out[n] = '\0';
	return STATUS_SUCCESS;
}

NTSTATUS
set_reparse(struct vcb *vcb, PFILE_OBJECT file, const REPARSE_DATA_BUFFER *r, ULONG len)
{
	struct { char target[XC_LINK_MAX + 8]; char extra[EXTRA_MAX + 8]; } *mem;
	struct swap_job	job = { .vcb = vcb };
	UNICODE_STRING	own = { 0 };
	const UCHAR	*paths;
	ULONG		head, room, used = 0, n;
	USHORT		first, first_len, second, second_len;
	BOOLEAN		junction = r->ReparseTag == IO_REPARSE_TAG_MOUNT_POINT;
	NTSTATUS	status;

	if (!CCB(file) || !CCB(file)->name)
		return STATUS_INVALID_PARAMETER;
	if (!junction && r->ReparseTag != IO_REPARSE_TAG_SYMLINK)
		return STATUS_NOT_SUPPORTED;	/* no equivalent in XFS */
	head = junction ? FIELD_OFFSET(REPARSE_DATA_BUFFER, MountPointReparseBuffer.PathBuffer) :
			FIELD_OFFSET(REPARSE_DATA_BUFFER, SymbolicLinkReparseBuffer.PathBuffer);
	if (len < head)
		return STATUS_IO_REPARSE_DATA_INVALID;
	/* same fields in both structures */
	first = r->SymbolicLinkReparseBuffer.SubstituteNameOffset;
	first_len = r->SymbolicLinkReparseBuffer.SubstituteNameLength;
	second = r->SymbolicLinkReparseBuffer.PrintNameOffset;
	second_len = r->SymbolicLinkReparseBuffer.PrintNameLength;
	if (((first | first_len | second | second_len) & 1) || !first_len ||
	    (ULONG)first + first_len > len - head || (ULONG)second + second_len > len - head)
		return STATUS_IO_REPARSE_DATA_INVALID;
	if (junction && FCB(file)->kind != FCB_DIR)
		return STATUS_NOT_A_DIRECTORY;
	paths = (const UCHAR *)r + head;

	mem = fsd_alloc(sizeof(*mem));
	job.check = fsd_alloc(2 * REPARSE_MAX);
	job.extra = mem ? (struct extra *)mem->extra : NULL;
	status = mem && job.check ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
	if (NT_SUCCESS(status)) {
		job.extra->version = 1;
		job.extra->tag = r->ReparseTag;
		job.extra->flags = junction ? 0 :
				(USHORT)(r->SymbolicLinkReparseBuffer.Flags & 1);
		/* the letter of this volume; without locks: asks the mount manager */
		if (!job.extra->flags) {
			status = IoVolumeDeviceToDosName(vcb->vpb->RealDevice, &own);
			if (!NT_SUCCESS(status))
				RtlZeroMemory(&own, sizeof(own));
		}
	}
	/* otherwise the link would seem to lead to another volume */
	if (status != STATUS_INSUFFICIENT_RESOURCES)
		status = to_unix((const WCHAR *)(paths + first), first_len / sizeof(WCHAR),
				 !!job.extra->flags, &own, mem->target);
	if (NT_SUCCESS(status)) {
		room = EXTRA_MAX - FIELD_OFFSET(struct extra, names) - 2;
		status = RtlUnicodeToUTF8N(job.extra->names, room, &used,
					   (PCWCH)(paths + first), first_len);
		if (status == STATUS_SUCCESS) {
			n = used + 1;
			status = RtlUnicodeToUTF8N(job.extra->names + n, room - used, &used,
						   (PCWCH)(paths + second), second_len);
			job.extra_len = FIELD_OFFSET(struct extra, names) + n + used + 1;
		}
		if (status == STATUS_SUCCESS) {
			if (!strcmp(job.extra->names + n, usual_print(job.extra->names))) {
				job.extra->version = 2;
				job.extra_len = FIELD_OFFSET(struct extra, names) + n;
			}
			/*
			 * The attribute must fit in a block with others. Small blocks: XFS alone keeps
			 * the text of a relative link.
			 */
			if (job.extra_len > vcb->info.block_size / 2) {
				if (job.extra->version == 2 && job.extra->flags) {
					job.extra->version = 3;
					job.extra->names[0] = '\0';
					job.extra_len = FIELD_OFFSET(struct extra, names) + 1;
				} else {
					status = STATUS_NAME_TOO_LONG;
				}
			}
		} else {
			status = STATUS_NAME_TOO_LONG;
		}
	}
	if (NT_SUCCESS(status)) {
		job.make.target = mem->target;
		status = swap_inode(&job, file);
	}
	if (own.Buffer)
		ExFreePool(own.Buffer);
	fsd_free(job.check);
	fsd_free(mem);
	return status;
}

NTSTATUS
delete_reparse(struct vcb *vcb, PFILE_OBJECT file, ULONG tag)
{
	struct swap_job	job = { .vcb = vcb };
	struct fcb	*fcb = FCB(file);

	if (fcb->kind != FCB_LINK || !CCB(file) || !CCB(file)->name)
		return STATUS_NOT_A_REPARSE_POINT;
	if (tag != fcb->tag)
		return STATUS_IO_REPARSE_TAG_MISMATCH;
	return swap_inode(&job, file);
}
