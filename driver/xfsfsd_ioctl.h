/* SPDX-License-Identifier: GPL-2.0 */
/* Request specific to xfsfsd.sys, for xfsdefrag.exe and other tools. */
#ifndef XFSWIN_IOCTL_H
#define XFSWIN_IOCTL_H

/*
 * Send TRIM for the free space. On a handle of the volume (\\.\X:) opened for reading and
 * writing; input and output: XFSWIN_TRIM. Each call only does a part of the work and
 * advances Offset: call again as long as Length is not zero. ERROR_NOT_SUPPORTED: the disk
 * does not accept TRIM.
 */
#define FSCTL_XFSWIN_TRIM	CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 0xF58, METHOD_BUFFERED, \
					 FILE_READ_DATA | FILE_WRITE_DATA)

typedef struct {
	ULONGLONG	Offset;		/* bytes, from the start of the volume */
	ULONGLONG	Length;		/* ~0: to the end; then what is left */
	ULONGLONG	Minimum;	/* ignore smaller free parts */
	ULONGLONG	Trimmed;	/* output: bytes reported to the disk */
} XFSWIN_TRIM;

/*
 * Can a repair write to this volume? ERROR_WRITE_PROTECT: no, BitLocker keeps parts of it
 * that XFS does not know. ERROR_FILE_ENCRYPTED: no, LUKS volumes are read-only. Without data.
 */
#define FSCTL_XFSWIN_CAN_REPAIR	CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 0xF59, METHOD_BUFFERED, \
					 FILE_ANY_ACCESS)

/*
 * The key of a LUKS volume, on a handle of \\?\GLOBALROOT\Xfs opened for reading and writing by an
 * administrator. The next mount of this volume uses it, if there is XFS inside: the program
 * dismounts the volume, then opens it again. The key is forgotten with this handle if it was
 * not used, and otherwise when the volume is dismounted. A volume that is not mounted by XFS
 * for Windows stays as it was.
 */
#define FSCTL_XFSWIN_UNLOCK	CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 0xF5A, METHOD_BUFFERED, \
					 FILE_READ_DATA | FILE_WRITE_DATA)

#define XFSWIN_MAX_PARTS	128

typedef struct {
	ULONG		Size;		/* sizeof(XFSWIN_UNLOCK) */
	ULONG		Mode;		/* AES: 1 XTS, 2 CBC */
	ULONG		KeyLength, IvKeyLength;
	ULONG		Sector;		/* 512 to 4096 */
	ULONG		Narrow;		/* 1: "plain", sector numbers of 32 bits */
	ULONGLONG	Volume;		/* handle of the volume, opened for reading */
	ULONGLONG	Offset, Length;	/* encrypted data in the volume, in bytes */
	ULONGLONG	First;		/* number of its first sector of 512 bytes */
	CHAR		Uuid[40];	/* as in the header: the volume must be the same */
	UCHAR		Key[32];
	UCHAR		IvKey[32];
	/*
	 * Where XFS is in the decrypted data, for a logical volume of LVM: these parts, one after the
	 * other, in bytes (multiples of 512). 0 parts: all the decrypted data.
	 */
	ULONG		Parts, Reserved;
	struct {
		ULONGLONG	From, Length;
	} Part[XFSWIN_MAX_PARTS];
} XFSWIN_UNLOCK;

/*
 * For xfsbitlocker.exe, on an open volume (administrators only). In: one of these values. ON: the
 * first sector looks like the one of NTFS, until OFF or until this handle is closed. QUERY: a
 * ULONG comes back, 1 if BitLocker encrypts or decrypts this volume.
 */
#define FSCTL_XFSWIN_MASK	CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 0xF5C, METHOD_BUFFERED, \
					 FILE_READ_DATA | FILE_WRITE_DATA)
#define XFSWIN_MASK_OFF		0
#define XFSWIN_MASK_ON		1
#define XFSWIN_MASK_QUERY	2

/*
 * For the context menu, on a handle of \\?\GLOBALROOT\Xfs, for everybody. In: a ULONGLONG, the
 * handle of a volume opened for its attributes. Out: a ULONG, one of these values.
 */
#define FSCTL_XFSWIN_LOOK	CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 0xF5D, METHOD_BUFFERED, \
					 FILE_ANY_ACCESS)
#define XFSWIN_OTHER		0
#define XFSWIN_LUKS_LOCKED	1	/* LUKS, not unlocked with XFS for Windows */
#define XFSWIN_LUKS_UNLOCKED	2
#define XFSWIN_CAN_ENCRYPT	3	/* XFS, writable, without BitLocker */

/*
 * When a user logs on: if this open volume is damaged, have Windows offer its repair. Windows only
 * gives this access to the volume to administrators. Out: nothing, or a ULONG, the error of the alert
 * before this one.
 */
#define FSCTL_XFSWIN_ALERT	CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 0xF5E, METHOD_BUFFERED, \
					 FILE_READ_DATA)

/* Is this volume XFS inside LUKS, unlocked? Success: yes. Without data. */
#define FSCTL_XFSWIN_IS_LUKS	CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 0xF5B, METHOD_BUFFERED, \
					 FILE_ANY_ACCESS)

#endif
