// SPDX-License-Identifier: GPL-2.0
/* Ouverture et fermeture. */
#include "fsd.h"

#define WRITE_ACCESS	(FILE_WRITE_DATA | FILE_APPEND_DATA | FILE_WRITE_EA | \
			 FILE_WRITE_ATTRIBUTES | FILE_DELETE_CHILD | DELETE | \
			 WRITE_DAC | WRITE_OWNER)

struct open_job {
	struct vcb		*vcb;
	uint64_t		start;		/* dossier de depart */
	const WCHAR		*name;		/* chemin demande */
	ULONG			chars;
	BOOLEAN			exact, open_link;
	/* creer ce nom s'il n'existe pas */
	BOOLEAN			may_create, make_dir;
	ULONG			new_attributes;
	WCHAR			*path;		/* chemin trouve, a completer */
	ULONG			path_chars;
	/* resultat */
	NTSTATUS		status;
	uint64_t		ino, parent;
	struct fcb		*fcb;		/* deja ouvert */
	struct xc_inode		*ip;		/* sinon */
	struct xc_stat		st;
	ULONG			attributes;
	ULONG			tag;
	BOOLEAN			created;
	char			utf8[NAME_CHARS * 3];	/* dernier nom ; racine : vide */
	LONG			len;
	ULONG			unparsed;	/* STATUS_REPARSE */
	REPARSE_DATA_BUFFER	*link;
	struct lookup		lookup;
};

/* job->ino : le dossier ; job->lookup : le nom qui n'y est pas. */
static NTSTATUS
make_file(struct open_job *job, struct xc_inode **ipp)
{
	struct make	make = { .vcb = job->vcb, .dir = job->ino, .name = job->utf8,
				 .is_dir = job->make_dir };
	int		error;

	job->len = name_to_utf8(job->lookup.name, job->lookup.chars, job->utf8);
	if (job->len <= 0 || job->len > XC_NAME_MAX)
		return STATUS_OBJECT_NAME_INVALID;
	make.len = job->len;
	error = make_inode(&make);
	if (error)
		return core_status(error);
	xc_getattr(make.ip, &job->st);
	if (job->new_attributes)
		set_dos_attributes(make.ip, &job->st, job->new_attributes);
	job->parent = job->ino;
	job->ino = job->st.ino;
	if (job->path[job->path_chars - 1] != L'\\')
		job->path[job->path_chars++] = L'\\';
	RtlCopyMemory(job->path + job->path_chars, job->lookup.name,
		      job->lookup.chars * sizeof(WCHAR));
	job->path_chars += job->lookup.chars;
	job->created = TRUE;
	*ipp = make.ip;
	return STATUS_SUCCESS;
}

static NTSTATUS
walk(struct open_job *job, struct xc_inode **ipp)
{
	struct lookup	*l = &job->lookup;
	struct xc_inode	*dir = NULL, *ip;
	ULONG		i = 0, end;
	BOOLEAN		last;
	int		error;

	job->ino = job->parent = job->start;
	error = xc_iget(job->vcb->vol, job->ino, &ip);
	if (error)
		return core_status(error);
	xc_getattr(ip, &job->st);
	while (i < job->chars) {
		if (job->name[i] == L'\\')	/* seul le premier peut l'etre */
			i++;
		if (i == job->chars)
			break;
		for (end = i; end < job->chars && job->name[end] != L'\\'; end++)
			;
		last = end == job->chars;
		dir = ip;
		if ((job->st.mode & XC_IFMT) != XC_IFDIR) {
			error = -ENOENT;
			last = FALSE;
			goto fail;
		}
		l->vcb = job->vcb;
		l->dir = dir;
		l->dir_ino = job->ino;
		l->name = job->name + i;
		l->chars = end - i;
		l->exact = job->exact;
		error = lookup_name(l);
		if (!error)
			error = xc_iget(job->vcb->vol, l->ino, &ip);
		if (error)
			goto fail;
		xc_iput(dir);
		job->parent = job->ino;
		job->ino = l->ino;
		xc_getattr(ip, &job->st);

		if ((job->st.mode & XC_IFMT) == XC_IFLNK && !(last && job->open_link)) {
			ULONG	size;

			/* donne tel quel a Windows, qui le libere */
			job->link = ExAllocatePoolWithTag(NonPagedPoolNx, REPARSE_MAX,
							  TAG_FSD);
			error = -ENOMEM;
			if (job->link) {
				RtlZeroMemory(job->link, REPARSE_MAX);
				error = read_reparse(ip, job->link, &size);
			}
			xc_iput(ip);
			job->unparsed = (job->chars - end) * sizeof(WCHAR);
			return error ? core_status(error) : STATUS_REPARSE;
		}
		if (job->path[job->path_chars - 1] != L'\\')
			job->path[job->path_chars++] = L'\\';
		RtlCopyMemory(job->path + job->path_chars, l->found,
			      l->found_chars * sizeof(WCHAR));
		job->path_chars += l->found_chars;
		job->len = name_to_utf8(l->found, l->found_chars, job->utf8);
		i = end;
	}
	*ipp = ip;
	return STATUS_SUCCESS;
fail:
	xc_iput(dir);
	if (xc_error(error) == XC_NOT_FOUND && last && job->may_create)
		return make_file(job, ipp);
	if (xc_error(error) == XC_NOT_FOUND && !last)
		return STATUS_OBJECT_PATH_NOT_FOUND;
	return core_status(error);
}

