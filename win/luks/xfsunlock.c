// SPDX-License-Identifier: GPL-2.0
/*
 * xfsunlock.exe: part of the driver, started by the entries "Unlock with XFS" and "Lock with XFS"
 * of the context menu. The driver has no window and must not compute a key from a password: this
 * program asks for the password in the window of Windows, computes the key, checks that there is
 * XFS inside, and gives the key to the driver. It never writes to the volume, and neither the
 * password nor the key is ever written anywhere.
 *
 * xfsunlock.exe X:          unlocks this volume
 * xfsunlock.exe             shows the LUKS volumes, with or without a letter
 * xfsunlock.exe /lock X:    locks it again; /force: even if it is in use
 * /stdin: for scripts; the password comes from the standard input, messages go to the output
 * /volume NAME: the logical volume "group/volume", if LVM is inside and has several with XFS
 *
 * Exit code: 0 done, 1 cancelled, 2 not a LUKS volume, 3 wrong password, 4 not XFS inside,
 * 5 not supported, 6 in use, 7 other error.
 */
#include <stdio.h>
#include <wchar.h>
#include "../../luks/luks.h"
#include "../../luks/lvm.h"
#include <winioctl.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <cfgmgr32.h>
#include <sddl.h>
#include <wincred.h>
#include "../../driver/xfsfsd_ioctl.h"
#include "../../core/other_system.h"
#include "inside.h"

/* not in every version of the headers */
#ifndef CRED_PACK_GENERIC_CREDENTIALS
#define CRED_PACK_GENERIC_CREDENTIALS	4
#endif
HRESULT WINAPI WerSetFlags(DWORD flags);
#define WER_FAULT_REPORTING_FLAG_NOHEAP	1
/* mountmgr.h, for drivers */
#define IOCTL_MOUNTMGR_CREATE_POINT		CTL_CODE(0x6d, 0, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)
#define IOCTL_MOUNTMGR_DELETE_POINTS_DBONLY	CTL_CODE(0x6d, 3, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)
#define IOCTL_MOUNTDEV_QUERY_DEVICE_NAME	CTL_CODE(0x4d, 2, METHOD_BUFFERED, FILE_ANY_ACCESS)
struct create_point {
	USHORT	link, link_len, device, device_len;
};
struct mount_point {
	ULONG	link;
	USHORT	link_len;
	ULONG	id;
	USHORT	id_len;
	ULONG	device;
	USHORT	device_len;
};
static const GUID volume_interface = { 0x53f5630d, 0xb6bf, 0x11d0,
	{ 0x94, 0xf2, 0x00, 0xa0, 0xc9, 0x1e, 0xfb, 0x8b } };

#define TITLE	L"XFS for Windows"
#define T(en, fr)	(french ? L##fr : L##en)
#define PC_MENU		L"Software\\Classes\\CLSID\\{20D04FE0-3AEA-1069-A2D8-08002B30309D}\\shell\\XFSUnlock"
#define MAX_VOLUMES	24

enum { DONE, CANCELLED, NOT_LUKS, WRONG, NOT_XFS, UNSUPPORTED, IN_USE, FAILED };

struct volume {
	WCHAR	path[300];		/* "\\?\STORAGE#Volume#..." or "\\.\X:" */
	WCHAR	device[100];		/* "\Device\HarddiskVolume4" */
	WCHAR	letter[4];		/* "X:", or empty */
	WCHAR	name[200];
	BOOL	unlocked, whole;	/* whole: a disk that Windows made no volume of */
};

/* a partition of a Linux type: Windows makes a volume of it, but does not show it */
static const GUID hidden_interface = { 0x7f108a28, 0x9833, 0x4b3b,
	{ 0xb7, 0x80, 0x2c, 0x6b, 0x5f, 0xa5, 0xc0, 0x62 } };

/* the only secrets of this program: locked in memory, zeroed at the end whatever happens */
static struct {
	WCHAR			wide[1024];
	char			text[3072];
	struct luks_cipher	cipher;
	XFSWIN_UNLOCK		key;
} secret;

static BOOL	french, script;
static const WCHAR	*wanted;	/* logical volume, for scripts */

static LONG WINAPI
forget(EXCEPTION_POINTERS *e)
{
	(void)e;
	SecureZeroMemory(&secret, sizeof(secret));
	TerminateProcess(GetCurrentProcess(), FAILED);
	return EXCEPTION_EXECUTE_HANDLER;
}

static int
say(int code, const WCHAR *text)
{
	char	utf8[2048];
	DWORD	done;

	if (script) {
		_snprintf(utf8, sizeof(utf8), "%d ", code);
		WideCharToMultiByte(CP_UTF8, 0, text, -1, utf8 + 2, sizeof(utf8) - 4, NULL, NULL);
		strcat(utf8, "\r\n");
		WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), utf8, (DWORD)strlen(utf8), &done, NULL);
	} else {
		MessageBoxW(NULL, text, TITLE, MB_SETFOREGROUND |
			    (code == DONE ? MB_ICONINFORMATION : MB_ICONEXCLAMATION));
	}
	return code;
}

static int
say_error(const WCHAR *what, DWORD error)
{
	WCHAR	reason[512] = L"", text[1024];

	FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, error, 0,
		       reason, 512, NULL);
	_snwprintf(text, 1023, L"%ls\n\n%ls(0x%lx)", what, reason, error);
	text[1023] = 0;
	return say(FAILED, text);
}

