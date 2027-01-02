// SPDX-License-Identifier: GPL-2.0
/*
 * Tests of xfsfsd.sys on a disk image.
 *   fsd_test.exe xfsfsd.sys image arbre    describes the whole volume (see fsd_tree.py)
 *   fsd_test.exe xfsfsd.sys image limite   same, only start and end of large files
 *   fsd_test.exe xfsfsd.sys image unlock key [4096]	LUKS volume, key made by luks_test.exe
 *   fsd_test.exe xfsfsd.sys image regles   refused opens, dismount, removal...
 *   fsd_test.exe xfsfsd.sys image ecrire operations trace [sector [externe]]
 *   fsd_test.exe xfsfsd.sys image memoire  refuses each allocation, one after the other
 */
#include "test.h"
#include "../../driver/xfsfsd_ioctl.h"

static char	*sys_path, *image_path;
static LONG	base_pools, base_core;
static BOOLEAN	skip_middle;	/* a damaged size can exceed 2^60 */

static PDEVICE_OBJECT vdev(void) { return disk.dev.Vpb->DeviceObject; }

NTSTATUS mount(void)
{
	PIRP			irp = new_irp(IRP_MJ_FILE_SYSTEM_CONTROL, IRP_MN_MOUNT_VOLUME, NULL);
	PIO_STACK_LOCATION	sp = IoGetNextIrpStackLocation(irp);
	NTSTATUS		s;

	if (disk.dev.Vpb->Flags & VPB_MOUNTED)
		fatal("montage d'un disque deja monte");	/* Windows asks for none */
	sp->Parameters.MountVolume.Vpb = disk.dev.Vpb;
	sp->Parameters.MountVolume.DeviceObject = &disk.dev;
	disk.refs++;			/* the I/O manager only takes it back after a failure */
	s = send(fs_device, irp);
	free_irp(irp);
	if (NT_SUCCESS(s))
		disk.dev.Vpb->Flags |= VPB_MOUNTED;
	else
		disk.refs--;
	return s;
}

/* --- Open like the I/O manager --- */


static PVOID pool(SIZE_T n)
{
	LONG	f = fail_in;
	PVOID	p;

	fail_in = 0;
	rich = TRUE;
	p = ((PVOID (NTAPI *)(POOL_TYPE, SIZE_T, ULONG))mock_symbol("ExAllocatePoolWithTag"))(PagedPool, n, 'tseT');
	rich = FALSE;
	fail_in = f;
	return p;
}
void unpool(PVOID p) { if (p) ((void (NTAPI *)(PVOID))mock_symbol("ExFreePool"))(p); }

/* Path after a relative link, as Windows computes it. */
static WCHAR *follow(PFILE_OBJECT f, REPARSE_DATA_BUFFER *r)
{
	WCHAR	*name = f->FileName.Buffer, *out = pool(70000);
	ULONG	total = f->FileName.Length / 2, unparsed = r->Reserved / 2;
	ULONG	at = total - unparsed, n = 0, i, k;
	WCHAR	*t = r->SymbolicLinkReparseBuffer.PathBuffer +
			r->SymbolicLinkReparseBuffer.SubstituteNameOffset / 2;
	ULONG	tl = r->SymbolicLinkReparseBuffer.SubstituteNameLength / 2;

	/* absolute, to another disk: only reached when refused operations changed what a path means */
	check(r->ReparseTag == IO_REPARSE_TAG_SYMLINK && (r->SymbolicLinkReparseBuffer.Flags == 1 ?
	      r->ReparseDataLength == 12 + 4 * tl : (disk.flaky || names_kept) && !r->SymbolicLinkReparseBuffer.Flags), "tampon de lien");
	check(name[0] == L'\\' && unparsed <= total && (!unparsed || name[at] == L'\\'), "partie restante du chemin");
	if (!tl || t[0] != L'\\') {			/* from the directory of the link */
		while (at && name[at - 1] != L'\\')
			at--;
		memcpy(out, name, at * 2);
		n = at;
	}
	memcpy(out + n, t, tl * 2);
	n += tl;
	memcpy(out + n, name + total - unparsed, unparsed * 2);
	n += unparsed;
	/* resolve "." and ".." */
	for (i = k = 0; i < n; ) {
		ULONG	e = i + 1;

		while (e < n && out[e] != L'\\')
			e++;
		if (e - i == 1 || (e - i == 2 && out[i + 1] == L'.')) {
			;
		} else if (e - i == 3 && out[i + 1] == L'.' && out[i + 2] == L'.') {
			while (k && out[--k] != L'\\')
				;
		} else {
			memmove(out + k, out + i, (e - i) * 2);
			k += e - i;
		}
		i = e;
	}
	if (!k)
		out[k++] = L'\\';
	out[k] = 0;
	return out;
}

NTSTATUS open_at(struct open *o, struct open *from, const WCHAR *path, ULONG chars,
			ACCESS_MASK access, ULONG share, ULONG disposition, ULONG options, UCHAR sl)
{
	PIRP			irp = new_irp(IRP_MJ_CREATE, 0, &o->file);
	PIO_STACK_LOCATION	sp = IoGetNextIrpStackLocation(irp);
	ACCESS_STATE		state;
	IO_SECURITY_CONTEXT	sec = { .AccessState = &state, .DesiredAccess = access };
	NTSTATUS		s;

	memset(o, 0, sizeof(*o));
	memset(&state, 0, sizeof(state));
	state.RemainingDesiredAccess = access;
	o->vpb = from ? from->vpb : disk.dev.Vpb;
	o->vpb->ReferenceCount++;
	o->file.Type = IO_TYPE_FILE;
	o->file.Size = sizeof(FILE_OBJECT);
	o->file.DeviceObject = &disk.dev;
	o->file.RelatedFileObject = from ? &from->file : NULL;
	o->file.Flags = FO_SYNCHRONOUS_IO;
	if (chars) {
		o->file.FileName.Buffer = pool(chars * 2);
		memcpy(o->file.FileName.Buffer, path, chars * 2);
		o->file.FileName.Length = o->file.FileName.MaximumLength = (USHORT)(chars * 2);
	}
	sp->Flags = sl;
	sp->Parameters.Create.SecurityContext = &sec;
	sp->Parameters.Create.Options = disposition << 24 | options;
	sp->Parameters.Create.ShareAccess = (USHORT)share;
	s = send(o->vpb->DeviceObject, irp);
	o->info = irp->IoStatus.Information;
	if (s == STATUS_REPARSE && o->info == IO_REPARSE_TAG_SYMLINK) {
		o->reparse = follow(&o->file, (PVOID)irp->Tail.Overlay.AuxiliaryBuffer);
		unpool(irp->Tail.Overlay.AuxiliaryBuffer);
	}
	if (s == STATUS_REPARSE && o->info != IO_REPARSE_TAG_SYMLINK)
		unpool(irp->Tail.Overlay.AuxiliaryBuffer);
	if (s != STATUS_SUCCESS) {
		check(!o->file.FsContext, "echec d'ouverture avec un FsContext");
		unpool(o->file.FileName.Buffer);
		o->file.FileName.Buffer = NULL;
		drop_vpb(o->vpb);
	}
	free_irp(irp);
	if (s == STATUS_REPARSE && disk.flaky) {	/* a link that ops thinks is gone */
		unpool(o->reparse);
		s = STATUS_STOPPED_ON_SYMLINK;
	}
	return s;
}

static NTSTATUS open_path(struct open *o, const WCHAR *path, ACCESS_MASK access, ULONG options)
{
	return open_at(o, NULL, path, (ULONG)wcslen(path), access, 7, FILE_OPEN, options, 0);
}

void close(struct open *o)
{
	PDEVICE_OBJECT	dev = o->vpb->DeviceObject;
	PIRP		irp = new_irp(IRP_MJ_CLEANUP, 0, &o->file);

	check(NT_SUCCESS(send(dev, irp)), "IRP_MJ_CLEANUP");
	free_irp(irp);
	unpool(o->file.FileName.Buffer);
	o->file.FileName.Buffer = NULL;
	if (cache_keeps(&o->file, o->vpb))
		return;
	irp = new_irp(IRP_MJ_CLOSE, 0, &o->file);
	check(NT_SUCCESS(send(dev, irp)), "IRP_MJ_CLOSE");
	free_irp(irp);
	drop_vpb(o->vpb);
}