struct map_job {
	struct fcb	*fcb;
	NTSTATUS	status;
};

static void
do_map(void *arg)
{
	struct map_job	*job = arg;
	struct fcb	*fcb = job->fcb;

	job->status = STATUS_VOLUME_DISMOUNTED;
	if (!fcb->ip)
		return;
	job->status = map_load(fcb, fcb->ip, 0,
			       ROUND_UP(fcb->disk_size, fcb->vcb->info.block_size));
}

/* Emplacement de tous les blocs du fichier, s'il n'est pas deja connu. */
NTSTATUS
load_map(struct fcb *fcb)
{
	struct map_job	job = { fcb, STATUS_SUCCESS };
	NTSTATUS	status;

	ExAcquireResourceExclusiveLite(&fcb->map_lock, TRUE);
	if (fcb->mapped) {
		ExReleaseResourceLite(&fcb->map_lock);
		return STATUS_SUCCESS;
	}
	status = core_run(do_map, &job);
	if (NT_SUCCESS(status))
		status = job.status;
	if (NT_SUCCESS(status))
		fcb->mapped = TRUE;
	else
		map_cut(fcb, 0);
	ExReleaseResourceLite(&fcb->map_lock);
	return status;
}

static void
do_open(void *arg)
{
	struct open_job	*job = arg;
	struct xc_inode	*ip;

	job->status = walk(job, &ip);
	if (job->status != STATUS_SUCCESS)
		return;
	job->fcb = find_fcb(job->vcb, job->ino);
	if (!job->fcb)
		job->attributes = attributes_of(job->vcb, ip, &job->st, job->parent,
						&job->tag);
	if (job->fcb)
		xc_iput(ip);
	else
		job->ip = ip;
}

/* Chemin valable : "\a\b", ou "a\b" depuis un dossier ouvert. */
static NTSTATUS
check_path(const WCHAR *name, ULONG chars, BOOLEAN relative)
{
	ULONG	i = 0, end;

	if (relative ? chars && name[0] == L'\\' : !chars || name[0] != L'\\')
		return relative ? STATUS_INVALID_PARAMETER : STATUS_OBJECT_NAME_INVALID;
	if (!relative)
		i = 1;
	while (i < chars) {
		for (end = i; end < chars && name[end] != L'\\'; end++)
			if (name[end] < 32 || wcschr(L"/:*?\"<>|", name[end]))
				return STATUS_OBJECT_NAME_INVALID;
		if (end == i || (end - i == 1 && name[i] == L'.') ||
		    (end - i == 2 && name[i] == L'.' && name[i + 1] == L'.'))
			return STATUS_OBJECT_NAME_INVALID;
		i = end + 1;
	}
	return STATUS_SUCCESS;
}

/* Laisser Windows suivre le lien : il recommencera avec le nouveau chemin. */
static NTSTATUS
reparse(struct open_job *job, PIRP irp, PFILE_OBJECT file, struct ccb *related)
{
	WCHAR			*full;
	ULONG			before, len;

	if (related) {
		/* Windows part du nom complet, sans RelatedFileObject */
		before = related->name->path.Length;
		if (before == sizeof(WCHAR))
			before = 0;		/* racine */
		len = before + sizeof(WCHAR) + file->FileName.Length;
		if (len > MAXUSHORT - 1)
			return STATUS_NAME_TOO_LONG;
		full = ExAllocatePoolWithTag(PagedPool, len, TAG_FSD);
		if (!full)
			return STATUS_INSUFFICIENT_RESOURCES;
		RtlCopyMemory(full, related->name->path.Buffer, before);
		full[before / sizeof(WCHAR)] = L'\\';
		RtlCopyMemory((PUCHAR)full + before + sizeof(WCHAR),
			      file->FileName.Buffer, file->FileName.Length);
		if (file->FileName.Buffer)
			ExFreePool(file->FileName.Buffer);
		file->FileName.Buffer = full;
		file->FileName.Length = file->FileName.MaximumLength = (USHORT)len;
	}
	job->link->Reserved = (USHORT)job->unparsed;
	irp->IoStatus.Information = job->link->ReparseTag;
	irp->Tail.Overlay.AuxiliaryBuffer = (PVOID)job->link;	/* libere par Windows */
	job->link = NULL;
	return STATUS_REPARSE;
}

