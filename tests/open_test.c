// SPDX-License-Identifier: GPL-2.0
/* Checks that win_open() refuses disks and volumes. Only opens for reading. */
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>

char *progname = "open_test";

int main(void)
{
	static const char *const paths[] = {
		"\\\\.\\PhysicalDrive0", "\\\\.\\C:", "//./C:", "\\\\?\\C:",
		"\\\\?\\GLOBALROOT\\Device\\Harddisk0\\Partition1",
		"C:", "C:\\", "NUL", "CON",
	};
	int bad = 0;

	for (unsigned int i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
		int fd = open(paths[i], O_RDONLY);

		if (fd >= 0) {
			printf("OUVERT : %s\n", paths[i]);
			close(fd);
			bad++;
		}
	}
	return bad != 0;
}
