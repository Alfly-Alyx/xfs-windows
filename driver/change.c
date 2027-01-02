// SPDX-License-Identifier: GPL-2.0
/* Names, attributes and dates: create, delete, rename, link. */
#include "fsd.h"

/* --- In core_run --- */

int
get_inode(struct vcb *vcb, uint64_t ino, struct xc_inode **ip, struct fcb **fcb)
{
	*fcb = find_fcb(vcb, ino);
	if (*fcb && (*fcb)->ip) {
		*ip = (*fcb)->ip;
		return 0;
	}
	*fcb = NULL;
	return xc_iget(vcb->vol, ino, ip);
}

void
put_inode(struct xc_inode *ip, struct fcb *fcb)
{
	if (fcb)
		refresh_stat(fcb);
	else if (ip)
		xc_iput(ip);
}

/* The new inode gets the owner and the rights of its directory. */
int
make_inode(struct make *m)
{
	struct xc_owner	owner;
	struct xc_inode	*dir;
	struct xc_stat	st;
	struct fcb	*fcb;
	uint32_t	mode;
	int		error;

	error = get_inode(m->vcb, m->dir, &dir, &fcb);
	if (error)
		return error;
	xc_getattr(dir, &st);
	owner.uid = st.uid;
	owner.gid = st.gid;
	mode = m->is_dir ? XC_IFDIR | 0700 | (st.mode & 0777) :
			XC_IFREG | 0600 | (st.mode & 0666);
	if (m->target)
		error = xc_symlink(dir, m->name, m->len, m->target, &owner, &m->ip);
	else
		error = xc_create(dir, m->name, m->len, mode, &owner, &m->ip);
	if (!error) {
		xc_getattr(m->ip, &st);
		index_add(m->vcb, m->dir, m->name, m->len, st.ino);
	}
	put_inode(dir, fcb);
	m->vcb->dirty = TRUE;
	update_free(m->vcb);
	return error;
}

/* "Hidden" and "system", stored the way Samba does. */
#define DOS_XATTR	"DOSATTRIB"
#define DOS_KEPT	(FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)

ULONG
dos_attributes(struct xc_inode *ip)
{
	char		text[64];
	unsigned int	len = sizeof(text) - 1, i;
	ULONG		value = 0, digit;

	if (xc_getxattr(ip, DOS_XATTR, text, &len) || len < 3 || len >= sizeof(text) ||
	    text[0] != '0' || text[1] != 'x')
		return 0;
	for (i = 2; i < len && text[i]; i++) {
		if (text[i] >= '0' && text[i] <= '9')
			digit = text[i] - '0';
		else if ((text[i] | 32) >= 'a' && (text[i] | 32) <= 'f')
			digit = (text[i] | 32) - 'a' + 10;
		else
			return 0;
		value = value << 4 | digit;
	}
	return value & DOS_KEPT;
}

int
set_dos_attributes(struct xc_inode *ip, struct xc_stat *st, ULONG attributes)
{
	static const char	hex[] = "0123456789abcdef";
	char			text[4] = "0x";
	uint32_t		mode = st->mode;
	int			error = 0;

	attributes &= DOS_KEPT | FILE_ATTRIBUTE_READONLY;
	if ((st->mode & XC_IFMT) != XC_IFLNK &&
	    dos_attributes(ip) != (attributes & DOS_KEPT)) {
		text[2] = hex[attributes & DOS_KEPT];
		error = xc_setxattr(ip, DOS_XATTR,
				    attributes & DOS_KEPT ? text : NULL, 3);
	}
	if ((st->mode & XC_IFMT) != XC_IFREG || error)
		return error;
	if (attributes & FILE_ATTRIBUTE_READONLY)
		mode &= ~0222;
	else if (!(mode & 0222))
		mode |= 0200;
	if (mode == st->mode)
		return 0;
	st->mode = mode;
	return xc_setattr(ip, st, XC_SET_MODE);
}

/* --- Open names --- */

void
put_name(struct name *name)
{
	if (!name || --name->refs)
		return;
	RemoveEntryList(&name->link);
	fsd_free(name->path.Buffer);
	fsd_free(name);
}

static ULONG
last_name(const UNICODE_STRING *path)		/* position, in bytes */
{
	ULONG	i = path->Length / sizeof(WCHAR);

	while (i && path->Buffer[i - 1] != L'\\')
		i--;
	return i * sizeof(WCHAR);
}

