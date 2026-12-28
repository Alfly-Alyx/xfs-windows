// SPDX-License-Identifier: GPL-2.0
/*
 * Installs VolFormat if it is missing or too old. Started by the XFS for Windows installer, as administrator,
 * from its own directory: only an administrator can thus replace the downloaded file.
 *
 * The expected SHA-256 hash is written in this program. A file that does not have this hash
 * is never run.
 */
#include <stdio.h>
#include <windows.h>
#include <bcrypt.h>
#include <winhttp.h>

#ifndef VOLFORMAT_VERSION
#define VOLFORMAT_VERSION	L"1.1"
#endif
#ifndef VOLFORMAT_SHA256
#define VOLFORMAT_SHA256 \
	"cd63ab86bc045abc18fac3c3b4c89a22dec5d07de55866503b1b6a923e92e166"
#endif
#ifndef VOLFORMAT_URL
#define VOLFORMAT_URL	L"https://github.com/Alfly-Alyx/VolFormat/releases/download/v" \
			VOLFORMAT_VERSION L"/VolFormat-setup.exe"
#endif
#ifndef WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY
#define WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY 4
#endif

#define KEY		L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\VolFormat"
#define MAX_SIZE	(64u << 20)
#define TIMEOUT_INSTALL	(5 * 60 * 1000)

/* exit codes, 0: VolFormat is installed */
enum { NO_HASH = 10, NO_DOWNLOAD, BAD_HASH, NOT_INSTALLED };

enum { MISSING, OLD, RECENT };

/* "1.10" is more recent than "1.9", and the same as "1.10.0" */
static BOOL is_older(const WCHAR *a, const WCHAR *b)
{
	unsigned long	x, y;

	while (*a || *b) {
		x = wcstoul(a, (WCHAR **)&a, 10);
		y = wcstoul(b, (WCHAR **)&b, 10);
		if (x != y)
			return x < y;
		if ((*a && *a != L'.') || (*b && *b != L'.'))
			return FALSE;		/* not a number: leave it */
		a += *a == L'.';
		b += *b == L'.';
	}
	return FALSE;
}

static int installed(void)
{
	WCHAR version[64];
	DWORD size = sizeof(version);

	if (RegGetValueW(HKEY_LOCAL_MACHINE, KEY, L"DisplayVersion",
			 RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, NULL, version, &size))
		return MISSING;
	return is_older(version, VOLFORMAT_VERSION) ? OLD : RECENT;
}

/* Writes the reply to file and computes its hash */
static BOOL receive(HINTERNET req, HANDLE file, BCRYPT_HASH_HANDLE hash)
{
	static UCHAR	buf[65536];
	DWORD		status = 0, len = sizeof(status), got, put, total = 0;

	if (!WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE |
				 WINHTTP_QUERY_FLAG_NUMBER, NULL, &status, &len,
				 NULL) || status != 200) {
		printf("HTTP reply %lu\n", status);
		return FALSE;
	}
	for (;;) {
		if (!WinHttpReadData(req, buf, sizeof(buf), &got))
			return FALSE;
		if (!got)
			return total > 0;
		total += got;
		if (total > MAX_SIZE ||
		    !WriteFile(file, buf, got, &put, NULL) || put != got ||
		    BCryptHashData(hash, buf, got, 0))
			return FALSE;
	}
}

static BOOL download(HANDLE file, BCRYPT_HASH_HANDLE hash)
{
	WCHAR		host[256], path[1024];
	URL_COMPONENTS	url = { .dwStructSize = sizeof(url),
				.lpszHostName = host, .dwHostNameLength = 256,
				.lpszUrlPath = path, .dwUrlPathLength = 1024 };
	HINTERNET	session, server = NULL, req = NULL;
	BOOL		ok = FALSE;

	if (!WinHttpCrackUrl(VOLFORMAT_URL, 0, 0, &url))
		return FALSE;
	session = WinHttpOpen(L"XFS-for-Windows-setup", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
			      NULL, NULL, 0);
	if (!session)
		session = WinHttpOpen(L"XFS-for-Windows-setup",
				      WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, NULL, NULL, 0);
	if (session) {
		WinHttpSetTimeouts(session, 10000, 10000, 30000, 30000);
		server = WinHttpConnect(session, host, url.nPort, 0);
	}
	if (server)
		req = WinHttpOpenRequest(server, L"GET", path, NULL, NULL, NULL,
					 url.nScheme == INTERNET_SCHEME_HTTPS ?
					 WINHTTP_FLAG_SECURE : 0);
	if (req && WinHttpSendRequest(req, NULL, 0, NULL, 0, 0, 0) &&
	    WinHttpReceiveResponse(req, NULL))
		ok = receive(req, file, hash);
	else
		printf("can't connect, error %lu\n", GetLastError());
	WinHttpCloseHandle(req);
	WinHttpCloseHandle(server);
	WinHttpCloseHandle(session);
	return ok;
}