/* --- Other requests --- */

NTSTATUS read_at(struct open *o, PVOID buf, ULONG len, LONGLONG off, BOOLEAN direct, ULONG *got)
{
	PIRP			irp = new_irp(IRP_MJ_READ, 0, &o->file);
	PIO_STACK_LOCATION	sp = IoGetNextIrpStackLocation(irp);
	NTSTATUS		s;

	irp->UserBuffer = buf;
	irp->Flags = direct ? IRP_NOCACHE : 0;
	sp->Parameters.Read.Length = len;
	sp->Parameters.Read.ByteOffset.QuadPart = off;
	s = send(o->vpb->DeviceObject, irp);
	*got = (ULONG)irp->IoStatus.Information;
	free_irp(irp);
	return s;
}

NTSTATUS query(struct open *o, int class, PVOID buf, ULONG len, ULONG *got)
{
	PIRP			irp = new_irp(IRP_MJ_QUERY_INFORMATION, 0, &o->file);
	PIO_STACK_LOCATION	sp = IoGetNextIrpStackLocation(irp);
	NTSTATUS		s;

	irp->AssociatedIrp.SystemBuffer = buf;
	sp->Parameters.QueryFile.Length = len;
	sp->Parameters.QueryFile.FileInformationClass = class;
	s = send(o->vpb->DeviceObject, irp);
	*got = (ULONG)irp->IoStatus.Information;
	check(*got <= len, "reponse plus grande que le tampon");
	free_irp(irp);
	return s;
}

NTSTATUS list(struct open *o, int class, const WCHAR *pattern, UCHAR flags, PVOID buf, ULONG len, ULONG *got)
{
	PIRP			irp = new_irp(IRP_MJ_DIRECTORY_CONTROL, IRP_MN_QUERY_DIRECTORY, &o->file);
	PIO_STACK_LOCATION	sp = IoGetNextIrpStackLocation(irp);
	UNICODE_STRING		name;
	NTSTATUS		s;

	if (pattern) {
		name.Buffer = (PWCH)pattern;
		name.Length = name.MaximumLength = (USHORT)(wcslen(pattern) * 2);
		sp->Parameters.QueryDirectory.FileName = &name;
	}
	sp->Flags = flags;
	irp->UserBuffer = buf;
	sp->Parameters.QueryDirectory.Length = len;
	sp->Parameters.QueryDirectory.FileInformationClass = class;
	s = send(o->vpb->DeviceObject, irp);
	*got = (ULONG)irp->IoStatus.Information;
	check(*got <= len, "liste plus grande que le tampon");
	free_irp(irp);
	return s;
}

NTSTATUS fsctl(struct open *o, ULONG code, PVOID buf, ULONG len, ULONG *got)
{
	PIRP			irp = new_irp(IRP_MJ_FILE_SYSTEM_CONTROL, IRP_MN_USER_FS_REQUEST, &o->file);
	PIO_STACK_LOCATION	sp = IoGetNextIrpStackLocation(irp);
	NTSTATUS		s;

	irp->AssociatedIrp.SystemBuffer = buf;
	sp->Parameters.FileSystemControl.FsControlCode = code;
	sp->Parameters.FileSystemControl.OutputBufferLength = len;
	sp->Parameters.FileSystemControl.InputBufferLength = len;
	if ((code & 3) == METHOD_NEITHER) {		/* a single buffer for both */
		sp->Parameters.FileSystemControl.Type3InputBuffer = buf;
		irp->UserBuffer = buf;
	}
	s = send(o->vpb->DeviceObject, irp);
	if (got)
		*got = (ULONG)irp->IoStatus.Information;
	free_irp(irp);
	return s;
}

NTSTATUS pnp(UCHAR minor)
{
	PIRP		irp = new_irp(IRP_MJ_PNP, minor, NULL);
	NTSTATUS	s;

	irp->IoStatus.Status = STATUS_NOT_SUPPORTED;
	s = send(vdev(), irp);
	free_irp(irp);
	return s;
}

void shut_down(void)
{
	PIRP	irp = new_irp(IRP_MJ_SHUTDOWN, 0, NULL);

	check(send(fs_device, irp) == STATUS_SUCCESS, "arret de Windows");
	free_irp(irp);
}

/* --- Description of the volume --- */

static void put_utf8(const WCHAR *s, ULONG n)
{
	char	out[4 * 1100], *o = out;
	ULONG	c;

	while (n--) {
		c = *s++;
		if (c >= 0xd800 && c < 0xdc00 && n) {
			c = 0x10000 + ((c - 0xd800) << 10) + (*s++ - 0xdc00);
			n--;
		}
		if (c < 0x80) {
			*o++ = (char)c;
		} else if (c < 0x800) {
			*o++ = (char)(0xc0 | c >> 6);
			*o++ = (char)(0x80 | (c & 63));
		} else if (c < 0x10000) {
			*o++ = (char)(0xe0 | c >> 12);
			*o++ = (char)(0x80 | (c >> 6 & 63));
			*o++ = (char)(0x80 | (c & 63));
		} else {
			*o++ = (char)(0xf0 | c >> 18);
			*o++ = (char)(0x80 | (c >> 12 & 63));
			*o++ = (char)(0x80 | (c >> 6 & 63));
			*o++ = (char)(0x80 | (c & 63));
		}
		if (o > out + sizeof(out) - 8) {
			*o = 0;
			host_printf("%s", out);
			o = out;
		}
	}
	*o = 0;
	host_printf("%s", out);
}

static UCHAR	data[1 << 20];
static ULONG	dir_no, file_no;

static void hash_file(struct open *o, LONGLONG size)
{
	char		hex[41];
	LONGLONG	off = 0;
	ULONG		got, len;
	BOOLEAN		direct = file_no++ & 1;
	NTSTATUS	s = STATUS_SUCCESS;
	int		before;

	host_sha1(0, NULL, 0, NULL);
	while (off < size) {
		/* without cache: multiples of sectors; with it: any sizes */
		len = direct ? sizeof(data) >> (off & 1) : 777777;
		memset(data, 0xAA, sizeof(data));
		before = asynchronous;
		s = read_at(o, data, len, off, direct, &got);
		if (!NT_SUCCESS(s) || got != min((LONGLONG)len, size - off)) {
			host_printf("ERREUR lecture %x a %lld, %u octets\n", s, off, got);
			errors++;
			break;
		}
		/* the program keeps the position of a request that nobody waits for */
		check(asynchronous != before || o->file.CurrentByteOffset.QuadPart == off + got, "position courante");
		host_sha1(1, data, got, NULL);
		off += got;
		if (skip_middle && size - off > 4 << 20)
			off = (size & ~0xfffLL) - (1 << 20);
	}
	check(read_at(o, data, 4096, (size + 4095) & ~4095LL, direct, &got) == STATUS_END_OF_FILE && !got, "lecture apres la fin");
	host_sha1(2, NULL, 0, hex);
	host_printf(" %s", hex);
}

struct child { struct child *next; ULONG chars; ULONG attributes; LONGLONG ino, size, mtime, alloc; WCHAR name[]; };

static struct child *children(struct open *dir)
{
	static const int	classes[] = { FileBothDirectoryInformation, FileIdBothDirectoryInformation,
					FileDirectoryInformation, FileFullDirectoryInformation, FileIdFullDirectoryInformation };
	static const ULONG	sizes[] = { 700, 4096, 65536, 1000000 };
	static UCHAR		buf[1000000];
	int			class = classes[dir_no % 5];
	ULONG			len = sizes[dir_no % 4], got, at;
	UCHAR			flags = dir_no % 7 == 3 ? SL_RETURN_SINGLE_ENTRY : 0;
	struct child		*head = NULL, *c;
	BOOLEAN			first = TRUE;
	NTSTATUS		s;