/* Tell the programs that watch a directory. */
void
report(struct vcb *vcb, const UNICODE_STRING *path, ULONG filter, ULONG action)
{
	if (!path->Length || (vcb->flags & VCB_DISMOUNTED))
		return;
	FsRtlNotifyFullReportChange(vcb->notify_sync, &vcb->notify, (PSTRING)path,
				    (USHORT)last_name(path), NULL, NULL, filter, action,
				    NULL);
}

static ULONG
name_filter(const struct fcb *fcb)
{
	return fcb->attributes & FILE_ATTRIBUTE_DIRECTORY ?
			FILE_NOTIFY_CHANGE_DIR_NAME : FILE_NOTIFY_CHANGE_FILE_NAME;
}

/* "directory\name" */
static NTSTATUS
join(const WCHAR *dir, ULONG bytes, const WCHAR *name, ULONG chars, UNICODE_STRING *out)
{
	ULONG	n = bytes / sizeof(WCHAR);

	if (n && dir[n - 1] == L'\\')
		n--;
	if ((n + 1 + chars) * sizeof(WCHAR) > MAXUSHORT - 1)
		return STATUS_NAME_TOO_LONG;
	out->Buffer = fsd_alloc((n + 1 + chars) * sizeof(WCHAR));
	if (!out->Buffer)
		return STATUS_INSUFFICIENT_RESOURCES;
	RtlCopyMemory(out->Buffer, dir, n * sizeof(WCHAR));
	out->Buffer[n] = L'\\';
	RtlCopyMemory(out->Buffer + n + 1, name, chars * sizeof(WCHAR));
	out->Length = out->MaximumLength = (USHORT)((n + 1 + chars) * sizeof(WCHAR));
	return STATUS_SUCCESS;
}

/* A file open below this directory? Its paths would become wrong. */
static BOOLEAN
open_below(struct vcb *vcb, const UNICODE_STRING *path)
{
	PLIST_ENTRY	e, f;
	struct name	*name;
	struct fcb	*fcb;

	for (e = vcb->fcbs.Flink; e != &vcb->fcbs; e = e->Flink) {
		fcb = CONTAINING_RECORD(e, struct fcb, link);
		for (f = fcb->names.Flink; f != &fcb->names; f = f->Flink) {
			name = CONTAINING_RECORD(f, struct name, link);
			if (name->handles && name->path.Length > path->Length &&
			    name->path.Buffer[path->Length / sizeof(WCHAR)] == L'\\' &&
			    RtlCompareMemory(name->path.Buffer, path->Buffer,
					     path->Length) == path->Length)
				return TRUE;
		}
	}
	return FALSE;
}

/* --- Delete --- */

struct remove_job {
	struct vcb	*vcb;
	struct fcb	*fcb;		/* NULL: not open */
	uint64_t	dir;
	const char	*name;
	ULONG		len;
	BOOLEAN		gone;		/* it was the last name */
	int		error;
};

static void
do_remove(void *arg)
{
	struct remove_job	*job = arg;
	struct xc_inode		*dir;
	struct fcb		*dir_fcb;

	job->error = get_inode(job->vcb, job->dir, &dir, &dir_fcb);
	if (job->error)
		return;
	job->error = xc_remove(dir, job->name, job->len);
	if (!job->error)
		index_remove(job->vcb, job->dir, job->name, job->len);
	put_inode(dir, dir_fcb);
	job->vcb->dirty = TRUE;
	if (!job->error && job->fcb) {
		job->gone = job->fcb->st.nlink <= 1 || job->fcb->kind == FCB_DIR;
		if (job->gone) {
			xc_iput(job->fcb->ip);
			job->fcb->ip = NULL;
		} else {
			job->error = xc_refresh(job->fcb->ip);
			refresh_stat(job->fcb);
		}
	}
	update_free(job->vcb);
}

/* The inode is about to disappear: the cache must not write any of it. */
static void
empty_file(struct fcb *fcb)
{
	ExAcquireResourceExclusiveLite(&fcb->resource, TRUE);
	ExAcquireResourceExclusiveLite(&fcb->paging, TRUE);
	ExAcquireResourceExclusiveLite(&fcb->map_lock, TRUE);
	set_sizes(fcb, 0);
	map_cut(fcb, 0);
	fcb->new_times = FALSE;
	ExReleaseResourceLite(&fcb->map_lock);
	ExReleaseResourceLite(&fcb->paging);
	ExReleaseResourceLite(&fcb->resource);
}

