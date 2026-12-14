/* OpenOrbis' musl has Linux assumptions that do not hold on the PS4 kernel.
 * Linked with --wrap=<name>. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/time.h>
#include <unistd.h>
#include <sys/stat.h>

#define DATA ORBIS_DATA

/* FreeBSD numbers CLOCK_MONOTONIC 4; musl passes Linux' 1, which the PS4
 * reads as CLOCK_VIRTUAL (CPU time of the process). */
int __real_clock_gettime(clockid_t id, struct timespec *ts);
uint64_t sceKernelReadTsc(void);
uint64_t sceKernelGetTscFrequency(void);
int __wrap_clock_gettime(clockid_t id, struct timespec *ts)
{
    if (id == 0) return __real_clock_gettime(0, ts);
    /* The kernel clock is a system call, and the framework's audio trace reads
     * it for every sound sample: use the time stamp counter. */
    static uint64_t hz;
    if (!hz) hz = sceKernelGetTscFrequency();
    uint64_t t = sceKernelReadTsc();
    ts->tv_sec = (time_t)(t / hz);
    ts->tv_nsec = (long)((t % hz) * 1000000000ull / hz);
    return 0;
}

/* SDL's ticks and performance counter use gettimeofday, a system call here,
 * and the host asks for the time on every sound chip access: take the wall
 * clock once, then advance it with the time stamp counter. */
int __real_gettimeofday(struct timeval *tv, void *tz);
int __wrap_gettimeofday(struct timeval *tv, void *tz)
{
    static uint64_t hz, tsc0, us0;
    if (!hz) {
        struct timeval base;
        int rc = __real_gettimeofday(&base, tz);
        if (rc) return rc;
        us0 = (uint64_t)base.tv_sec * 1000000u + (uint64_t)base.tv_usec;
        tsc0 = sceKernelReadTsc();
        hz = sceKernelGetTscFrequency();
    }
    uint64_t d = sceKernelReadTsc() - tsc0;
    uint64_t us = us0 + d / hz * 1000000u + d % hz * 1000000u / hz;
    tv->tv_sec = (time_t)(us / 1000000u);
    tv->tv_usec = (suseconds_t)(us % 1000000u);
    return 0;
}

/* musl counts processors with a Linux system call. A game gets at least six
 * cores; the render workers use up to four. */
long __real_sysconf(int name);
long __wrap_sysconf(int name)
{
    if (name == _SC_NPROCESSORS_ONLN) return 6;
    return __real_sysconf(name);
}

/* musl's getcwd/realpath/freopen are stubs or depend on Linux syscalls. */
char *__wrap_getcwd(char *buf, size_t n)
{
    if (!buf) return strdup(DATA);
    if (n < sizeof DATA) return NULL;
    return strcpy(buf, DATA);
}

char *__wrap_realpath(const char *path, char *resolved)
{
    char full[2048], out[2048];
    struct stat st;
    size_t len = 0;
    snprintf(full, sizeof full, "%s%s%s", path[0] == '/' ? "" : DATA,
             path[0] == '/' ? "" : "/", path);
    out[0] = 0;
    for (char *save = NULL, *p = strtok_r(full, "/", &save); p; p = strtok_r(NULL, "/", &save)) {
        if (!strcmp(p, ".")) continue;
        if (!strcmp(p, "..")) {
            while (len && out[--len] != '/') {}
            out[len] = 0;
            continue;
        }
        len += (size_t)snprintf(out + len, sizeof out - len, "/%s", p);
    }
    if (!len) strcpy(out, "/");
    if (stat(out, &st)) return NULL;
    if (!resolved) return strdup(out);
    return strcpy(resolved, out);
}

FILE *__wrap_freopen(const char *path, const char *mode, FILE *stream)
{
    printf("orbis: freopen %s %s ignored\n", path ? path : "(null)", mode);
    return stream;
}

/* stdout/stderr go to the log file: redirect the writes themselves. */
#include <sys/uio.h>
#include <unistd.h>

int orbis_log_fd = -1;
#define TO_LOG(fd) (((fd) == 1 || (fd) == 2) && orbis_log_fd >= 0 ? orbis_log_fd : (fd))

/* The console's SDL prints this line many times per frame: drop it. */
static int muted(const void *p, size_t n)
{
    static const char what[] = "FFS - Video";
    const char *s = p;
    for (size_t i = 0; i < 4 && i + sizeof what - 1 <= n; i++)
        if (!memcmp(s + i, what, sizeof what - 1)) return 1;
    return 0;
}
ssize_t __real__write(int fd, const void *p, size_t n);
ssize_t __wrap__write(int fd, const void *p, size_t n) { return muted(p, n) ? (ssize_t)n : __real__write(TO_LOG(fd), p, n); }
ssize_t __real_write(int fd, const void *p, size_t n);
ssize_t __wrap_write(int fd, const void *p, size_t n) { return muted(p, n) ? (ssize_t)n : __real_write(TO_LOG(fd), p, n); }
ssize_t __real__writev(int fd, const struct iovec *v, int c);
ssize_t __wrap__writev(int fd, const struct iovec *v, int c)
{
    for (int i = 0; i < c; i++)
        if (muted(v[i].iov_base, v[i].iov_len)) {
            ssize_t total = 0;
            for (i = 0; i < c; i++) total += (ssize_t)v[i].iov_len;
            return total;
        }
    return __real__writev(TO_LOG(fd), v, c);
}