static HANDLE
open_volume(const struct volume *v, DWORD access)
{
	return CreateFileW(v->path, access, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
}

static BOOL
control(HANDLE h, DWORD code, void *out, DWORD len)
{
	DWORD	done;

	return DeviceIoControl(h, code, NULL, 0, out, len, &done, NULL);
}

/* What the LUKS code reads. Whole sectors in an aligned memory. */
struct disk {
	HANDLE		h;
	uint64_t	size;
	uint8_t		*buf;
};
#define DISK_BUF	(256 * 1024)

static int
read_disk(void *ctx, void *to, uint32_t len, uint64_t off)
{
	struct disk	*d = ctx;
	LARGE_INTEGER	at;
	uint32_t	skip = (uint32_t)(off & 4095), part;
	uint64_t	end;
	DWORD		want, done;

	while (len) {
		part = min(len, DISK_BUF - 4096 - skip);
		at.QuadPart = off - skip;
		/* the end of the volume may not be a multiple of 4096 */
		end = min((off + part + 4095) & ~4095ULL, d->size);
		if (off + part > d->size)
			return -1;
		want = (DWORD)(end - at.QuadPart);
		if (!SetFilePointerEx(d->h, at, NULL, FILE_BEGIN) ||
		    !ReadFile(d->h, d->buf, want, &done, NULL) || done != want)
			return -1;
		memcpy(to, d->buf + skip, part);
		to = (uint8_t *)to + part;
		off += part;
		len -= part;
		skip = 0;
	}
	return 0;
}

static BOOL
use_disk(struct disk *d, HANDLE h)
{
	GET_LENGTH_INFORMATION	length;

	memset(d, 0, sizeof(*d));
	d->h = h;
	if (h == INVALID_HANDLE_VALUE || !control(h, IOCTL_DISK_GET_LENGTH_INFO, &length, sizeof(length)))
		return FALSE;
	d->size = length.Length.QuadPart;
	d->buf = VirtualAlloc(NULL, DISK_BUF, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
	return d->buf != NULL;
}

static void
leave_disk(struct disk *d)
{
	if (d->buf)
		VirtualFree(d->buf, 0, MEM_RELEASE);
	if (d->h != INVALID_HANDLE_VALUE)
		CloseHandle(d->h);
	d->buf = NULL;
	d->h = INVALID_HANDLE_VALUE;
}

/* --- The volumes --- */

/* "Samsung T7, 465 GB" */
static void
describe(struct volume *v, HANDLE h, uint64_t size)
{
	STORAGE_PROPERTY_QUERY		ask = { StorageDeviceProperty, PropertyStandardQuery };
	union { STORAGE_DEVICE_DESCRIPTOR d; char b[1024]; } o;
	char				*model = "";
	DWORD				done;
	WCHAR				unit = L'M';

	memset(&o, 0, sizeof(o));
	if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &ask, sizeof(ask), &o, sizeof(o) - 1, &done, NULL) &&
	    o.d.ProductIdOffset && o.d.ProductIdOffset < sizeof(o))
		model = o.b + o.d.ProductIdOffset;
	while (*model == ' ')
		model++;
	for (done = (DWORD)strlen(model); done && model[done - 1] == ' '; )
		model[--done] = 0;
	size >>= 20;
	if (size >= 10240) {
		size >>= 10;
		unit = L'G';
	}
	_snwprintf(v->name, 199, L"%ls%ls%hs%hs%llu %lc%ls", v->letter, v->letter[0] ? L"  " : L"", model,
		   *model ? ", " : "", (unsigned long long)size, unit, T("B", "o"));
}

/* Is it LUKS, locked or unlocked by the driver? */
static BOOL
is_luks(struct volume *v, HANDLE h)
{
	struct luks_volume	l;
	struct disk		d;
	BOOL			yes = FALSE;

	if (use_disk(&d, h)) {
		v->unlocked = !v->whole && control(h, FSCTL_XFSWIN_IS_LUKS, NULL, 0);
		yes = v->unlocked || luks_open(&l, read_disk, &d, d.size) != LUKS_NONE;
		/* a disk that can't be read at all is not in the list */
		if (yes && !v->unlocked && read_disk(&d, &l, 8, 0))
			yes = FALSE;
		if (yes)
			describe(v, h, d.size);
	}
	leave_disk(&d);
	return yes;
}

/* Its name for the kernel, and its letter. Windows gives no other name to a partition of Linux. */
static void
find_letter(struct volume *v, HANDLE h)
{
	struct { USHORT len; WCHAR name[200]; } n;
	WCHAR	drive[3] = L"A:", name[300];

	v->letter[0] = v->device[0] = 0;
	memset(&n, 0, sizeof(n));
	if (!control(h, IOCTL_MOUNTDEV_QUERY_DEVICE_NAME, &n, sizeof(n) - 2) || n.len / 2 >= 100)
		return;
	wcscpy(v->device, n.name);
	for (; drive[0] <= L'Z'; drive[0]++)
		if (QueryDosDeviceW(drive, name, 300) && !_wcsicmp(name, v->device)) {
			wcscpy(v->letter, drive);
			return;
		}
}