/* The last handle opened by this name is being closed. */
NTSTATUS
delete_name(struct fcb *fcb, struct name *name, PFILE_OBJECT file)
{
	struct vcb		*vcb = fcb->vcb;
	struct remove_job	job = { vcb, fcb, name->parent, name->utf8, name->len };
	LARGE_INTEGER		zero = { .QuadPart = 0 };
	LARGE_INTEGER		pause = { .QuadPart = -1000000 };	/* 100 ms */
	BOOLEAN			last = fcb->st.nlink <= 1;
	NTSTATUS		status = STATUS_SUCCESS;
	ULONG			i;

	if (!fcb->ip || !vcb->writable)
		return STATUS_VOLUME_DISMOUNTED;
	if (fcb->kind == FCB_FILE && last)
		empty_file(fcb);
	/* no memory: the program that deletes is not told, so insist */
	for (i = 0; i < 20; i++) {
		status = core_run(do_remove, &job);
		if (NT_SUCCESS(status))
			status = core_status(job.error);
		if (status != STATUS_INSUFFICIENT_RESOURCES)
			break;
		KeDelayExecutionThread(KernelMode, FALSE, &pause);
	}
	name->deleting = FALSE;		/* if it stays, it can be opened again */
	if (!NT_SUCCESS(status))
		return status;
	RemoveEntryList(&name->link);		/* this name is free */
	InitializeListHead(&name->link);
	if (job.gone) {
		fcb->deleted = TRUE;
		unlist_fcb(fcb);		/* the inode number too */
		if (fcb->kind == FCB_FILE && file)
			CcUninitializeCacheMap(file, &zero, NULL);
	}
	report(vcb, &name->path, name_filter(fcb), FILE_ACTION_REMOVED);
	return STATUS_SUCCESS;
}

struct empty_job {
	struct fcb	*fcb;
	BOOLEAN		empty;
	int		error;
};

static int
not_dots(void *ctx, const char *name, unsigned int len, uint64_t ino, uint64_t pos)
{
	struct empty_job	*job = ctx;

	UNREFERENCED_PARAMETER(ino);
	UNREFERENCED_PARAMETER(pos);
	if (name[0] == '.' && (len == 1 || (len == 2 && name[1] == '.')))
		return 1;
	job->empty = FALSE;
	return 0;
}

static void
do_is_empty(void *arg)
{
	struct empty_job	*job = arg;
	uint64_t		pos = 0;
	int			eof = 0;

	job->empty = TRUE;
	job->error = job->fcb->ip ? 0 : -EIO;
	while (!job->error && !eof && job->empty)
		job->error = xc_readdir(job->fcb->ip, &pos, &eof, not_dots, job);
}

struct fixed_job {
	struct vcb	*vcb;
	uint64_t	dir;
	BOOLEAN		fixed;
};

static void
do_dir_is_fixed(void *arg)
{
	struct fixed_job	*job = arg;
	struct xc_inode		*dir;
	struct fcb		*dir_fcb;
	struct xc_stat		st;

	if (get_inode(job->vcb, job->dir, &dir, &dir_fcb))
		return;		/* the operation will tell */
	xc_getattr(dir, &st);
	job->fixed = !!st.fixed;
	put_inode(dir, dir_fcb);
}

/* The names of a directory protected by "chattr" on Linux don't change. */
BOOLEAN
dir_is_fixed(struct vcb *vcb, uint64_t dir)
{
	struct fixed_job	job = { vcb, dir };

	return NT_SUCCESS(core_run(do_dir_is_fixed, &job)) && job.fixed;
}

static NTSTATUS
check_delete(struct fcb *fcb, struct name *name)
{
	struct empty_job	job = { fcb };
	NTSTATUS		status;

	if (fcb->st.ino == fcb->vcb->info.root_ino || fcb->st.fixed ||
	    (fcb->attributes & FILE_ATTRIBUTE_READONLY) ||
	    dir_is_fixed(fcb->vcb, name->parent))
		return STATUS_CANNOT_DELETE;
	if (fcb->section.ImageSectionObject &&
	    !MmFlushImageSection(&fcb->section, MmFlushForDelete))
		return STATUS_CANNOT_DELETE;
	if (fcb->kind != FCB_DIR)
		return STATUS_SUCCESS;
	status = core_run(do_is_empty, &job);
	if (NT_SUCCESS(status))
		status = core_status(job.error);
	if (NT_SUCCESS(status) && !job.empty)
		status = STATUS_DIRECTORY_NOT_EMPTY;
	return status;
}