/* Le nom par lequel ce fichier vient d'etre trouve. vcb->lock exclusif. */
static struct name *
get_name(struct fcb *fcb, const struct open_job *job)
{
	struct name	*name;
	PLIST_ENTRY	e;
	PWCH		path;

	for (e = fcb->names.Flink; e != &fcb->names; e = e->Flink) {
		name = CONTAINING_RECORD(e, struct name, link);
		if (name->parent != job->parent || name->len != (ULONG)job->len ||
		    RtlCompareMemory(name->utf8, job->utf8, job->len) != name->len)
			continue;
		if (!name->handles) {	/* un dossier au-dessus a pu etre renomme */
			path = fsd_alloc(job->path_chars * sizeof(WCHAR));
			if (!path)
				return NULL;
			fsd_free(name->path.Buffer);
			name->path.Buffer = path;
			goto fill;
		}
		name->refs++;
		return name;
	}
	name = fsd_alloc(sizeof(*name));
	path = fsd_alloc(job->path_chars * sizeof(WCHAR));
	if (!name || !path) {
		fsd_free(name);
		fsd_free(path);
		return NULL;
	}
	name->path.Buffer = path;
	name->parent = job->parent;
	name->len = job->len;
	RtlCopyMemory(name->utf8, job->utf8, job->len);
	InsertTailList(&fcb->names, &name->link);
fill:
	name->refs++;
	name->path.Length = name->path.MaximumLength =
			(USHORT)(job->path_chars * sizeof(WCHAR));
	RtlCopyMemory(path, job->path, name->path.Length);
	return name;
}

static void
free_ccb(struct ccb *ccb)
{
	if (!ccb)
		return;
	put_name(ccb->name);
	fsd_free(ccb->pattern.Buffer);
	fsd_free(ccb);
}

/* Partage, puis rattachement de l'objet fichier. vcb->lock exclusif. */
static NTSTATUS
attach(struct fcb *fcb, struct ccb *ccb, PFILE_OBJECT file, ACCESS_MASK access,
       USHORT share)
{
	NTSTATUS	status = STATUS_SUCCESS;

	if (fcb->handles)
		status = IoCheckShareAccess(access, share, file, &fcb->share, TRUE);
	else
		IoSetShareAccess(access, share, file, &fcb->share);
	if (!NT_SUCCESS(status))
		return status;
	fcb->handles++;
	fcb->opens++;
	fcb->vcb->handles++;
	fcb->vcb->opens++;
	if (ccb->name)
		ccb->name->handles++;
	ccb->fcb = fcb;
	file->FsContext = fcb;
	file->FsContext2 = ccb;
	file->SectionObjectPointer = &fcb->section;
	file->Vpb = fcb->vcb->vpb;
	return STATUS_SUCCESS;
}

static NTSTATUS
open_volume(struct vcb *vcb, PFILE_OBJECT file, ACCESS_MASK access, USHORT share,
	    ULONG options)
{
	struct ccb	*ccb;
	NTSTATUS	status;

	if (options & FILE_DIRECTORY_FILE)
		return STATUS_NOT_A_DIRECTORY;
	ccb = fsd_alloc(sizeof(*ccb));
	if (!ccb)
		return STATUS_INSUFFICIENT_RESOURCES;
	status = attach(&vcb->volume, ccb, file, access, share);
	if (!NT_SUCCESS(status)) {
		free_ccb(ccb);
		return status;
	}
	file->Flags |= FO_NO_INTERMEDIATE_BUFFERING;
	return STATUS_SUCCESS;
}

