/*
 * volchk.h: interface between uraw.dll and the libraries that check
 * filesystems for chkdsk.exe, see docs/adding-a-filesystem.md.
 *
 * chkdsk only knows the filesystems of Microsoft and loads uraw.dll from the
 * system directory for all others. There can be only one file with this name,
 * so the one of VolFormat finds the library of the driver in the registry:
 *
 *   HKEY_LOCAL_MACHINE\SOFTWARE\VolFormat\Checkers\<name>
 *
 *   Library     REG_SZ     Full path of a DLL that exports ChkdskEx, of the
 *               or         same architecture as Windows.
 *               REG_EXPAND_SZ
 *   Signatures  REG_SZ     What the volume must contain, see signature.h.
 *
 * This key is not the same as FileSystems, everything in that one is shown in
 * the list of VolFormat. Unknown values are ignored, names that start with
 * "Optimize" are reserved.
 */

#ifndef _VOLCHK_H_
#define _VOLCHK_H_

#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VOLCHK_KEY      L"SOFTWARE\\VolFormat\\Checkers"

/* C++ object from ulib.dll, only the pointer to the text can be used */
typedef struct _VOLCHK_STRING {
    PVOID       Table;
    PVOID       Reserved;
    PWSTR       String;         /* NT path: \??\X: or \Device\... */
} VOLCHK_STRING, *PVOLCHK_STRING;

/* the start of the structure, the rest is not known */
typedef struct _VOLCHK_OPTIONS {
    UCHAR       Major;
    UCHAR       Minor;
    ULONG       Flags;
} VOLCHK_OPTIONS, *PVOLCHK_OPTIONS;

/* for *ExitStatus, these are the exit codes of chkdsk */
#define VOLCHK_CLEAN    0       /* no errors */
#define VOLCHK_FIXED    1       /* errors were found, all are corrected */
#define VOLCHK_MINOR    2       /* only harmless ones, not corrected */
#define VOLCHK_FAILED   3       /* not checked, or errors are left */

/*
 * This is not documented by Microsoft. Returns FALSE and sets the last error
 * if the volume could not be checked, ERROR_UNRECOGNIZED_VOLUME if it has a
 * different filesystem. chkdsk itself only looks at *ExitStatus, so always set
 * it. Only Fix allows to write, not a flag in Options. The library locks the
 * volume itself, chkdsk doesn't look if it is in use. Message is an internal object of chkdsk,
 * write the text to STD_OUTPUT_HANDLE instead.
 */
typedef BOOL (WINAPI *VOLCHK_FUNCTION)(PVOLCHK_STRING Volume, PVOID Message,
                                       BOOLEAN Fix, PVOLCHK_OPTIONS Options,
                                       PULONG ExitStatus);

#ifdef __cplusplus
}
#endif

#endif /* _VOLCHK_H_ */