static NTSTATUS
set_disposition(struct fcb *fcb, struct ccb *ccb, BOOLEAN delete)
{
	NTSTATUS	status = STATUS_SUCCESS;

	if (delete)
		status = check_delete(fcb, ccb->name);
	if (NT_SUCCESS(status))
		ccb->name->deleting = delete;
	return status;
}

/* --- Rename, link --- */

struct rename_job {
	struct vcb	*vcb;
	struct fcb	*fcb;
	struct name	*old;
	uint64_t	to;
	const char	*name;
	ULONG		len;
	/* the target, if it exists: its exact name */
	char		target[XC_NAME_MAX];
	ULONG		target_len;
	struct fcb	*target_fcb;
	int		error;
};

static BOOLEAN
same_bytes(const char *a, ULONG alen, const char *b, ULONG blen)
{
	return alen == blen && RtlCompareMemory(a, b, alen) == alen;
}

static void
do_rename(void *arg)
{
	struct rename_job	*job = arg;
	struct vcb		*vcb = job->vcb;
	struct name		*old = job->old;
	struct xc_inode		*from, *to;
	struct fcb		*from_fcb, *to_fcb = NULL;
	const char		*first = job->target_len ? job->target : job->name;
	ULONG			first_len = job->target_len ? job->target_len : job->len;

	job->error = get_inode(vcb, old->parent, &from, &from_fcb);
	if (job->error)
		return;
	to = from;
	if (job->to != old->parent) {
		job->error = get_inode(vcb, job->to, &to, &to_fcb);
		if (job->error) {
			put_inode(from, from_fcb);
			return;
		}
	}
	vcb->dirty = TRUE;
	/*
	 * Replace the target under its own name, then change its case: after a power cut
	 * there is always the old content or the new one.
	 */
	job->error = xc_rename(from, old->utf8, old->len, to, first, first_len);
	if (!job->error) {
		index_remove(vcb, old->parent, old->utf8, old->len);
		if (job->target_len)
			index_remove(vcb, job->to, first, first_len);
		index_add(vcb, job->to, first, first_len, job->fcb->st.ino);
		if (!same_bytes(first, first_len, job->name, job->len)) {
			job->error = xc_rename(to, first, first_len, to, job->name,
					       job->len);
			if (!job->error) {
				index_remove(vcb, job->to, first, first_len);
				index_add(vcb, job->to, job->name, job->len,
					  job->fcb->st.ino);
			}
		}
	}
	if (to != from)
		put_inode(to, to_fcb);
	put_inode(from, from_fcb);
	if (!job->error) {
		job->error = xc_refresh(job->fcb->ip);
		refresh_stat(job->fcb);
	}
	if (!job->error && job->target_fcb) {
		if (job->target_fcb->st.nlink <= 1 || job->target_fcb->kind == FCB_DIR) {
			xc_iput(job->target_fcb->ip);
			job->target_fcb->ip = NULL;
		} else {
			xc_refresh(job->target_fcb->ip);
			refresh_stat(job->target_fcb);
		}
	}
	update_free(vcb);
}

static void
do_link(void *arg)
{
	struct rename_job	*job = arg;
	struct xc_inode		*to;
	struct fcb		*to_fcb;

	job->error = get_inode(job->vcb, job->to, &to, &to_fcb);
	if (job->error)
		return;
	job->vcb->dirty = TRUE;
	job->error = xc_link(job->fcb->ip, to, job->name, job->len);
	if (!job->error)
		index_add(job->vcb, job->to, job->name, job->len, job->fcb->st.ino);
	put_inode(to, to_fcb);
	refresh_stat(job->fcb);
	update_free(job->vcb);
}

struct find_job {
	struct lookup	lookup;
	uint64_t	dir;
	struct xc_stat	st;
	int		error;
};

static void
do_find(void *arg)
{
	struct find_job	*job = arg;
	struct xc_inode	*dir, *ip;
	struct fcb	*fcb;

	job->error = get_inode(job->lookup.vcb, job->dir, &dir, &fcb);
	if (job->error)
		return;
	job->lookup.dir = dir;
	job->lookup.dir_ino = job->dir;
	job->error = lookup_name(&job->lookup);
	if (!job->error)
		job->error = xc_iget(job->lookup.vcb->vol, job->lookup.ino, &ip);
	if (!job->error) {
		xc_getattr(ip, &job->st);
		xc_iput(ip);
	}
	put_inode(dir, fcb);
}

