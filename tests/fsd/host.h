/* SPDX-License-Identifier: GPL-2.0 */
/* Test bench: what the fake kernel (ntos.c) asks from the real Windows (host.c). */
#ifndef HOST_H
#define HOST_H

#include <stdint.h>
#include <stddef.h>

void	*host_alloc(size_t size);
void	host_free(void *p);
int	host_disk_open(const char *path, uint64_t *size);
int	host_disk_read(void *buf, uint32_t len, uint64_t off);	/* 0: success */
int	host_disk_write(const void *buf, uint32_t len, uint64_t off);
/* Before host_disk_open(): open for writing, and record the sequence of writes. */
void	host_disk_writable(const char *trace);
void	host_trace(char type, uint64_t off, const void *data, uint32_t len);
int	host_file(const char *path, void *buf, uint32_t len);	/* 0: whole file read */
char	*host_line(const char *path);				/* next line, or NULL */
/* System thread of the driver: runs until its next wait. */
void	host_thread(void (*fn)(void *), void *arg);
void	host_thread_run(void);
int	host_thread_wait(void);					/* 0: not in this thread */
int	host_can_run(void);
void	*host_load_driver(const char *path);			/* entry point */
void	host_on_kernel_stack(void (*fn)(void *), void *arg);
long long host_time(void);				/* 100 ns since 1601 */
size_t	host_stack_used(void);
void	host_sha1(int step, const void *data, uint32_t len, char *hex);
int	host_printf(const char *fmt, ...);
void	host_exit(int code) __attribute__((noreturn));

void	*mock_symbol(const char *name);
int	test_main(int argc, char **argv);

#endif