static NTSTATUS
new_fcb(struct vcb *vcb, struct open_job *job, struct fcb **out)
{
	struct fcb	*fcb;
	NTSTATUS	status;
	uint32_t	type = job->st.mode & XC_IFMT;

	fcb = ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(*fcb), TAG_FSD);
	if (!fcb)
		return STATUS_INSUFFICIENT_RESOURCES;
	status = init_fcb(fcb, vcb, type == XC_IFDIR ? FCB_DIR : type == XC_IFREG ? FCB_FILE :
			  type == XC_IFLNK ? FCB_LINK : FCB_OTHER);
	if (!NT_SUCCESS(status)) {
		ExFreePoolWithTag(fcb, TAG_FSD);
		return status;
	}
	fcb->ip = job->ip;
	job->ip = NULL;
	fcb->st = job->st;
	fcb->disk_size = job->st.size;
	fcb->attributes = job->attributes;
	fcb->tag = job->tag;
	if (fcb->kind == FCB_FILE)
		set_sizes(fcb, fcb->st.size);
	InsertTailList(&vcb->fcbs, &fcb->link);
	*out = fcb;
	return STATUS_SUCCESS;
}

/* Ce que cette ouverture demande est-il permis ? */
static NTSTATUS
check_open(struct fcb *fcb, struct name *name, const struct open_job *job, ULONG options,
	   ULONG disposition, ACCESS_MASK access, BOOLEAN must_be_dir)
{
	BOOLEAN		writable = fcb->vcb->writable;
	BOOLEAN		replace = disposition != FILE_OPEN && disposition != FILE_OPEN_IF &&
				  disposition != FILE_CREATE;
	BOOLEAN		is_dir = fcb->kind == FCB_DIR ||
				 (fcb->kind == FCB_LINK &&
				  (fcb->attributes & FILE_ATTRIBUTE_DIRECTORY));
	LARGE_INTEGER	zero = { .QuadPart = 0 };

	if (name->deleting)
		return STATUS_DELETE_PENDING;
	if (job->created)
		return STATUS_SUCCESS;
	if (disposition == FILE_CREATE)
		return STATUS_OBJECT_NAME_COLLISION;
	if (is_dir && (options & FILE_NON_DIRECTORY_FILE))
		return STATUS_FILE_IS_A_DIRECTORY;
	if (!is_dir && ((options & FILE_DIRECTORY_FILE) || must_be_dir))
		return STATUS_NOT_A_DIRECTORY;
	if (replace && !writable)
		return STATUS_MEDIA_WRITE_PROTECTED;
	if (!writable && (access & WRITE_ACCESS))
		return STATUS_ACCESS_DENIED;
	if ((options & FILE_DELETE_ON_CLOSE) &&
	    (!writable || !name->len || (fcb->attributes & FILE_ATTRIBUTE_READONLY)))
		return STATUS_CANNOT_DELETE;
	if (replace) {
		if (is_dir)
			return STATUS_OBJECT_NAME_COLLISION;
		if (fcb->kind != FCB_FILE || (fcb->attributes & FILE_ATTRIBUTE_READONLY) ||
		    /* Windows exige que ces attributs soient repetes */
		    ((fcb->attributes & ~job->new_attributes) &
		     (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)))
			return STATUS_ACCESS_DENIED;
	}
	if ((fcb->attributes & FILE_ATTRIBUTE_READONLY) &&
	    (access & (FILE_WRITE_DATA | FILE_APPEND_DATA)))
		return STATUS_ACCESS_DENIED;
	if (fcb->section.ImageSectionObject &&
	    (replace || (access & FILE_WRITE_DATA) || (options & FILE_DELETE_ON_CLOSE)) &&
	    !MmFlushImageSection(&fcb->section, options & FILE_DELETE_ON_CLOSE ?
				 MmFlushForDelete : MmFlushForWrite))
		return STATUS_SHARING_VIOLATION;
	if (replace && !MmCanFileBeTruncated(&fcb->section, &zero))
		return STATUS_USER_MAPPED_FILE;
	return STATUS_SUCCESS;
}

struct attributes_job {
	struct fcb	*fcb;
	uint64_t	parent;
	ULONG		attributes;
};

static void
do_set_attributes(void *arg)
{
	struct attributes_job	*job = arg;
	struct fcb		*fcb = job->fcb;

	if (!fcb->ip)
		return;
	fcb->vcb->dirty = TRUE;
	if (set_dos_attributes(fcb->ip, &fcb->st, job->attributes))
		return;
	refresh_stat(fcb);
	fcb->attributes = attributes_of(fcb->vcb, fcb->ip, &fcb->st, job->parent, &fcb->tag);
}

