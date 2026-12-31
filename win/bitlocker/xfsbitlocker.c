// SPDX-License-Identifier: GPL-2.0
/*
 * xfsbitlocker.exe: part of the driver, started by the entry "Turn on BitLocker (XFS)" of the
 * context menu. Windows only offers BitLocker on its own filesystems, that it recognizes by the
 * first sector of the disk. This program asks the driver to disguise this sector, starts the
 * window of Windows that turns BitLocker on, and has the XFS header put back as soon as BitLocker
 * has started, or if it did not. The driver puts it back by itself if this program is stopped,
 * and at the next mount after a power cut (driver/mask.c).
 *
 * xfsbitlocker.exe X:              with the window of Windows
 * xfsbitlocker.exe X: command...   with this command instead, for example: manage-bde -on X: -pw
 *
 * Exit code: 0 BitLocker has started, 1 it was not turned on, 2 not possible on this volume,
 * 3 other error.
 */
#include <windows.h>
#include <winioctl.h>
#include <stdio.h>
#include <wchar.h>
#include <shellapi.h>
#include "../../driver/xfsfsd_ioctl.h"

/* mountmgr.h, for drivers */
#define IOCTL_MOUNTDEV_QUERY_DEVICE_NAME	CTL_CODE(0x4d, 2, METHOD_BUFFERED, FILE_ANY_ACCESS)
#ifndef ERROR_NO_SUCH_DEVICE
#define ERROR_NO_SUCH_DEVICE	433
#endif

#define TITLE	L"XFS for Windows"
#define T(en, fr)	(french ? L##fr : L##en)

enum { STARTED, NOT_STARTED, IMPOSSIBLE, FAILED };

static BOOL	french, script;
static WCHAR	volume_name[] = L"\\\\.\\X:", device_name[250];

static int
say(int code, const WCHAR *text)
{
	char	utf8[2048];
	DWORD	done;

	if (script) {
		WideCharToMultiByte(CP_UTF8, 0, text, -1, utf8, sizeof(utf8) - 2, NULL, NULL);
		strcat(utf8, "\r\n");
		WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), utf8, (DWORD)strlen(utf8), &done, NULL);
	} else {
		MessageBoxW(NULL, text, TITLE, MB_SETFOREGROUND | MB_ICONEXCLAMATION);
	}
	return code;
}

static int
say_error(int code, const WCHAR *what, DWORD error)
{
	WCHAR	reason[512] = L"", text[1024];

	FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, error, 0,
		       reason, 512, NULL);
	_snwprintf(text, 1023, L"%ls\n\n%ls(0x%lx)", what, reason, error);
	text[1023] = 0;
	return say(code, text);
}

static HANDLE
open_volume(const WCHAR *name)
{
	return CreateFileW(name, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
			   NULL, OPEN_EXISTING, 0, NULL);
}

static DWORD
mask(HANDLE h, ULONG what, ULONG *answer)
{
	DWORD	done;

	return DeviceIoControl(h, FSCTL_XFSWIN_MASK, &what, sizeof(what), answer,
			       answer ? sizeof(*answer) : 0, &done, NULL) ? 0 : GetLastError();
}

static DWORD
serial(HANDLE h)
{
	DWORD	number = 0;

	return GetVolumeInformationByHandleW(h, NULL, 0, &number, NULL, NULL, NULL, 0) ? number : 0;
}

/*
 * The name of this volume until the disk is unplugged. A letter would also be the same disk
 * connected again, or another one.
 */
static void
find_device(HANDLE h)
{
	struct { USHORT len; WCHAR name[200]; } n;
	DWORD	done;

	memset(&n, 0, sizeof(n));
	wcscpy(device_name, volume_name);
	if (DeviceIoControl(h, IOCTL_MOUNTDEV_QUERY_DEVICE_NAME, NULL, 0, &n, sizeof(n) - 2, &done, NULL) && n.name[0])
		_snwprintf(device_name, 249, L"\\\\?\\GLOBALROOT%ls", n.name);
}

/*
 * TRUE: BitLocker has started. The volume can have been dismounted since the last time: the
 * driver has then put the header back, and the mask is asked again. Not if the disk was
 * unplugged: when it comes back, its header must stay.
 */
static BOOL
started(HANDLE *h, DWORD number, BOOL *unplugged)
{
	ULONG	yes = 0;
	DWORD	error = mask(*h, XFSWIN_MASK_QUERY, &yes);

	if (!error)
		return yes;
	*unplugged = *h != INVALID_HANDLE_VALUE && error != ERROR_NOT_READY;
	if (*unplugged)
		return FALSE;
	CloseHandle(*h);
	*h = open_volume(device_name);
	error = GetLastError();
	*unplugged = *h == INVALID_HANDLE_VALUE && (error == ERROR_FILE_NOT_FOUND ||
		     error == ERROR_PATH_NOT_FOUND || error == ERROR_NO_SUCH_DEVICE);
	if (*h == INVALID_HANDLE_VALUE || serial(*h) != number || mask(*h, XFSWIN_MASK_QUERY, &yes))
		return FALSE;
	if (!yes)
		mask(*h, XFSWIN_MASK_ON, NULL);
	return yes;
}

