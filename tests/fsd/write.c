// SPDX-License-Identifier: GPL-2.0
/*
 * fsd_test.exe xfsfsd.sys image ecrire operations trace [sector] [externe]
 *
 * Runs the operations of tests/fsd_write.py with the requests Windows would send. Between
 * them, the cache writes some of its pages whenever it wants.
 */
#include "test.h"
#include "../../driver/xfsfsd_ioctl.h"

#define ANY	7		/* all kinds of sharing */

/* once the disk has refused writes, only the structure and what was safe before are known */
#define check(ok, what)	check((ok) || disk.flaky, what)

static UCHAR	data[4 << 20];
static ULONG	line, moves;
static BOOLEAN	quiet, hungry;		/* hungry: Windows often has no memory left */

/* Content: byte o of the file is (seed + o / 509) & 255. */
static void fill(ULONGLONG off, ULONG len, ULONG seed)
{
	ULONG	i;

	for (i = 0; i < len; i++)
		data[i] = (UCHAR)(seed + (off + i) / 509);
}

static NTSTATUS write_at(struct open *o, PVOID buf, ULONG len, LONGLONG off, BOOLEAN direct)
{
	PIRP			irp = new_irp(IRP_MJ_WRITE, 0, &o->file);
	PIO_STACK_LOCATION	sp = IoGetNextIrpStackLocation(irp);
	NTSTATUS		s;

	irp->UserBuffer = buf;
	irp->Flags = direct ? IRP_NOCACHE : 0;
	sp->Parameters.Write.Length = len;
	sp->Parameters.Write.ByteOffset.QuadPart = off;
	s = send(o->vpb->DeviceObject, irp);
	check(!NT_SUCCESS(s) || irp->IoStatus.Information == len, "longueur ecrite");
	free_irp(irp);
	return s;
}

/* As the file sharing of Windows: the place first, then the data, and the end later. */
static NTSTATUS write_begin(struct open *o, const void *buf, ULONG len, LONGLONG off, PMDL *mdl)
{
	PIRP			irp = new_irp(IRP_MJ_WRITE, IRP_MN_MDL, &o->file);
	PIO_STACK_LOCATION	sp = IoGetNextIrpStackLocation(irp);
	NTSTATUS		s;

	sp->Parameters.Write.Length = len;
	sp->Parameters.Write.ByteOffset.QuadPart = off;
	s = send(o->vpb->DeviceObject, irp);
	*mdl = irp->MdlAddress;
	irp->MdlAddress = NULL;
	check(!NT_SUCCESS(s) || (*mdl && irp->IoStatus.Information == len), "longueur preparee");
	if (NT_SUCCESS(s))
		memcpy((PUCHAR)(*mdl)->StartVa + (*mdl)->ByteOffset, buf, len);
	free_irp(irp);
	return s;
}

static NTSTATUS write_end(struct open *o, ULONG len, LONGLONG off, PMDL mdl)
{
	PIRP			irp = new_irp(IRP_MJ_WRITE, IRP_MN_MDL | IRP_MN_COMPLETE, &o->file);
	PIO_STACK_LOCATION	sp = IoGetNextIrpStackLocation(irp);
	NTSTATUS		s;

	check(!fsd->FastIoDispatch->MdlWriteComplete(&o->file, &sp->Parameters.Write.ByteOffset, mdl, o->vpb->DeviceObject),
	      "fin d'une ecriture en deux temps, sans controle");
	irp->MdlAddress = mdl;
	sp->Parameters.Write.Length = len;
	sp->Parameters.Write.ByteOffset.QuadPart = off;
	s = send(o->vpb->DeviceObject, irp);
	check(!irp->MdlAddress, "MDL rendu");
	free_irp(irp);
	return s;
}

static NTSTATUS set(struct open *o, int class, PVOID buf, ULONG len, struct open *target, BOOLEAN replace)
{
	PIRP			irp = new_irp(IRP_MJ_SET_INFORMATION, 0, &o->file);
	PIO_STACK_LOCATION	sp = IoGetNextIrpStackLocation(irp);
	NTSTATUS		s;

	irp->AssociatedIrp.SystemBuffer = buf;
	sp->Parameters.SetFile.Length = len;
	sp->Parameters.SetFile.FileInformationClass = class;
	sp->Parameters.SetFile.FileObject = target ? &target->file : NULL;
	sp->Parameters.SetFile.ReplaceIfExists = replace;
	if (mapping) {		/* Windows holds the file meanwhile, as no callback says otherwise */
		irp->Flags = IRP_PAGING_IO | IRP_SYNCHRONOUS_PAGING_IO;
		my_KeEnterCriticalRegion();
		my_ExAcquireResourceExclusiveLite(((FSRTL_COMMON_FCB_HEADER *)o->file.FsContext)->Resource, TRUE);
	}
	s = send(o->vpb->DeviceObject, irp);
	if (mapping) {
		my_ExReleaseResourceLite(((FSRTL_COMMON_FCB_HEADER *)o->file.FsContext)->Resource);
		my_KeLeaveCriticalRegion();
	}
	free_irp(irp);
	return s;
}

static NTSTATUS set_label(struct open *o, const char *label)
{
	PIRP			irp = new_irp(IRP_MJ_SET_VOLUME_INFORMATION, 0, &o->file);
	PIO_STACK_LOCATION	sp = IoGetNextIrpStackLocation(irp);
	union {
		FILE_FS_LABEL_INFORMATION	l;
		UCHAR				room[100];
	}			buf;
	ULONG			i;
	NTSTATUS		s;

	for (i = 0; label[i]; i++)
		buf.l.VolumeLabel[i] = label[i];
	buf.l.VolumeLabelLength = i * sizeof(WCHAR);
	irp->AssociatedIrp.SystemBuffer = &buf;
	sp->Parameters.SetVolume.Length = FIELD_OFFSET(FILE_FS_LABEL_INFORMATION, VolumeLabel) + i * sizeof(WCHAR);
	sp->Parameters.SetVolume.FsInformationClass = FileFsLabelInformation;
	s = send(o->vpb->DeviceObject, irp);
	check(!NT_SUCCESS(s) || (o->vpb->VolumeLabelLength == i * sizeof(WCHAR) &&
	      !memcmp(o->vpb->VolumeLabel, buf.l.VolumeLabel, i * sizeof(WCHAR))), "etiquette du volume");
	free_irp(irp);
	return s;
}

static NTSTATUS flush(struct open *o)
{
	PIRP		irp = new_irp(IRP_MJ_FLUSH_BUFFERS, 0, &o->file);
	NTSTATUS	s = send(o->vpb->DeviceObject, irp);

	free_irp(irp);
	return s;
}

static NTSTATUS set_reparse(struct open *o, PVOID buf, ULONG len, ULONG code)
{
	PIRP			irp = new_irp(IRP_MJ_FILE_SYSTEM_CONTROL, IRP_MN_USER_FS_REQUEST, &o->file);
	PIO_STACK_LOCATION	sp = IoGetNextIrpStackLocation(irp);
	NTSTATUS		s;

	irp->AssociatedIrp.SystemBuffer = buf;
	sp->Parameters.FileSystemControl.FsControlCode = code;
	sp->Parameters.FileSystemControl.InputBufferLength = len;
	s = send(o->vpb->DeviceObject, irp);
	free_irp(irp);
	return s;
}

/* "a/b" becomes "\a\b" */
static WCHAR *widen(const char *path, WCHAR *out)
{
	WCHAR	*w = out;

	*w++ = L'\\';
	for (; *path; path++)
		*w++ = *path == '/' ? L'\\' : (WCHAR)(UCHAR)*path;
	*w = 0;
	return out;
}

static LONGLONG size_of(const char *path);
static BOOLEAN	full;		/* the disk has already been full */
BOOLEAN	names_kept;
static BOOLEAN	read_only_kept;		/* attributes refused on a full disk */

static NTSTATUS through_link(struct open *o, NTSTATUS s)
{
	if (s != STATUS_REPARSE || !names_kept)
		return s;
	if (o->reparse)
		unpool(o->reparse);
	return STATUS_OBJECT_PATH_NOT_FOUND;
}

static NTSTATUS open_as(struct open *o, const char *path, ACCESS_MASK access, ULONG disposition, ULONG options)
{
	static WCHAR	w[5000];


	widen(path, w);
	return through_link(o, open_at(o, NULL, w, (ULONG)wcslen(w), access, ANY, disposition, options, 0));
}

static NTSTATUS rename_link(const char *from, const char *to, BOOLEAN replace, int class)
{
	static WCHAR	w[5000];
	static union { FILE_RENAME_INFORMATION r; UCHAR room[11000]; } u;
	struct open	o, dir;
	NTSTATUS	s;
	BOOLEAN		same;
	const char	*a = strrchr(from, '/'), *b = strrchr(to, '/');

	/* in the same directory, Windows only gives the new name */
	same = (a ? a - from : 0) == (b ? b - to : 0) && !memcmp(from, to, a ? a - from : 0);
	s = open_as(&o, from, DELETE | FILE_READ_ATTRIBUTES, FILE_OPEN, FILE_OPEN_REPARSE_POINT);
	if (!NT_SUCCESS(s))
		return s;
	widen(to, w);
	if (same && rnd(2)) {
		WCHAR	*name = wcsrchr(w, L'\\') + 1;

		u.r.FileNameLength = (ULONG)wcslen(name) * 2;
		memcpy(u.r.FileName, name, u.r.FileNameLength);
		s = set(&o, class, &u, FIELD_OFFSET(FILE_RENAME_INFORMATION, FileName) + u.r.FileNameLength, NULL, replace);
	} else {
		s = open_at(&dir, NULL, w, (ULONG)wcslen(w), FILE_ADD_FILE, ANY, FILE_OPEN, 0, SL_OPEN_TARGET_DIRECTORY);
		s = through_link(&dir, s);
		if (s == STATUS_REPARSE) {		/* the directory is a link */
			WCHAR	*real = dir.reparse;

			s = open_at(&dir, NULL, real, (ULONG)wcslen(real), FILE_ADD_FILE, ANY, FILE_OPEN, 0, SL_OPEN_TARGET_DIRECTORY);
			check(s == STATUS_SUCCESS, "dossier d'arrivee par un lien");
			unpool(real);
		}
		if (NT_SUCCESS(s)) {
			check(dir.info == FILE_EXISTS || dir.info == FILE_DOES_NOT_EXIST, "dossier d'arrivee");
			u.r.FileNameLength = (ULONG)wcslen(w) * 2;
			memcpy(u.r.FileName, w, u.r.FileNameLength);
			s = set(&o, class, &u, FIELD_OFFSET(FILE_RENAME_INFORMATION, FileName) + u.r.FileNameLength, &dir, replace);
			close(&dir);
		}
	}
	close(&o);
	return s;
}