/* Nothing may use the file any more: no handle, no loaded program. */
static NTSTATUS
release_target(struct fcb *fcb)
{
	ULONGLONG	size;
	NTSTATUS	status = STATUS_SUCCESS;

	if (fcb->handles)
		return STATUS_ACCESS_DENIED;
	size = fcb->header.FileSize.QuadPart;
	fcb->opens++;		/* the purge can close the file */
	if (fcb->section.ImageSectionObject &&
	    !MmFlushImageSection(&fcb->section, MmFlushForDelete)) {
		status = STATUS_ACCESS_DENIED;
	} else if (fcb->kind == FCB_FILE && fcb->st.nlink <= 1) {
		empty_file(fcb);
		purge_file(fcb, 0, size, soon());
	}
	put_fcb(fcb);
	return status;
}

/*
 * rename: FileRenameInformation, otherwise FileLinkInformation. target: the destination
 * directory, opened by Windows; NULL: the same directory.
 */
static NTSTATUS
rename_or_link(struct fcb *fcb, struct ccb *ccb, PFILE_OBJECT target, WCHAR *full,
	       ULONG bytes, BOOLEAN replace, BOOLEAN rename)
{
	struct vcb		*vcb = fcb->vcb;
	UNICODE_STRING		whole = { (USHORT)bytes, (USHORT)bytes, full }, path = { 0 };
	ULONG			at = last_name(&whole) / sizeof(WCHAR);
	ULONG			chars = bytes / sizeof(WCHAR) - at, i, same_dir, above;
	struct { struct rename_job r; struct find_job f;
		 char utf8[NAME_CHARS * 3], utf8_found[NAME_CHARS * 3]; } *job;
	struct name		*name = ccb->name;
	const UNICODE_STRING	*dir;
	struct fcb		*target_fcb = NULL;
	struct remove_job	remove;
	UNICODE_STRING		swap;
	BOOLEAN			bad_name = FALSE;
	NTSTATUS		status;
	LONG			len;

	if (fcb->st.ino == vcb->info.root_ino || fcb->deleted || !fcb->ip ||
	    name->deleting)
		return STATUS_ACCESS_DENIED;
	if (!rename && (fcb->attributes & FILE_ATTRIBUTE_DIRECTORY))
		return STATUS_FILE_IS_A_DIRECTORY;
	full += at;
	if (!chars || chars > NAME_CHARS)
		return STATUS_OBJECT_NAME_INVALID;
	for (i = 0; i < chars; i++)
		if (full[i] < 32 || wcschr(L"/:*?\"<>|", full[i]))
			bad_name = TRUE;
	if (full[0] == L'.' && (chars == 1 || (chars == 2 && full[1] == L'.')))
		bad_name = TRUE;
	if (target && (!target->FsContext || FCB(target)->vcb != vcb ||
		       FCB(target)->kind != FCB_DIR || !CCB(target)))
		return STATUS_NOT_SAME_DEVICE;

	job = fsd_alloc(sizeof(*job));
	if (!job)
		return STATUS_INSUFFICIENT_RESOURCES;
	len = name_to_utf8(full, chars, job->utf8);
	if (len <= 0 || len > XC_NAME_MAX) {
		status = STATUS_OBJECT_NAME_INVALID;
		goto out;
	}
	job->r.vcb = vcb;
	job->r.fcb = fcb;
	job->r.old = name;
	job->r.to = target ? FCB(target)->st.ino : name->parent;
	job->r.name = job->utf8;
	job->r.len = len;
	same_dir = job->r.to == name->parent;
	if (rename && same_dir && same_bytes(job->utf8, len, name->utf8, name->len)) {
		status = STATUS_SUCCESS;
		goto out;
	}

	/* before anything is prepared for the change */
	if (fcb->st.fixed || dir_is_fixed(vcb, job->r.to) || (rename && dir_is_fixed(vcb, name->parent))) {
		status = STATUS_ACCESS_DENIED;
		goto out;
	}

	/* destination path */
	dir = target ? &CCB(target)->name->path : &name->path;
	above = target ? dir->Length : last_name(dir);
	status = join(dir->Buffer, above, full, chars, &path);
	if (!NT_SUCCESS(status))
		goto out;
	if (is_bitlocker_file(&name->path) || is_bitlocker_file(&path)) {
		status = STATUS_ACCESS_DENIED;
		goto out;
	}
	if (rename && fcb->kind == FCB_DIR) {
		if (job->r.to == fcb->st.ino) {		/* right below itself: NTFS has its own answer */
			status = STATUS_INVALID_PARAMETER;
			goto out;
		}
		if (open_below(vcb, &name->path)) {
			status = STATUS_ACCESS_DENIED;
			goto out;
		}
		/* a directory can't go below itself; core/change.c also checks it, without the paths */
		if (path.Length > name->path.Length &&
		    path.Buffer[name->path.Length / sizeof(WCHAR)] == L'\\' &&
		    RtlCompareMemory(path.Buffer, name->path.Buffer, name->path.Length) ==
		    name->path.Length) {
			status = STATUS_ACCESS_DENIED;
			goto out;
		}
	}
	if (bad_name) {			/* like NTFS, after the refusal above */
		status = STATUS_OBJECT_NAME_INVALID;
		goto out;
	}

	job->f.lookup.vcb = vcb;
	job->f.dir = job->r.to;
	job->f.lookup.name = full;
	job->f.lookup.chars = chars;
	status = core_run(do_find, &job->f);
	if (NT_SUCCESS(status))
		status = core_status(job->f.error);
	if (status == STATUS_OBJECT_NAME_NOT_FOUND)
		goto change;
	if (!NT_SUCCESS(status))
		goto out;

	/* this name exists */
	len = name_to_utf8(job->f.lookup.found, job->f.lookup.found_chars, job->utf8_found);
	if (len <= 0 || len > XC_NAME_MAX) {
		status = STATUS_OBJECT_NAME_INVALID;
		goto out;
	}
	RtlCopyMemory(job->r.target, job->utf8_found, len);
	if (rename && same_dir && same_bytes(job->r.target, len, name->utf8, name->len))
		goto change;		/* only the case changes */
	if (!replace) {
		status = STATUS_OBJECT_NAME_COLLISION;
		goto out;
	}
	if ((job->f.st.mode & XC_IFMT) == XC_IFDIR || fcb->kind == FCB_DIR ||
	    ((job->f.st.mode & XC_IFMT) == XC_IFREG && !(job->f.st.mode & 0222)) ||
	    job->f.st.fixed) {
		status = STATUS_ACCESS_DENIED;
		goto out;
	}
	target_fcb = find_fcb(vcb, job->f.st.ino);
	if (target_fcb && target_fcb != fcb) {
		status = release_target(target_fcb);
		if (!NT_SUCCESS(status))
			goto out;
		/* NULL if nobody has it open any more */
		target_fcb = find_fcb(vcb, job->f.st.ino);
	}
	if (!rename || target_fcb == fcb) {
		/* no direct replacement in these cases: free the name first */
		remove = (struct remove_job){ vcb, target_fcb, job->r.to, job->r.target, len };
		status = core_run(do_remove, &remove);
		if (NT_SUCCESS(status))
			status = core_status(remove.error);
		if (!NT_SUCCESS(status))
			goto out;
	} else {
		job->r.target_len = len;
		job->r.target_fcb = target_fcb;
	}
change:
	status = core_run(rename ? do_rename : do_link, &job->r);
	if (NT_SUCCESS(status))
		status = core_status(job->r.error);
	if (target_fcb && target_fcb != fcb && !target_fcb->ip) {
		target_fcb->deleted = TRUE;
		unlist_fcb(target_fcb);
	}
	if (!NT_SUCCESS(status))
		goto out;
	if (rename) {
		report(vcb, &name->path, name_filter(fcb), same_dir ?
		       FILE_ACTION_RENAMED_OLD_NAME : FILE_ACTION_REMOVED);
		swap = name->path;
		name->path = path;
		path = swap;
		name->parent = job->r.to;
		name->len = job->r.len;
		RtlCopyMemory(name->utf8, job->utf8, name->len);
		report(vcb, &name->path, name_filter(fcb), same_dir ?
		       FILE_ACTION_RENAMED_NEW_NAME : FILE_ACTION_ADDED);
	} else {
		report(vcb, &path, name_filter(fcb), FILE_ACTION_ADDED);
	}
out:
	fsd_free(path.Buffer);
	fsd_free(job);
	return status;
}

