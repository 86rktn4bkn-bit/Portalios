#pragma once
#include <stddef.h>
#include <errno.h>
#include <unistd.h>
#define CTL_KERN 1
#define KERN_PROC 14
#define KERN_PROC_PID 1
#define KERN_PROCARGS2 49
#define KERN_ARGMAX 8
static inline int sysctlbyname(const char *n, void *o, size_t *l, void *nw, size_t nl) {
    (void)nw; (void)nl;
    if (n && o && l && *l == 8 && !__builtin_strcmp(n, "hw.memsize")) { *(unsigned long long *)o = (unsigned long long)sysconf(_SC_PHYS_PAGES) * 4096ull; return 0; }
    if (n && o && l && *l == 4 && (!__builtin_strcmp(n, "hw.ncpu") || !__builtin_strcmp(n, "hw.logicalcpu") || !__builtin_strcmp(n, "hw.physicalcpu"))) { *(int *)o = (int)sysconf(_SC_NPROCESSORS_ONLN); return 0; }
    errno = ENOENT; return -1;
}
static inline int sysctl(int *m, unsigned n, void *o, size_t *l, void *nw, size_t nl) { (void)m; (void)n; (void)o; (void)l; (void)nw; (void)nl; errno = ENOENT; return -1; }
struct xsw_usage { unsigned long long xsu_total, xsu_avail, xsu_used; unsigned xsu_pagesize; int xsu_encrypted; };