	dir_no++;
	for (;; first = FALSE) {
		s = list(dir, class, first && dir_no % 2 ? L"*" : NULL, flags, buf, len, &got);
		if (s == STATUS_NO_MORE_FILES || (first && s == STATUS_NO_SUCH_FILE))
			break;
		if (!NT_SUCCESS(s)) {
			host_printf("ERREUR liste %x\n", s);
			errors++;
			break;
		}
		for (at = 0;;) {
			FILE_BOTH_DIR_INFORMATION	*d = (PVOID)(buf + at);
			const WCHAR			*name = class == FileBothDirectoryInformation ? d->FileName :
				class == FileIdBothDirectoryInformation ? ((FILE_ID_BOTH_DIR_INFORMATION *)d)->FileName :
				class == FileDirectoryInformation ? ((FILE_DIRECTORY_INFORMATION *)d)->FileName :
				class == FileFullDirectoryInformation ? ((FILE_FULL_DIR_INFORMATION *)d)->FileName :
				((FILE_ID_FULL_DIR_INFORMATION *)d)->FileName;

			check(!(at & 7) && at + d->FileNameLength < got, "entree de dossier mal placee");
			if (!(d->FileNameLength == 2 && name[0] == L'.') &&
			    !(d->FileNameLength == 4 && name[0] == L'.' && name[1] == L'.')) {
				c = pool(sizeof(*c) + d->FileNameLength);
				c->chars = d->FileNameLength / 2;
				memcpy(c->name, name, d->FileNameLength);
				c->attributes = d->FileAttributes;
				c->size = d->EndOfFile.QuadPart;
				c->alloc = d->AllocationSize.QuadPart;
				c->mtime = d->LastWriteTime.QuadPart;
				c->ino = class == FileIdBothDirectoryInformation ? ((FILE_ID_BOTH_DIR_INFORMATION *)d)->FileId.QuadPart :
					class == FileIdFullDirectoryInformation ? ((FILE_ID_FULL_DIR_INFORMATION *)d)->FileId.QuadPart : 0;
				c->next = head;
				head = c;
			}
			check(!flags || !d->NextEntryOffset, "une seule entree demandee");
			if (!d->NextEntryOffset)
				break;
			at += d->NextEntryOffset;
		}
	}
	return head;
}

static void walk(struct open *dir, const WCHAR *path, ULONG chars)
{
	static UCHAR	info[70000];
	struct child	*list_of = children(dir), *c;
	struct open	o, o2, o3;
	NTSTATUS	s;
	WCHAR		*sub, *up;
	ULONG		n, got, i;
	BOOLEAN		is_link;
	LONGLONG	ino;

	while ((c = list_of)) {
		FILE_ALL_INFORMATION	*all = (PVOID)info;

		list_of = c->next;
		sub = pool((chars + c->chars + 2) * 2);
		memcpy(sub, path, chars * 2);
		n = chars;
		if (n > 1)
			sub[n++] = L'\\';
		memcpy(sub + n, c->name, c->chars * 2);
		n += c->chars;
		is_link = !!(c->attributes & FILE_ATTRIBUTE_REPARSE_POINT);

		/* from the root, then from the directory */
		s = open_at(&o, NULL, sub, n, FILE_GENERIC_READ, 7, FILE_OPEN, FILE_OPEN_REPARSE_POINT, 0);
		if (s != STATUS_SUCCESS) {
			host_printf("ERREUR ouverture %x ", s);
			put_utf8(sub, n);
			host_printf("\n");
			errors++;
			goto next;
		}
		check(query(&o, FileAllInformation, info, sizeof(info), &got) == STATUS_SUCCESS, "FileAllInformation");
		ino = all->InternalInformation.IndexNumber.QuadPart;
		check(!c->ino || c->ino == ino, "numero d'inode de la liste");
		check(c->attributes == all->BasicInformation.FileAttributes && c->size == all->StandardInformation.EndOfFile.QuadPart &&
		      c->alloc == all->StandardInformation.AllocationSize.QuadPart &&
		      c->mtime == all->BasicInformation.LastWriteTime.QuadPart, "liste et ouverture differentes");
		check(all->NameInformation.FileNameLength == n * 2 && !memcmp(all->NameInformation.FileName, sub, n * 2), "nom complet");

		s = open_at(&o2, dir, c->name, c->chars, FILE_READ_ATTRIBUTES, 7, FILE_OPEN, FILE_OPEN_REPARSE_POINT, 0);
		check(s == STATUS_SUCCESS && o2.file.FsContext == o.file.FsContext, "ouverture relative");
		if (s == STATUS_SUCCESS)
			close(&o2);

		/* case inverted: a file of the same name, otherwise the same one */
		up = pool(c->chars * 2);
		for (i = 0; i < c->chars; i++)
			up[i] = c->name[i] ^ ((c->name[i] | 32) >= L'a' && (c->name[i] | 32) <= L'z' ? 32 : 0);
		s = open_at(&o2, dir, up, c->chars, FILE_READ_ATTRIBUTES, 7, FILE_OPEN, FILE_OPEN_REPARSE_POINT, 0);
		check(s == STATUS_SUCCESS && (o2.file.FsContext == o.file.FsContext || (c->chars == 1 && (up[0] | 32) == L'a')),
		      "ouverture sans la casse");
		if (s == STATUS_SUCCESS)
			close(&o2);
		unpool(up);

		host_printf(is_link ? "L " : c->attributes & FILE_ATTRIBUTE_DIRECTORY ? "D " : "F ");
		put_utf8(sub, n);
		host_printf(" %lld %x %lld %lld %u", ino, c->attributes, c->size, c->mtime, all->StandardInformation.NumberOfLinks);
		if (is_link) {
			REPARSE_DATA_BUFFER	*r = (PVOID)info;

			s = fsctl(&o, FSCTL_GET_REPARSE_POINT, info, sizeof(info), &got);
			check(s == STATUS_SUCCESS && got == 8u + r->ReparseDataLength, "FSCTL_GET_REPARSE_POINT");
			host_printf(" ");
			put_utf8(r->SymbolicLinkReparseBuffer.PathBuffer, r->SymbolicLinkReparseBuffer.SubstituteNameLength / 2);

			/* follow, from the root and then from the directory */
			s = open_at(&o2, NULL, sub, n, FILE_READ_ATTRIBUTES, 7, FILE_OPEN, 0, 0);
			check(s == STATUS_REPARSE && o2.reparse, "lien suivi");
			s = open_at(&o3, dir, c->name, c->chars, FILE_READ_ATTRIBUTES, 7, FILE_OPEN, 0, 0);
			check(s == STATUS_REPARSE && o3.reparse && !wcscmp(o2.reparse, o3.reparse), "lien suivi depuis un dossier");
			unpool(o3.reparse);
			for (i = 0, s = STATUS_REPARSE; i < 40 && s == STATUS_REPARSE; i++) {
				WCHAR	*to = o2.reparse;

				s = open_path(&o2, to, FILE_READ_ATTRIBUTES, 0);
				unpool(to);
			}
			if (s == STATUS_REPARSE)
				unpool(o2.reparse);
			if (s == STATUS_SUCCESS) {
				query(&o2, FileInternalInformation, info, 8, &got);
				host_printf(" -> %lld", *(LONGLONG *)info);
				close(&o2);
			} else {
				host_printf(" -> rien");
			}
		} else if (!(c->attributes & FILE_ATTRIBUTE_DIRECTORY)) {
			hash_file(&o, c->size);
		}
		host_printf("\n");
		if (!is_link && (c->attributes & FILE_ATTRIBUTE_DIRECTORY))
			walk(&o, sub, n);
		close(&o);
next:
		unpool(sub);
		unpool(c);
	}
}

/* Nothing may remain after a dismount. */
void check_clean(const char *when)
{
	check(devices == 1, when);
	check(pools == base_pools + 1, when);		/* + the VPB of the disk */
	check(pools_core == base_core, when);
	check(!disk.refs, when);
	check(disk.dev.Vpb && !disk.dev.Vpb->DeviceObject && !disk.dev.Vpb->ReferenceCount, when);
	if (errors)
		host_printf("# %s : %d volumes, %d blocs (attendu %d), libxfs %d (attendu %d), %d Kio, %d references\n", when, devices - 1, pools, base_pools + 1, pools_core, base_core, (int)(pool_bytes >> 10), disk.refs);
	if (pools_core != base_core || pools != base_pools + 1)
		show_pools(8);
}

