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
	BOOLEAN			exact, open_link, want_data;
	WCHAR			*path;		/* chemin trouve, a completer */
	ULONG			path_chars;
	/* resultat */
	NTSTATUS		status;
	uint64_t		ino, parent;
	struct fcb		*fcb;		/* deja ouvert */
	struct xc_inode		*ip;		/* sinon */
	struct xc_stat		st;
	ULONG			attributes;
	struct extent		*map;
	ULONG			nr_map;
	ULONG			unparsed;	/* STATUS_REPARSE */
	char			link[XC_LINK_MAX + 1];
	struct lookup		lookup;
};

/* Emplacement de tous les blocs du fichier. */
static NTSTATUS
load_map(struct open_job *job, struct xc_inode *ip, uint64_t size)
{
	struct extent	*map = NULL, *bigger, *last;
	ULONG		nr = 0, max = 0;
	uint64_t	off = 0, len;
	int64_t		disk;
	int		error;

	while (off < size) {
		len = size - off;
		error = xc_map(ip, off, &len, &disk);
		if (error) {
			fsd_free(map);
			return core_status(error);
		}
		last = nr ? &map[nr - 1] : NULL;
		if (last && (disk == XC_HOLE ? last->disk == XC_HOLE :
			     last->disk != XC_HOLE &&
			     last->disk + (LONGLONG)last->len == disk)) {
			last->len += len;
			off += len;
			continue;
		}
		if (nr == max) {
			max = max ? max * 2 : 4;
			bigger = max <= MAXLONG / sizeof(*map) ?
					fsd_alloc(max * sizeof(*map)) : NULL;
			if (!bigger) {
				fsd_free(map);
				return STATUS_INSUFFICIENT_RESOURCES;
			}
			RtlCopyMemory(bigger, map, nr * sizeof(*map));
			fsd_free(map);
			map = bigger;
		}
		map[nr].off = off;
		map[nr].len = len;
		map[nr++].disk = disk;
		off += len;
	}
	job->map = map;
	job->nr_map = nr;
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
			error = xc_readlink(ip, job->link);
			xc_iput(ip);
			job->unparsed = (job->chars - end) * sizeof(WCHAR);
			return error ? core_status(error) : STATUS_REPARSE;
		}
		if (job->path[job->path_chars - 1] != L'\\')
			job->path[job->path_chars++] = L'\\';
		RtlCopyMemory(job->path + job->path_chars, l->found,
			      l->found_chars * sizeof(WCHAR));
		job->path_chars += l->found_chars;
		i = end;
	}
	*ipp = ip;
	return STATUS_SUCCESS;
fail:
	xc_iput(dir);
	if (xc_error(error) == XC_NOT_FOUND && !last)
		return STATUS_OBJECT_PATH_NOT_FOUND;
	return core_status(error);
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
		job->attributes = attributes_of(job->vcb, ip, &job->st, job->parent);
	if (job->want_data && (job->st.mode & XC_IFMT) == XC_IFREG &&
	    !(job->fcb && job->fcb->mapped))
		job->status = load_map(job, ip, job->st.size);
	else
		job->want_data = FALSE;
	if (job->fcb || !NT_SUCCESS(job->status))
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
	REPARSE_DATA_BUFFER	*r;
	WCHAR			*full;
	ULONG			before, len;

	if (related) {
		/* Windows part du nom complet, sans RelatedFileObject */
		before = related->path.Length;
		if (before == sizeof(WCHAR))
			before = 0;		/* racine */
		len = before + sizeof(WCHAR) + file->FileName.Length;
		if (len > MAXUSHORT - 1)
			return STATUS_NAME_TOO_LONG;
		full = ExAllocatePoolWithTag(PagedPool, len, TAG_FSD);
		if (!full)
			return STATUS_INSUFFICIENT_RESOURCES;
		RtlCopyMemory(full, related->path.Buffer, before);
		full[before / sizeof(WCHAR)] = L'\\';
		RtlCopyMemory((PUCHAR)full + before + sizeof(WCHAR),
			      file->FileName.Buffer, file->FileName.Length);
		if (file->FileName.Buffer)
			ExFreePool(file->FileName.Buffer);
		file->FileName.Buffer = full;
		file->FileName.Length = file->FileName.MaximumLength = (USHORT)len;
	}
	r = ExAllocatePoolWithTag(NonPagedPoolNx, REPARSE_MAX, TAG_FSD);
	if (!r)
		return STATUS_INSUFFICIENT_RESOURCES;
	RtlZeroMemory(r, REPARSE_MAX);
	fill_reparse(job->link, r);
	r->Reserved = (USHORT)job->unparsed;
	irp->Tail.Overlay.AuxiliaryBuffer = (PVOID)r;	/* libere par Windows */
	irp->IoStatus.Information = IO_REPARSE_TAG_SYMLINK;
	return STATUS_REPARSE;
}