/* What follows the drive on our command line, or the window of Windows. */
static BOOL
start(WCHAR *command, PROCESS_INFORMATION *p)
{
	STARTUPINFOW	s = { sizeof(s) };
	WCHAR		line[2 * MAX_PATH];
	UINT		len;

	if (!command[0]) {
		len = GetSystemDirectoryW(line, MAX_PATH);
		if (!len || len >= MAX_PATH)
			return FALSE;
		_snwprintf(line + len, MAX_PATH, L"\\BitLockerWizardElev.exe %ls\\ T", volume_name + 4);
		command = line;
	}
	return CreateProcessW(NULL, command, NULL, NULL, TRUE, 0, NULL, NULL, &s, p);
}

/* The command line after the program and the drive, as it was typed. */
static WCHAR *
rest(WCHAR *line)
{
	int	i;
	BOOL	quoted;

	for (i = 0; i < 2; i++) {
		for (quoted = FALSE; *line && (quoted || (*line != L' ' && *line != L'\t')); line++)
			if (*line == L'"')
				quoted = !quoted;
		while (*line == L' ' || *line == L'\t')
			line++;
	}
	return line;
}

int WINAPI
wWinMain(HINSTANCE self, HINSTANCE before, WCHAR *unused, int show)
{
	const WCHAR		*text;
	PROCESS_INFORMATION	p;
	WCHAR			**argv, *command;
	HANDLE			h;
	ULONG			yes = 0;
	DWORD			error, number, over = WAIT_TIMEOUT;
	BOOL			unplugged = FALSE;
	int			argc, i;

	(void)self; (void)before; (void)unused; (void)show;
	SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX);
	french = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_FRENCH;
	argv = CommandLineToArgvW(GetCommandLineW(), &argc);
	command = rest(GetCommandLineW());
	script = command[0] != 0;
	if (!argv || argc < 2 || !iswalpha(argv[1][0]) || argv[1][1] != L':')
		return say(FAILED, L"xfsbitlocker.exe X: [command]");
	volume_name[4] = towupper(argv[1][0]);

	h = open_volume(volume_name);
	if (h == INVALID_HANDLE_VALUE)
		return say_error(FAILED, T("The volume could not be opened.", "Le volume n'a pas pu être ouvert."), GetLastError());
	error = mask(h, XFSWIN_MASK_QUERY, &yes);
	if (error)
		return say(IMPOSSIBLE, T("This drive is not an XFS volume of XFS for Windows.",
					 "Ce lecteur n'est pas un volume XFS de XFS for Windows."));
	if (yes)
		return say(IMPOSSIBLE, T("BitLocker is already on for this drive.", "BitLocker est déjà activé sur ce lecteur."));
	if (!script && MessageBoxW(NULL, T("BitLocker encrypts the whole drive. Once it is encrypted, only computers that can open BitLocker can read it.\n\n"
			"The window of Windows opens next: it asks for a password and for a place to keep the recovery key. Leave the drive connected until the encryption is over.\n\nKeep a backup of your files, and do not cut the power before the end: Windows could then stop on its logo at the next start, until the PC is restarted by force.\n\nContinue?",
			"BitLocker chiffre tout le lecteur. Une fois chiffré, seuls les ordinateurs capables d'ouvrir BitLocker peuvent le lire.\n\n"
			"La fenêtre de Windows s'ouvre ensuite : elle demande un mot de passe et un endroit où garder la clé de récupération. Laissez le lecteur branché jusqu'à la fin du chiffrement.\n\nGardez une sauvegarde de vos fichiers, et ne coupez pas le courant avant la fin : Windows pourrait alors rester bloqué sur son logo au démarrage suivant, jusqu'à un redémarrage forcé du PC.\n\nContinuer ?"),
			TITLE, MB_OKCANCEL | MB_ICONINFORMATION | MB_SETFOREGROUND) != IDOK)
		return NOT_STARTED;

	number = serial(h);
	find_device(h);
	error = mask(h, XFSWIN_MASK_ON, NULL);
	if (error)
		return say_error(IMPOSSIBLE, T("This volume can't be prepared for BitLocker. Nothing was changed.",
					       "Ce volume ne peut pas être préparé pour BitLocker. Rien n'a été changé."), error);
	if (!start(command, &p)) {
		error = GetLastError();
		mask(h, XFSWIN_MASK_OFF, NULL);
		return say_error(FAILED, T("The window of BitLocker could not be started.",
					   "La fenêtre de BitLocker n'a pas pu être ouverte."), error);
	}
	/* a few more seconds after the end of the window: the service of BitLocker does the work */
	for (i = 0; i < 20 && !(yes = started(&h, number, &unplugged)) && !unplugged; i += over != WAIT_TIMEOUT) {
		if (over == WAIT_TIMEOUT)
			over = WaitForSingleObject(p.hProcess, 250);
		else
			Sleep(250);
	}
	error = h == INVALID_HANDLE_VALUE || unplugged ? ERROR_INVALID_HANDLE : mask(h, XFSWIN_MASK_OFF, NULL);
	if (h != INVALID_HANDLE_VALUE)
		CloseHandle(h);			/* puts the header back in any case */
	if (script)
		WaitForSingleObject(p.hProcess, INFINITE);
	CloseHandle(p.hThread);
	CloseHandle(p.hProcess);
	if (error && error != ERROR_INVALID_HANDLE) {
		text = T("The XFS header could not be put back now. The driver does it the next time that this drive is connected to a computer with XFS for Windows.",
			 "L'en-tête XFS n'a pas pu être remis maintenant. Le driver le fait la prochaine fois que ce lecteur est branché à un ordinateur qui a XFS for Windows.");
		return say_error(FAILED, text, error);
	}
	return yes ? STARTED : NOT_STARTED;
}