static void tree(void)
{
	struct open	root;
	static UCHAR	info[512];
	PIRP		irp;
	PIO_STACK_LOCATION sp;
	PFILE_FS_FULL_SIZE_INFORMATION fs = (PVOID)info;

	if (open_path(&root, L"\\", FILE_GENERIC_READ, FILE_DIRECTORY_FILE) != STATUS_SUCCESS) {
		check(FALSE, "ouverture de la racine");
		return;
	}
	irp = new_irp(IRP_MJ_QUERY_VOLUME_INFORMATION, 0, &root.file);
	sp = IoGetNextIrpStackLocation(irp);
	irp->AssociatedIrp.SystemBuffer = info;
	sp->Parameters.QueryVolume.Length = sizeof(info);
	sp->Parameters.QueryVolume.FsInformationClass = FileFsFullSizeInformation;
	check(send(vdev(), irp) == STATUS_SUCCESS, "taille du volume");
	free_irp(irp);
	host_printf("V ");
	put_utf8(disk.dev.Vpb->VolumeLabel, disk.dev.Vpb->VolumeLabelLength / 2);
	host_printf(" %lld %u\n", fs->TotalAllocationUnits.QuadPart, fs->SectorsPerAllocationUnit * fs->BytesPerSector);
	walk(&root, L"\\", 1);
	close(&root);
}

/* What Windows learns about a damaged volume: tests/fsd.sh knows what to expect. */
static void damage(void)
{
	struct open	v;
	ULONG		dirty = 9, got = 0, bits[70];
	NTSTATUS	s;
	static UCHAR	info[512];
	PFILE_FS_ATTRIBUTE_INFORMATION fs = (PVOID)info;
	PIRP		irp;
	PIO_STACK_LOCATION sp;

	if (open_path(&v, L"", FILE_READ_DATA, 0) != STATUS_SUCCESS) {
		check(FALSE, "ouverture du volume");
		return;
	}
	query(&v, FileStandardInformation, bits, sizeof(bits), &got);
	s = fsctl(&v, FSCTL_IS_VOLUME_DIRTY, &dirty, sizeof(dirty), &got);
	check(s == STATUS_SUCCESS && got == sizeof(dirty) && dirty <= VOLUME_IS_DIRTY, "FSCTL_IS_VOLUME_DIRTY");
	check(chkdsk_events <= 1, "un seul signalement");
	check(logged_events == chkdsk_events, "evenement 55 avec le signalement");
	run_work_items();
	host_printf("# abime : %u, signale %d fois, alerte %d fois\n", dirty, chkdsk_events, alerts / 2);
	s = fsctl(&v, FSCTL_XFSWIN_ALERT, NULL, 0, &got);
	check(NT_SUCCESS(s) == !!dirty, "FSCTL_XFSWIN_ALERT");
	run_work_items();
	check(!dirty || alerts >= 2, "alerte demandee");
	close(&v);

	/* GetVolumeInformation(), also when the root can't be read */
	if (open_path(&v, L"\\", FILE_READ_ATTRIBUTES | SYNCHRONIZE, 0) != STATUS_SUCCESS) {
		check(FALSE, "racine, pour le nom du systeme de fichiers");
		return;
	}
	irp = new_irp(IRP_MJ_QUERY_VOLUME_INFORMATION, 0, &v.file);
	sp = IoGetNextIrpStackLocation(irp);
	irp->AssociatedIrp.SystemBuffer = info;
	sp->Parameters.QueryVolume.Length = sizeof(info);
	sp->Parameters.QueryVolume.FsInformationClass = FileFsAttributeInformation;
	check(send(vdev(), irp) == STATUS_SUCCESS && fs->FileSystemNameLength == 6 &&
	      !memcmp(fs->FileSystemName, L"XFS", 6), "nom du systeme de fichiers");
	free_irp(irp);
	close(&v);
}

/* --- Rules: volume that contains A, a, dossier\fichier and lien -> dossier --- */

static void expect(NTSTATUS got, NTSTATUS want, const char *what)
{
	if (got != want) {
		host_printf("ERREUR %s : %x au lieu de %x\n", what, got, want);
		errors++;
	}
}

static NTSTATUS try_open(const WCHAR *path, ACCESS_MASK access, ULONG disposition, ULONG options, UCHAR sl)
{
	struct open	o;
	NTSTATUS	s = open_at(&o, NULL, path, (ULONG)wcslen(path), access, 7, disposition, options, sl);

	if (s == STATUS_SUCCESS)
		close(&o);
	if (s == STATUS_REPARSE)
		unpool(o.reparse);
	return s;
}

static LONGLONG ino_of(const WCHAR *path)
{
	struct open	o;
	LONGLONG	ino = -1;
	ULONG		got;

	if (open_path(&o, path, FILE_READ_ATTRIBUTES, 0) == STATUS_SUCCESS) {
		query(&o, FileInternalInformation, &ino, 8, &got);
		close(&o);
	}
	return ino;
}

static void remount(void)
{
	expect(mount(), STATUS_SUCCESS, "remontage");
}

static NTSTATUS write_volume(struct open *v, ULONG len)
{
	PIRP			irp = new_irp(IRP_MJ_WRITE, 0, &v->file);
	PIO_STACK_LOCATION	sp = IoGetNextIrpStackLocation(irp);
	NTSTATUS		s;

	irp->UserBuffer = data;
	irp->Flags = IRP_NOCACHE;
	sp->Parameters.Write.Length = len;
	s = send(v->vpb->DeviceObject, irp);
	free_irp(irp);
	return s;
}

