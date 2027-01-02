// SPDX-License-Identifier: GPL-2.0
/* Directory listings. */
#include "fsd.h"

#define BATCH_BYTES	32768U
#define MAX_OUTPUT	(256U << 10)

struct dir_entry {		/* in the batch, aligned to 8 bytes */
	uint64_t	ino, pos;
	ULONG		len;
	char		name[];
};

struct dir_job {
	struct fcb	*fcb;
	struct ccb	*ccb;
	FILE_INFORMATION_CLASS class;
	ULONG		head;		/* size of an entry without its name */
	BOOLEAN		single;
	/* batch of names that were read */
	PUCHAR		batch;
	ULONG		batch_used, batch_nr, batch_max;
	/* reply */
	PUCHAR		out;
	ULONG		out_max, out_used, last;
	ULONG		nr;
	NTSTATUS	status;
	ULONG		tag;
	WCHAR		upper[NAME_CHARS];
	WCHAR		wide[NAME_CHARS];
	struct lookup	lookup;
};

static int
collect(void *ctx, const char *name, unsigned int len, uint64_t ino, uint64_t pos)
{
	struct dir_job		*job = ctx;
	struct dir_entry	*e = (PVOID)(job->batch + job->batch_used);
	ULONG			size = (FIELD_OFFSET(struct dir_entry, name) + len + 7) & ~7U;

	if (job->batch_nr == job->batch_max || size > BATCH_BYTES - job->batch_used)
		return 0;
	e->ino = ino;
	e->pos = pos;
	e->len = len;
	RtlCopyMemory(e->name, name, len);
	job->batch_used += size;
	job->batch_nr++;
	return 1;
}

static ULONG
head_size(FILE_INFORMATION_CLASS class)
{
	switch ((int)class) {
	case FileDirectoryInformation:
		return FIELD_OFFSET(FILE_DIRECTORY_INFORMATION, FileName);
	case FileFullDirectoryInformation:
		return FIELD_OFFSET(FILE_FULL_DIR_INFORMATION, FileName);
	case FileIdFullDirectoryInformation:
		return FIELD_OFFSET(FILE_ID_FULL_DIR_INFORMATION, FileName);
	case FileBothDirectoryInformation:
		return FIELD_OFFSET(FILE_BOTH_DIR_INFORMATION, FileName);
	case FileIdBothDirectoryInformation:
		return FIELD_OFFSET(FILE_ID_BOTH_DIR_INFORMATION, FileName);
	case FileNamesInformation:
		return FIELD_OFFSET(FILE_NAMES_INFORMATION, FileName);
	default:
		return 0;
	}
}