/* Log big or failed allocations: memory is the tightest limit on the console. */
void *__real_malloc(size_t n);
void *__real_calloc(size_t n, size_t s);
void *__real_realloc(void *p, size_t n);
static void note_alloc(const char *what, size_t n, const void *r)
{
    static size_t total;
    char line[96];
    if (n < (4u << 20) && (r || !n)) return;
    if (r) total += n;
    int len = snprintf(line, sizeof line, "orbis: %s %zu KB %s (big total %zu MB)\n",
                       what, n >> 10, r ? "ok" : "FAILED", total >> 20);
    __real_write(2, line, (size_t)len);
}
void *__wrap_malloc(size_t n) { void *r = __real_malloc(n); note_alloc("malloc", n, r); return r; }
void *__wrap_calloc(size_t n, size_t s) { void *r = __real_calloc(n, s); note_alloc("calloc", n * s, r); return r; }
void *__wrap_realloc(void *p, size_t n) { void *r = __real_realloc(p, n); note_alloc("realloc", n, r); return r; }

/* The console rejects relative paths ("Invalid argument"), and the framework
 * uses them for its mods, saves and settings: put the data folder in front. */
static const char *full_path(const char *path, char *buf, size_t n)
{
    if (!path || !path[0] || path[0] == '/') return path;
    while (path[0] == '.' && path[1] == '/') path += 2;
    snprintf(buf, n, "%s/%s", DATA, strcmp(path, ".") ? path : "");
    return buf;
}
#define FULL(p) char buf_##p[1024]; p = full_path(p, buf_##p, sizeof buf_##p)

#include <dirent.h>
#include <fcntl.h>
#include <stdarg.h>

FILE *__real_fopen(const char *path, const char *mode);
FILE *__wrap_fopen(const char *path, const char *mode) { FULL(path); return __real_fopen(path, mode); }
int __real_open(const char *path, int flags, ...);
int __wrap_open(const char *path, int flags, ...)
{
    int mode = 0;
    if (flags & O_CREAT) { va_list ap; va_start(ap, flags); mode = va_arg(ap, int); va_end(ap); }
    FULL(path);
    return __real_open(path, flags, mode);
}
int __real_mkdir(const char *path, mode_t mode);
int __wrap_mkdir(const char *path, mode_t mode) { FULL(path); return __real_mkdir(path, mode); }
int __real_rename(const char *from, const char *to);
int __wrap_rename(const char *from, const char *to) { FULL(from); FULL(to); return __real_rename(from, to); }
int __real_remove(const char *path);
int __wrap_remove(const char *path) { FULL(path); return __real_remove(path); }
int __real_unlink(const char *path);
int __wrap_unlink(const char *path) { FULL(path); return __real_unlink(path); }
int __real_rmdir(const char *path);
int __wrap_rmdir(const char *path) { FULL(path); return __real_rmdir(path); }
int __real_access(const char *path, int how);
int __wrap_access(const char *path, int how) { FULL(path); return __real_access(path, how); }
DIR *__real_opendir(const char *path);
DIR *__wrap_opendir(const char *path) { FULL(path); return __real_opendir(path); }

/* stat: the PS4 kernel fills FreeBSD's layout, the toolkit's headers describe
 * another one (modification time 8 bytes further on): save states showed 1970
 * and file sizes were wrong. Translate. */
struct kernel_stat {
    uint32_t dev, ino;
    uint16_t mode, nlink;
    uint32_t uid, gid, rdev;
    struct { int64_t sec, nsec; } atim, mtim, ctim;
    int64_t size, blocks;
    uint32_t blksize, flags, gen;
    int32_t spare;
    struct { int64_t sec, nsec; } birth;
};

static void from_kernel(const struct kernel_stat *k, struct stat *st)
{
    memset(st, 0, sizeof *st);
    st->st_dev = k->dev;
    st->st_ino = k->ino;
    st->st_mode = k->mode;
    st->st_nlink = k->nlink;
    st->st_uid = k->uid;
    st->st_gid = k->gid;
    st->st_rdev = k->rdev;
    st->st_atim.tv_sec = k->atim.sec; st->st_atim.tv_nsec = k->atim.nsec;
    st->st_mtim.tv_sec = k->mtim.sec; st->st_mtim.tv_nsec = k->mtim.nsec;
    st->st_ctim.tv_sec = k->ctim.sec; st->st_ctim.tv_nsec = k->ctim.nsec;
    st->st_size = k->size;
    st->st_blocks = k->blocks;
    st->st_blksize = k->blksize;
}

union stat_buffer { struct kernel_stat k; char room[256]; };

int __real_stat(const char *path, void *buf);
int __wrap_stat(const char *path, struct stat *st)
{
    union stat_buffer b;
    FULL(path);
    int rc = __real_stat(path, &b);
    if (!rc) from_kernel(&b.k, st);
    return rc;
}
int __real_lstat(const char *path, void *buf);
int __wrap_lstat(const char *path, struct stat *st)
{
    union stat_buffer b;
    FULL(path);
    int rc = __real_lstat(path, &b);
    if (!rc) from_kernel(&b.k, st);
    return rc;
}
int __real_fstat(int fd, void *buf);
int __wrap_fstat(int fd, struct stat *st)
{
    union stat_buffer b;
    int rc = __real_fstat(fd, &b);
    if (!rc) from_kernel(&b.k, st);
    return rc;
}
