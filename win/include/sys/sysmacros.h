#pragma once
/* same formulas as glibc, limited to a 32-bit dev_t */
#define major(d)	((unsigned)(((d) >> 8) & 0xfff))
#define minor(d)	((unsigned)(((d) & 0xff) | (((d) >> 12) & 0xfff00)))
#define makedev(a, b)	((dev_t)((((a) & 0xfff) << 8) | ((b) & 0xff) | (((b) & 0xfff00) << 12)))