/* --- Attributes and dates --- */

struct basic_job {
	struct fcb	*fcb;
	const FILE_BASIC_INFORMATION *info;
	struct ccb	*ccb;
	int		error;
};

/* 0: unchanged; -1 and -2: stop or resume the automatic update */
static BOOLEAN
set_one_time(LARGE_INTEGER nt, struct xc_time *t)
{
	if (nt.QuadPart <= 0)
		return FALSE;
	from_nt_time(nt.QuadPart, t);
	return TRUE;
}

static void
do_set_basic(void *arg)
{
	struct basic_job	*job = arg;
	const FILE_BASIC_INFORMATION *info = job->info;
	struct fcb		*fcb = job->fcb;
	struct xc_stat		st = fcb->st;
	unsigned int		what = 0;

	job->error = -EIO;
	if (!fcb->ip)
		return;
	job->error = 0;
	time_now(&st.ctime);
	if (set_one_time(info->CreationTime, &st.crtime))
		what |= XC_SET_CRTIME;
	if (set_one_time(info->LastAccessTime, &st.atime))
		what |= XC_SET_ATIME;
	if (set_one_time(info->LastWriteTime, &st.mtime))
		what |= XC_SET_MTIME;
	if (set_one_time(info->ChangeTime, &st.ctime))
		what |= XC_SET_CTIME;
	if (info->LastWriteTime.QuadPart == -2)
		job->ccb->keep_mtime = FALSE;
	else if (info->LastWriteTime.QuadPart)
		job->ccb->keep_mtime = TRUE;
	fcb->vcb->dirty = TRUE;
	if (info->FileAttributes)
		job->error = set_dos_attributes(fcb->ip, &st, info->FileAttributes);
	if (!job->error && (what || info->FileAttributes))
		job->error = xc_setattr(fcb->ip, &st, what | XC_SET_CTIME);
	if (job->error)
		return;
	fcb->st.mode = st.mode;
	fcb->st.atime = st.atime;
	fcb->st.mtime = st.mtime;
	fcb->st.ctime = st.ctime;
	fcb->st.crtime = st.crtime;
	refresh_stat(fcb);
	fcb->attributes = attributes_of(fcb->vcb, fcb->ip, &fcb->st, job->ccb->name->parent,
					&fcb->tag);
	update_free(fcb->vcb);
}