static void rules(void)
{
	struct open	o, v, w, l;
	ULONG		got;
	PIRP		irp;
	NTSTATUS	s;
	FILE_FS_PERSISTENT_VOLUME_INFORMATION state = { 9, ~0u, 1, 0 };

	/* what BitLocker waits for, and asks */
	if (open_path(&o, L"\\", FILE_READ_ATTRIBUTES | SYNCHRONIZE, 0) == STATUS_SUCCESS) {
		expect(fsctl(&o, FSCTL_QUERY_PERSISTENT_VOLUME_STATE, &state, sizeof(state), &got), STATUS_SUCCESS, "etat permanent");
		check(got == sizeof(state) && !(state.VolumeFlags & ~PERSISTENT_VOLUME_STATE_SHORT_NAME_CREATION_DISABLED), "etat permanent");
		expect(fsctl(&o, FSCTL_GET_RETRIEVAL_POINTER_BASE, &state, sizeof(state), &got), STATUS_SUCCESS, "debut des clusters");
		check(got == 8 && !*(LONGLONG *)&state, "debut des clusters");
		expect(fsctl(&o, FSCTL_MARK_HANDLE, &state, sizeof(state), &got), STATUS_INVALID_DEVICE_REQUEST, "FSCTL_MARK_HANDLE demande par un programme");
		check(mount_events == 1, "montage annonce une fois");
		close(&o);
	} else {
		check(FALSE, "racine");
	}

	/* paths */
	expect(try_open(L"\\absent", FILE_READ_DATA, FILE_OPEN, 0, 0), STATUS_OBJECT_NAME_NOT_FOUND, "nom absent");
	expect(try_open(L"\\absent\\x", FILE_READ_DATA, FILE_OPEN, 0, 0), STATUS_OBJECT_PATH_NOT_FOUND, "dossier absent");
	expect(try_open(L"\\a\\x", FILE_READ_DATA, FILE_OPEN, 0, 0), STATUS_OBJECT_PATH_NOT_FOUND, "fichier pris pour un dossier");
	expect(try_open(L"\\dossier\\\\fichier", FILE_READ_DATA, FILE_OPEN, 0, 0), STATUS_OBJECT_NAME_INVALID, "double barre");
	expect(try_open(L"\\dossier\\..\\a", FILE_READ_DATA, FILE_OPEN, 0, 0), STATUS_OBJECT_NAME_INVALID, "..");
	expect(try_open(L"\\a:flux", FILE_READ_DATA, FILE_OPEN, 0, 0), STATUS_OBJECT_NAME_INVALID, "flux nomme");
	expect(try_open(L"\\DOSSIER\\Fichier", FILE_READ_DATA, FILE_OPEN, 0, 0), STATUS_SUCCESS, "autre casse");
	expect(try_open(L"\\DOSSIER\\Fichier", FILE_READ_DATA, FILE_OPEN, 0, SL_CASE_SENSITIVE), STATUS_OBJECT_PATH_NOT_FOUND, "casse exacte demandee");
	expect(try_open(L"\\dossier\\", FILE_READ_DATA, FILE_OPEN, 0, 0), STATUS_SUCCESS, "barre finale, dossier");
	expect(try_open(L"\\a\\", FILE_READ_DATA, FILE_OPEN, 0, 0), STATUS_NOT_A_DIRECTORY, "barre finale, fichier");
	check(ino_of(L"\\A") != ino_of(L"\\a") && ino_of(L"\\A") > 0, "A et a sont deux fichiers");
	expect(try_open(L"\\lien\\fichier", FILE_READ_DATA, FILE_OPEN, 0, 0), STATUS_REPARSE, "a travers un lien");
	expect(open_at(&l, NULL, L"\\lien\\", 6, FILE_READ_DATA, 7, FILE_OPEN, 0, 0), STATUS_REPARSE, "lien, barre finale");
	check(l.reparse && !wcscmp(l.reparse, L"\\dossier"), "lien, barre finale : bon dossier");
	unpool(l.reparse);

	/* options and rights */
	expect(try_open(L"\\a", FILE_READ_DATA, FILE_OPEN, FILE_DIRECTORY_FILE, 0), STATUS_NOT_A_DIRECTORY, "FILE_DIRECTORY_FILE");
	expect(try_open(L"\\dossier", FILE_READ_DATA, FILE_OPEN, FILE_NON_DIRECTORY_FILE, 0), STATUS_FILE_IS_A_DIRECTORY, "FILE_NON_DIRECTORY_FILE");
	expect(try_open(L"\\a", FILE_WRITE_DATA, FILE_OPEN, 0, 0), STATUS_ACCESS_DENIED, "ouverture en ecriture");
	expect(try_open(L"\\a", DELETE, FILE_OPEN, 0, 0), STATUS_MEDIA_WRITE_PROTECTED, "suppression");
	expect(try_open(L"\\a", FILE_READ_DATA, FILE_OPEN, FILE_DELETE_ON_CLOSE, 0), STATUS_CANNOT_DELETE, "FILE_DELETE_ON_CLOSE");
	expect(try_open(L"\\a", MAXIMUM_ALLOWED, FILE_OPEN, 0, 0), STATUS_SUCCESS, "MAXIMUM_ALLOWED");
	expect(try_open(L"\\a", FILE_READ_DATA, FILE_CREATE, 0, 0), STATUS_OBJECT_NAME_COLLISION, "FILE_CREATE existant");
	expect(try_open(L"\\neuf", FILE_READ_DATA, FILE_CREATE, 0, 0), STATUS_MEDIA_WRITE_PROTECTED, "FILE_CREATE nouveau");
	expect(try_open(L"\\neuf", FILE_READ_DATA, FILE_OPEN_IF, 0, 0), STATUS_MEDIA_WRITE_PROTECTED, "FILE_OPEN_IF nouveau");
	expect(try_open(L"\\a", FILE_READ_DATA, FILE_OPEN_IF, 0, 0), STATUS_SUCCESS, "FILE_OPEN_IF existant");
	expect(try_open(L"\\a", FILE_READ_DATA, FILE_OVERWRITE_IF, 0, 0), STATUS_MEDIA_WRITE_PROTECTED, "FILE_OVERWRITE_IF");
	expect(try_open(L"\\a", FILE_READ_DATA, FILE_OPEN, 0, SL_OPEN_PAGING_FILE), STATUS_ACCESS_DENIED, "fichier d'echange");

	/* share access */
	expect(open_at(&o, NULL, L"\\a", 2, FILE_READ_DATA, 0, FILE_OPEN, 0, 0), STATUS_SUCCESS, "ouverture exclusive");
	expect(try_open(L"\\a", FILE_READ_DATA, FILE_OPEN, 0, 0), STATUS_SHARING_VIOLATION, "partage refuse");
	expect(try_open(L"\\a", FILE_READ_ATTRIBUTES, FILE_OPEN, 0, 0), STATUS_SHARING_VIOLATION * 0, "attributs toujours lisibles");
	close(&o);

	/* nothing is below the volume itself, nor below a file */
	expect(open_at(&o, NULL, NULL, 0, FILE_READ_ATTRIBUTES, 7, FILE_OPEN, 0, 0), STATUS_SUCCESS, "volume");
	expect(open_at(&w, &o, L"a", 1, FILE_READ_ATTRIBUTES, 7, FILE_OPEN, 0, 0), STATUS_OBJECT_PATH_NOT_FOUND, "nom relatif au volume");
	expect(open_at(&w, &o, L"\\a", 2, FILE_READ_ATTRIBUTES, 7, FILE_OPEN, 0, 0), STATUS_OBJECT_PATH_NOT_FOUND, "chemin relatif au volume");
	close(&o);
	expect(open_path(&o, L"\\a", FILE_READ_ATTRIBUTES, 0), STATUS_SUCCESS, "fichier");
	expect(open_at(&w, &o, L"a", 1, FILE_READ_ATTRIBUTES, 7, FILE_OPEN, 0, 0), STATUS_OBJECT_PATH_NOT_FOUND, "nom relatif a un fichier");
	close(&o);

	/* opened without reading, then read again */
	expect(open_path(&o, L"\\dossier\\fichier", FILE_READ_ATTRIBUTES, 0), STATUS_SUCCESS, "attributs seuls");
	expect(read_at(&o, data, 512, 0, FALSE, &got), STATUS_ACCESS_DENIED, "lecture sans droit");
	expect(open_path(&w, L"\\dossier\\fichier", FILE_READ_DATA, 0), STATUS_SUCCESS, "seconde ouverture, en lecture");
	expect(read_at(&w, data, 512, 0, FALSE, &got), STATUS_SUCCESS, "lecture par la seconde ouverture");
	expect(read_at(&w, data, 100, 0, TRUE, &got), STATUS_INVALID_PARAMETER, "lecture directe mal alignee");
	close(&w);
	close(&o);

	/* listings: exact name, wildcard, buffer too short, resume */
	expect(open_path(&o, L"\\", FILE_READ_DATA, FILE_DIRECTORY_FILE), STATUS_SUCCESS, "racine");
	expect(list(&o, FileBothDirectoryInformation, L"DOSSIER", 0, data, 4096, &got), STATUS_SUCCESS, "liste d'un nom");
	check(got == 94 + 14 && !memcmp(data + 94, L"dossier", 14), "nom rendu avec sa casse");
	expect(list(&o, FileBothDirectoryInformation, NULL, 0, data, 4096, &got), STATUS_NO_MORE_FILES, "suite d'un nom");
	expect(list(&o, FileBothDirectoryInformation, NULL, SL_RESTART_SCAN, data, 4096, &got), STATUS_SUCCESS, "nouvelle liste du meme nom");
	close(&o);
	expect(open_path(&o, L"\\", FILE_READ_DATA, FILE_DIRECTORY_FILE), STATUS_SUCCESS, "racine");
	expect(list(&o, FileNamesInformation, L"dos*", 0, data, 14, &got), STATUS_BUFFER_OVERFLOW, "nom coupe");
	expect(list(&o, FileNamesInformation, NULL, 0, data, 4096, &got), STATUS_NO_MORE_FILES, "suite apres un nom coupe");
	expect(list(&o, FileNamesInformation, NULL, 0, data, 4, &got), STATUS_INFO_LENGTH_MISMATCH, "tampon minuscule");
	expect(list(&o, 200, NULL, 0, data, 4096, &got), STATUS_INVALID_INFO_CLASS, "classe inconnue");
	close(&o);
	expect(open_path(&o, L"\\", FILE_READ_DATA, FILE_DIRECTORY_FILE), STATUS_SUCCESS, "racine");
	expect(list(&o, FileNamesInformation, L"zz*", 0, data, 4096, &got), STATUS_NO_SUCH_FILE, "aucun nom");

	/* a pending change notification ends at the close */
	irp = new_irp(IRP_MJ_DIRECTORY_CONTROL, IRP_MN_NOTIFY_CHANGE_DIRECTORY, &o.file);
	expect(send(vdev(), irp), STATUS_PENDING, "attente de changement");
	close(&o);
	expect(irp->IoStatus.Status, STATUS_NOTIFY_CLEANUP, "fin de l'attente");
	free_irp(irp);

	/* locking */
	expect(open_path(&v, L"", FILE_READ_DATA | FILE_WRITE_DATA, 0), STATUS_SUCCESS, "ouverture du volume");
	expect(open_path(&o, L"\\a", FILE_READ_DATA, 0), STATUS_SUCCESS, "fichier ouvert");
	expect(fsctl(&v, FSCTL_LOCK_VOLUME, NULL, 0, NULL), STATUS_ACCESS_DENIED, "verrou avec un fichier ouvert");
	expect(pnp(IRP_MN_QUERY_REMOVE_DEVICE), STATUS_ACCESS_DENIED, "ejection avec un fichier ouvert");
	close(&o);
	expect(write_volume(&v, 512), STATUS_ACCESS_DENIED, "ecriture sans verrou");
	expect(fsctl(&v, FSCTL_LOCK_VOLUME, NULL, 0, NULL), STATUS_SUCCESS, "verrou");
	expect(try_open(L"\\a", FILE_READ_DATA, FILE_OPEN, 0, 0), STATUS_ACCESS_DENIED, "ouverture sous verrou");
	expect(fsctl(&v, FSCTL_UNLOCK_VOLUME, NULL, 0, NULL), STATUS_SUCCESS, "deverrouillage");
	expect(try_open(L"\\a", FILE_READ_DATA, FILE_OPEN, 0, 0), STATUS_SUCCESS, "ouverture apres le verrou");
	expect(read_at(&v, data, 512, 0, TRUE, &got), STATUS_SUCCESS, "lecture du volume");
	check(got == 512 && !memcmp(data, "XFSB", 4), "contenu du volume");

	/* format: lock, write, dismount; the handle can still be used */
	expect(fsctl(&v, FSCTL_LOCK_VOLUME, NULL, 0, NULL), STATUS_SUCCESS, "verrou");
	expect(write_volume(&v, 4096), STATUS_SUCCESS, "ecriture sous verrou");
	expect(fsctl(&v, FSCTL_DISMOUNT_VOLUME, NULL, 0, NULL), STATUS_SUCCESS, "demontage");
	expect(write_volume(&v, 4096), STATUS_SUCCESS, "ecriture apres le demontage");
	expect(fsctl(&v, FSCTL_IS_VOLUME_MOUNTED, NULL, 0, NULL), STATUS_VOLUME_DISMOUNTED, "FSCTL_IS_VOLUME_MOUNTED");
	/* nobody mounts the disk again under this program */
	check(disk.dev.Vpb == v.vpb && (v.vpb->Flags & VPB_MOUNTED), "VPB garde apres le demontage");
	expect(try_open(L"\\a", FILE_READ_DATA, FILE_OPEN, 0, 0), STATUS_VOLUME_DISMOUNTED, "ouverture pendant le formatage");
	expect(try_open(L"", FILE_READ_DATA, FILE_OPEN, 0, 0), STATUS_VOLUME_DISMOUNTED, "volume pendant le formatage");
	expect(write_volume(&v, 4096), STATUS_SUCCESS, "ecriture encore permise");
	expect(fsctl(&v, FSCTL_UNLOCK_VOLUME, NULL, 0, NULL), STATUS_SUCCESS, "deverrouillage apres le demontage");
	check(disk.dev.Vpb != v.vpb, "nouveau VPB apres le deverrouillage");
	remount();
	expect(try_open(L"\\a", FILE_READ_DATA, FILE_OPEN, 0, 0), STATUS_SUCCESS, "nouveau montage, ancienne poignee ouverte");
	close(&v);
	check(devices == 2, "ancien volume libere");

	/* dismounted without a lock: until the handle is closed */
	expect(open_path(&v, L"", FILE_READ_DATA | FILE_WRITE_DATA, 0), STATUS_SUCCESS, "volume");
	expect(fsctl(&v, FSCTL_DISMOUNT_VOLUME, NULL, 0, NULL), STATUS_SUCCESS, "demontage sans verrou");
	check(disk.dev.Vpb == v.vpb, "VPB garde sans verrou");
	expect(try_open(L"\\a", FILE_READ_DATA, FILE_OPEN, 0, 0), STATUS_VOLUME_DISMOUNTED, "ouverture avant la fermeture");
	close(&v);
	check_clean("demontage, puis fermeture");
	remount();

	/* unplugged meanwhile */
	expect(open_path(&v, L"", FILE_READ_DATA | FILE_WRITE_DATA, 0), STATUS_SUCCESS, "volume");
	expect(fsctl(&v, FSCTL_LOCK_VOLUME, NULL, 0, NULL), STATUS_SUCCESS, "verrou");
	expect(fsctl(&v, FSCTL_DISMOUNT_VOLUME, NULL, 0, NULL), STATUS_SUCCESS, "demontage");
	expect(pnp(IRP_MN_SURPRISE_REMOVAL), STATUS_SUCCESS, "arrachage pendant le formatage");
	check(disk.dev.Vpb != v.vpb, "VPB rendu a l'arrachage");
	close(&v);
	check_clean("arrachage pendant le formatage");
	remount();

	/* write then close without dismounting: the content read is stale */
	expect(open_path(&v, L"", FILE_READ_DATA | FILE_WRITE_DATA, 0), STATUS_SUCCESS, "volume");
	expect(fsctl(&v, FSCTL_LOCK_VOLUME, NULL, 0, NULL), STATUS_SUCCESS, "verrou");
	expect(write_volume(&v, 4096), STATUS_SUCCESS, "ecriture");
	close(&v);
	check_clean("demontage a la fermeture");

	/* eject */
	remount();
	expect(pnp(IRP_MN_QUERY_REMOVE_DEVICE), STATUS_SUCCESS, "ejection");
	check_clean("ejection");

	/* unplugged, with open files */
	remount();
	expect(open_path(&o, L"\\dossier\\fichier", FILE_READ_DATA, 0), STATUS_SUCCESS, "fichier");
	expect(open_path(&w, L"\\", FILE_READ_DATA, 0), STATUS_SUCCESS, "racine");
	expect(read_at(&o, data, 512, 0, FALSE, &got), STATUS_SUCCESS, "lecture avant l'arrachage");
	disk.gone = TRUE;
	expect(read_at(&o, data, 512, 0, FALSE, &got), STATUS_NO_SUCH_DEVICE, "lecture pendant l'arrachage");
	expect(pnp(IRP_MN_SURPRISE_REMOVAL), STATUS_SUCCESS, "arrachage");
	expect(read_at(&o, data, 512, 0, FALSE, &got), STATUS_VOLUME_DISMOUNTED, "lecture apres l'arrachage");
	expect(list(&w, FileNamesInformation, NULL, 0, data, 4096, &got), STATUS_VOLUME_DISMOUNTED, "liste apres l'arrachage");
	expect(query(&o, FileStandardInformation, data, 100, &got), STATUS_SUCCESS, "informations apres l'arrachage");
	close(&o);
	close(&w);
	check_clean("arrachage");
	disk.gone = FALSE;

	/* verification of a removable medium: same disk, then changed disk */
	remount();
	disk.dev.Flags |= DO_VERIFY_VOLUME;
	expect(try_open(L"\\a", FILE_READ_DATA, FILE_OPEN, 0, 0), STATUS_SUCCESS, "meme disque");
	check(!(disk.dev.Flags & DO_VERIFY_VOLUME), "verification terminee");
	expect(open_path(&o, L"\\a", FILE_READ_DATA, 0), STATUS_SUCCESS, "fichier");
	disk.dev.Flags |= DO_VERIFY_VOLUME;
	disk.gone = TRUE;
	s = open_path(&w, L"\\a", FILE_READ_DATA, 0);
	expect(s, STATUS_REPARSE, "disque change");
	check(w.info == IO_REMOUNT, "IO_REMOUNT");
	disk.gone = FALSE;
	disk.dev.Flags &= ~DO_VERIFY_VOLUME;
	close(&o);
	check_clean("disque change");

	announce_volume(FALSE, FALSE);
	check(letters == 1, "lettre de lecteur");
	announce_volume(FALSE, TRUE);
	check(!registry, "volume ordinaire : l'affaire de Windows");
	announce_volume(TRUE, FALSE);
	check(letters == 2 && points == 2, "partition Linux : lettre");
	announce_volume(TRUE, TRUE);
	check(!points && registry == 2, "partition Linux retiree : lettre liberee, et gardee pour son retour");
	announce_volume(TRUE, TRUE);
	check(registry == 2, "partition Linux deja retiree");
	no_new_letter = TRUE;
	announce_volume(TRUE, FALSE);
	check(letters == 2 && !points, "lettres automatiques interdites : rien pour un volume inconnu");
	no_new_letter = FALSE;
	host_printf("regles : %d erreur(s)\n", errors);
}