/* LUKS disks without partitions, that Windows makes no volume of. */
static int
find_disks(struct volume *list, int nr)
{
	struct volume	*v;
	BYTE		parts[65536];
	DWORD		done;
	HANDLE		h;
	int		i;

	for (i = 0; i < 64 && nr < MAX_VOLUMES; i++) {
		v = &list[nr];
		memset(v, 0, sizeof(*v));
		v->whole = TRUE;
		_snwprintf(v->path, 300, L"\\\\.\\PhysicalDrive%d", i);
		h = open_volume(v, GENERIC_READ);
		if (h == INVALID_HANDLE_VALUE)
			continue;
		/* a removable disk without partitions has one volume: already in the list */
		if (DeviceIoControl(h, IOCTL_DISK_GET_DRIVE_LAYOUT_EX, NULL, 0, parts, sizeof(parts), &done, NULL) &&
		    ((DRIVE_LAYOUT_INFORMATION_EX *)parts)->PartitionStyle != PARTITION_STYLE_RAW &&
		    ((DRIVE_LAYOUT_INFORMATION_EX *)parts)->PartitionCount) {
			CloseHandle(h);
			continue;
		}
		if (is_luks(v, h))
			nr++;
	}
	return nr;
}

static int
find_volumes_of(const GUID *interface_of, struct volume *list, int nr)
{
	struct volume	*v;
	WCHAR		*names, *p;
	ULONG		len = 0;
	HANDLE		h;

	/* FindFirstVolumeW does not know the partitions of a Linux type */
	if (CM_Get_Device_Interface_List_SizeW(&len, (GUID *)interface_of, NULL, CM_GET_DEVICE_INTERFACE_LIST_PRESENT))
		return nr;
	names = calloc(len + 1, sizeof(WCHAR));
	if (!names)
		return nr;
	if (CM_Get_Device_Interface_ListW((GUID *)interface_of, NULL, names, len, CM_GET_DEVICE_INTERFACE_LIST_PRESENT))
		names[0] = 0;
	for (p = names; *p && nr < MAX_VOLUMES; p += wcslen(p) + 1) {
		v = &list[nr];
		memset(v, 0, sizeof(*v));
		if (wcslen(p) >= 300)
			continue;
		wcscpy(v->path, p);
		h = open_volume(v, GENERIC_READ);
		if (h == INVALID_HANDLE_VALUE)
			continue;
		find_letter(v, h);
		if (is_luks(v, h))
			nr++;
	}
	free(names);
	return nr;
}

static int
find_volumes(struct volume *list)
{
	int	nr = find_volumes_of(&volume_interface, list, 0);

	return find_disks(list, find_volumes_of(&hidden_interface, list, nr));
}

/* "X:", "X:\", or a path of the list */
static BOOL
volume_of(const WCHAR *arg, struct volume *v)
{
	HANDLE	h;

	memset(v, 0, sizeof(*v));
	if (iswalpha(arg[0]) && arg[1] == L':')
		_snwprintf(v->path, 300, L"\\\\.\\%lc:", towupper(arg[0]));
	else if (!wcsncmp(arg, L"\\\\?\\", 4) && wcslen(arg) < 300)
		wcscpy(v->path, arg);
	else
		return FALSE;
	h = open_volume(v, GENERIC_READ);
	if (h == INVALID_HANDLE_VALUE)
		return FALSE;
	find_letter(v, h);
	CloseHandle(h);
	wcscpy(v->name, v->letter);
	return TRUE;
}

/* Which one? The simple choice box of Windows. NULL: cancelled. */
static struct volume *
choose(struct volume *list, int nr)
{
	TASKDIALOGCONFIG	c = { sizeof(c) };
	TASKDIALOG_BUTTON	b[MAX_VOLUMES];
	static WCHAR		text[MAX_VOLUMES][300];
	int			i, pressed = IDCANCEL;

	for (i = 0; i < nr; i++) {
		_snwprintf(text[i], 299, L"%ls\n%ls", list[i].name, list[i].unlocked ?
			   T("Unlocked. Lock it again.", "Déverrouillé. Le verrouiller de nouveau.") :
			   T("Locked. Unlock it with a password.", "Verrouillé. Le déverrouiller avec un mot de passe."));
		b[i].nButtonID = 100 + i;
		b[i].pszButtonText = text[i];
	}
	c.dwFlags = TDF_USE_COMMAND_LINKS | TDF_ALLOW_DIALOG_CANCELLATION;
	c.dwCommonButtons = TDCBF_CANCEL_BUTTON;
	c.pszWindowTitle = TITLE;
	c.pszMainInstruction = T("LUKS volumes", "Volumes LUKS");
	c.pButtons = b;
	c.cButtons = nr;
	if (FAILED(TaskDialogIndirect(&c, &pressed, NULL, NULL)) || pressed < 100 || pressed >= 100 + nr)
		return NULL;
	return &list[pressed - 100];
}

/* --- Letters --- */

/*
 * A letter until the disk goes away: Windows must not remember it, because it would give it to the
 * locked volume the next time, and offer to format it.
 */