static struct ccb *
new_ccb(const WCHAR *path, ULONG chars)
{
	struct ccb	*ccb = fsd_alloc(sizeof(*ccb) + chars * sizeof(WCHAR));

	if (ccb) {
		ccb->path.Buffer = (PWCH)(ccb + 1);
		ccb->path.Length = ccb->path.MaximumLength = (USHORT)(chars * sizeof(WCHAR));
		RtlCopyMemory(ccb->path.Buffer, path, chars * sizeof(WCHAR));
	}
	return ccb;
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
	ccb = new_ccb(L"", 0);
	if (!ccb)
		return STATUS_INSUFFICIENT_RESOURCES;
	status = attach(&vcb->volume, ccb, file, access, share);
	if (!NT_SUCCESS(status)) {
		fsd_free(ccb);
		return status;
	}
	file->Flags |= FO_NO_INTERMEDIATE_BUFFERING;
	return STATUS_SUCCESS;
}

static NTSTATUS
open_file(struct vcb *vcb, struct open_job *job, PIRP irp, struct ccb *related,
	  ACCESS_MASK access, BOOLEAN must_be_dir)
{
	PIO_STACK_LOCATION	sp = SP(irp);
	PFILE_OBJECT		file = sp->FileObject;
	ULONG			options = sp->Parameters.Create.Options & FILE_VALID_OPTION_FLAGS;
	ULONG			disposition = sp->Parameters.Create.Options >> 24;
	struct fcb		*fcb;
	struct ccb		*ccb;
	NTSTATUS		status;
	BOOLEAN			is_dir;

	status = core_run(do_open, job);
	if (NT_SUCCESS(status))
		status = job->status;
	if (status == STATUS_REPARSE)
		return reparse(job, irp, file, related);
	if (status == STATUS_OBJECT_NAME_NOT_FOUND && disposition != FILE_OPEN &&
	    disposition != FILE_OVERWRITE)
		return STATUS_MEDIA_WRITE_PROTECTED;	/* il faudrait le creer */
	if (!NT_SUCCESS(status))
		return status;

	fcb = job->fcb;
	if (!fcb) {
		fcb = ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(*fcb), TAG_FSD);
		status = fcb ? init_fcb(fcb, vcb,
				(job->st.mode & XC_IFMT) == XC_IFDIR ? FCB_DIR :
				(job->st.mode & XC_IFMT) == XC_IFREG ? FCB_FILE :
				(job->st.mode & XC_IFMT) == XC_IFLNK ? FCB_LINK :
				FCB_OTHER) : STATUS_INSUFFICIENT_RESOURCES;
		if (!NT_SUCCESS(status)) {
			if (fcb)
				ExFreePoolWithTag(fcb, TAG_FSD);
			return status;
		}
		fcb->ip = job->ip;
		job->ip = NULL;
		fcb->st = job->st;
		fcb->attributes = job->attributes;
		if (fcb->kind == FCB_FILE) {
			fcb->header.FileSize.QuadPart =
				fcb->header.ValidDataLength.QuadPart = fcb->st.size;
			fcb->header.AllocationSize.QuadPart =
				(fcb->st.size + vcb->info.block_size - 1) &
				~(LONGLONG)(vcb->info.block_size - 1);
		}
		InsertTailList(&vcb->fcbs, &fcb->link);
	}
	if (job->want_data && !fcb->mapped) {
		fcb->map = job->map;
		fcb->nr_map = job->nr_map;
		job->map = NULL;
		fcb->mapped = TRUE;
	}
	fcb->opens++;			/* garde jusqu'a put_fcb() */

	is_dir = fcb->kind == FCB_DIR ||
		 (fcb->kind == FCB_LINK && (fcb->attributes & FILE_ATTRIBUTE_DIRECTORY));
	ccb = NULL;
	if (disposition == FILE_CREATE)
		status = STATUS_OBJECT_NAME_COLLISION;
	else if (is_dir && (options & FILE_NON_DIRECTORY_FILE))
		status = STATUS_FILE_IS_A_DIRECTORY;
	else if (!is_dir && ((options & FILE_DIRECTORY_FILE) || must_be_dir))
		status = STATUS_NOT_A_DIRECTORY;
	else if (disposition != FILE_OPEN && disposition != FILE_OPEN_IF)
		status = STATUS_MEDIA_WRITE_PROTECTED;
	else if (access & WRITE_ACCESS)
		status = STATUS_ACCESS_DENIED;
	else if (options & FILE_DELETE_ON_CLOSE)
		status = STATUS_CANNOT_DELETE;
	else if (!(ccb = new_ccb(job->path, job->path_chars)))
		status = STATUS_INSUFFICIENT_RESOURCES;
	else
		status = attach(fcb, ccb, file, access, sp->Parameters.Create.ShareAccess);
	put_fcb(fcb);
	if (!NT_SUCCESS(status)) {
		fsd_free(ccb);
		return status;
	}
	if (fcb->kind == FCB_FILE && !(options & FILE_NO_INTERMEDIATE_BUFFERING))
		file->Flags |= FO_CACHE_SUPPORTED;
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
	BOOLEAN			must_be_dir = FALSE;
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
	if (!related && !chars)
		return open_volume(vcb, file, access, share, options);

	if (!vcb->vol)
		return vcb->bad;
	if (options & FILE_OPEN_BY_FILE_ID)
		return STATUS_NOT_SUPPORTED;
	if (sp->Flags & SL_OPEN_TARGET_DIRECTORY)
		return STATUS_MEDIA_WRITE_PROTECTED;	/* renommage */
	if (from && FCB(related)->kind != FCB_DIR && chars)
		return STATUS_OBJECT_PATH_NOT_FOUND;
	if (access & MAXIMUM_ALLOWED) {
		access = (access & ~MAXIMUM_ALLOWED) | FILE_GENERIC_READ |
			 FILE_GENERIC_EXECUTE;
		state->PreviouslyGrantedAccess |= FILE_GENERIC_READ | FILE_GENERIC_EXECUTE;
		state->RemainingDesiredAccess &= ~(MAXIMUM_ALLOWED | FILE_GENERIC_READ |
						   FILE_GENERIC_EXECUTE);
	}
	if (chars > 1 && name[chars - 1] == L'\\') {
		chars--;
		must_be_dir = TRUE;
	}
	status = check_path(name, chars, from != NULL);
	if (!NT_SUCCESS(status))
		return status;

	job = fsd_alloc(sizeof(*job));
	if (!job)
		return STATUS_INSUFFICIENT_RESOURCES;
	job->vcb = vcb;
	job->start = from ? FCB(related)->st.ino : vcb->info.root_ino;
	job->name = name;
	job->chars = chars;
	job->exact = !!(sp->Flags & SL_CASE_SENSITIVE);
	job->open_link = !!(options & FILE_OPEN_REPARSE_POINT);
	job->want_data = !!(access & (FILE_READ_DATA | FILE_EXECUTE));
	job->path_chars = from ? from->path.Length / sizeof(WCHAR) : 1;
	/* un nom trouve a la longueur du nom demande : la place est connue */
	job->path = fsd_alloc((job->path_chars + chars + 2) * sizeof(WCHAR));
	if (!job->path) {
		status = STATUS_INSUFFICIENT_RESOURCES;
	} else if (job->path_chars + chars + 1 > MAXUSHORT / sizeof(WCHAR)) {
		status = STATUS_NAME_TOO_LONG;
	} else {
		if (from)
			RtlCopyMemory(job->path, from->path.Buffer, from->path.Length);
		else
			job->path[0] = L'\\';
		/* le lien lui-meme, rouvert depuis son propre objet */
		if (from && !chars && FCB(related)->kind == FCB_LINK)
			job->open_link = TRUE;
		status = open_file(vcb, job, irp, from, access, must_be_dir);
		if (job->ip)
			core_run(do_forget, job->ip);
	}
	fsd_free(job->map);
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
	if (status == STATUS_SUCCESS) {
		irp->IoStatus.Information = FILE_OPENED;
	} else if (status == STATUS_VOLUME_DISMOUNTED) {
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

/* Derniere poignee fermee ; l'objet peut survivre pour le cache. */
NTSTATUS
fsd_cleanup(PDEVICE_OBJECT dev, PIRP irp, BOOLEAN *sent)
{
	PIO_STACK_LOCATION	sp = SP(irp);
	PFILE_OBJECT		file = sp->FileObject;
	struct vcb		*vcb = dev->DeviceExtension;
	struct fcb		*fcb = FCB(file);
	BOOLEAN			unlocked = FALSE;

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
	if (fcb->kind == FCB_FILE) {
		FsRtlFastUnlockAll(fcb->lock, file, IoGetRequestorProcess(irp), NULL);
		CcUninitializeCacheMap(file, NULL, NULL);
	}
	IoRemoveShareAccess(file, &fcb->share);
	fcb->handles--;
	vcb->handles--;
	file->Flags |= FO_CLEANUP_COMPLETE;
	/* un outil a ecrit sur le volume sans le verrouiller jusqu'au bout */
	if (!unlocked && fcb->kind == FCB_VOLUME && !fcb->handles &&
	    (vcb->flags & VCB_REWRITTEN))
		dismount(vcb);
	ExReleaseResourceLite(&vcb->lock);
	return STATUS_SUCCESS;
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
	fsd_free(ccb->pattern.Buffer);
	fsd_free(ccb);
	file->FsContext2 = NULL;
	ExAcquireResourceExclusiveLite(&vcb->lock, TRUE);
	put_fcb(fcb);
	vcb->opens--;
	last = !vcb->opens && (vcb->flags & VCB_DISMOUNTED);
	ExReleaseResourceLite(&vcb->lock);
	if (last)
		try_delete_vcb(vcb, 1);
	return STATUS_SUCCESS;
}