/* --- Each allocation refused in turn --- */

static void one_pass(void)
{
	static UCHAR	buf[70000];
	struct open	o;
	ULONG		got;
	NTSTATUS	s;

	if (NT_SUCCESS(mount())) {
		check(vdev() != NULL, "montage reussi sans volume");
		if (NT_SUCCESS(open_path(&o, L"\\DOSSIER\\fichier", FILE_READ_DATA, 0))) {
			read_at(&o, buf, 4000, 0, FALSE, &got);
			read_at(&o, buf, 4096, 0, TRUE, &got);
			close(&o);
		}
		s = open_path(&o, L"\\lien\\fichier", FILE_READ_DATA, 0);
		if (s == STATUS_REPARSE)
			unpool(o.reparse);
		if (NT_SUCCESS(open_path(&o, L"\\lien", FILE_READ_DATA, FILE_OPEN_REPARSE_POINT))) {
			fsctl(&o, FSCTL_GET_REPARSE_POINT, buf, sizeof(buf), &got);
			close(&o);
		}
		if (NT_SUCCESS(open_path(&o, L"\\", FILE_READ_DATA, 0))) {
			while (NT_SUCCESS(list(&o, FileBothDirectoryInformation, L"*o*", 0, buf, 4096, &got)))
				;
			close(&o);
		}
		if (NT_SUCCESS(open_path(&o, L"", FILE_READ_DATA, 0))) {
			fsctl(&o, FSCTL_DISMOUNT_VOLUME, NULL, 0, NULL);
			close(&o);
		} else if (vdev()) {
			fail_in = 0;
			pnp(IRP_MN_SURPRISE_REMOVAL);
		}
	}
}