/* FILE_OVERWRITE, FILE_SUPERSEDE : le meme fichier, vide. */
static NTSTATUS
empty_existing(struct fcb *fcb, PFILE_OBJECT file, ULONG attributes)
{
	struct ccb		*ccb = CCB(file);
	struct attributes_job	job = { fcb, ccb->name->parent, attributes };
	NTSTATUS		status;

	ExAcquireResourceExclusiveLite(&fcb->resource, TRUE);
	__try {
		status = set_file_size(fcb, file, 0);
	} __finally {
		ExReleaseResourceLite(&fcb->resource);
	}
	if (!NT_SUCCESS(status))
		return status;
	time_now(&fcb->st.mtime);
	fcb->st.ctime = fcb->st.mtime;
	fcb->new_times = TRUE;
	ccb->wrote = TRUE;
	return core_run(do_set_attributes, &job);
}

static void detach(struct fcb *fcb, struct ccb *ccb, PFILE_OBJECT file);

static NTSTATUS
open_file(struct vcb *vcb, struct open_job *job, PIRP irp, struct ccb *related,
	  ACCESS_MASK access, BOOLEAN must_be_dir)
{
	PIO_STACK_LOCATION	sp = SP(irp);
	PFILE_OBJECT		file = sp->FileObject;
	ULONG			options = sp->Parameters.Create.Options & FILE_VALID_OPTION_FLAGS;
	ULONG			disposition = sp->Parameters.Create.Options >> 24;
	USHORT			share = sp->Parameters.Create.ShareAccess;
	BOOLEAN			replace, wants_new;
	struct fcb		*fcb;
	struct ccb		*ccb;
	NTSTATUS		status;

	wants_new = disposition != FILE_OPEN && disposition != FILE_OVERWRITE;
	replace = disposition == FILE_OVERWRITE || disposition == FILE_OVERWRITE_IF ||
		  disposition == FILE_SUPERSEDE;
	job->make_dir = !!(options & FILE_DIRECTORY_FILE);
	job->may_create = wants_new && vcb->writable && (job->make_dir || !must_be_dir);
	job->new_attributes = sp->Parameters.Create.FileAttributes;
	status = core_run(do_open, job);
	if (NT_SUCCESS(status))
		status = job->status;
	if (status == STATUS_REPARSE)
		return reparse(job, irp, file, related);
	if (status == STATUS_OBJECT_NAME_NOT_FOUND && wants_new)
		return vcb->writable ? STATUS_OBJECT_NAME_INVALID :
				STATUS_MEDIA_WRITE_PROTECTED;
	if (!NT_SUCCESS(status))
		return status;

	fcb = job->fcb;
	if (!fcb) {
		status = new_fcb(vcb, job, &fcb);
		if (!NT_SUCCESS(status))
			return status;
	}
	fcb->opens++;			/* garde jusqu'a put_fcb() */

	ccb = fsd_alloc(sizeof(*ccb));
	if (ccb)
		ccb->name = get_name(fcb, job);
	status = ccb && ccb->name ? check_open(fcb, ccb->name, job, options, disposition,
					       access, must_be_dir) :
			STATUS_INSUFFICIENT_RESOURCES;
	if (NT_SUCCESS(status) && fcb->kind == FCB_FILE && !fcb->mapped &&
	    (replace || (access & (FILE_READ_DATA | FILE_EXECUTE | FILE_WRITE_DATA |
				   FILE_APPEND_DATA))))
		status = load_map(fcb);
	/* vider le fichier demande le meme partage qu'y ecrire */
	if (NT_SUCCESS(status) && replace && !job->created && fcb->handles)
		status = IoCheckShareAccess(access | FILE_WRITE_DATA, share, file,
					    &fcb->share, FALSE);
	if (NT_SUCCESS(status))
		status = attach(fcb, ccb, file, access, share);
	if (!NT_SUCCESS(status)) {
		free_ccb(ccb);
		put_fcb(fcb);
		return status;
	}
	irp->IoStatus.Information = job->created ? FILE_CREATED : FILE_OPENED;
	if (replace && !job->created) {
		status = empty_existing(fcb, file, job->new_attributes);
		if (!NT_SUCCESS(status)) {
			detach(fcb, ccb, file);
			vcb->opens--;
			fcb->opens--;
			free_ccb(ccb);
			file->FsContext = file->FsContext2 = NULL;
			file->SectionObjectPointer = NULL;
			put_fcb(fcb);
			return status;
		}
		irp->IoStatus.Information = disposition == FILE_SUPERSEDE ?
				FILE_SUPERSEDED : FILE_OVERWRITTEN;
	}
	ccb->delete_on_close = !!(options & FILE_DELETE_ON_CLOSE);
	if (job->created)
		report(vcb, &ccb->name->path, fcb->kind == FCB_DIR ?
		       FILE_NOTIFY_CHANGE_DIR_NAME : FILE_NOTIFY_CHANGE_FILE_NAME,
		       FILE_ACTION_ADDED);
	put_fcb(fcb);
	if (fcb->kind == FCB_FILE && !(options & FILE_NO_INTERMEDIATE_BUFFERING))
		file->Flags |= FO_CACHE_SUPPORTED;
	return STATUS_SUCCESS;
}

