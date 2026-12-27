/* SPDX-License-Identifier: GPL-2.0 */
/* Request specific to openxfs.sys, for xfsdefrag.exe and other tools. */
#ifndef OPENXFS_IOCTL_H
#define OPENXFS_IOCTL_H

/*
 * Send TRIM for the free space. On a handle of the volume (\\.\X:) opened for reading and
 * writing; input and output: OPENXFS_TRIM. Each call only does a part of the work and
 * advances Offset: call again as long as Length is not zero. ERROR_NOT_SUPPORTED: the disk
 * does not accept TRIM.
 */
#define FSCTL_OPENXFS_TRIM	CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 0xF58, METHOD_BUFFERED, \
					 FILE_READ_DATA | FILE_WRITE_DATA)

typedef struct {
	ULONGLONG	Offset;		/* bytes, from the start of the volume */
	ULONGLONG	Length;		/* ~0: to the end; then what is left */
	ULONGLONG	Minimum;	/* ignore smaller free parts */
	ULONGLONG	Trimmed;	/* output: bytes reported to the disk */
} OPENXFS_TRIM;

#endif