static void memory(void)
{
	LONG	n;

	pnp(IRP_MN_SURPRISE_REMOVAL);
	check_clean("depart");
	for (n = 1; n < 100000; n++) {
		fail_in = n;
		one_pass();
		if (fail_in > 0) {		/* all the allocations succeeded */
			fail_in = 0;
			check_clean("dernier passage");
			break;
		}
		check_clean("allocation refusee");
		if (errors) {
			host_printf("# allocation %d\n", n);
			return;
		}
	}
	host_printf("memoire : %d allocations refusees tour a tour\n", n - 1);

	/* those of the core: the volume is abandoned, and so is its memory */
	fail_core = TRUE;
	for (n = 1; n < 4000; n += 1 + n / 20) {
		fail_in = n;
		one_pass();
		fail_in = 0;
		check(devices == 1, "volume garde apres un refus dans le coeur");
	}
	fail_core = FALSE;
	one_pass();
	check(devices == 1, "volume garde apres le dernier passage");
	expect(mount(), STATUS_SUCCESS, "montage apres les refus");
	expect(try_open(L"\\dossier\\fichier", FILE_READ_DATA, FILE_OPEN, 0, 0), STATUS_SUCCESS, "ouverture apres les refus");
	host_printf("memoire, coeur : %d erreur(s)\n", errors);
}

/* --- XFS inside LUKS --- */

/* The handle is the address of a file object */
static NTSTATUS give_key(PFILE_OBJECT owner, const XFSWIN_UNLOCK *key, ULONG len)
{
	static FILE_OBJECT	volume;
	XFSWIN_UNLOCK		copy = *key;
	PIRP			irp = new_irp(IRP_MJ_FILE_SYSTEM_CONTROL, IRP_MN_USER_FS_REQUEST, owner);
	PIO_STACK_LOCATION	sp = IoGetNextIrpStackLocation(irp);
	NTSTATUS		s;
	ULONG			i;

	volume.DeviceObject = &disk.dev;
	copy.Volume = (ULONG_PTR)&volume;
	sp->Parameters.FileSystemControl.FsControlCode = FSCTL_XFSWIN_UNLOCK;
	sp->Parameters.FileSystemControl.InputBufferLength = len;
	irp->AssociatedIrp.SystemBuffer = &copy;
	s = send(fs_device, irp);
	for (i = 0; i < len; i++)
		check(!((PUCHAR)&copy)[i], "cle laissee dans la requete");
	free_irp(irp);
	return s;
}

/* What the context menu asks: which entries for this drive? */
static ULONG look(void)
{
	static FILE_OBJECT	volume, owner;
	ULONGLONG		data = (ULONG_PTR)&volume;
	PIRP			irp = new_irp(IRP_MJ_FILE_SYSTEM_CONTROL, IRP_MN_USER_FS_REQUEST, &owner);
	PIO_STACK_LOCATION	sp = IoGetNextIrpStackLocation(irp);

	volume.DeviceObject = &disk.dev;
	sp->Parameters.FileSystemControl.FsControlCode = FSCTL_XFSWIN_LOOK;
	sp->Parameters.FileSystemControl.InputBufferLength = sizeof(data);
	sp->Parameters.FileSystemControl.OutputBufferLength = sizeof(data);
	irp->AssociatedIrp.SystemBuffer = &data;
	expect(send(fs_device, irp), STATUS_SUCCESS, "menu");
	free_irp(irp);
	return (ULONG)data;
}

static void give_up(PFILE_OBJECT owner)
{
	PIRP	irp = new_irp(IRP_MJ_CLEANUP, 0, owner);

	send(fs_device, irp);
	free_irp(irp);
}