static BOOL hash_matches(BCRYPT_HASH_HANDLE hash)
{
	UCHAR	digest[32];
	char	text[65];
	int	i;

	if (BCryptFinishHash(hash, digest, sizeof(digest), 0))
		return FALSE;
	for (i = 0; i < 32; i++)
		sprintf(text + 2 * i, "%02x", digest[i]);
	return !_stricmp(text, VOLFORMAT_SHA256);
}

static BOOL run_silently(const WCHAR *path)
{
	STARTUPINFOW		si = { .cb = sizeof(si) };
	PROCESS_INFORMATION	pi;
	WCHAR			cmd[MAX_PATH + 16];
	DWORD			code = 1;

	swprintf(cmd, MAX_PATH + 16, L"\"%ls\" /S", path);
	if (!CreateProcessW(path, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
		return FALSE;
	if (WaitForSingleObject(pi.hProcess, TIMEOUT_INSTALL) == WAIT_OBJECT_0)
		GetExitCodeProcess(pi.hProcess, &code);
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	printf("exit code of VolFormat-setup.exe: %lu\n", code);
	return code == 0;
}

static int install(const WCHAR *path)
{
	BCRYPT_ALG_HANDLE	alg = NULL;
	BCRYPT_HASH_HANDLE	hash = NULL;
	HANDLE			file, held;
	int			rc = NO_DOWNLOAD;

	DeleteFileW(path);
	file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL,
			   CREATE_NEW, 0, NULL);
	if (file == INVALID_HANDLE_VALUE)
		return rc;
	if (!BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) &&
	    !BCryptCreateHash(alg, &hash, NULL, 0, NULL, 0, 0) &&
	    download(file, hash))
		rc = hash_matches(hash) ? 0 : BAD_HASH;
	if (hash)
		BCryptDestroyHash(hash);
	if (alg)
		BCryptCloseAlgorithmProvider(alg, 0);
	CloseHandle(file);

	if (!rc) {
		/* nobody can change the file during the installation */
		held = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL,
				   OPEN_EXISTING, 0, NULL);
		if (held == INVALID_HANDLE_VALUE || !run_silently(path) ||
		    installed() != RECENT)
			rc = NOT_INSTALLED;
		if (held != INVALID_HANDLE_VALUE)
			CloseHandle(held);
	}
	DeleteFileW(path);
	return rc;
}

int main(void)
{
	WCHAR	path[MAX_PATH], *name;
	DWORD	len;
	int	rc;

	if (installed() == RECENT) {
		printf("VolFormat is already installed.\n");
		return 0;
	}
	if (strlen(VOLFORMAT_SHA256) != 64) {
		printf("No version of VolFormat is defined yet.\n");
		return NO_HASH;
	}
	len = GetModuleFileNameW(NULL, path, MAX_PATH);
	name = len && len < MAX_PATH ? wcsrchr(path, L'\\') : NULL;
	if (!name || name + 1 - path + 20 > MAX_PATH)
		return NO_DOWNLOAD;
	wcscpy(name + 1, L"VolFormat-setup.exe");

	rc = install(path);
	switch (rc) {
	case 0:			printf("VolFormat is installed.\n"); break;
	case NO_DOWNLOAD:	printf("VolFormat could not be downloaded.\n"); break;
	case BAD_HASH:		printf("Wrong SHA-256 hash, file deleted without being run.\n"); break;
	default:		printf("The installation of VolFormat failed.\n");
	}
	if (rc && installed() != MISSING) {
		printf("The version of VolFormat that was there is kept.\n");
		return 0;
	}
	return rc;
}