static void
give_letter(struct volume *v)
{
	struct { struct create_point p; WCHAR link[14], device[100]; } add;
	struct { struct mount_point p; WCHAR link[16]; } forget_it;
	BYTE	out[4096];
	DWORD	used = GetLogicalDrives(), done;
	HANDLE	h;
	int	i;

	if (!v->device[0])
		return;
	h = CreateFileW(L"\\\\.\\MountPointManager", GENERIC_READ | GENERIC_WRITE,
			FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
	if (h == INVALID_HANDLE_VALUE)
		return;
	for (i = 3; i < 26; i++) {
		if (used & 1u << i)
			continue;
		memset(&add, 0, sizeof(add));
		add.p.link = offsetof(__typeof__(add), link);
		add.p.link_len = sizeof(add.link);
		wcsncpy(add.link, L"\\DosDevices\\X:", 14);
		add.link[12] = L'A' + i;
		add.p.device = offsetof(__typeof__(add), device);
		add.p.device_len = (USHORT)(wcslen(v->device) * sizeof(WCHAR));
		wcscpy(add.device, v->device);
		if (!DeviceIoControl(h, IOCTL_MOUNTMGR_CREATE_POINT, &add, sizeof(add), NULL, 0, &done, NULL))
			continue;
		_snwprintf(v->letter, 4, L"%lc:", L'A' + i);
		memset(&forget_it, 0, sizeof(forget_it));
		forget_it.p.link = offsetof(__typeof__(forget_it), link);
		forget_it.p.link_len = sizeof(add.link);
		memcpy(forget_it.link, add.link, sizeof(add.link));
		DeviceIoControl(h, IOCTL_MOUNTMGR_DELETE_POINTS_DBONLY, &forget_it, sizeof(forget_it), out, sizeof(out), &done, NULL);
		break;
	}
	CloseHandle(h);
}

/* Given by give_letter(): Windows does not remember it. */
static BOOL
is_our_letter(const struct volume *v)
{
	WCHAR	name[16];
	HKEY	key;
	LONG	error;

	if (!v->letter[0] || RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\MountedDevices", 0, KEY_QUERY_VALUE, &key))
		return FALSE;
	_snwprintf(name, 16, L"\\DosDevices\\%ls", v->letter);
	error = RegQueryValueExW(key, name, NULL, NULL, NULL, NULL);
	RegCloseKey(key);
	return error == ERROR_FILE_NOT_FOUND;
}

static void
tell_explorer(LONG event, const struct volume *v)
{
	WCHAR	root[4];

	if (!v->letter[0])
		return;
	_snwprintf(root, 4, L"%ls\\", v->letter);
	SHChangeNotify(event, SHCNF_PATHW | SHCNF_FLUSH, root, NULL);
}

/* --- Lock --- */

/* The driver erases the key. FALSE: in use, and not forced. */
static BOOL
dismount(const struct volume *v, BOOL force, DWORD *error)
{
	HANDLE	h = open_volume(v, GENERIC_READ | GENERIC_WRITE);
	BOOL	locked = FALSE;
	int	i;

	*error = 0;
	if (h == INVALID_HANDLE_VALUE) {
		*error = GetLastError();
		return FALSE;
	}
	for (i = 0; i < 10 && !(locked = control(h, FSCTL_LOCK_VOLUME, NULL, 0)); i++)
		Sleep(100);
	if ((locked || force) && !control(h, FSCTL_DISMOUNT_VOLUME, NULL, 0))
		*error = GetLastError();
	CloseHandle(h);
	return (locked || force) && !*error;
}

static int
lock(struct volume *v, BOOL force)
{
	WCHAR	root[4];
	HANDLE	h = open_volume(v, GENERIC_READ);
	BOOL	yes;
	DWORD	error;

	yes = h != INVALID_HANDLE_VALUE && control(h, FSCTL_XFSWIN_IS_LUKS, NULL, 0);
	if (h != INVALID_HANDLE_VALUE)
		CloseHandle(h);
	if (!yes)
		return say(NOT_LUKS, T("This drive is not a LUKS volume unlocked with XFS for Windows.",
				       "Ce lecteur n'est pas un volume LUKS déverrouillé avec XFS for Windows."));
	if (!dismount(v, force, &error)) {
		if (error)
			return say_error(T("The volume could not be locked.", "Le volume n'a pas pu être verrouillé."), error);
		if (script)
			return say(IN_USE, T("The volume is in use.", "Le volume est utilisé."));
		if (MessageBoxW(NULL, T("A program uses this volume. Lock it anyway? The program can no longer read its files.",
					"Un programme utilise ce volume. Le verrouiller quand même ? Le programme ne pourra plus lire ses fichiers."),
				TITLE, MB_YESNO | MB_DEFBUTTON2 | MB_ICONEXCLAMATION | MB_SETFOREGROUND) != IDYES)
			return CANCELLED;
		if (!dismount(v, TRUE, &error))
			return say_error(T("The volume could not be locked.", "Le volume n'a pas pu être verrouillé."), error);
	}
	if (is_our_letter(v)) {
		_snwprintf(root, 4, L"%ls\\", v->letter);
		if (DeleteVolumeMountPointW(root))
			tell_explorer(SHCNE_DRIVEREMOVED, v);
	} else {
		tell_explorer(SHCNE_UPDATEDIR, v);
	}
	return script ? say(DONE, T("Locked.", "Verrouillé.")) : DONE;
}

/* --- Unlock --- */

/* In secret.text, UTF-8, as cryptsetup expects it. Length, or -1: cancelled. */
static int
ask_password(const struct volume *v, BOOL again)
{
	static BYTE	in[1024];
	CREDUI_INFOW	info = { sizeof(info) };
	WCHAR		user[256], domain[8] = L"";
	DWORD		in_len = sizeof(in), users = 256, domains = 8, words = 1024, done, all = 0, error;
	ULONG		package = 0, out_len = 0;
	void		*out = NULL;
	BOOL		save = FALSE;
	int		len;

	SecureZeroMemory(secret.wide, sizeof(secret.wide));
	SecureZeroMemory(secret.text, sizeof(secret.text));
	if (script) {
		if (again)
			return -1;
		while (all < 1024 && ReadFile(GetStdHandle(STD_INPUT_HANDLE), secret.text + all, 1024 - all, &done, NULL) && done)
			all += done;
		while (all && (secret.text[all - 1] == '\n' || secret.text[all - 1] == '\r'))
			all--;
		return (int)all;
	}
	/* the window of Windows wants a name: it is shown, and can't be changed */
	_snwprintf(user, 255, L"LUKS %ls", v->name);
	if (!CredPackAuthenticationBufferW(CRED_PACK_GENERIC_CREDENTIALS, user, (WCHAR *)L"", in, &in_len))
		in_len = 0;
	info.pszCaptionText = T("Unlock with XFS", "Déverrouiller avec XFS");
	info.pszMessageText = again ? T("Wrong password. Password of the LUKS volume:", "Mot de passe refusé. Mot de passe du volume LUKS :") :
			      T("Password of the LUKS volume:", "Mot de passe du volume LUKS :");
	error = CredUIPromptForWindowsCredentialsW(&info, again ? ERROR_LOGON_FAILURE : 0, &package, in_len ? in : NULL, in_len,
						   &out, &out_len, &save,
						   CREDUIWIN_GENERIC | (in_len ? CREDUIWIN_IN_CRED_ONLY : 0));
	if (error)
		return -1;
	len = CredUnPackAuthenticationBufferW(0, out, out_len, user, &users, domain, &domains, secret.wide, &words) ?
	      WideCharToMultiByte(CP_UTF8, 0, secret.wide, -1, secret.text, sizeof(secret.text), NULL, NULL) - 1 : -1;
	SecureZeroMemory(out, out_len);
	CoTaskMemFree(out);
	SecureZeroMemory(secret.wide, sizeof(secret.wide));
	return len;
}

/* Decrypted bytes, for inside(). */
struct clear {
	struct disk		*d;
	struct luks_volume	*l;
	struct luks_keys	*k;
	uint8_t			*in, *out;
};

static int
read_clear(void *ctx, void *buf, uint32_t len, uint64_t off)
{
	struct clear	*c = ctx;

	if (len > 65536 || (off | len) & 4095 || off + len > c->l->length ||
	    read_disk(c->d, c->in, len, c->l->offset + off) || luks_decrypt(c->k, c->in, c->out, len, off) < 0)
		return -1;
	memcpy(buf, c->out, len);
	return 0;
}

/* The logical volumes of LVM, if there are some; what is in each of them. */
static struct lvm_volume	logical[LVM_MAX_VOLUMES];
static const char		*content[LVM_MAX_VOLUMES];

struct clear_volume {
	struct clear			*c;
	const struct lvm_volume		*v;
};

static int
read_logical(void *ctx, void *buf, uint32_t len, uint64_t off)
{
	struct clear_volume	*cv = ctx;

	return lvm_read_volume(read_clear, cv->c, cv->c->l->length, cv->v, buf, len, off);
}

/*
 * The name of what is in the volume; "XFS" is the only one that the driver gets. "LVM": *nr
 * logical volumes are in the list.
 */
static const char *
look_inside(struct disk *d, struct luks_volume *l, uint32_t *nr)
{
	static uint8_t		buf[OTHER_SIZE];
	struct luks_keys	k;
	struct clear		c = { d, l, &k };
	struct clear_volume	cv = { &c };
	const char		*name = "";
	uint32_t		i;

	*nr = 0;
	if (luks_open_keys(&k, &secret.cipher) < 0)
		return "";
	c.in = VirtualAlloc(NULL, 131072, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
	if (c.in) {
		c.out = c.in + 65536;
		name = inside(read_clear, &c, buf, l->length);
		if (!strcmp(name, "LVM") && lvm_find(read_clear, &c, l->length, logical, nr) != LVM_OK)
			*nr = 0;
		for (i = 0; i < *nr; i++) {
			cv.v = &logical[i];
			content[i] = logical[i].nr ? inside(read_logical, &cv, buf, logical[i].size) : logical[i].why;
		}
		SecureZeroMemory(c.in, 131072);
		VirtualFree(c.in, 0, MEM_RELEASE);
	}
	SecureZeroMemory(buf, sizeof(buf));
	luks_close_keys(&k);
	return name;
}

static BOOL
privilege(const WCHAR *name)
{
	TOKEN_PRIVILEGES	p = { 1 };
	HANDLE			token;
	BOOL			ok;

	if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, &token))
		return FALSE;
	p.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
	ok = LookupPrivilegeValueW(NULL, name, &p.Privileges[0].Luid) &&
	     AdjustTokenPrivileges(token, FALSE, &p, 0, NULL, NULL) && !GetLastError();
	CloseHandle(token);
	return ok;
}

/* The driver keeps the key only if it mounts XFS with it. */
static int
give_key(struct volume *v, struct disk *d, const struct luks_volume *l, const struct lvm_volume *lv)
{
	const WCHAR	*text = T("The volume could not be unlocked.", "Le volume n'a pas pu être déverrouillé.");
	WCHAR		root[304];
	XFSWIN_UNLOCK	*k = &secret.key;
	HANDLE		driver, h;
	DWORD		error = 0, reason = 0, done;
	int		i;

	if (!privilege(L"SeManageVolumePrivilege"))
		return say_error(text, GetLastError());
	driver = CreateFileW(L"\\\\?\\GLOBALROOT\\Xfs", GENERIC_READ | GENERIC_WRITE,
			     FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
	if (driver == INVALID_HANDLE_VALUE)
		return say_error(T("The XFS driver is not running.", "Le driver XFS n'est pas démarré."), GetLastError());
	memset(k, 0, sizeof(*k));
	k->Size = sizeof(*k);
	k->Mode = secret.cipher.mode;
	k->KeyLength = secret.cipher.key_len;
	k->IvKeyLength = secret.cipher.iv_key_len;
	k->Sector = secret.cipher.sector;
	k->Narrow = secret.cipher.narrow;
	k->Volume = (ULONG_PTR)d->h;
	k->Offset = l->offset;
	k->Length = l->length;
	k->First = secret.cipher.first;
	for (i = 0; lv && i < (int)lv->nr; i++) {
		k->Part[i].From = lv->parts[i].from;
		k->Part[i].Length = lv->parts[i].len;
		k->Parts++;
	}
	memcpy(k->Uuid, l->uuid, sizeof(k->Uuid));
	memcpy(k->Key, secret.cipher.key, sizeof(k->Key));
	memcpy(k->IvKey, secret.cipher.iv_key, sizeof(k->IvKey));
	if (!DeviceIoControl(driver, FSCTL_XFSWIN_UNLOCK, k, sizeof(*k), NULL, 0, &done, NULL))
		error = GetLastError();
	SecureZeroMemory(&secret, sizeof(secret));
	leave_disk(d);
	/*
	 * Any opening of the volume can cause the mount that takes the key: only what is not XFS
	 * yet is dismounted. The volume can also be mounted by the raw filesystem of Windows
	 * between two steps.
	 */
	for (i = 0; !error && i < 30; i++) {
		h = open_volume(v, GENERIC_READ | GENERIC_WRITE);
		if (h == INVALID_HANDLE_VALUE) {
			reason = GetLastError();
		} else if (control(h, FSCTL_XFSWIN_IS_LUKS, NULL, 0)) {
			CloseHandle(h);
			break;
		} else {
			reason = ERROR_UNRECOGNIZED_VOLUME;
			control(h, FSCTL_LOCK_VOLUME, NULL, 0);
			if (!control(h, FSCTL_DISMOUNT_VOLUME, NULL, 0))
				reason = GetLastError();
			CloseHandle(h);
		}
		if (i)
			Sleep(100);
	}
	if (i == 30)
		error = reason;
	CloseHandle(driver);		/* a key that was not used is erased here */
	if (error)
		return say_error(text, error);
	if (!v->letter[0])
		give_letter(v);
	tell_explorer(SHCNE_DRIVEADD, v);
	tell_explorer(SHCNE_UPDATEITEM, v);
	if (script)
		return say(DONE, v->letter);
	_snwprintf(root, 304, L"%ls\\", v->letter);
	if (v->letter[0])
		ShellExecuteW(NULL, L"open", L"explorer.exe", root, NULL, SW_SHOWNORMAL);
	return DONE;
}

/* "fedora/root: XFS, fedora/swap: thin" */
static void
list_logical(WCHAR *text, int max, uint32_t nr)
{
	uint32_t	i;
	int		at = 0, len;

	text[0] = 0;
	for (i = 0; i < nr; i++) {
		len = _snwprintf(text + at, max - at, L"%ls%hs: %hs", i ? L", " : L"", logical[i].name,
				 *content[i] ? content[i] : french ? "format inconnu" : "unknown format");
		if (len < 0 || len >= max - at) {
			text[at] = 0;		/* no more room */
			return;
		}
		at += len;
	}
}

/* Which logical volume has the XFS that the person wants? NULL: none, *code says why. */
static const struct lvm_volume *
choose_logical(uint32_t nr, int *code)
{
	static WCHAR		names[LVM_MAX_VOLUMES][300], all[1200], text[1800];
	TASKDIALOGCONFIG	c = { sizeof(c) };
	TASKDIALOG_BUTTON	b[LVM_MAX_VOLUMES];
	const struct lvm_volume	*found = NULL;
	uint32_t		i, xfs = 0;
	int			pressed = IDCANCEL;

	for (i = 0; i < nr; i++) {
		if (strcmp(content[i], "XFS"))
			continue;
		_snwprintf(names[xfs], 299, L"%hs", logical[i].name);
		if (wanted && !wcscmp(wanted, names[xfs]))
			return &logical[i];
		_snwprintf(names[xfs], 299, L"%hs\n%llu %ls", logical[i].name,
			   (unsigned long long)(logical[i].size >> 20), T("MB", "Mo"));
		b[xfs].nButtonID = 100 + i;
		b[xfs].pszButtonText = names[xfs];
		found = &logical[i];
		xfs++;
	}
	if (xfs == 1 && !wanted)
		return found;
	list_logical(all, 1200, nr);
	if (!xfs || wanted) {
		_snwprintf(text, 1799, T("The password is right, but there is no logical volume with XFS to open in the LVM of this volume (seen: %ls). It was not unlocked, and nothing was written.",
					 "Le mot de passe est bon, mais le LVM de ce volume ne contient pas de volume logique en XFS à ouvrir (vu : %ls). Il n'a pas été déverrouillé et rien n'a été écrit."),
			   nr ? all : T("nothing readable", "rien de lisible"));
		*code = say(NOT_XFS, text);
		return NULL;
	}
	if (script) {
		_snwprintf(text, 1799, T("Several logical volumes have XFS, choose one with /volume: %ls",
					 "Plusieurs volumes logiques sont en XFS, en choisir un avec /volume : %ls"), all);
		*code = say(NOT_XFS, text);
		return NULL;
	}
	c.dwFlags = TDF_USE_COMMAND_LINKS | TDF_ALLOW_DIALOG_CANCELLATION;
	c.dwCommonButtons = TDCBF_CANCEL_BUTTON;
	c.pszWindowTitle = TITLE;
	c.pszMainInstruction = T("Which logical volume?", "Quel volume logique ?");
	c.pszContent = T("This LUKS volume contains several logical volumes (LVM) with XFS. To open another one later, lock the volume, then unlock it again.",
			 "Ce volume LUKS contient plusieurs volumes logiques (LVM) en XFS. Pour en ouvrir un autre ensuite, verrouillez le volume, puis déverrouillez-le de nouveau.");
	c.pButtons = b;
	c.cButtons = xfs;
	*code = CANCELLED;
	if (FAILED(TaskDialogIndirect(&c, &pressed, NULL, NULL)) || pressed < 100 || pressed >= 100 + (int)nr)
		return NULL;
	return &logical[pressed - 100];
}

static int
unlock(struct volume *v)
{
	const struct lvm_volume	*lv;
	uint32_t		nr;
	struct luks_volume	l;
	struct disk		d;
	enum luks_result	r;
	const char		*name;
	WCHAR			text[600];
	HCURSOR			arrow;
	BOOL			again = FALSE;
	int			len, code = FAILED;

	if (v->whole)
		return say(UNSUPPORTED, T("This disk is entirely LUKS, without partitions: Windows does not make a volume of it, so it can't be unlocked here.",
					  "Ce disque est entièrement en LUKS, sans partition : Windows n'en fait pas un volume, il ne peut donc pas être déverrouillé ici."));
	if (!use_disk(&d, open_volume(v, GENERIC_READ))) {
		code = say_error(T("The volume could not be read.", "Le volume n'a pas pu être lu."), GetLastError());
		leave_disk(&d);
		return code;
	}
	r = luks_open(&l, read_disk, &d, d.size);
	while (r == LUKS_OK) {
		len = ask_password(v, again);
		if (len < 0) {
			SecureZeroMemory(&secret, sizeof(secret));
			leave_disk(&d);
			return again && script ? say(WRONG, T("Wrong password.", "Mot de passe refusé.")) : CANCELLED;
		}
		arrow = SetCursor(LoadCursorW(NULL, (WCHAR *)IDC_WAIT));
		r = luks_unlock(&l, (uint8_t *)secret.text, (uint32_t)len, &secret.cipher);
		SetCursor(arrow);
		SecureZeroMemory(secret.text, sizeof(secret.text));
		if (r == LUKS_WRONG_PASSWORD) {
			r = LUKS_OK;
			again = TRUE;
			continue;
		}
		if (r != LUKS_OK)
			break;
		name = look_inside(&d, &l, &nr);
		if (!strcmp(name, "XFS")) {
			code = give_key(v, &d, &l, NULL);
		} else if (!strcmp(name, "LVM")) {
			lv = choose_logical(nr, &code);
			if (lv)
				code = give_key(v, &d, &l, lv);
		} else {
			SecureZeroMemory(&secret, sizeof(secret));
			_snwprintf(text, 599, T("The password is right, but this volume does not contain XFS (seen: %hs). It was not unlocked, and nothing was written.",
						"Le mot de passe est bon, mais ce volume ne contient pas de XFS (vu : %hs). Il n'a pas été déverrouillé et rien n'a été écrit."),
				   *name ? name : french ? "format inconnu" : "unknown format");
			code = say(NOT_XFS, text);
		}
		SecureZeroMemory(&secret, sizeof(secret));
		leave_disk(&d);
		return code;
	}
	SecureZeroMemory(&secret, sizeof(secret));
	leave_disk(&d);
	switch (r) {
	case LUKS_NONE:
		return say(NOT_LUKS, T("This drive is not a LUKS volume. If it was locked by another program, use that program.",
				       "Ce lecteur n'est pas un volume LUKS. S'il a été verrouillé par un autre programme, utilisez ce programme."));
	case LUKS_UNSUPPORTED:
		_snwprintf(text, 599, T("This LUKS volume uses something that XFS for Windows does not support: %hs.",
					"Ce volume LUKS utilise quelque chose que XFS for Windows ne prend pas en charge : %hs."), l.why);
		return say(UNSUPPORTED, text);
	case LUKS_DAMAGED:
		return say(FAILED, T("The LUKS header of this volume is damaged. Nothing was written.",
				     "L'en-tête LUKS de ce volume est abîmé. Rien n'a été écrit."));
	case LUKS_NO_MEMORY:
		return say(FAILED, T("Not enough memory to compute the key of this volume. Close programs, then try again.",
				     "Pas assez de mémoire pour calculer la clé de ce volume. Fermez des programmes, puis réessayez."));
	case LUKS_READ_ERROR:
		return say(FAILED, T("The volume could not be read.", "Le volume n'a pas pu être lu."));
	default:
		return say(FAILED, T("The cryptography of Windows refused the key.", "Le chiffrement de Windows a refusé la clé."));
	}
}

/*
 * The entry of "This PC". Windows lets only its own installer add keys there; an administrator can
 * add one with the right to restore. Nothing that exists is changed. The new key belongs to the
 * administrators, so that our uninstaller removes it as any other.
 */
static void
add_pc_menu(void)
{
	SECURITY_ATTRIBUTES	sa = { sizeof(sa), NULL, FALSE };
	const WCHAR		*text = T("LUKS volumes (XFS)...", "Volumes LUKS (XFS)...");
	WCHAR			self[MAX_PATH], command[MAX_PATH + 3];
	HKEY			key, sub;

	if (!privilege(L"SeRestorePrivilege") || !GetModuleFileNameW(NULL, self, MAX_PATH) ||
	    !ConvertStringSecurityDescriptorToSecurityDescriptorW(L"O:BAG:BAD:P(A;CI;KA;;;BA)(A;CI;KA;;;SY)(A;CI;KR;;;BU)(A;CI;KR;;;AC)",
			SDDL_REVISION_1, &sa.lpSecurityDescriptor, NULL))
		return;
	_snwprintf(command, MAX_PATH + 3, L"\"%ls\"", self);
	if (!RegCreateKeyExW(HKEY_LOCAL_MACHINE, PC_MENU, 0, NULL, REG_OPTION_BACKUP_RESTORE,
			     KEY_ALL_ACCESS | KEY_WOW64_64KEY, &sa, &key, NULL)) {
		RegSetValueExW(key, NULL, 0, REG_SZ, (BYTE *)text, (DWORD)(wcslen(text) + 1) * 2);
		RegSetValueExW(key, L"Icon", 0, REG_SZ, (BYTE *)self, (DWORD)(wcslen(self) + 1) * 2);
		RegSetValueExW(key, L"HasLUAShield", 0, REG_SZ, (BYTE *)L"", 2);
		if (!RegCreateKeyExW(key, L"command", 0, NULL, REG_OPTION_BACKUP_RESTORE,
				     KEY_ALL_ACCESS | KEY_WOW64_64KEY, &sa, &sub, NULL)) {
			RegSetValueExW(sub, NULL, 0, REG_SZ, (BYTE *)command, (DWORD)(wcslen(command) + 1) * 2);
			RegCloseKey(sub);
		}
		RegCloseKey(key);
	}
	LocalFree(sa.lpSecurityDescriptor);
}

int WINAPI
wWinMain(HINSTANCE self, HINSTANCE before, WCHAR *line, int show)
{
	static struct volume	list[MAX_VOLUMES + 1];
	struct volume		*v = NULL;
	BOOL			force = FALSE, relock = FALSE, only_list = FALSE;
	const WCHAR		*drive = NULL;
	WCHAR			**argv;
	int			argc, i, nr;

	(void)self; (void)before; (void)line; (void)show;
	SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
	SetUnhandledExceptionFilter(forget);
	WerSetFlags(WER_FAULT_REPORTING_FLAG_NOHEAP);
	VirtualLock(&secret, sizeof(secret));
	french = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_FRENCH;
	argv = CommandLineToArgvW(GetCommandLineW(), &argc);
	for (i = 1; argv && i < argc; i++) {
		if (!_wcsicmp(argv[i], L"/lock"))
			relock = TRUE;
		else if (!_wcsicmp(argv[i], L"/force"))
			force = TRUE;
		else if (!_wcsicmp(argv[i], L"/stdin"))
			script = TRUE;
		else if (!_wcsicmp(argv[i], L"/volume") && i + 1 < argc)
			wanted = argv[++i];
		else if (!_wcsicmp(argv[i], L"/list"))
			script = only_list = TRUE;
		else if (!_wcsicmp(argv[i], L"/menu")) {	/* installer */
			add_pc_menu();
			return 0;
		} else
			drive = argv[i];
	}
	CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
	if (drive) {
		if (!volume_of(drive, &list[0]))
			return say_error(T("This drive was not found.", "Ce lecteur est introuvable."), GetLastError());
		return relock ? lock(&list[0], force) : unlock(&list[0]);
	}
	nr = find_volumes(list);
	if (only_list) {
		for (i = 0; i < nr; i++) {
			WCHAR text[400];

			_snwprintf(text, 399, L"%ls | %ls | %ls | %ls", list[i].path, list[i].letter,
				   list[i].whole ? L"disk" : list[i].unlocked ? L"unlocked" : L"locked", list[i].name);
			say(DONE, text);
		}
		return DONE;
	}
	if (!nr)
		return say(NOT_LUKS, T("No LUKS volume was found.", "Aucun volume LUKS trouvé."));
	v = choose(list, nr);
	if (!v)
		return CANCELLED;
	return v->unlocked ? lock(v, FALSE) : unlock(v);
}