/* two directories go below each other at the same time: everything is open before the first move */
static NTSTATUS cross(const char *a, const char *b)
{
	static union { FILE_RENAME_INFORMATION r; UCHAR room[600]; } u;
	struct open	o[2], dir[2];
	static WCHAR	w[2][200];
	const char	*from[2] = { a, b };
	char		to[200];
	NTSTATUS	s, t;
	int		i;

	for (i = 0; i < 2; i++) {
		s = open_as(&o[i], from[i], DELETE | FILE_READ_ATTRIBUTES, FILE_OPEN, FILE_OPEN_REPARSE_POINT);
		if (!NT_SUCCESS(s))
			return s;
	}
	for (i = 0; i < 2; i++) {
		strcpy(to, from[!i]);
		strcat(to, "/croise");
		widen(to, w[i]);
		s = open_at(&dir[i], NULL, w[i], (ULONG)wcslen(w[i]), FILE_ADD_FILE, ANY, FILE_OPEN, 0, SL_OPEN_TARGET_DIRECTORY);
		if (!NT_SUCCESS(s))
			return s;
	}
	for (i = 0; i < 2; i++) {
		u.r.FileNameLength = (ULONG)wcslen(w[i]) * 2;
		memcpy(u.r.FileName, w[i], u.r.FileNameLength);
		t = set(&o[i], FileRenameInformation, &u, FIELD_OFFSET(FILE_RENAME_INFORMATION, FileName) + u.r.FileNameLength, &dir[i], TRUE);
		host_printf("# croise %d : %x\n", i, t);
		if (i)
			check(!NT_SUCCESS(t), "deplacement croise accepte");
		else
			s = t;
	}
	for (i = 0; i < 2; i++) {
		close(&dir[i]);
		close(&o[i]);
	}
	return s;
}

/* mode: d (request), c (on close), h (another handle stays open) */
static NTSTATUS delete_file(const char *path, char mode)
{
	FILE_DISPOSITION_INFORMATION	d = { TRUE };
	struct open	o, other, third;
	NTSTATUS	s;

	if (mode == 'h') {
		s = open_as(&other, path, FILE_READ_ATTRIBUTES, FILE_OPEN, FILE_OPEN_REPARSE_POINT);
		if (!NT_SUCCESS(s))
			return s;
	}
	if (mode == 'r') {			/* opened again through its own object, without a name */
		s = open_as(&other, path, FILE_READ_ATTRIBUTES, FILE_OPEN, FILE_OPEN_REPARSE_POINT);
		if (!NT_SUCCESS(s))
			return s;
		s = open_at(&o, &other, NULL, 0, DELETE, ANY, FILE_OPEN, FILE_OPEN_REPARSE_POINT, 0);
		close(&other);
	} else {
		s = open_as(&o, path, DELETE, FILE_OPEN, FILE_OPEN_REPARSE_POINT | (mode == 'c' ? FILE_DELETE_ON_CLOSE : 0));
	}
	if (NT_SUCCESS(s) && mode != 'c')
		s = set(&o, FileDispositionInformation, &d, sizeof(d), NULL, FALSE);
	if (o.file.FsContext)
		close(&o);
	if (mode == 'o')			/* the caller has it open too */
		return s;
	if (mode == 'h') {
		NTSTATUS	pending = open_as(&third, path, FILE_READ_ATTRIBUTES, FILE_OPEN, FILE_OPEN_REPARSE_POINT);

		check(pending == STATUS_DELETE_PENDING || !NT_SUCCESS(s), "fichier en cours de suppression");
		if (pending == STATUS_SUCCESS)
			close(&third);
		close(&other);
	}
	if (NT_SUCCESS(s)) {
		NTSTATUS	gone = open_as(&third, path, FILE_READ_ATTRIBUTES, FILE_OPEN, FILE_OPEN_REPARSE_POINT);

		/* a directory keeps what a full volume did not let go of */
		check(gone == STATUS_OBJECT_NAME_NOT_FOUND || (names_kept && NT_SUCCESS(gone)), "fichier supprime");
		if (NT_SUCCESS(gone)) {
			close(&third);
			return STATUS_DISK_FULL;	/* a close has no answer: for the list of what is kept */
		}
	}
	return s;
}