/* Returns FALSE if the reply is full. */
static BOOLEAN
put_entry(struct dir_job *job, const WCHAR *name, ULONG chars, uint64_t ino,
	  const struct xc_stat *st, ULONG attributes)
{
	ULONG				at = (job->out_used + 7) & ~7U;
	ULONG				bytes = chars * sizeof(WCHAR), fits = bytes;
	FILE_BOTH_DIR_INFORMATION	*d = (PVOID)(job->out + at);
	FILE_BASIC_INFORMATION		b;

	if (at > job->out_max || job->out_max - at < job->head + bytes) {
		if (job->nr)
			return FALSE;
		/* the first name is truncated rather than lost */
		if (job->out_max < job->head) {
			job->status = STATUS_BUFFER_OVERFLOW;
			return FALSE;
		}
		fits = (job->out_max - job->head) & ~1U;
		job->status = STATUS_BUFFER_OVERFLOW;
	}
	RtlZeroMemory(d, job->head);
	if (job->class == FileNamesInformation) {
		((FILE_NAMES_INFORMATION *)d)->FileNameLength = bytes;
	} else {
		/*
		 * start common to all the other classes; EaSize and the short names stay
		 * zero
		 */
		fill_basic(st, attributes, &b);
		d->CreationTime = b.CreationTime;
		d->LastAccessTime = b.LastAccessTime;
		d->LastWriteTime = b.LastWriteTime;
		d->ChangeTime = b.ChangeTime;
		d->EndOfFile.QuadPart = file_size(st);
		d->AllocationSize.QuadPart = file_allocated(st);
		d->FileAttributes = attributes;
		d->FileNameLength = bytes;
		/* for a link, EaSize holds its kind */
		if (job->class != FileDirectoryInformation &&
		    (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
			d->EaSize = job->tag;
		if (job->class == FileIdBothDirectoryInformation)
			((FILE_ID_BOTH_DIR_INFORMATION *)d)->FileId.QuadPart = ino;
		else if (job->class == FileIdFullDirectoryInformation)
			((FILE_ID_FULL_DIR_INFORMATION *)d)->FileId.QuadPart = ino;
	}
	RtlCopyMemory((PUCHAR)d + job->head, name, fits);
	if (job->nr)
		*(PULONG)(job->out + job->last) = at - job->last;
	job->last = at;
	job->out_used = at + job->head + fits;
	job->nr++;
	return TRUE;
}

static BOOLEAN
matches(struct dir_job *job, const WCHAR *name, ULONG chars)
{
	UNICODE_STRING	upper = { (USHORT)(chars * sizeof(WCHAR)),
				  (USHORT)(chars * sizeof(WCHAR)), job->upper };
	ULONG		i;

	if (!job->ccb->pattern.Length)
		return TRUE;
	for (i = 0; i < chars; i++)
		job->upper[i] = RtlUpcaseUnicodeChar(name[i]);
	/* already in upper case on both sides */
	return FsRtlIsNameInExpression(&job->ccb->pattern, &upper, FALSE, NULL);
}

/* A damaged file must not hide the rest of the directory. */
static ULONG
get_stat(struct dir_job *job, uint64_t ino, struct xc_stat *st)
{
	struct xc_inode	*ip;
	struct fcb	*fcb;
	ULONG		attributes;

	fcb = find_fcb(job->fcb->vcb, ino);
	if (fcb && fcb->ip) {		/* with what is still in the cache */
		*st = fcb->st;
		job->tag = fcb->tag;
		return fcb->attributes;
	}
	if (xc_iget(job->fcb->vcb->vol, ino, &ip)) {
		RtlZeroMemory(st, sizeof(*st));
		st->mode = XC_IFREG;
		return FILE_ATTRIBUTE_NORMAL;
	}
	xc_getattr(ip, st);
	attributes = attributes_of(job->fcb->vcb, ip, st, job->fcb->st.ino, &job->tag);
	xc_iput(ip);
	return attributes;
}

static void
do_list(void *arg)
{
	struct dir_job		*job = arg;
	struct ccb		*ccb = job->ccb;
	BOOLEAN			root = job->fcb->st.ino == job->fcb->vcb->info.root_ino;
	struct dir_entry	*e;
	struct xc_stat		st;
	uint64_t		pos;
	ULONG			i, at, chars, attributes;
	int			error, eof;

	if (!job->fcb->ip) {
		job->status = STATUS_VOLUME_DISMOUNTED;
		return;
	}
	if (ccb->single) {			/* an exact name, without wildcards */
		if (ccb->eof)
			return;
		ccb->eof = TRUE;
		error = lookup_name(&job->lookup);
		if (error) {
			if (xc_error(error) == XC_NO_MEMORY)
				ccb->eof = FALSE;
			if (xc_error(error) != XC_NOT_FOUND)
				job->status = core_status(error);
			return;
		}
		attributes = get_stat(job, job->lookup.ino, &st);
		if (krt_refused()) {
			ccb->eof = FALSE;
			job->status = STATUS_INSUFFICIENT_RESOURCES;
			return;
		}
		put_entry(job, job->lookup.found, job->lookup.found_chars,
			  job->lookup.ino, &st, attributes);
		return;
	}

	while (!ccb->eof) {
		job->batch_used = job->batch_nr = 0;
		pos = ccb->pos;
		error = xc_readdir(job->fcb->ip, &pos, &eof, collect, job);
		if (error) {
			if (!job->nr)
				job->status = core_status(error);
			return;
		}
		for (i = at = 0; i < job->batch_nr; i++) {
			e = (PVOID)(job->batch + at);
			at += (FIELD_OFFSET(struct dir_entry, name) + e->len + 7) & ~7U;
			ccb->pos = e->pos;	/* to resume here if it is full */
			if (root && e->name[0] == '.' &&
			    (e->len == 1 || (e->len == 2 && e->name[1] == '.')))
				continue;
			chars = name_to_utf16(e->name, e->len, job->wide);
			if (!matches(job, job->wide, chars))
				continue;
			attributes = job->class == FileNamesInformation && !ccb->no_links ? 0 :
					get_stat(job, e->ino, &st);
			if (krt_refused()) {		/* the rest later */
				if (!job->nr)
					job->status = STATUS_INSUFFICIENT_RESOURCES;
				return;
			}
			if (ccb->no_links && (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
				continue;
			if (!put_entry(job, job->wide, chars, e->ino, &st, attributes))
				return;
			if (job->single || job->status == STATUS_BUFFER_OVERFLOW) {
				if (i + 1 < job->batch_nr)
					ccb->pos = ((struct dir_entry *)
						    (job->batch + at))->pos;
				else
					ccb->pos = pos, ccb->eof = !!eof;
				return;
			}
		}
		ccb->pos = pos;
		ccb->eof = !!eof;
	}
}

static NTSTATUS
set_pattern(struct ccb *ccb, PUNICODE_STRING name)
{
	ULONG	i;

	fsd_free(ccb->pattern.Buffer);
	RtlZeroMemory(&ccb->pattern, sizeof(ccb->pattern));
	ccb->single = FALSE;
	if (!name || !name->Length || (name->Length == 2 && name->Buffer[0] == L'*'))
		return STATUS_SUCCESS;
	ccb->pattern.Buffer = fsd_alloc(name->Length);
	if (!ccb->pattern.Buffer)
		return STATUS_INSUFFICIENT_RESOURCES;
	ccb->pattern.Length = ccb->pattern.MaximumLength = name->Length;
	for (i = 0; i < name->Length / sizeof(WCHAR); i++)
		ccb->pattern.Buffer[i] = RtlUpcaseUnicodeChar(name->Buffer[i]);
	ccb->single = !FsRtlDoesNameContainWildCards(name);
	return STATUS_SUCCESS;
}

static NTSTATUS
list_directory(PIRP irp, PIO_STACK_LOCATION sp)
{
	struct fcb	*fcb = FCB(sp->FileObject);
	struct ccb	*ccb = CCB(sp->FileObject);
	PUNICODE_STRING	name = sp->Parameters.QueryDirectory.FileName;
	ULONG		len = sp->Parameters.QueryDirectory.Length, head;
	struct dir_job	*job;
	BOOLEAN		first;
	NTSTATUS	status;
	PVOID		user;

	head = head_size(sp->Parameters.QueryDirectory.FileInformationClass);
	if (!head)
		return STATUS_INVALID_INFO_CLASS;
	if (len < head)
		return STATUS_INFO_LENGTH_MISMATCH;
	len = min(len, MAX_OUTPUT);

	job = fsd_alloc(sizeof(*job) + BATCH_BYTES + len);
	if (!job)
		return STATUS_INSUFFICIENT_RESOURCES;
	job->batch = (PUCHAR)(job + 1);
	job->batch = (PUCHAR)(((ULONG_PTR)job->batch + 7) & ~(ULONG_PTR)7);
	job->out = job->batch + BATCH_BYTES;
	job->out_max = len;
	job->fcb = fcb;
	job->ccb = ccb;
	job->class = sp->Parameters.QueryDirectory.FileInformationClass;
	job->head = head;
	job->single = !!(sp->Flags & SL_RETURN_SINGLE_ENTRY);
	job->batch_max = job->single && !ccb->pattern.Length ? 4 : len / (head + 2) + 4;

	ExAcquireResourceSharedLite(&fcb->vcb->lock, TRUE);	/* find_fcb() */
	/* two reads of the same directory by the same object: one after the other */
	ExAcquireResourceExclusiveLite(&fcb->resource, TRUE);
	first = !ccb->started;
	status = STATUS_SUCCESS;
	if (first) {
		status = set_pattern(ccb, name);
		ccb->started = NT_SUCCESS(status);
		/* on FAT32, it expects none, and would follow them, in circles or to another disk */
		ccb->no_links = optimizes(irp);
	}
	if (NT_SUCCESS(status)) {
		if (sp->Flags & SL_RESTART_SCAN) {
			ccb->pos = 0;
			ccb->eof = FALSE;
		}
		job->lookup.vcb = fcb->vcb;
		job->lookup.dir = fcb->ip;
		job->lookup.dir_ino = fcb->st.ino;
		job->lookup.name = ccb->pattern.Buffer;
		job->lookup.chars = ccb->pattern.Length / sizeof(WCHAR);
		/* the exact name first: pattern is in upper case */
		if (ccb->single && name && name->Length == ccb->pattern.Length)
			job->lookup.name = name->Buffer;
		status = core_run(do_list, job);
	}
	ExReleaseResourceLite(&fcb->resource);
	ExReleaseResourceLite(&fcb->vcb->lock);

	if (NT_SUCCESS(status))
		status = job->status;
	if (first && status == STATUS_INSUFFICIENT_RESOURCES)
		ccb->started = FALSE;
	if (NT_SUCCESS(status) && !job->nr)
		status = first ? STATUS_NO_SUCH_FILE : STATUS_NO_MORE_FILES;
	if (job->nr && (NT_SUCCESS(status) || status == STATUS_BUFFER_OVERFLOW)) {
		user = irp->MdlAddress ?
			MmGetSystemAddressForMdlSafe(irp->MdlAddress, NormalPagePriority |
						     MdlMappingNoExecute) :
			irp->UserBuffer;
		if (!user) {
			status = STATUS_INSUFFICIENT_RESOURCES;
		} else {
			__try {
				if (!irp->MdlAddress && irp->RequestorMode != KernelMode)
					ProbeForWrite(user, job->out_used, 1);
				RtlCopyMemory(user, job->out, job->out_used);
				irp->IoStatus.Information = job->out_used;
			} __except (EXCEPTION_EXECUTE_HANDLER) {
				status = STATUS_INVALID_USER_BUFFER;
			}
		}
	}
	fsd_free(job);
	return status;
}

NTSTATUS
fsd_directory(PDEVICE_OBJECT dev, PIRP irp, BOOLEAN *sent)
{
	PIO_STACK_LOCATION	sp = SP(irp);
	struct vcb		*vcb = dev->DeviceExtension;
	NTSTATUS		status;

	if (dev == global.device || !FCB(sp->FileObject) || !CCB(sp->FileObject) ||
	    FCB(sp->FileObject)->kind != FCB_DIR)
		return STATUS_INVALID_PARAMETER;
	status = check_volume(vcb);
	if (!NT_SUCCESS(status))
		return status;
	switch (sp->MinorFunction) {
	case IRP_MN_QUERY_DIRECTORY:
		return list_directory(irp, sp);
	case IRP_MN_NOTIFY_CHANGE_DIRECTORY:
		*sent = TRUE;
		ExAcquireResourceSharedLite(&vcb->lock, TRUE);
		FsRtlNotifyFullChangeDirectory(vcb->notify_sync, &vcb->notify,
			CCB(sp->FileObject), (PSTRING)&CCB(sp->FileObject)->name->path,
			!!(sp->Flags & SL_WATCH_TREE), FALSE,
			sp->Parameters.NotifyDirectory.CompletionFilter, irp, NULL, NULL);
		ExReleaseResourceLite(&vcb->lock);
		return STATUS_PENDING;
	default:
		return STATUS_INVALID_DEVICE_REQUEST;
	}
}