/*
 * SL_OPEN_TARGET_DIRECTORY : le dossier ou mettre le fichier a renommer. Windows
 * attend le nouveau nom seul dans FileName, et de savoir s'il existe deja.
 */
struct target_job {
	struct lookup	lookup;
	int		error;
};

static void
do_look(void *arg)
{
	struct target_job	*job = arg;
	struct fcb		*fcb = find_fcb(job->lookup.vcb, job->lookup.dir_ino);

	job->error = -ENOENT;
	if (fcb && fcb->ip) {
		job->lookup.dir = fcb->ip;
		job->error = lookup_name(&job->lookup);
	}
}

static NTSTATUS
finish_target(struct vcb *vcb, PIRP irp, PFILE_OBJECT file, ULONG at)
{
	struct target_job	*job = fsd_alloc(sizeof(*job));
	USHORT			bytes = file->FileName.Length - (USHORT)(at * sizeof(WCHAR));

	if (!job)
		return STATUS_INSUFFICIENT_RESOURCES;
	RtlMoveMemory(file->FileName.Buffer, file->FileName.Buffer + at, bytes);
	file->FileName.Length = bytes;
	job->lookup.vcb = vcb;
	job->lookup.dir_ino = FCB(file)->st.ino;
	job->lookup.name = file->FileName.Buffer;
	job->lookup.chars = bytes / sizeof(WCHAR);
	core_run(do_look, job);
	irp->IoStatus.Information = job->error ? FILE_DOES_NOT_EXIST : FILE_EXISTS;
	fsd_free(job);
	return STATUS_SUCCESS;
}

static void
do_forget(void *arg)
{
	xc_iput(arg);
}