/* kind: f or d (link to a file, a directory), j (junction) */
static NTSTATUS make_link(const char *target, const char *path, char kind)
{
	static union { REPARSE_DATA_BUFFER r; UCHAR room[17000]; } u, back;
	struct open	o;
	NTSTATUS	s;
	WCHAR		*out;
	ULONG		n = 0, i, head, print, got;
	BOOLEAN		absolute = target[1] == ':';

	memset(&u, 0, sizeof(u));
	out = kind == 'j' ? u.r.MountPointReparseBuffer.PathBuffer : u.r.SymbolicLinkReparseBuffer.PathBuffer;
	head = kind == 'j' ? 8 : 12;
	if (absolute || kind == 'j')
		memcpy(out, L"\\??\\", 8), n = 4;
	for (i = 0; target[i]; i++)
		out[n++] = target[i] == '/' ? L'\\' : (WCHAR)(UCHAR)target[i];
	print = n + (kind == 'j');
	for (i = 0; target[i]; i++)
		out[print + i] = target[i] == '/' ? L'\\' : (WCHAR)(UCHAR)target[i];
	u.r.ReparseTag = kind == 'j' ? IO_REPARSE_TAG_MOUNT_POINT : IO_REPARSE_TAG_SYMLINK;
	u.r.SymbolicLinkReparseBuffer.SubstituteNameLength = (USHORT)(n * 2);
	u.r.SymbolicLinkReparseBuffer.PrintNameOffset = (USHORT)(print * 2);
	u.r.SymbolicLinkReparseBuffer.PrintNameLength = (USHORT)(i * 2);
	if (kind != 'j')
		u.r.SymbolicLinkReparseBuffer.Flags = !absolute;
	u.r.ReparseDataLength = (USHORT)(head + (print + i + (kind == 'j')) * 2);

	s = open_as(&o, path, FILE_WRITE_ATTRIBUTES | DELETE, FILE_CREATE, FILE_OPEN_REPARSE_POINT |
		    (kind == 'f' ? FILE_NON_DIRECTORY_FILE : FILE_DIRECTORY_FILE));
	if (!NT_SUCCESS(s))
		return s;
	s = set_reparse(&o, &u, 8 + u.r.ReparseDataLength, FSCTL_SET_REPARSE_POINT);
	if (!NT_SUCCESS(s)) {			/* like CreateSymbolicLink() and mklink */
		FILE_DISPOSITION_INFORMATION	d = { TRUE };

		set(&o, FileDispositionInformation, &d, sizeof(d), NULL, FALSE);
		close(&o);
		return s;
	}
	if (NT_SUCCESS(s) && rnd(2)) {		/* read back through the same handle, or another one */
		close(&o);
		s = open_as(&o, path, FILE_READ_ATTRIBUTES, FILE_OPEN, FILE_OPEN_REPARSE_POINT);
	}
	if (NT_SUCCESS(s)) {
		FILE_ATTRIBUTE_TAG_INFORMATION	t;

		s = query(&o, FileAttributeTagInformation, &t, sizeof(t), &got);
		check(NT_SUCCESS(s) && t.ReparseTag == u.r.ReparseTag && (t.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
		      !(t.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) == (kind == 'f'), "attributs du lien");
		memset(&back, 0, sizeof(back));
		s = fsctl(&o, FSCTL_GET_REPARSE_POINT, &back, sizeof(back), &got);
		if (kind != 'j' && !absolute) {		/* "./" and "//" are simplified */
			check(NT_SUCCESS(s) && back.r.ReparseTag == u.r.ReparseTag, "lien relu");
		} else {
			check(NT_SUCCESS(s) && got == 8u + u.r.ReparseDataLength && !memcmp(&back, &u, got),
			      "lien relu a l'identique");
		}
	}
	close(&o);
	return s;
}

static NTSTATUS set_size(struct open *o, LONGLONG size)
{
	FILE_END_OF_FILE_INFORMATION	e = { .EndOfFile.QuadPart = size };

	return set(o, FileEndOfFileInformation, &e, sizeof(e), NULL, FALSE);
}

static NTSTATUS digest(const char *path, BOOLEAN direct)
{
	FILE_STANDARD_INFORMATION	info;
	struct open	o;
	NTSTATUS	s;
	LONGLONG	off = 0, size;
	ULONG		got;
	char		hex[41];

	s = open_as(&o, path, FILE_READ_DATA, FILE_OPEN, 0);
	if (!NT_SUCCESS(s))
		return s;
	s = query(&o, FileStandardInformation, &info, sizeof(info), &got);
	size = info.EndOfFile.QuadPart;
	host_sha1(0, NULL, 0, NULL);
	while (NT_SUCCESS(s) && off < size) {
		s = read_at(&o, data, direct ? 1 << 20 : 700001, off, direct, &got);
		if (NT_SUCCESS(s))
			host_sha1(1, data, got, NULL);
		off += got;
	}
	host_sha1(2, NULL, 0, hex);
	close(&o);
	host_printf("H %u %lld %u %s\n", line, size, info.NumberOfLinks, hex);
	return s;
}

static NTSTATUS open_volume(struct open *o)
{
	NTSTATUS	s = open_at(o, NULL, NULL, 0, FILE_READ_DATA | FILE_WRITE_DATA, ANY, FILE_OPEN, 0, 0);

	o->file.ReadAccess = o->file.WriteAccess = TRUE;
	return s;
}

static NTSTATUS trim_volume(ULONGLONG min)
{
	XFSWIN_TRIM	t = { .Length = ~0ULL, .Minimum = min };
	ULONG		turns = 0;
	struct open	o;
	NTSTATUS	s = open_volume(&o);

	while (NT_SUCCESS(s) && t.Length && turns++ < 5000)
		s = fsctl(&o, FSCTL_XFSWIN_TRIM, &t, sizeof(t), NULL);
	check(!NT_SUCCESS(s) || !t.Length, "TRIM sans fin");
	close(&o);
	return s;
}

/* In bytes; the blocks of the journal are not counted. */
static ULONGLONG xfs_size(struct open *vol, ULONG *block)
{
	FILE_FS_FULL_SIZE_INFORMATION	fs = { 0 };
	PIRP				irp = new_irp(IRP_MJ_QUERY_VOLUME_INFORMATION, 0, &vol->file);
	PIO_STACK_LOCATION		sp = IoGetNextIrpStackLocation(irp);

	irp->AssociatedIrp.SystemBuffer = &fs;
	sp->Parameters.QueryVolume.Length = sizeof(fs);
	sp->Parameters.QueryVolume.FsInformationClass = FileFsFullSizeInformation;
	check(send(disk.dev.Vpb->DeviceObject, irp) == STATUS_SUCCESS, "taille du volume");
	free_irp(irp);
	*block = fs.SectorsPerAllocationUnit * fs.BytesPerSector;
	return (ULONGLONG)fs.TotalAllocationUnits.QuadPart * *block;
}

/*
 * BitLocker takes what is not in the map for free blocks: one bit for each block of XFS, journal
 * included, or of the disk while it encrypts the room that was added.
 */
static BOOLEAN whole_map(struct open *vol, const VOLUME_BITMAP_BUFFER *b)
{
	static ULONGLONG	journal;	/* in bytes; the first sector can be disguised */
	static UCHAR		sector[4096];
	ULONGLONG		size, bits = b->BitmapSize.QuadPart;
	ULONG			unit;

	if (!host_disk_read(sector, sizeof(sector), 0) && !memcmp(sector, "XFSB", 4))
		journal = (ULONGLONG)_byteswap_ulong(*(ULONG *)(sector + 96)) *
			_byteswap_ulong(*(ULONG *)(sector + 4));
	size = xfs_size(vol, &unit) + journal;
	if (bits == size / unit || bits == disk.size / unit)
		return TRUE;
	host_printf("carte %llu, XFS %llu, disque %llu\n", bits, size / unit, disk.size / unit);
	return FALSE;
}

/* Move a part of a file to a free place, like a defragmenter. */
static NTSTATUS move_some(const char *path)
{
	static union { STARTING_LCN_INPUT_BUFFER in; VOLUME_BITMAP_BUFFER b; UCHAR room[1 << 19]; } map;
	static union { STARTING_VCN_INPUT_BUFFER in; RETRIEVAL_POINTERS_BUFFER p; UCHAR room[1 << 16]; } a;
	MOVE_FILE_DATA	m;
	struct open	vol, o;
	LONGLONG	vcn = 0, free = 0, best = 0, best_at = 0, i;
	ULONGLONG	size;
	ULONG		n, unit;
	NTSTATUS	s = open_volume(&vol);

	if (!NT_SUCCESS(s))
		return s;
	s = open_as(&o, path, FILE_READ_ATTRIBUTES, FILE_OPEN, 0);
	if (!NT_SUCCESS(s))
		goto out;
	if (rnd(5))
		s = flush(&o);
	map.in.StartingLcn.QuadPart = 0;
	if (NT_SUCCESS(s))
		s = fsctl(&vol, FSCTL_GET_VOLUME_BITMAP, &map, sizeof(map), NULL);
	check(NT_SUCCESS(s), "carte du volume");
	check(!NT_SUCCESS(s) || whole_map(&vol, &map.b), "carte du volume entiere");
	n = rnd(4) ? 1 << 30 : 1 + rnd(40);
	for (i = 0; NT_SUCCESS(s) && i < map.b.BitmapSize.QuadPart && best < 1000; i++) {
		free = map.b.Buffer[i / 8] >> (i & 7) & 1 ? 0 : free + 1;
		if (free > best && rnd(8)) {
			best = free;
			best_at = i + 1 - free;
		}
	}
	a.in.StartingVcn.QuadPart = 0;
	if (NT_SUCCESS(s))
		s = fsctl(&o, FSCTL_GET_RETRIEVAL_POINTERS, &a, sizeof(a), NULL);
	if (s == STATUS_END_OF_FILE || !best) {
		s = STATUS_SUCCESS;
	} else if (NT_SUCCESS(s) || s == STATUS_BUFFER_OVERFLOW) {
		i = rnd(a.p.ExtentCount);
		vcn = i ? a.p.Extents[i - 1].NextVcn.QuadPart : 0;
		m.FileHandle = &o.file;
		m.StartingVcn.QuadPart = vcn;
		size = xfs_size(&vol, &unit) + (64ULL << 20);	/* more than the journal */
		if ((ULONGLONG)map.b.BitmapSize.QuadPart * unit > size) {
			/* the map shows what was added, but XFS does not have it yet */
			m.StartingLcn.QuadPart = map.b.BitmapSize.QuadPart - 1;
			m.ClusterCount = 1;
			check(fsctl(&vol, FSCTL_MOVE_FILE, &m, sizeof(m), NULL) == STATUS_DISK_FULL, "place ajoutee, pas encore a XFS");
			host_printf("# place ajoutee refusee\n");
		}
		m.StartingLcn.QuadPart = best_at;
		m.ClusterCount = (ULONG)min(min(best, n), a.p.Extents[i].NextVcn.QuadPart - vcn);
		s = fsctl(&vol, FSCTL_MOVE_FILE, &m, sizeof(m), NULL);
		if (NT_SUCCESS(s)) {
			moves++;
			a.in.StartingVcn.QuadPart = vcn;
			check(NT_SUCCESS(fsctl(&o, FSCTL_GET_RETRIEVAL_POINTERS, &a, sizeof(a), NULL)) ||
			      TRUE, "");
			i = vcn - a.p.StartingVcn.QuadPart;
			check(i >= 0 && a.p.Extents[0].Lcn.QuadPart + i == best_at, "partie deplacee");
		} else if (a.p.Extents[i].Lcn.QuadPart == -1 || s == STATUS_NOT_SUPPORTED ||
			   s == STATUS_ALREADY_COMMITTED) {
			/* refused: hole, shared blocks, place of a TRIM, or taken by the trees of its group */
			s = STATUS_SUCCESS;
		}
	}
	close(&o);
out:
	close(&vol);
	return s;
}

/* As BitLocker: whatever the map shows free, in any allocation group, must take a part of this file. */
static NTSTATUS move_everywhere(const char *path)
{
	static union { STARTING_LCN_INPUT_BUFFER in; VOLUME_BITMAP_BUFFER b; UCHAR room[1 << 19]; } map;
	static union { STARTING_VCN_INPUT_BUFFER in; RETRIEVAL_POINTERS_BUFFER p; UCHAR room[1 << 16]; } a;
	MOVE_FILE_DATA	m;
	struct open	vol, o;
	LONGLONG	at = 0, run, tried = 0, refused = 0;
	NTSTATUS	s = open_volume(&vol), moved;

	if (!NT_SUCCESS(s))
		return s;
	s = open_as(&o, path, FILE_READ_ATTRIBUTES, FILE_OPEN, 0);
	while (NT_SUCCESS(s)) {
		map.in.StartingLcn.QuadPart = 0;
		a.in.StartingVcn.QuadPart = 0;
		s = fsctl(&vol, FSCTL_GET_VOLUME_BITMAP, &map, sizeof(map), NULL);
		if (NT_SUCCESS(s))
			s = fsctl(&o, FSCTL_GET_RETRIEVAL_POINTERS, &a, sizeof(a), NULL);
		if (s == STATUS_BUFFER_OVERFLOW)
			s = STATUS_SUCCESS;
		if (!NT_SUCCESS(s))
			break;
#define SHOWN_FREE(i) ((i) < map.b.BitmapSize.QuadPart && !(map.b.Buffer[(i) / 8] >> ((i) & 7) & 1))
		while (at < map.b.BitmapSize.QuadPart && !SHOWN_FREE(at))
			at++;
		if (at >= map.b.BitmapSize.QuadPart)
			break;
		for (run = 1; run < 16 && SHOWN_FREE(at + run); run++)
			;
		m.FileHandle = &o.file;
		m.StartingVcn.QuadPart = 0;
		m.StartingLcn.QuadPart = at;
		m.ClusterCount = (ULONG)min(run, a.p.Extents[0].NextVcn.QuadPart);
		moved = fsctl(&vol, FSCTL_MOVE_FILE, &m, sizeof(m), NULL);
		tried++;
		if (!NT_SUCCESS(moved) && !refused++)
			host_printf("%lld, %lu blocs : %08lx\n", at, m.ClusterCount, (unsigned long)moved);
		at += 64;
	}
	host_printf("# places libres essayees : %lld, refusees : %lld\n", tried, refused);
	check(tried && !refused, "place montree libre");
	close(&o);
	close(&vol);
	return s;
}

static void spaces(char *name);

/* The disk refuses what the cache writes by itself, and the cache drops it. */
static void forget(void)
{
	disk.broken = 100000;
	cache_forgets = TRUE;
	lazy_writer(1);
	cache_forgets = FALSE;
	disk.broken = 0;
}

/* The volume is gone: Windows ends up dropping what it could not write. */
static void give_up_pages(void)
{
	run_background();
	cache_forgets = TRUE;
	lazy_writer(1);
	cache_forgets = FALSE;
	run_background();
}

static NTSTATUS eject(void)
{
	NTSTATUS	s = pnp(IRP_MN_QUERY_REMOVE_DEVICE);

	if (disk.flaky && !NT_SUCCESS(s)) {	/* unplugged, plugged in again */
		disk.gone = TRUE;
		s = pnp(IRP_MN_SURPRISE_REMOVAL);
		give_up_pages();
		disk.gone = FALSE;
	}
	run_background();		/* closes put off for later */
	return s;
}

static BOOLEAN all_are(const UCHAR *p, ULONG n, UCHAR want)
{
	while (n && *p == want)
		p++, n--;
	return !n;
}

/*
 * The disk refuses a write that adds something to the file: the error is not enough, the file
 * must not show the old content of its new blocks either, now or after the next mount.
 * media: a defect of the disk at this place; otherwise, nothing more is journaled.
 */
static NTSTATUS denied(const char *path, BOOLEAN media)
{
	const ACCESS_MASK access = FILE_READ_DATA | FILE_WRITE_DATA | SYNCHRONIZE;
	static const struct { ULONG off, len, before; const char *what; } t[] = {
		{ 8192, 65536, 0, "ajout refuse" },
		{ 8192, 3 << 20, 1, "ajout refuse au milieu" },
		{ 4096, 8192, 0, "fin du dernier bloc et ajout refuses" },
		{ 5 << 20, 65536, 0, "ajout refuse loin de la fin" },
	};
	struct open	o;
	NTSTATUS	s;
	LONGLONG	size;
	ULONG		i, got;
	int		turn;

	disk.media = media;
	/* old content on the free part of the disk */
	s = open_as(&o, "ancien", access, FILE_CREATE, 0);
	if (!NT_SUCCESS(s))
		return s;
	memset(data, 0xAA, sizeof(data));
	for (i = 0; i < 40; i++)
		check(NT_SUCCESS(write_at(&o, data, sizeof(data), (LONGLONG)i * sizeof(data), TRUE)), "ancien contenu");
	close(&o);
	s = delete_file("ancien", 'd');
	if (NT_SUCCESS(s))
		s = open_as(&o, path, access, FILE_CREATE, 0);
	if (!NT_SUCCESS(s))
		return s;
	memset(data, 0x55, 5000);
	check(NT_SUCCESS(write_at(&o, data, 5000, 0, FALSE)), "debut du fichier");
	check(NT_SUCCESS(flush(&o)), "debut du fichier enregistre");
	for (i = 0; i < RTL_NUMBER_OF(t); i++) {
		memset(data, 0x77, t[i].len);
		disk.before = t[i].before;
		disk.broken = 1;
		check(!NT_SUCCESS(write_at(&o, data, t[i].len, t[i].off, TRUE)), t[i].what);
		disk.before = disk.broken = 0;
		run_background();
		size = size_of(path);
		if (size != 5000)
			host_printf("%s : %lld octets au lieu de 5000\n", t[i].what, size);
		check(size == 5000, t[i].what);
	}
	/* a hole in the middle, without then with the cache */
	s = set_size(&o, 2 << 20);
	check(NT_SUCCESS(s) || !media, "taille");
	disk.broken = 1;
	check(!NT_SUCCESS(write_at(&o, data, 65536, 1 << 20, TRUE)), "ecriture refusee dans un trou");
	close(&o);
	for (turn = 0; turn < 2; turn++) {
		disk.flaky = !media;		/* cannot be ejected */
		s = eject();
		disk.flaky = FALSE;
		if (NT_SUCCESS(s))
			s = mount();
		if (NT_SUCCESS(s))
			s = open_as(&o, path, access, FILE_OPEN, 0);
		if (!NT_SUCCESS(s))
			return s;
		size = size_of(path);
		check(size == 5000 || (media && size == 2 << 20), "taille au retour");
		check(NT_SUCCESS(read_at(&o, data, 2 << 20, 0, FALSE, &got)) && got == size, "relecture");
		check(all_are(data, 5000, 0x55), "debut intact");
		check(size < 5000 || all_are(data + 5000, (ULONG)size - 5000, 0), turn ? "ancien contenu, cache" : "ancien contenu");
		if (!turn) {
			memset(data, 0x77, 4096);
			check(NT_SUCCESS(write_at(&o, data, 4096, 512 << 10, FALSE)), "ecriture dans le cache");
			disk.broken = 100000;
			lazy_writer(1);
			close(&o);
			run_background();
			disk.gone = TRUE;
			pnp(IRP_MN_SURPRISE_REMOVAL);
			give_up_pages();
			disk.gone = FALSE;
			disk.broken = 0;
			s = mount();
			if (!NT_SUCCESS(s))
				return s;
		}
	}
	close(&o);
	return s;
}

/* The first sector looks like the one of NTFS on the disk, and like XFS for any program. */
static NTSTATUS mask(int what)
{
	static struct open	o;
	static BOOLEAN		opened, on;
	static UCHAR		buf[4096], first[4096];
	static ULONG		writes;
	ULONG			code = what == 1 ? XFSWIN_MASK_ON : XFSWIN_MASK_OFF, got;
	NTSTATUS		s = STATUS_SUCCESS;

	if (what == 2 && !opened)
		return s;
	if (on)		/* BitLocker replaces it at that time */
		check(disk.start_writes == writes, "rien d'ecrit au debut du disque sous le faux en-tete");
	if (!opened) {
		s = open_at(&o, NULL, NULL, 0, FILE_READ_DATA | FILE_WRITE_DATA, ANY, FILE_OPEN, 0, 0);
		if (!NT_SUCCESS(s))
			return s;
		opened = TRUE;
	}
	if (what == 2) {
		close(&o);
		opened = on = FALSE;
	} else {
		s = fsctl(&o, FSCTL_XFSWIN_MASK, &code, sizeof(code), &got);
		if (on && what == 1)
			s = s == STATUS_SHARING_VIOLATION ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
		if (!NT_SUCCESS(s))
			return s;
		on = what == 1;
		check(NT_SUCCESS(read_at(&o, buf, disk.sector, 0, TRUE, &got)) && !memcmp(buf, "XFSB", 4) && !buf[510], "en-tete vu par un programme");
		check(!on || write_at(&o, buf, disk.sector, 0, TRUE) == STATUS_ACCESS_DENIED, "en-tete protege");
	}
	host_disk_read(first, disk.sector, 0);
	check(!memcmp(first, on ? "\xeb\x52\x90NTFS" : "XFSB", on ? 7 : 4), "en-tete sur le disque");
	writes = disk.start_writes;
	return s;
}

/*
 * size N: to N MiB, larger or smaller; ready N: only the first request of Windows, the files then keep
 * changing until cut, or until give-up. No room, or a file that can't move: said, not a failure.
 */
static ULONGLONG	volume_size;

static NTSTATUS resize(const char *op, ULONGLONG mib)
{
	static ULONGLONG		next;
	SHRINK_VOLUME_INFORMATION	shrink = { .ShrinkRequestType = ShrinkPrepare };
	ULONGLONG			sectors = (mib << 20) / disk.sector, before;
	ULONG				unit;
	struct open			o;
	ULONG				got;
	NTSTATUS			s;

	if (!volume_size)
		volume_size = disk.size;
	s = open_at(&o, NULL, NULL, 0, FILE_READ_DATA | FILE_WRITE_DATA, ANY, FILE_OPEN, 0, 0);
	if (!NT_SUCCESS(s))
		return s;
	if (*op != 'c' && *op != 'g' && mib << 20 > volume_size) {
		s = fsctl(&o, FSCTL_EXTEND_VOLUME, &sectors, sizeof(sectors), &got);
		if (NT_SUCCESS(s))
			volume_size = mib << 20;
	} else if (*op == 'g') {
		shrink.ShrinkRequestType = ShrinkAbort;
		s = fsctl(&o, FSCTL_SHRINK_VOLUME, &shrink, sizeof(shrink), &got);
	} else {
		if (*op != 'c') {
			next = mib << 20;
			shrink.NewNumberOfSectors = sectors;
			s = fsctl(&o, FSCTL_SHRINK_VOLUME, &shrink, sizeof(shrink), &got);
		}
		if (NT_SUCCESS(s) && *op != 'r') {
			shrink.ShrinkRequestType = ShrinkCommit;
			shrink.NewNumberOfSectors = 0;
			before = xfs_size(&o, &unit);
			s = fsctl(&o, FSCTL_SHRINK_VOLUME, &shrink, sizeof(shrink), &got);
			if (NT_SUCCESS(s))
				volume_size = next;
			else if (s == STATUS_DISK_FULL)
				check(xfs_size(&o, &unit) == before, "taille gardee apres un refus");
		}
	}
	close(&o);
	host_printf("T %u %s %u : %08x, %u Mio\n", line, op, (unsigned)mib, (unsigned)s, (unsigned)(volume_size >> 20));
	/* cut: without a request that is ready */
	return s == STATUS_DISK_FULL || s == STATUS_DEVICE_BUSY || s == STATUS_INVALID_PARAMETER ? STATUS_SUCCESS : s;

}

/*
 * room N: the partition has N MiB; raw N: BitLocker has only encrypted N MiB of it; coded N: it has
 * declared encrypted what is after N MiB, and what the driver wrote there before can't be read any
 * more. grown N: XFS has nearly N MiB, or not yet. lag N: it has encrypted everything, its copies still
 * say N MiB. part N: the partition and the volume, as diskpart; settle: then BitLocker encrypts.
 */
extern uint64_t bitlocker_coded, bitlocker_real;

static NTSTATUS room(const char *op, ULONGLONG mib, BOOLEAN yes)
{
	static UCHAR			junk[65536];
	struct open			o;
	ULONGLONG			at;
	NTSTATUS			s;
	ULONG				unit;

	if (!strcmp(op, "room")) {
		if (!volume_size)
			volume_size = mib << 20;
		if (mib << 20 > (ULONGLONG)disk.size && bitlocker_real > (ULONGLONG)disk.size)
			bitlocker_real = disk.size;
		if (bitlocker_coded > bitlocker_real)
			bitlocker_coded = bitlocker_real;
		disk.size = mib << 20;
	} else if (!strcmp(op, "part")) {
		if (!volume_size)
			volume_size = disk.size;
		if (mib << 20 > volume_size) {
			room("room", mib, TRUE);
			return resize("size", mib);
		}
		s = resize("size", mib);
		disk.size = volume_size;
		return s;
	} else if (!strcmp(op, "settle")) {
		if (bitlocker_real < (ULONGLONG)disk.size)
			room(line % 3 ? "coded" : "late", bitlocker_real >> 20, TRUE);
	} else if (!strcmp(op, "raw")) {
		bitlocker_coded = bitlocker_real = mib << 20;
	} else if (!strcmp(op, "lag")) {
		bitlocker_coded = mib << 20;
		bitlocker_real = 1ULL << 40;
	} else if (*op == 'c' || *op == 'l') {
		if (*op == 'c')
			bitlocker_coded = disk.size;
		bitlocker_real = 1ULL << 40;
		memset(junk, 0x5A, sizeof(junk));
		for (at = mib << 20; at < disk.size; at += sizeof(junk))
			host_disk_write(junk, sizeof(junk), at);
	} else {
		run_background();
		s = open_volume(&o);
		if (!NT_SUCCESS(s))
			return s;
		at = xfs_size(&o, &unit) >> 20;
		close(&o);
		host_printf("T %u XFS : %u Mio\n", line, (unsigned)at);
		check((at + 90 > mib) == yes, "taille de XFS");
	}
	return STATUS_SUCCESS;
}

static NTSTATUS one(const char *op, const char *a, const char *b, const char *text);

static void number(char *at, ULONG n)
{
	int	i;

	for (i = 3; i >= 0; i--, n /= 10)
		at[i] = (char)('0' + n % 10);
}

/* Opened long before, as by a window of Explorer. */
#define HELD	12
static struct open	held_dir[HELD], held_file[HELD];

static NTSTATUS hold(void)
{
	static char	path[20] = "tenu0000";
	NTSTATUS	s = STATUS_SUCCESS;
	ULONG		i;

	for (i = 0; i < HELD && NT_SUCCESS(s); i++) {
		strcpy(path, "tenu0000");
		number(path + 4, line % 90 * 100 + i);
		s = open_as(&held_dir[i], path, FILE_LIST_DIRECTORY | FILE_ADD_FILE | FILE_WRITE_ATTRIBUTES | DELETE | FILE_READ_ATTRIBUTES,
			    FILE_OPEN_IF, FILE_DIRECTORY_FILE);
		strcat(path, "/f");
		if (NT_SUCCESS(s))
			s = open_as(&held_file[i], path, FILE_READ_DATA | FILE_WRITE_DATA | FILE_WRITE_ATTRIBUTES | DELETE | FILE_READ_ATTRIBUTES,
				    FILE_OPEN_IF, FILE_NON_DIRECTORY_FILE);
		fill(0, 300000, i);
		if (NT_SUCCESS(s))
			s = write_at(&held_file[i], data, 300000, 0, FALSE);
	}
	return s;
}

static ULONGLONG number_of(struct open *o)
{
	FILE_INTERNAL_INFORMATION	n = { .IndexNumber.QuadPart = 0 };
	ULONG				got;

	query(o, FileInternalInformation, &n, sizeof(n), &got);
	return n.IndexNumber.QuadPart;
}

/* Every kind of change, by these handles. gone: the volume was dismounted, all must be refused. */
static void use_held(BOOLEAN gone)
{
	FILE_DISPOSITION_INFORMATION	d = { TRUE };
	FILE_BASIC_INFORMATION		b = { .FileAttributes = FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM };
	struct open			n;
	ULONG				i;

	for (i = 0; i < HELD; i++) {
		memset(data, 0xA5, 8192);
		check(NT_SUCCESS(write_at(&held_file[i], data, 100, 200000, FALSE)) != gone, "fichier tenu : ecriture");
		check(NT_SUCCESS(write_at(&held_file[i], data, 8192, 8192, TRUE)) != gone, "fichier tenu : ecriture directe");
		check(NT_SUCCESS(set_size(&held_file[i], 290000)) != gone, "fichier tenu : taille");
		check(NT_SUCCESS(flush(&held_file[i])) != gone, "fichier tenu : vidage");
		check(NT_SUCCESS(set(&held_file[i], FileBasicInformation, &b, sizeof(b), NULL, FALSE)) != gone, "fichier tenu : attributs");
		check(NT_SUCCESS(set(&held_dir[i], FileBasicInformation, &b, sizeof(b), NULL, FALSE)) != gone, "dossier tenu : attributs");
		n.file.FsContext = NULL;
		check(NT_SUCCESS(open_at(&n, &held_dir[i], L"neuf", 4, FILE_WRITE_DATA, ANY, FILE_CREATE, 0, 0)) != gone, "dossier tenu : creation");
		if (!gone)
			close(&n);
		if (i % 3 == 0)
			check(NT_SUCCESS(set(&held_file[i], FileDispositionInformation, &d, sizeof(d), NULL, FALSE)) != gone, "fichier tenu : suppression");
	}
}

static void let_go(void)
{
	ULONG	i;

	for (i = 0; i < HELD; i++) {
		close(&held_file[i]);
		close(&held_dir[i]);
	}
}

/* changed: use_held(FALSE) was done before the handles were closed */
static void check_held(BOOLEAN changed)
{
	static char			path[20];
	static UCHAR			back[300000];
	FILE_BASIC_INFORMATION		b;
	FILE_STANDARD_INFORMATION	st;
	struct open			o;
	ULONG				i, got = 0;
	NTSTATUS			s;

	for (i = 0; i < HELD; i++) {
		strcpy(path, "tenu0000");
		number(path + 4, line % 90 * 100 + i);
		s = open_as(&o, path, FILE_READ_ATTRIBUTES, FILE_OPEN, 0);
		check(NT_SUCCESS(s), "dossier tenu, apres");
		if (!NT_SUCCESS(s))
			return;
		query(&o, FileBasicInformation, &b, sizeof(b), &got);
		check(!(b.FileAttributes & FILE_ATTRIBUTE_HIDDEN) == !changed, "dossier tenu, apres : attributs");
		close(&o);
		strcat(path, "/f");
		s = open_as(&o, path, FILE_READ_DATA | FILE_READ_ATTRIBUTES, FILE_OPEN, 0);
		check(NT_SUCCESS(s) == !(changed && i % 3 == 0), "fichier tenu, apres : present");
		if (!NT_SUCCESS(s))
			continue;
		query(&o, FileStandardInformation, &st, sizeof(st), &got);
		query(&o, FileBasicInformation, &b, sizeof(b), &got);
		s = read_at(&o, back, sizeof(back), 0, FALSE, &got);
		close(&o);
		fill(0, 300000, i);
		if (changed) {
			memset(data + 200000, 0xA5, 100);
			memset(data + 8192, 0xA5, 8192);
		}
		check(NT_SUCCESS(s) && got == (changed ? 290000 : 300000) && st.EndOfFile.QuadPart == got && !memcmp(back, data, got),
		      "fichier tenu, apres : contenu");
		check(!(b.FileAttributes & FILE_ATTRIBUTE_HIDDEN) == !changed, "fichier tenu, apres : attributs");
	}
}

/* held N: files and directories remain open while the size becomes N MiB. dropped: while the volume is dismounted. */
static NTSTATUS hold_through(const char *op, ULONGLONG mib)
{
	static ULONGLONG	was[2 * HELD];
	struct open		v;
	ULONG			i, n = 0, got;
	NTSTATUS		s = hold();

	if (!NT_SUCCESS(s))
		return s;
	for (i = 0; i < HELD; i++) {
		was[2 * i] = number_of(&held_dir[i]);
		was[2 * i + 1] = number_of(&held_file[i]);
	}
	if (*op == 'h') {
		s = resize("size", mib);
		for (i = 0; i < HELD; i++)
			n += (was[2 * i] != number_of(&held_dir[i])) + (was[2 * i + 1] != number_of(&held_file[i]));
		host_printf("# tenus : %u numeros changes sur %u\n", n, 2 * HELD);
		use_held(FALSE);
		let_go();
		check_held(TRUE);
		return s;
	}
	s = open_at(&v, NULL, NULL, 0, FILE_READ_DATA | FILE_WRITE_DATA, ANY, FILE_OPEN, 0, 0);
	if (!NT_SUCCESS(s))
		return s;
	s = fsctl(&v, FSCTL_DISMOUNT_VOLUME, NULL, 0, &got);
	use_held(TRUE);
	close(&v);
	check(NT_SUCCESS(mount()), "nouveau montage");
	use_held(TRUE);			/* the old handles, beside the new mount */
	check_held(FALSE);
	let_go();
	check_held(FALSE);
	return s;
}

/*
 * "during file operation...": the file is moved in eight steps by a defragmenter that does not
 * look again, and the operation comes after the third one. The volume must not look damaged.
 */
static NTSTATUS during(const char *path, const char *text)
{
	static union { STARTING_LCN_INPUT_BUFFER in; VOLUME_BITMAP_BUFFER b; UCHAR room[1 << 19]; } map;
	static char	op[20], a[5000], b[5000];
	MOVE_FILE_DATA	m;
	struct open	vol, o;
	LONGLONG	size = size_of(path), i, free = 0;
	ULONG		dirty = 1, got, bs, step, done = 0;
	NTSTATUS	s, moved;

	*a = *b = 0;
	sscanf(text, "%*s %*s %19s %4999s %4999s", op, a, b);
	text = strstr(strstr(text, path) + strlen(path), op);
	s = open_volume(&vol);
	if (!NT_SUCCESS(s))
		return s;
	s = open_as(&o, path, FILE_READ_ATTRIBUTES, FILE_OPEN, 0);
	check(NT_SUCCESS(s), "fichier a defragmenter");
	flush(&o);
	bs = 4096;
	step = (ULONG)(size / bs / 8);
	check(step, "fichier assez grand");
	map.in.StartingLcn.QuadPart = 0;
	check(NT_SUCCESS(fsctl(&vol, FSCTL_GET_VOLUME_BITMAP, &map, sizeof(map), NULL)), "carte du volume");
	for (i = 0; i < map.b.BitmapSize.QuadPart && free < step * 8; i++)
		free = map.b.Buffer[i / 8] >> (i & 7) & 1 ? 0 : free + 1;
	check(free == step * 8, "place libre");
	m.FileHandle = &o.file;
	m.ClusterCount = step;
	for (ULONG n = 0; n < 8; n++) {
		if (n == 3)
			s = one(op, a, b, text);
		m.StartingVcn.QuadPart = (LONGLONG)n * step;
		m.StartingLcn.QuadPart = i - free + (LONGLONG)n * step;
		moved = fsctl(&vol, FSCTL_MOVE_FILE, &m, sizeof(m), NULL);
		check(n >= 3 || NT_SUCCESS(moved), "partie deplacee");
		check(moved != STATUS_DISK_CORRUPT_ERROR && moved != STATUS_FILE_CORRUPT_ERROR, "deplacement : disque abime");
		done += NT_SUCCESS(moved);
	}
	host_printf("# %s pendant la defragmentation : %lu parties sur 8, la derniere %08lx\n", op, done, moved);
	close(&o);
	check(NT_SUCCESS(fsctl(&vol, FSCTL_IS_VOLUME_DIRTY, &dirty, sizeof(dirty), &got)) && !dirty, "volume signale abime a tort");
	close(&vol);
	return s;
}

static NTSTATUS invalidate(void)
{
	static FILE_OBJECT	volume, owner;
	HANDLE			h = &volume;
	NTSTATUS		s = 0;
	int			i;

	volume.DeviceObject = &disk.dev;
	for (i = 0; i < 2; i++) {
		PIRP			irp = new_irp(IRP_MJ_FILE_SYSTEM_CONTROL, IRP_MN_USER_FS_REQUEST, &owner);
		PIO_STACK_LOCATION	sp = IoGetNextIrpStackLocation(irp);

		sp->Parameters.FileSystemControl.FsControlCode = FSCTL_INVALIDATE_VOLUMES;
		sp->Parameters.FileSystemControl.InputBufferLength = sizeof(h);
		irp->AssociatedIrp.SystemBuffer = &h;
		no_privilege = !i;
		s = send(fs_device, irp);
		check(i || s == STATUS_PRIVILEGE_NOT_HELD, "invalider sans privilege");
		free_irp(irp);
	}
	return s;
}

static uint64_t big(const UCHAR *p, int n)
{
	uint64_t	v = 0;

	while (n--)
		v = v << 8 | *p++;
	return v;
}

/*
 * The disk is no longer ours, or may not be: with a file open and data in memory, nothing may be
 * written after that. same: it is still ours, and everything goes on.
 */
static NTSTATUS stranger(const char *how)
{
	static UCHAR	sector[4096], kept[4096];
	struct open	o, other, v;
	ULONG		n = disk.sector, writes, trims = 0, got;
	uint64_t	at = 0;
	NTSTATUS	s;
	PMDL		mdl;
	int		i;
	BOOLEAN		swap = !strncmp(how, "swap-", 5);	/* only the disk knows, at the next request */
	BOOLEAN		silent = !strncmp(how, "silent-", 7);	/* nobody says anything, a count changes */
	BOOLEAN		same = !strcmp(how += swap ? 5 : silent ? 7 : 0, "same"), dismounted = !strcmp(how, "dismount");

	check(!host_disk_read(sector, n, 0), "premier secteur");
	if (silent) {				/* a card reader */
		disk.dev.Characteristics |= FILE_REMOVABLE_MEDIA;
		check(NT_SUCCESS(eject()) && NT_SUCCESS(mount()), "lecteur de cartes");
	}
	disk.log_from = ((big(sector + 48, 8) >> sector[124]) * big(sector + 84, 4) +
			 (big(sector + 48, 8) & ((1ULL << sector[124]) - 1))) << sector[120];
	disk.log_to = disk.log_from + (big(sector + 96, 4) << sector[120]);
	s = open_as(&o, "etranger", FILE_READ_DATA | FILE_WRITE_DATA | DELETE, FILE_OPEN_IF, 0);
	if (!NT_SUCCESS(s))
		return s;
	fill(0, 300000, 1);
	check(NT_SUCCESS(write_at(&o, data, 300000, 0, FALSE)), "ecriture avant");
	check(NT_SUCCESS(open_at(&v, NULL, NULL, 0, FILE_READ_DATA | FILE_WRITE_DATA, ANY, FILE_OPEN, 0, 0)), "volume");
	check(NT_SUCCESS(flush(&v)), "vidage");
	check(disk.log_last && disk.log_next, "journal vu");
	fill(0, 100000, 4);
	o.file.Flags |= FO_WRITE_THROUGH;
	check(NT_SUCCESS(write_begin(&o, data, 100000, 1000, &mdl)) && NT_SUCCESS(write_end(&o, 100000, 1000, mdl)), "ecriture en deux temps");
	o.file.Flags &= ~FO_WRITE_THROUGH;
	check(!dirty_pages(), "ecriture en deux temps, enregistree");
	check(NT_SUCCESS(read_at(&o, sector, 4096, 50000, FALSE, &got)) && !memcmp(sector, data + 49000, 4096), "ecriture en deux temps, relue");
	fill(0, 900000, 2);
	check(NT_SUCCESS(write_at(&o, data, 900000, 4096, FALSE)), "ecriture gardee en memoire");
	check(NT_SUCCESS(write_begin(&o, data, 70000, 8192, &mdl)), "ecriture en deux temps, debut");

	stuck = rnd(2) ? rnd(300) : 0;
	if (dismounted) {
		check(NT_SUCCESS(fsctl(&v, FSCTL_DISMOUNT_VOLUME, NULL, 0, &got)), "demontage force");
	} else if (!strcmp(how, "invalidate")) {
		writes = disk.writes;
		check(NT_SUCCESS(invalidate()), "volumes invalides");
		check(disk.writes == writes, "rien d'ecrit en invalidant");
	} else {
		at = !strcmp(how, "after") ? disk.log_next : !strcmp(how, "before") ? disk.log_last : 0;
		check(!host_disk_read(kept, n, at), "lu");
		memcpy(sector, kept, n);
		if (!strcmp(how, "after")) {		/* another system went on with the journal */
			check(!host_disk_read(sector, n, disk.log_last), "lu");
			if (disk.log_next < disk.log_last) {	/* from its start again: the next cycle */
				ULONG	cycle = (ULONG)big(sector + 4, 4) + 1;

				host_printf("# journal revenu au debut, cycle %lu\n", cycle);
				for (i = 7; i >= 4; i--, cycle >>= 8)
					sector[i] = (UCHAR)cycle;
			}
		}
		else if (!strcmp(how, "before"))	/* an older copy of the disk */
			memset(sector, 0, n);
		else if (!same)
			sector[200]++;
		check(!host_disk_write(sector, n, at), "ecrit");
		writes = disk.writes;
		trims = disk.trims;
		if (silent) {
			disk.media_count++;
			disk.later += 5000000;
		}
		if (swap || silent) {
			disk.changed = swap;
			switch (rnd(5)) {
			case 0: write_at(&o, data, 65536, 0, TRUE); break;
			case 1: flush(&o); break;
			case 2: flush(&v); break;
			case 3: lazy_writer(1); break;
			default: run_background();
			}
			check(same || disk.writes == writes, "ecrit sur le nouveau support");
			if (!same)
				lazy_writer(1);
		}
		if (!silent && (!same || !swap))
			disk.dev.Flags |= DO_VERIFY_VOLUME;
		if (disk.dev.Flags & DO_VERIFY_VOLUME) {
			mapping = TRUE;
			check(!NT_SUCCESS(set_size(&o, 6000000)), "projection sur un disque a verifier");
			mapping = FALSE;
		}
		if (disk.dev.Vpb->Flags & VPB_MOUNTED) {
			s = open_as(&other, "etranger", FILE_READ_DATA, FILE_OPEN, 0);
			if (s == STATUS_SUCCESS)
				close(&other);
			check(same ? s == STATUS_SUCCESS : s == STATUS_REPARSE && other.info == IO_REMOUNT, "disque verifie");
		} else {
			check(!same, "demonte sans raison");
		}
		check(same || disk.writes == writes, "rien d'ecrit en verifiant");
		if (!same)
			check(!host_disk_write(kept, n, at), "remis");
	}

	stuck = 0;
	writes = disk.writes;
	fill(0, 65536, 3);
	check(NT_SUCCESS(write_at(&o, data, 65536, 0, TRUE)) == same, "ecriture directe");
	check(NT_SUCCESS(write_at(&o, data, 65536, 65536, FALSE)) == same, "ecriture par le cache");
	check(NT_SUCCESS(write_end(&o, 70000, 8192, mdl)) == same, "ecriture en deux temps, fin");
	check(NT_SUCCESS(set_size(&o, 5000000)) == same, "taille");
	check(NT_SUCCESS(flush(&o)) == same, "vidage du fichier");
	check(NT_SUCCESS(flush(&v)) == (same || dismounted), "vidage du volume");
	lazy_writer(1);
	run_background();
	if (!same) {
		give_up_pages();
		check(!at || disk.trims == trims, "TRIM sur un disque qui n'est plus le notre");
		check(disk.writes == writes, "ecrit sur un disque qui n'est plus le notre");
		disk.dev.Flags &= ~DO_VERIFY_VOLUME;
		if (dismounted) {
			/* only the handle that dismounted the volume may still write to it; nobody mounts it */
			check(!host_disk_read(kept, n, 0), "lu");
			check(NT_SUCCESS(write_at(&v, kept, n, 0, TRUE)), "ancien volume, avant le nouveau montage");
			check(disk.dev.Vpb == v.vpb, "disque garde par le volume ouvert");
			check(open_as(&other, "etranger", FILE_READ_DATA, FILE_OPEN, 0) == STATUS_VOLUME_DISMOUNTED, "ouverture sous le volume ouvert");
			check(NT_SUCCESS(fsctl(&v, FSCTL_UNLOCK_VOLUME, NULL, 0, &got)), "volume rendu");
		}
		check(NT_SUCCESS(mount()), "nouveau montage");
		writes = disk.writes;
		check(!NT_SUCCESS(write_at(&o, data, 65536, 0, TRUE)), "ancien fichier, nouveau montage");
		/* the old file is still open: the new mount works all the same */
		check(open_as(&other, "nouveau", FILE_READ_DATA | FILE_WRITE_DATA, FILE_CREATE, 0) == STATUS_SUCCESS, "fichier cree, nouveau montage");
		check(NT_SUCCESS(write_at(&other, data, 65536, 0, TRUE)), "ecriture, nouveau montage");
		close(&other);
		check(NT_SUCCESS(delete_file("nouveau", 'd')), "effacement, nouveau montage");
		writes = disk.writes;
		check(!NT_SUCCESS(write_at(&o, data, 65536, 0, TRUE)), "ancien fichier, encore");
		check(!host_disk_read(kept, n, 0), "lu");
		check(!NT_SUCCESS(write_at(&v, kept, n, 0, TRUE)), "ancien volume");
		check(disk.writes == writes, "ecrit sous le nouveau montage");
	}
	close(&o);
	close(&v);
	run_background();
	return delete_file("etranger", 'd');
}

/* A read-only file is neither written nor deleted, as on NTFS. */
static void read_only(const char *a)
{
	FILE_DISPOSITION_INFORMATION	d = { TRUE };
	struct open	o;
	NTSTATUS	s;

	check(open_as(&o, a, FILE_WRITE_DATA, FILE_OPEN, 0) == STATUS_ACCESS_DENIED, "ecrire dans un fichier en lecture seule");
	check(open_as(&o, a, FILE_APPEND_DATA, FILE_OPEN_IF, 0) == STATUS_ACCESS_DENIED, "allonger un fichier en lecture seule");
	check(open_as(&o, a, FILE_WRITE_ATTRIBUTES, FILE_OVERWRITE, 0) == STATUS_ACCESS_DENIED, "remplacer un fichier en lecture seule");
	check(open_as(&o, a, DELETE, FILE_OPEN, FILE_DELETE_ON_CLOSE) == STATUS_CANNOT_DELETE, "fichier en lecture seule, supprime a la fermeture");
	s = open_as(&o, a, DELETE, FILE_OPEN, 0);
	check(NT_SUCCESS(s), "ouvrir un fichier en lecture seule pour le supprimer");
	if (NT_SUCCESS(s)) {
		check(set(&o, FileDispositionInformation, &d, sizeof(d), NULL, FALSE) == STATUS_CANNOT_DELETE, "supprimer un fichier en lecture seule");
		close(&o);
	}
}

static NTSTATUS one(const char *op, const char *a, const char *b, const char *text)
{
	unsigned long long	off, len;
	ULONG		seed, access = FILE_READ_DATA | FILE_WRITE_DATA | SYNCHRONIZE;
	struct open	o;
	NTSTATUS	s;
	char		mode;

	if (!strcmp(op, "refuse") || !strcmp(op, "invalide") || !strcmp(op, "dedans")) {
		/* the rest of the line must be refused; invalide: for its name; dedans: a directory right below itself */
		static char	op2[20], a2[5000], b2[5000];

		*a2 = *b2 = 0;
		sscanf(text, "%*s %19s %4999s %4999s", op2, a2, b2);
		spaces(a2);
		spaces(b2);
		s = one(op2, a2, b2, text + strlen(op) + 1);
		if (*op != 'r')
			return s == (*op == 'i' ? STATUS_OBJECT_NAME_INVALID : STATUS_INVALID_PARAMETER) ? STATUS_SUCCESS : NT_SUCCESS(s) ? STATUS_UNSUCCESSFUL : s;
		return s == STATUS_ACCESS_DENIED || s == STATUS_CANNOT_DELETE || s == STATUS_DIRECTORY_NOT_EMPTY || s == STATUS_MEDIA_WRITE_PROTECTED ? STATUS_SUCCESS :
		       NT_SUCCESS(s) ? STATUS_UNSUCCESSFUL : s;
	}
	if (!strcmp(op, "create") || !strcmp(op, "mkdir")) {
		s = open_as(&o, a, access, FILE_CREATE, *op == 'm' ? FILE_DIRECTORY_FILE : FILE_NON_DIRECTORY_FILE);
		if (NT_SUCCESS(s)) {
			check(o.info == FILE_CREATED, "FILE_CREATED");
			close(&o);
		}
	} else if (!strcmp(op, "write") && sscanf(text, "%*s %*s %llu %llu %lu %c", &off, &len, &seed, &mode) == 4) {
		s = open_as(&o, a, access, FILE_OPEN_IF, mode == 't' || (mode == 'd' && line % 3 == 0) ? FILE_WRITE_THROUGH : 0);
		if (!NT_SUCCESS(s))
			return s;
		if (mode == 't' || (mode == 'd' && line % 3 == 0))
			o.file.Flags |= FO_WRITE_THROUGH;
		while (len && NT_SUCCESS(s)) {		/* in several times */
			ULONG	n = (ULONG)min(len, sizeof(data));

			if (n > 70000 && rnd(2))
				n = 65536;
			fill(off, n, seed);
			s = write_at(&o, data, n, off, mode == 'd');
			off += n;
			len -= n;
		}
		close(&o);
	} else if (!strcmp(op, "append") && sscanf(text, "%*s %*s %llu %llu %lu", &off, &len, &seed) == 3) {
		s = open_as(&o, a, FILE_APPEND_DATA, FILE_OPEN, 0);
		if (!NT_SUCCESS(s))
			return s;
		fill(off, (ULONG)len, seed);
		s = write_at(&o, data, (ULONG)len, -1, FALSE);
		close(&o);
	} else if (!strcmp(op, "truncate") && sscanf(text, "%*s %*s %llu", &off) == 1) {
		s = open_as(&o, a, FILE_WRITE_DATA, FILE_OPEN, 0);
		if (NT_SUCCESS(s)) {
			/* CreateFileMapping(), longer than the file */
			mapping = off > (ULONGLONG)size_of(a) && rnd(2);
			s = set_size(&o, off);
			mapping = FALSE;
			close(&o);
		}
	} else if (!strcmp(op, "replace") && sscanf(text, "%*s %*s %llu %lu", &len, &seed) == 2) {
		s = open_as(&o, a, FILE_WRITE_DATA, line & 1 ? FILE_OVERWRITE_IF : FILE_SUPERSEDE, 0);
		if (!NT_SUCCESS(s))
			return s;
		check(o.info == (line & 1 ? FILE_OVERWRITTEN : FILE_SUPERSEDED) || (full && o.info == FILE_CREATED), "FILE_OVERWRITTEN");
		fill(0, (ULONG)len, seed);
		if (len)
			s = write_at(&o, data, (ULONG)len, 0, FALSE);
		close(&o);
	} else if (!strcmp(op, "rm")) {
		s = delete_file(a, *b);
	} else if (!strcmp(op, "mv")) {
		s = rename_link(a, b, TRUE, FileRenameInformation);
	} else if (!strcmp(op, "cross")) {
		s = cross(a, b);
	} else if (!strcmp(op, "link")) {
		s = rename_link(a, b, FALSE, FileLinkInformation);
	} else if (!strcmp(op, "symlink") && sscanf(text, "%*s %*s %*s %c", &mode) == 1) {
		s = make_link(a, b, mode);
	} else if (!strcmp(op, "unlink")) {		/* a link becomes an empty directory again */
		static union { REPARSE_DATA_BUFFER r; UCHAR room[64]; } u;
		FILE_ATTRIBUTE_TAG_INFORMATION	t;
		ULONG	got;

		s = open_as(&o, a, FILE_WRITE_ATTRIBUTES, FILE_OPEN, FILE_OPEN_REPARSE_POINT);
		if (!NT_SUCCESS(s))
			return s;
		query(&o, FileAttributeTagInformation, &t, sizeof(t), &got);
		u.r.ReparseTag = t.ReparseTag;
		s = set_reparse(&o, &u, 8, FSCTL_DELETE_REPARSE_POINT);
		close(&o);
	} else if (!strcmp(op, "attr") && sscanf(text, "%*s %*s %lx", &seed) == 1) {
		FILE_BASIC_INFORMATION	i = { .FileAttributes = seed };
		ULONG	got;

		/* 2001-01-01, plus that many seconds */
		i.LastWriteTime.QuadPart = 126227808000000000LL + line * 10000000LL + 1234500;
		s = open_as(&o, a, FILE_WRITE_ATTRIBUTES, FILE_OPEN, 0);
		if (NT_SUCCESS(s)) {
			s = set(&o, FileBasicInformation, &i, sizeof(i), NULL, FALSE);
			close(&o);
		}
		if (NT_SUCCESS(s))
			s = open_as(&o, a, FILE_READ_ATTRIBUTES, FILE_OPEN, 0);
		if (NT_SUCCESS(s)) {
			LONGLONG	want = i.LastWriteTime.QuadPart;

			s = query(&o, FileBasicInformation, &i, sizeof(i), &got);
			check(i.LastWriteTime.QuadPart == want, "date de modification");
			check((i.FileAttributes & 7) == (seed & 7), "attributs");
			close(&o);
			if ((seed & 1) && !(i.FileAttributes & FILE_ATTRIBUTE_DIRECTORY))
				read_only(a);
		}
	} else if (!strcmp(op, "sync")) {
		s = open_as(&o, a, FILE_WRITE_DATA, FILE_OPEN, 0);
		if (NT_SUCCESS(s)) {
			s = flush(&o);
			close(&o);
		}
	} else if (!strcmp(op, "commit")) {		/* the whole volume */
		s = open_at(&o, NULL, NULL, 0, FILE_READ_DATA | FILE_WRITE_DATA, ANY, FILE_OPEN, 0, 0);
		if (NT_SUCCESS(s)) {
			s = flush(&o);
			close(&o);
		}
	} else if (!strcmp(op, "stranger")) {
		access = errors;
		s = stranger(a);
		if (errors != (int)access)
			host_printf("# stranger %s\n", a);
	} else if (!strcmp(op, "label")) {
		s = open_at(&o, NULL, NULL, 0, FILE_READ_DATA | FILE_WRITE_DATA, ANY, FILE_OPEN, 0, 0);
		if (NT_SUCCESS(s)) {
			check(set_label(&o, "treize lettre") == STATUS_INVALID_VOLUME_LABEL, "etiquette trop longue");
			s = set_label(&o, a);
			close(&o);
		}
	} else if (!strcmp(op, "move")) {
		s = move_some(a);
	} else if (!strcmp(op, "everywhere")) {
		s = move_everywhere(a);
	} else if (!strcmp(op, "absent")) {		/* opens that fail keep nothing, even before a dismount */
		static const char	*names[] = { "absent####", "vide/absent####", "absent####/b", "plein/absent####" };
		LONG			mine, core;
		ULONG			i, n;
		char			name[40];

		for (n = 0; n < 2; n++) {		/* the first time, directories are read */
			mine = pools;
			core = pools_core;
			for (i = 0; i < 2000; i++) {
				strcpy(name, names[i % 4]);
				number(strchr(name, '#'), n * 2000 + i);
				if (NT_SUCCESS(open_as(&o, name, access, i & 4 ? FILE_OPEN : FILE_OVERWRITE, 0)))
					check(FALSE, "fichier absent");
			}
			for (i = 0; i < 500; i++) {	/* present, but refused */
				if (NT_SUCCESS(open_as(&o, i & 1 ? "vide" : "plein", access, i & 2 ? FILE_CREATE : FILE_OPEN,
						       i & 1 ? FILE_NON_DIRECTORY_FILE : FILE_DIRECTORY_FILE)))
					check(FALSE, "ouverture refusee");
			}
		}
		host_printf("# 2500 ouvertures refusees : %d blocs, libxfs %d de plus\n", pools - mine, pools_core - core);
		check(pools == mine && pools_core == core, "ouvertures refusees : memoire gardee");
		s = STATUS_SUCCESS;
	} else if (!strcmp(op, "memory")) {		/* tests/fsd.sh compares them */
		run_background();
		host_printf("# memoire : %d blocs, libxfs %d hors tampons, %d en tout, %d Kio\n", pools, pools_beside_buffers(),
			    pools_core, (int)(pool_bytes >> 10));
		s = STATUS_SUCCESS;
	} else if (!strcmp(op, "during")) {
		s = during(a, text);
	} else if (!strcmp(op, "kernel") || !strcmp(op, "user")) {	/* who asks from now on */
		requestor = *op == 'k' ? KernelMode : UserMode;
		s = STATUS_SUCCESS;
	} else if (!strcmp(op, "pin")) {		/* as BitLocker does for its files */
		MARK_HANDLE_INFO	mark = { .HandleInfo = MARK_HANDLE_PROTECT_CLUSTERS };

		s = open_as(&o, a, access, FILE_OPEN, 0);
		if (NT_SUCCESS(s)) {
			s = fsctl(&o, FSCTL_MARK_HANDLE, &mark, sizeof(mark), NULL);
			close(&o);
		}
	} else if (!strcmp(op, "kept")) {		/* written, and the file stays open */
		static UCHAR	data[8192];
		ULONG		writes;

		s = open_as(&o, a, access, FILE_OPEN_IF, 0);
		if (!NT_SUCCESS(s))
			return s;
		check(NT_SUCCESS(write_at(&o, data, 8192, 0, FALSE)), "fichier garde ouvert");
		check(!dirty_pages() == (disk.hotplug == 1), "grande ecriture, fichier garde ouvert");
		check(NT_SUCCESS(write_at(&o, data, 100, 8192, FALSE)), "fichier garde ouvert");
		check(dirty_pages(), "petite ecriture gardee par le cache");
		run_background();
		check(!dirty_pages() == (disk.hotplug == 1), "petite ecriture, fichier garde ouvert");
		writes = disk.writes;
		run_background();
		check(disk.writes == writes, "rien de plus a ecrire");
		close(&o);
	} else if (!strcmp(op, "broken")) {		/* the disk refuses to write, with "externe" */
		static UCHAR	data[8192];

		disk.media = TRUE;
		s = open_as(&o, a, access, FILE_OPEN_IF, 0);
		if (!NT_SUCCESS(s))
			return s;
		run_background();
		check(NT_SUCCESS(write_at(&o, data, 100, 0, FALSE)), "ecriture dans le cache");
		disk.broken = 1;
		run_background();
		check(lost_messages == 1 && lost_events == 1 && wcsstr(lost_name, L"Volume5\\"), "perte dite, fichier ouvert");
		check(NT_SUCCESS(write_at(&o, data, 100, 0, FALSE)), "ecriture dans le cache");
		disk.broken = 1;
		close(&o);
		check(lost_messages == 2 && lost_events == 2, "perte dite a la fermeture");
		disk.broken = 100000;			/* then the journal itself */
		s = open_as(&o, "autre", access, FILE_CREATE, 0);
		if (NT_SUCCESS(s))
			close(&o);
		check(lost_messages == 3 && lost_events == 3 && !wcscmp(lost_name, L"\\Device\\HarddiskVolume5"), "journal perdu");
		run_background();
		check(lost_messages == 3, "dit une fois");
		disk.broken = 0;
		s = STATUS_SUCCESS;
	} else if (!strcmp(op, "denied")) {
		s = denied(a, *b);
	} else if (!strcmp(op, "lost")) {		/* an ordinary copy, then the disk refuses */
		static UCHAR		data[8192];
		static const char	*when[] = { "en une seconde", "vidage du volume", "verrouillage", "demontage", "arret" };
		struct open		v;
		PMDL			mdl;
		ULONG			got;
		LONG			said;
		int			i;

		disk.media = TRUE;
		for (i = 0; i < 10; i++) {		/* 5 to 9: the cache tried first, and forgot */
			s = open_as(&o, a, access, FILE_OPEN_IF, 0);
			if (!NT_SUCCESS(s))
				return s;
			run_background();
			said = lost_messages;
			check(NT_SUCCESS(write_at(&o, data, sizeof(data), 0, FALSE)), "ecriture dans le cache");
			close(&o);
			check(lost_messages == said, "rien a dire, tout est en memoire");
			disk.broken = 100000;
			if (i >= 5) {
				cache_forgets = TRUE;
				lazy_writer(1);
				cache_forgets = FALSE;
				check(!dirty_pages(), "donnees oubliees par le cache");
			} else if (!i) {
				lazy_writer(1);
			}
			s = open_at(&v, NULL, NULL, 0, FILE_READ_DATA | FILE_WRITE_DATA, ANY, FILE_OPEN, 0, 0);
			check(NT_SUCCESS(s), "volume ouvert");
			got = 0;
			if (i % 5 == 0)
				run_background();
			else if (i % 5 == 1)
				check(!NT_SUCCESS(flush(&v)), "vidage : erreur rendue");
			else if (i % 5 == 2)
				check(!NT_SUCCESS(fsctl(&v, FSCTL_LOCK_VOLUME, NULL, 0, &got)), "verrouillage : erreur rendue");
			else if (i % 5 == 3)
				fsctl(&v, FSCTL_DISMOUNT_VOLUME, NULL, 0, &got);
			else
				shut_down();
			if (lost_messages == said)
				host_printf("perdu en silence : %s, %d\n", when[i % 5], i);
			check(lost_messages > said && lost_messages <= said + 2, "perte dite : le fichier, et le journal");
			close(&v);
			disk.broken = 0;
			if (!(disk.dev.Vpb->Flags & VPB_MOUNTED)) {
				run_background();
				s = mount();
			} else {
				lazy_writer(1);
				run_background();
				/* once the journal is refused, nothing gets a place on the disk any more */
				check(!dirty_pages() || lost_messages == said + 2, "ecrit ensuite");
				s = pnp(IRP_MN_QUERY_REMOVE_DEVICE);
				run_background();
				if (NT_SUCCESS(s))
					s = mount();
			}
			if (!NT_SUCCESS(s))
				return s;
		}
		/* the second try succeeds: nothing is lost, nothing to say */
		s = open_as(&o, a, access, FILE_OPEN_IF, 0);
		if (!NT_SUCCESS(s))
			return s;
		said = lost_messages;
		check(NT_SUCCESS(write_at(&o, data, sizeof(data), 0, FALSE)), "ecriture dans le cache");
		disk.broken = 1;
		lazy_writer(1);
		disk.broken = 0;
		run_background();
		check(!dirty_pages() && lost_messages == said, "second essai reussi, rien a dire");
		/* the cache forgets what was refused, and the user is told: the program must know it as well */
		check(NT_SUCCESS(write_at(&o, data, sizeof(data), 0, FALSE)), "ecriture dans le cache");
		forget();
		check(!dirty_pages(), "donnees oubliees par le cache");
		check(!NT_SUCCESS(read_at(&o, data, 4096, 0, TRUE, &got)), "lecture sans cache de ce qui est perdu");
		run_background();
		run_background();
		check(lost_messages == said + 1, "perte dite une fois");
		check(!NT_SUCCESS(flush(&o)), "vidage du fichier apres la perte");
		check(NT_SUCCESS(flush(&o)), "vidage suivant");
		said = lost_messages;
		/* the same for a write-through request */
		o.file.Flags |= FO_WRITE_THROUGH;
		disk.broken = 1;
		cache_forgets = TRUE;
		check(!NT_SUCCESS(write_at(&o, data, sizeof(data), 0, FALSE)), "ecriture immediate, perdue");
		cache_forgets = FALSE;
		disk.broken = 0;
		check(NT_SUCCESS(write_at(&o, data, sizeof(data), 0, FALSE)), "ecriture immediate, refaite");
		o.file.Flags &= ~FO_WRITE_THROUGH;
		check(NT_SUCCESS(flush(&o)), "vidage, tout est ecrit");
		/* in two steps and write-through: the error is raised by the cache, the pages are given back */
		o.file.Flags |= FO_WRITE_THROUGH;
		check(NT_SUCCESS(write_begin(&o, data, sizeof(data), 0, &mdl)), "ecriture en deux temps, debut");
		disk.broken = 1;
		check(!NT_SUCCESS(write_end(&o, sizeof(data), 0, mdl)), "ecriture en deux temps refusee par le disque");
		disk.broken = 0;
		o.file.Flags &= ~FO_WRITE_THROUGH;
		run_background();
		run_background();
		check(!dirty_pages(), "ecriture en deux temps, second essai");
		close(&o);
	} else if (!strcmp(op, "size") || !strcmp(op, "ready") || !strcmp(op, "cut") || !strcmp(op, "give-up")) {
		s = resize(op, atoi(a));
	} else if (!strcmp(op, "room") || !strcmp(op, "raw") || !strcmp(op, "lag") || !strcmp(op, "part") || !strcmp(op, "settle") || !strcmp(op, "coded") || !strcmp(op, "grown")) {
		s = room(op, atoi(a), !b || strcmp(b, "no"));
	} else if (!strcmp(op, "held") || !strcmp(op, "dropped")) {
		s = hold_through(op, atoi(a));
	} else if (!strcmp(op, "quiet")) {		/* quiet 1: Windows writes nothing by itself, until quiet 0 */
		quiet = a[0] == '1';
		s = STATUS_SUCCESS;
	} else if (!strcmp(op, "trim")) {
		s = trim_volume(atoi(a));
	} else if (!strcmp(op, "have")) {		/* already there */
		s = STATUS_SUCCESS;
	} else if (!strcmp(op, "hash")) {
		s = digest(a, line & 1);
	} else if (!strcmp(op, "mask")) {		/* mask 1, mask 0; mask 2: the program ends */
		s = mask(atoi(a));
	} else if (!strcmp(op, "grow")) {		/* appended with FILE_WRITE_THROUGH, the disk accepts b writes only */
		LONGLONG	old = size_of(a);

		s = open_as(&o, a, FILE_WRITE_DATA | SYNCHRONIZE, FILE_OPEN, FILE_WRITE_THROUGH);
		if (!NT_SUCCESS(s))
			return s;
		o.file.Flags |= FO_WRITE_THROUGH;
		fill(old, 65536, 1);
		disk.before = atoi(b);
		disk.broken = 1000;
		disk.flaky = TRUE;
		s = write_at(&o, data, 65536, old, TRUE);
		disk.before = disk.broken = 0;
		close(&o);
		host_printf("# ajout, %s ecritures : %08lx, %llu octets de plus\n", b, s, size_of(a) - old);
		if (size_of(a) != (NT_SUCCESS(s) ? old + 65536 : old))
			errors++, host_printf("ERREUR taille apres un ajout refuse\n");
		s = STATUS_SUCCESS;
	} else if (!strcmp(op, "deaf")) {		/* the disk refuses the next reads */
		disk.deaf = atoi(a);
		s = STATUS_SUCCESS;
	} else if (!strcmp(op, "hungry")) {
		hungry = a[0] == '1';
		s = STATUS_SUCCESS;
	} else if (!strcmp(op, "flaky")) {		/* accepts a writes, refuses b, then accepts again */
		disk.before = atoi(a);
		disk.broken = atoi(b);
		disk.flaky = TRUE;
		host_trace('X', line, NULL, 0);
		s = STATUS_SUCCESS;
	} else if (!strcmp(op, "remount")) {
		mask(2);
		s = eject();
		if (disk.flaky)
			give_up_pages();
		check_clean("ejection");
		if (NT_SUCCESS(s))
			s = mount();
	} else if (!strcmp(op, "lock")) {		/* lock, then unlock the volume */
		static BOOLEAN	repair;
		ULONG		got, writes;

		mask(2);
		s = open_at(&o, NULL, NULL, 0, FILE_READ_DATA | FILE_WRITE_DATA, ANY, FILE_OPEN, 0, 0);
		if (NT_SUCCESS(s)) {
			s = fsctl(&o, FSCTL_LOCK_VOLUME, NULL, 0, &got);
			writes = disk.writes;
			repair = !repair;
			if (NT_SUCCESS(s) && repair) {
				/* like xfs_repair: nothing of the driver may come over its work */
				run_background();
				check(NT_SUCCESS(fsctl(&o, FSCTL_DISMOUNT_VOLUME, NULL, 0, &got)), "demontage sous verrou");
				fsctl(&o, FSCTL_UNLOCK_VOLUME, NULL, 0, &got);
				close(&o);
				run_background();
				check(disk.writes == writes, "le driver a ecrit pendant ou apres une reparation");
				return mount();
			}
			if (NT_SUCCESS(s))
				s = fsctl(&o, FSCTL_UNLOCK_VOLUME, NULL, 0, &got);
			close(&o);
			/* files still held by the cache: volume to be mounted again */
			if (NT_SUCCESS(s) && !(disk.dev.Vpb->Flags & VPB_MOUNTED)) {
				run_background();
				s = mount();
			}
		}
	} else {
		s = STATUS_NOT_IMPLEMENTED;
	}
	return s;
}

static LONGLONG size_of(const char *path)
{
	FILE_STANDARD_INFORMATION	info = { .EndOfFile.QuadPart = -1 };
	struct open	o;
	ULONG		got;

	if (!NT_SUCCESS(open_as(&o, path, FILE_READ_ATTRIBUTES, FILE_OPEN, FILE_OPEN_REPARSE_POINT)))
		return -1;
	query(&o, FileStandardInformation, &info, sizeof(info), &got);
	close(&o);
	return info.EndOfFile.QuadPart;
}

/* the only name with spaces: written "System~Volume~Information" */
static void spaces(char *name)
{
	if (!strncmp(name, "System~Volume~Information", 25))
		name[6] = name[13] = ' ';
}

void write_test(const char *ops)
{
	static char	op[20], a[5000], b[5000];
	char		*text;
	NTSTATUS	s;

	run_background();
	while ((text = host_line(ops))) {
		line++;
		*a = *b = 0;
		sscanf(text, "%19s %4999s %4999s", op, a, b);
		spaces(a);
		spaces(b);
		if (disk.flaky && !(disk.dev.Vpb->Flags & VPB_MOUNTED) && !NT_SUCCESS(mount())) {
			host_printf("N %u montage\n", line);	/* refused writes, too */
			continue;
		}
		busy_close = !rnd(5);
		cache_forgets = hungry;		/* as Windows does, for lack of memory too */
		if (hungry && rnd(3))
			starve = rnd(2) ? rnd(8) : rnd(200);
		s = one(op, a, b, text);
		starve = -1;
		busy_close = FALSE;
		if (s == STATUS_DISK_FULL)
			full = TRUE;
		if (full && (s == STATUS_DISK_FULL || s == STATUS_OBJECT_NAME_NOT_FOUND ||
			     s == STATUS_OBJECT_PATH_NOT_FOUND || (names_kept && (s == STATUS_OBJECT_NAME_COLLISION || s == STATUS_DIRECTORY_NOT_EMPTY || s == STATUS_NOT_SAME_DEVICE)) ||
			     (read_only_kept && (s == STATUS_ACCESS_DENIED || s == STATUS_CANNOT_DELETE)) ||
			     (!strcmp(op, "unlink") && s == STATUS_NOT_A_REPARSE_POINT))) {
			if (!strcmp(op, "attr"))
				read_only_kept = TRUE;
			if (!strcmp(op, "mv") || !strcmp(op, "rm") || !strcmp(op, "unlink"))
				names_kept = TRUE;
			host_printf("F %u %lld\n", line, size_of(a));
		} else if (!NT_SUCCESS(s) && disk.flaky) {
			host_printf("N %u %x\n", line, s);
		} else if (!NT_SUCCESS(s)) {
			host_printf("ERREUR ligne %u : %x : %.200s\n", line, s, text);
			if (++errors > 5)
				return;
		}
		host_trace(!disk.flaky && (!strcmp(op, "commit") || !strcmp(op, "remount") || !strcmp(op, "lock")) ? 'C' : 'O', line, NULL, 0);
		if (hungry && rnd(2))
			starve = rnd(40);
		if (!quiet && !rnd(4))
			lazy_writer(1 + rnd(4));
		if (!quiet && !rnd(4))
			run_background();
		starve = -1;
	}
	mask(2);
	s = eject();
	if (disk.flaky)
		give_up_pages();
	if (s)
		check(FALSE, "ejection a la fin");
	check_clean("fin");
	if (refused)
		host_printf("%u refus faute de memoire\n", refused);
	host_printf("%u operations, %u signalements, %u deplacements, %u sans attente, %u TRIM pendant autre chose, %llu Mio en TRIM\n", line, reports, moves, asynchronous, slow_trims,
		    disk.trimmed >> 20);
}