static NTSTATUS
set_basic(struct fcb *fcb, struct ccb *ccb, const FILE_BASIC_INFORMATION *info)
{
	struct basic_job	job = { fcb, info, ccb, 0 };
	NTSTATUS		status;

	if ((info->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
	    !(fcb->attributes & FILE_ATTRIBUTE_DIRECTORY))
		return STATUS_INVALID_PARAMETER;
	status = core_run(do_set_basic, &job);
	if (NT_SUCCESS(status))
		status = core_status(job.error);
	if (NT_SUCCESS(status))
		report(fcb->vcb, &ccb->name->path, FILE_NOTIFY_CHANGE_ATTRIBUTES |
		       FILE_NOTIFY_CHANGE_LAST_WRITE, FILE_ACTION_MODIFIED);
	return status;
}

/* --- IRP_MJ_SET_INFORMATION --- */

static NTSTATUS
set_size(struct vcb *vcb, struct fcb *fcb, PFILE_OBJECT file, FILE_INFORMATION_CLASS class,
	 LONGLONG size, BOOLEAN mapping)
{
	struct ccb	*ccb = CCB(file);
	ULONGLONG	room;
	NTSTATUS	status = STATUS_SUCCESS;

	if (fcb->kind != FCB_FILE || size < 0)
		return STATUS_INVALID_PARAMETER;
	ExAcquireResourceExclusiveLite(&fcb->resource, TRUE);
	__try {
		if (vcb->closing) {
			status = STATUS_VOLUME_DISMOUNTED;
		} else if (class == FileAllocationInformation && size >= fcb->header.FileSize.QuadPart) {
			/* nothing is reserved; refusing avoids a useless copy */
			room = free_for_users(vcb) * vcb->info.block_size;
			if ((ULONGLONG)(size - fcb->header.FileSize.QuadPart) > room)
				status = STATUS_DISK_FULL;
		} else if (size != fcb->header.FileSize.QuadPart) {
			status = set_file_size(fcb, file, size, mapping);
			if (NT_SUCCESS(status)) {
				time_now(&fcb->st.ctime);
				if (!ccb->keep_mtime)
					fcb->st.mtime = fcb->st.ctime;
				fcb->new_times = TRUE;
				ccb->wrote = TRUE;
			}
		}
	} __finally {
		ExReleaseResourceLite(&fcb->resource);
	}
	return status;
}

NTSTATUS
fsd_set_info(PDEVICE_OBJECT dev, PIRP irp, BOOLEAN *sent)
{
	PIO_STACK_LOCATION	sp = SP(irp);
	PFILE_OBJECT		file = sp->FileObject;
	struct vcb		*vcb = dev->DeviceExtension;
	FILE_INFORMATION_CLASS	class = sp->Parameters.SetFile.FileInformationClass;
	ULONG			max = sp->Parameters.SetFile.Length;
	PVOID			buf = irp->AssociatedIrp.SystemBuffer;
	FILE_RENAME_INFORMATION	*r = buf;	/* same layout as FILE_LINK_INFORMATION */
	struct fcb		*fcb;
	struct ccb		*ccb;
	NTSTATUS		status;

	UNREFERENCED_PARAMETER(sent);
	if (dev == global.device || !(fcb = FCB(file)) || !(ccb = CCB(file)) || !buf)
		return STATUS_INVALID_PARAMETER;
	if (class == FilePositionInformation) {
		PFILE_POSITION_INFORMATION	p = buf;

		if (max < sizeof(*p) || p->CurrentByteOffset.QuadPart < 0)
			return STATUS_INVALID_PARAMETER;
		file->CurrentByteOffset = p->CurrentByteOffset;
		return STATUS_SUCCESS;
	}
	if (fcb->kind == FCB_VOLUME)
		return STATUS_INVALID_PARAMETER;
	/* the cache reports what it wrote: the core already knows */
	if (class == FileEndOfFileInformation && sp->Parameters.SetFile.AdvanceOnly)
		return STATUS_SUCCESS;
	/*
	 * CreateFileMapping: Windows already holds fcb->resource, and looking at the disk takes
	 * vcb->lock, whose owner can wait for this file. The next request will look.
	 */
	if (irp->Flags & IRP_PAGING_IO)
		status = vcb->flags & VCB_DISMOUNTED ? STATUS_VOLUME_DISMOUNTED :
				in_doubt(vcb) ? STATUS_DEVICE_NOT_READY : STATUS_SUCCESS;
	else
		status = check_volume(vcb);
	if (!NT_SUCCESS(status))
		return status;
	if (!vcb->writable)
		return STATUS_MEDIA_WRITE_PROTECTED;
	if (fcb->deleted)
		return STATUS_FILE_DELETED;

	switch ((int)class) {
	case 39:				/* FileValidDataLengthInformation */
		return fcb->kind == FCB_FILE && program_of(irp) == RESIZER_DEFRAG ?
				trim_by_windows(vcb, ccb) : STATUS_INVALID_PARAMETER;
	case FileEndOfFileInformation:
	case FileAllocationInformation:
		if (max < sizeof(LARGE_INTEGER))
			return STATUS_INFO_LENGTH_MISMATCH;
		return set_size(vcb, fcb, file, class, ((PLARGE_INTEGER)buf)->QuadPart,
				!!(irp->Flags & IRP_PAGING_IO));
	case FileBasicInformation:
		if (max < FIELD_OFFSET(FILE_BASIC_INFORMATION, FileAttributes) + sizeof(ULONG))
			return STATUS_INFO_LENGTH_MISMATCH;
		break;
	case FileDispositionInformation:
		if (max < sizeof(FILE_DISPOSITION_INFORMATION))
			return STATUS_INFO_LENGTH_MISMATCH;
		break;
	case FileRenameInformation:
	case FileLinkInformation:
		if (max < FIELD_OFFSET(FILE_RENAME_INFORMATION, FileName) ||
		    (r->FileNameLength & 1) || r->FileNameLength > MAXUSHORT - 1 ||
		    r->FileNameLength > max - FIELD_OFFSET(FILE_RENAME_INFORMATION, FileName))
			return STATUS_INFO_LENGTH_MISMATCH;
		break;
	default:
		return STATUS_INVALID_PARAMETER;
	}

	ExAcquireResourceExclusiveLite(&vcb->lock, TRUE);
	if (vcb->flags & (VCB_DISMOUNTED | VCB_LOCKED))
		status = STATUS_VOLUME_DISMOUNTED;
	else if (class == FileBasicInformation)
		status = set_basic(fcb, ccb, buf);
	else if (class == FileDispositionInformation)
		status = set_disposition(fcb, ccb,
				((PFILE_DISPOSITION_INFORMATION)buf)->DeleteFile);
	else
		status = rename_or_link(fcb, ccb, sp->Parameters.SetFile.FileObject,
				r->FileName, r->FileNameLength,
				sp->Parameters.SetFile.ReplaceIfExists,
				class == FileRenameInformation);
	ExReleaseResourceLite(&vcb->lock);
	return status;
}