static void luks(const char *path)
{
	XFSWIN_UNLOCK	key, bad;
	FILE_OBJECT	owner = { 0 }, other = { 0 };
	static UCHAR	buf[131072];
	struct open	o, f;
	ULONG		got, i;
	LONG		n;

	if (host_file(path, &key, sizeof(key))) {
		host_printf("cle illisible\n");
		errors++;
		return;
	}
	expect(mount(), STATUS_UNRECOGNIZED_VOLUME, "sans cle : pas a nous");
	expect(look(), XFSWIN_LUKS_LOCKED, "menu : verrouille");
	check_clean("sans cle");
	no_privilege = TRUE;
	expect(give_key(&owner, &key, sizeof(key)), STATUS_PRIVILEGE_NOT_HELD, "sans privilege");
	no_privilege = FALSE;
	expect(give_key(&owner, &key, sizeof(key) - 1), STATUS_INVALID_PARAMETER, "taille");
	for (i = 0; i < 7; i++) {
		bad = key;
		switch (i) {
		case 0:	bad.Mode = 3; break;
		case 1:	bad.KeyLength = 33; break;
		case 2:	bad.IvKeyLength = 64; break;
		case 3:	bad.Sector = 8192; break;
		case 4:	bad.Offset = 0; break;
		case 5:	bad.Length = ~0ULL << 12; break;
		case 6:	bad.Length = 1; break;
		}
		expect(give_key(&owner, &bad, sizeof(bad)), STATUS_INVALID_PARAMETER, "valeur refusee");
	}
	check_clean("cles refusees");
	/* given, then not used */
	expect(give_key(&owner, &key, sizeof(key)), STATUS_SUCCESS, "cle");
	give_up(&other);
	give_up(&owner);
	check_clean("cle oubliee");
	expect(mount(), STATUS_UNRECOGNIZED_VOLUME, "cle oubliee");
	/* of another volume, or wrong */
	bad = key;
	bad.Uuid[3] ^= 1;
	expect(give_key(&owner, &bad, sizeof(bad)), STATUS_SUCCESS, "cle d'un autre volume");
	expect(mount(), STATUS_UNRECOGNIZED_VOLUME, "cle d'un autre volume");
	give_up(&owner);
	bad = key;
	bad.Key[3] ^= 1;
	expect(give_key(&owner, &bad, sizeof(bad)), STATUS_SUCCESS, "cle fausse");
	expect(mount(), STATUS_UNRECOGNIZED_VOLUME, "cle fausse");
	give_up(&owner);
	check_clean("cles fausses");

	/* refused memory */
	for (n = 1; n < 100000; n++) {
		fail_in = n;
		if (NT_SUCCESS(give_key(&owner, &key, sizeof(key))) && NT_SUCCESS(mount())) {
			fail_in = 0;
			pnp(IRP_MN_SURPRISE_REMOVAL);
			check_clean("retire");
			break;
		}
		fail_in = 0;
		give_up(&owner);
		check_clean("memoire refusee");
	}
	host_printf("# %d allocations refusees\n", n - 1);

	expect(give_key(&owner, &key, sizeof(key)), STATUS_SUCCESS, "cle");
	expect(mount(), STATUS_SUCCESS, "montage");
	give_up(&owner);
	expect(open_path(&o, L"", FILE_READ_DATA | FILE_WRITE_DATA, 0), STATUS_SUCCESS, "volume");
	expect(fsctl(&o, FSCTL_XFSWIN_IS_LUKS, NULL, 0, NULL), STATUS_SUCCESS, "volume LUKS");
	expect(fsctl(&o, FSCTL_XFSWIN_CAN_REPAIR, NULL, 0, NULL), STATUS_FILE_ENCRYPTED, "reparation refusee");
	/* what chkdsk reads: decrypted; nothing can be written, even locked */
	expect(read_at(&o, buf, 65536, 0, TRUE, &got), STATUS_SUCCESS, "lecture du volume");
	check(got == 65536 && !memcmp(buf, "XFSB", 4), "volume dechiffre");
	expect(read_at(&o, buf + 65536, disk.sector, 8192, TRUE, &got), STATUS_SUCCESS, "un secteur");
	check(!memcmp(buf + 65536, buf + 8192, disk.sector), "un secteur");
	expect(read_at(&o, buf, 65536, key.Length, TRUE, &got), STATUS_END_OF_FILE, "apres la fin");
	expect(fsctl(&o, FSCTL_LOCK_VOLUME, NULL, 0, NULL), STATUS_SUCCESS, "verrou");
	expect(write_volume(&o, 4096), STATUS_MEDIA_WRITE_PROTECTED, "ecriture refusee");
	expect(fsctl(&o, FSCTL_UNLOCK_VOLUME, NULL, 0, NULL), STATUS_SUCCESS, "verrou rendu");
	expect(read_at(&o, buf, 65536, 0, TRUE, &got), STATUS_SUCCESS, "lecture apres le verrou");
	check(got == 65536 && !memcmp(buf, "XFSB", 4), "toujours dechiffre apres le verrou");
	expect(try_open(L"\\", FILE_READ_DATA, FILE_OPEN, 0, 0), STATUS_SUCCESS, "racine apres le verrou");
	expect(fsctl(&o, FSCTL_LOCK_VOLUME, NULL, 0, NULL), STATUS_SUCCESS, "verrou");
	expect(fsctl(&o, FSCTL_DISMOUNT_VOLUME, NULL, 0, NULL), STATUS_SUCCESS, "demontage");
	expect(write_volume(&o, 4096), STATUS_MEDIA_WRITE_PROTECTED, "ecriture apres le demontage");
	check(!NT_SUCCESS(read_at(&o, buf, 65536, 0, TRUE, &got)), "lecture apres le demontage");
	close(&o);
	check_clean("demonte");
	expect(mount(), STATUS_UNRECOGNIZED_VOLUME, "demonte : de nouveau verrouille");

	/* sleep, with an open file */
	expect(give_key(&owner, &key, sizeof(key)), STATUS_SUCCESS, "cle");
	expect(mount(), STATUS_SUCCESS, "montage");
	expect(give_key(&owner, &key, sizeof(key)), STATUS_SUCCESS, "cle en attente");
	expect(open_path(&f, L"\\dossier\\fichier", FILE_READ_DATA, 0), STATUS_SUCCESS, "fichier");
	expect(look(), XFSWIN_LUKS_UNLOCKED, "menu : deverrouille");
	power_changed(NULL, (PVOID)PO_CB_SYSTEM_STATE_LOCK, (PVOID)1);
	expect(read_at(&f, buf, 4096, 0, TRUE, &got), STATUS_SUCCESS, "reveil : rien ne change");
	power_changed(NULL, (PVOID)PO_CB_SYSTEM_STATE_LOCK, NULL);
	check(!NT_SUCCESS(read_at(&f, buf, 4096, 0, TRUE, &got)), "lecture apres la veille");
	close(&f);
	run_work_items();
	expect(mount(), STATUS_UNRECOGNIZED_VOLUME, "veille : de nouveau verrouille");
	expect(look(), XFSWIN_LUKS_LOCKED, "menu : verrouille par la veille");
	check_clean("veille");

	/* the whole content, compared with Linux */
	expect(give_key(&owner, &key, sizeof(key)), STATUS_SUCCESS, "cle");
	expect(mount(), STATUS_SUCCESS, "montage");
	tree();
	expect(pnp(IRP_MN_QUERY_REMOVE_DEVICE), STATUS_SUCCESS, "ejection a la fin");
	check_clean("fin");
	check(!disk.writes, "rien n'est ecrit sur le disque");
	host_printf("luks : %d erreur(s)\n", errors);
}

int test_main(int argc, char **argv)
{
	NTSTATUS	(NTAPI *entry)(PDRIVER_OBJECT, PUNICODE_STRING);
	DRIVER_OBJECT	driver;
	UNICODE_STRING	reg = { 0 };
	NTSTATUS	s;

	if (argc < 4)
		return 2;
	sys_path = argv[1];
	image_path = argv[2];
	disk.sector = argc > 4 ? 4096 : 512;
	if (argv[3][0] == 'e') {
		if (argc < 6)
			return 2;
		disk.writable = TRUE;
		disk.sector = argc > 6 && argv[6][0] == '4' ? 4096 : 512;
		disk.hotplug = argc > 7 ? 1 + (argv[7][0] == 'c') : 0;
		host_disk_writable(argv[5]);
	}
	if (host_disk_open(image_path, &disk.size)) {
		host_printf("image illisible\n");
		return 2;
	}
	entry = host_load_driver(sys_path);
	if (!entry)
		return 2;
	memset(&driver, 0, sizeof(driver));
	fsd = &driver;
	((void (NTAPI *)(void))mock_symbol("KeEnterCriticalRegion"))();
	s = entry(&driver, &reg);
	((void (NTAPI *)(void))mock_symbol("KeLeaveCriticalRegion"))();
	if (s != STATUS_SUCCESS || !fs_device) {
		host_printf("DriverEntry : %x\n", s);
		return 2;
	}
	base_pools = pools;
	base_core = pools_core;
	insert_disk();
	if (argv[3][0] == 'u') {
		disk.sector = argc > 5 ? 4096 : 512;
		disk.writable = TRUE;
		luks(argv[4]);
		return errors ? 1 : 0;
	}
	s = mount();
	if (s != STATUS_SUCCESS) {
		host_printf("montage : %x\n", s);
		return 10;
	}
	switch (argv[3][0]) {
	case 'l':
		skip_middle = TRUE;
		/* fall through */
	case 'a':
		tree();
		damage();
		s = pnp(IRP_MN_QUERY_REMOVE_DEVICE);
		expect(s, STATUS_SUCCESS, "ejection a la fin");
		check_clean("fin");
		break;
	case 'r':
		rules();
		break;
	case 'e':
		write_test(argv[4]);
		break;
	case 'm':
		memory();
		break;
	}
	host_printf("# pile : %u octets au plus\n", (ULONG)host_stack_used());
	return errors ? 1 : 0;
}