static NTSTATUS
do_create(struct vcb *vcb, PIRP irp)
{
	PIO_STACK_LOCATION	sp = SP(irp);
	PFILE_OBJECT		file = sp->FileObject, related = file->RelatedFileObject;
	PACCESS_STATE		state = sp->Parameters.Create.SecurityContext->AccessState;
	ACCESS_MASK		access = sp->Parameters.Create.SecurityContext->DesiredAccess;
	USHORT			share = sp->Parameters.Create.ShareAccess;
	ULONG			options = sp->Parameters.Create.Options & FILE_VALID_OPTION_FLAGS;
	const WCHAR		*name = file->FileName.Buffer;
	ULONG			chars = file->FileName.Length / sizeof(WCHAR);
	struct ccb		*from = NULL;
	struct open_job		*job;
	BOOLEAN			must_be_dir = FALSE, target = !!(sp->Flags & SL_OPEN_TARGET_DIRECTORY);
	ULONG			all_access = FILE_GENERIC_READ | FILE_GENERIC_EXECUTE, last = 0;
	NTSTATUS		status;

	if (sp->Flags & SL_OPEN_PAGING_FILE)
		return STATUS_ACCESS_DENIED;
	if (vcb->flags & VCB_LOCKED)
		return STATUS_ACCESS_DENIED;
	if (related) {
		if (!related->FsContext || !related->FsContext2)
			return STATUS_INVALID_PARAMETER;
		if (FCB(related)->kind == FCB_VOLUME) {
			related = NULL;
			if (chars && name[0] != L'\\')
				return STATUS_OBJECT_PATH_NOT_FOUND;
		} else {
			from = CCB(related);
		}
	}
	if (!related && !chars) {
		irp->IoStatus.Information = FILE_OPENED;
		return open_volume(vcb, file, access, share, options);
	}

	if (!vcb->vol)
		return vcb->bad;
	if (options & FILE_OPEN_BY_FILE_ID)
		return STATUS_NOT_SUPPORTED;
	if (target && !vcb->writable)
		return STATUS_MEDIA_WRITE_PROTECTED;
	if (from && FCB(related)->kind != FCB_DIR && chars)
		return STATUS_OBJECT_PATH_NOT_FOUND;
	if (access & MAXIMUM_ALLOWED) {
		if (vcb->writable)
			all_access = FILE_ALL_ACCESS;
		access = (access & ~MAXIMUM_ALLOWED) | all_access;
		state->PreviouslyGrantedAccess |= all_access;
		state->RemainingDesiredAccess &= ~(MAXIMUM_ALLOWED | all_access);
	}
	if (chars > 1 && name[chars - 1] == L'\\') {
		chars--;
		must_be_dir = TRUE;
	}
	status = check_path(name, chars, from != NULL);
	if (!NT_SUCCESS(status))
		return status;
	if (target) {			/* ouvrir ce qui precede le dernier nom */
		if (!chars || must_be_dir)
			return STATUS_OBJECT_NAME_INVALID;
		for (last = chars; last && name[last - 1] != L'\\'; last--)
			;
		chars = last > 1 ? last - 1 : last;
	}

	job = fsd_alloc(sizeof(*job));
	if (!job)
		return STATUS_INSUFFICIENT_RESOURCES;
	job->vcb = vcb;
	job->start = from ? FCB(related)->st.ino : vcb->info.root_ino;
	job->name = name;
	job->chars = chars;
	job->exact = !!(sp->Flags & SL_CASE_SENSITIVE);
	job->open_link = !!(options & FILE_OPEN_REPARSE_POINT);
	job->path_chars = from ? from->name->path.Length / sizeof(WCHAR) : 1;
	/* un nom trouve a la longueur du nom demande : la place est connue */
	job->path = fsd_alloc((job->path_chars + chars + 2) * sizeof(WCHAR));
	if (!job->path) {
		status = STATUS_INSUFFICIENT_RESOURCES;
	} else if (job->path_chars + chars + 1 > MAXUSHORT / sizeof(WCHAR)) {
		status = STATUS_NAME_TOO_LONG;
	} else {
		if (from)
			RtlCopyMemory(job->path, from->name->path.Buffer,
				      from->name->path.Length);
		else
			job->path[0] = L'\\';
		if (from && !chars) {	/* rouvrir le meme fichier par le meme nom */
			job->len = from->name->len;
			RtlCopyMemory(job->utf8, from->name->utf8, job->len);
		}
		/* le lien lui-meme, rouvert depuis son propre objet */
		if (from && !chars && FCB(related)->kind == FCB_LINK)
			job->open_link = TRUE;
		status = open_file(vcb, job, irp, from, access, must_be_dir);
		if (NT_SUCCESS(status) && status != STATUS_REPARSE && target)
			status = finish_target(vcb, irp, file, last);
		if (job->ip)
			core_run(do_forget, job->ip);
	}
	if (job->link)
		ExFreePoolWithTag(job->link, TAG_FSD);
	fsd_free(job->path);
	fsd_free(job);
	return status;
}

NTSTATUS
fsd_create(PDEVICE_OBJECT dev, PIRP irp, BOOLEAN *sent)
{
	struct vcb	*vcb = dev->DeviceExtension;
	NTSTATUS	status;

	UNREFERENCED_PARAMETER(sent);
	if (dev == global.device) {
		irp->IoStatus.Information = FILE_OPENED;
		return STATUS_SUCCESS;
	}
	status = check_volume(vcb);
	if (NT_SUCCESS(status)) {
		ExAcquireResourceExclusiveLite(&vcb->lock, TRUE);
		if (vcb->flags & VCB_DISMOUNTED)
			status = STATUS_VOLUME_DISMOUNTED;
		else
			status = do_create(vcb, irp);
		ExReleaseResourceLite(&vcb->lock);
	}
	if (status == STATUS_VOLUME_DISMOUNTED) {
		/* un autre disque a pris la place : Windows recommence avec lui */
		if (vcb->vpb->RealDevice->Vpb != vcb->vpb &&
		    !SP(irp)->FileObject->RelatedFileObject) {
			irp->IoStatus.Information = IO_REMOUNT;
			status = STATUS_REPARSE;
		}
		try_delete_vcb(vcb, 1);
	}
	return status;
}

static void
detach(struct fcb *fcb, struct ccb *ccb, PFILE_OBJECT file)
{
	IoRemoveShareAccess(file, &fcb->share);
	fcb->handles--;
	fcb->vcb->handles--;
	if (ccb->name)
		ccb->name->handles--;
}

