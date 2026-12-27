#pragma once
/* Prototypes for the files that include <windows.h> */
#include <stdint.h>
#include <sys/stat.h>
int win_fsync(int fd);
int win_fstat(int fd, struct _stat64 *st);