/* Supprimer, ou enregistrer. Rend TRUE s'il faut journaliser sans attendre. */
static BOOLEAN
finish_writes(struct fcb *fcb, struct ccb *ccb, PFILE_OBJECT file)
{
	struct vcb	*vcb = fcb->vcb;
	BOOLEAN		now = !!(vcb->flags & VCB_HOTPLUG);

	if (!ccb->name || !vcb->writable || (vcb->flags & VCB_DISMOUNTED) || fcb->deleted)
		return FALSE;
	if (ccb->delete_on_close)
		ccb->name->deleting = TRUE;
	if (ccb->name->deleting && !ccb->name->handles) {
		delete_name(fcb, ccb->name, file);
		return now;
	}
	if (!ccb->wrote)
		return now && vcb->dirty;
	if (now) {
		ExAcquireResourceExclusiveLite(&fcb->resource, TRUE);
		flush_file(fcb);
		ExReleaseResourceLite(&fcb->resource);
	} else {
		save_times(fcb);
	}
	report(vcb, &ccb->name->path, FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE,
	       FILE_ACTION_MODIFIED);
	return now;
}

/* Derniere poignee fermee ; l'objet peut survivre pour le cache. */
NTSTATUS
fsd_cleanup(PDEVICE_OBJECT dev, PIRP irp, BOOLEAN *sent)
{
	PIO_STACK_LOCATION	sp = SP(irp);
	PFILE_OBJECT		file = sp->FileObject;
	struct vcb		*vcb = dev->DeviceExtension;
	struct fcb		*fcb = FCB(file);
	BOOLEAN			unlocked = FALSE, flush;

	UNREFERENCED_PARAMETER(sent);
	if (dev == global.device || !fcb || !CCB(file))
		return STATUS_SUCCESS;
	if (vcb->locker == file)
		FsRtlNotifyVolumeEvent(file, FSRTL_VOLUME_UNLOCK);
	ExAcquireResourceExclusiveLite(&vcb->lock, TRUE);
	if (vcb->locker == file) {
		unlock_volume(vcb);
		unlocked = TRUE;
	}
	if (fcb->kind == FCB_DIR)
		FsRtlNotifyCleanup(vcb->notify_sync, &vcb->notify, CCB(file));
	if (fcb->kind == FCB_FILE)
		FsRtlFastUnlockAll(fcb->lock, file, IoGetRequestorProcess(irp), NULL);
	detach(fcb, CCB(file), file);
	flush = finish_writes(fcb, CCB(file), file);
	if (fcb->kind == FCB_FILE)
		CcUninitializeCacheMap(file, NULL, NULL);
	file->Flags |= FO_CLEANUP_COMPLETE;
	/* un outil a ecrit sur le volume sans le verrouiller jusqu'au bout */
	if (!unlocked && fcb->kind == FCB_VOLUME && !fcb->handles &&
	    (vcb->flags & VCB_REWRITTEN))
		dismount(vcb);
	ExReleaseResourceLite(&vcb->lock);
	if (flush)
		commit(vcb, TRUE);
	return STATUS_SUCCESS;
}

void
finish_close(struct ccb *ccb)
{
	struct fcb	*fcb = ccb->fcb;
	struct vcb	*vcb = fcb->vcb;

	free_ccb(ccb);
	put_fcb(fcb);
	vcb->opens--;
}

NTSTATUS
fsd_close(PDEVICE_OBJECT dev, PIRP irp, BOOLEAN *sent)
{
	PFILE_OBJECT	file = SP(irp)->FileObject;
	struct vcb	*vcb = dev->DeviceExtension;
	struct ccb	*ccb = file->FsContext2;
	struct fcb	*fcb = file->FsContext;
	BOOLEAN		last;

	UNREFERENCED_PARAMETER(sent);
	if (dev == global.device || !fcb || !ccb)
		return STATUS_SUCCESS;
	file->FsContext2 = NULL;
	/*
	 * Le cache peut fermer un fichier au milieu d'une operation qui tient deja
	 * un verrou : ne pas attendre ici, la tache de fond s'en chargera.
	 */
	if (!ExAcquireResourceExclusiveLite(&vcb->lock, FALSE)) {
		ExAcquireFastMutex(&global.closes_lock);
		InsertTailList(&global.closes, &ccb->closing);
		ExReleaseFastMutex(&global.closes_lock);
		KeSetEvent(&global.wake, IO_NO_INCREMENT, FALSE);
		return STATUS_SUCCESS;
	}
	finish_close(ccb);
	last = !vcb->opens && (vcb->flags & VCB_DISMOUNTED);
	ExReleaseResourceLite(&vcb->lock);
	if (last)
		try_delete_vcb(vcb, 1);
	return STATUS_SUCCESS;
}
