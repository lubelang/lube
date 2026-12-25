/*
 * sys.c - OS and POSIX systems-level programming plugin for Lube (`import sys`).
 *
 * Provides:
 *   - Environment & process info (env, set_env, unset_env, env_all, cwd, chdir, pid, ppid, uid, gid,
 *     platform, arch, hostname, clock_ns, wall_ns, sleep_ns)
 *   - Subprocesses & pipes (run, spawn -> Process, pipe)
 *   - Filesystem metadata & links (stat, lstat, chmod, symlink, readlink, realpath, umask, isatty)
 *   - Low-level file descriptors & I/O multiplexing (open_fd, fd_from_raw, Fd, poll)
 *   - Memory-mapped files & anonymous shared memory (mmap, mmap_file -> Mmap, shareable across isolates)
 *   - Async-signal-safe signal trapping & signaling (kill, signal_trap, signal_poll)
 */
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#elif !defined(_WIN32)
#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#define _FILE_OFFSET_BITS 64
#include "mem_api.h"

#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <process.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach/mach_time.h>
#endif
extern char **environ;
#endif

#define FN(name) static LubeValue name(LubeVM *vm, int argc, const LubeValue *argv)
#define NEED_UNSAFE(what)                                                                                      \
    do {                                                                                                       \
        if (!lube->in_unsafe(vm)) return lube->error(vm, "%s requires an unsafe { ... } block", (what));       \
    } while (0)

enum { K_I8 = 0, K_I16 = 1, K_I32 = 2, K_I64 = 3, K_U8 = 4, K_U16 = 5, K_U32 = 6, K_U64 = 7 };

static const LubeAPI *lube;
static const LubeMemAPI *mem_api;
static LubeType *FdType;
static LubeType *ProcType;
static LubeType *MmapType;

/* Atomic refcount helpers (TSan-safe under C99) */
static size_t atomic_inc(size_t *p) {
#if defined(__GNUC__) || defined(__clang__)
    return __atomic_add_fetch(p, 1, __ATOMIC_RELAXED);
#else
    return ++(*p);
#endif
}
static size_t atomic_dec(size_t *p) {
#if defined(__GNUC__) || defined(__clang__)
    return __atomic_sub_fetch(p, 1, __ATOMIC_ACQ_REL);
#else
    return --(*p);
#endif
}

static LubeValue sys_err(LubeVM *vm, const char *what, const char *detail) {
    if (detail) return lube->error(vm, "%s '%s': %s", what, detail, strerror(errno));
    return lube->error(vm, "%s: %s", what, strerror(errno));
}

static int get_size(LubeVM *vm, LubeValue v, const char *what, size_t *out, LubeValue *err) {
    uint64_t u = 0;
    if (!lube->uint64(v, &u) || u > (uint64_t)SIZE_MAX) {
        *err = lube->error(vm, "%s expects a non-negative whole number, got %s", what, lube->type_name(v));
        return 0;
    }
    *out = (size_t)u;
    return 1;
}

static int get_i64(LubeVM *vm, LubeValue v, const char *what, int64_t *out, LubeValue *err) {
    if (!lube->int64(v, out)) {
        *err = lube->error(vm, "%s expects a whole integer, got %s", what, lube->type_name(v));
        return 0;
    }
    return 1;
}

#ifndef _WIN32
typedef struct {
    unsigned char *data;
    size_t len, cap;
} ByteBuf;

static void bb_add(ByteBuf *b, const void *p, size_t n) {
    if (n == 0) return;
    if (b->len + n > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 256;
        while (cap < b->len + n) cap *= 2;
        unsigned char *d = (unsigned char *)realloc(b->data, cap);
        if (!d) abort();
        b->data = d;
        b->cap = cap;
    }
    memcpy(b->data + b->len, p, n);
    b->len += n;
}
#endif

/* ======================================================================
 * Environment, Process Info & High-Resolution Clocks
 * ==================================================================== */

FN(f_env) {
    const char *name = lube->str(argv[0], NULL);
    if (!name) return lube->error(vm, "sys.env() expects a variable name str");
    const char *val = getenv(name);
    if (!val) return argc >= 2 ? lube->retain(argv[1]) : lube->new_str(vm, "", 0);
    return lube->new_str(vm, val, strlen(val));
}

FN(f_has_env) {
    (void)argc;
    const char *name = lube->str(argv[0], NULL);
    if (!name) return lube->error(vm, "sys.has_env() expects a variable name str");
    return lube->boolean(getenv(name) != NULL);
}

FN(f_set_env) {
    (void)argc;
    const char *name = lube->str(argv[0], NULL);
    const char *val = lube->str(argv[1], NULL);
    if (!name || !val) return lube->error(vm, "sys.set_env() expects (name: str, value: str)");
#ifdef _WIN32
    if (_putenv_s(name, val) != 0) return sys_err(vm, "sys.set_env()", name);
#else
    if (setenv(name, val, 1) != 0) return sys_err(vm, "sys.set_env()", name);
#endif
    return lube->nothing();
}

FN(f_unset_env) {
    (void)argc;
    const char *name = lube->str(argv[0], NULL);
    if (!name) return lube->error(vm, "sys.unset_env() expects a variable name str");
#ifdef _WIN32
    if (_putenv_s(name, "") != 0) return sys_err(vm, "sys.unset_env()", name);
#else
    if (unsetenv(name) != 0) return sys_err(vm, "sys.unset_env()", name);
#endif
    return lube->nothing();
}

FN(f_env_all) {
    (void)argc; (void)argv;
    LubeValue obj = lube->new_object(vm);
#ifdef _WIN32
    LPCH env = GetEnvironmentStringsA();
    if (env) {
        for (const char *e = env; *e; e += strlen(e) + 1) {
            const char *eq = strchr(e, '=');
            if (!eq || eq == e) continue;
            size_t klen = (size_t)(eq - e);
            char *k = (char *)malloc(klen + 1);
            if (!k) abort();  /* LCOV_EXCL_LINE: out of memory */
            memcpy(k, e, klen);
            k[klen] = '\0';
            lube->object_set(vm, obj, k, lube->new_str(vm, eq + 1, strlen(eq + 1)));
            free(k);
        }
        FreeEnvironmentStringsA(env);
    }
#else
    if (environ) {
        for (char **e = environ; *e; e++) {
            const char *eq = strchr(*e, '=');
            if (!eq || eq == *e) continue;
            size_t klen = (size_t)(eq - *e);
            char *k = (char *)malloc(klen + 1);
            if (!k) abort();  /* LCOV_EXCL_LINE: out of memory */
            memcpy(k, *e, klen);
            k[klen] = '\0';
            lube->object_set(vm, obj, k, lube->new_str(vm, eq + 1, strlen(eq + 1)));
            free(k);
        }
    }
#endif
    return obj;
}

FN(f_cwd) {
    (void)argc; (void)argv;
    char buf[4096];
#ifdef _WIN32
    if (!_getcwd(buf, (int)sizeof buf)) return sys_err(vm, "sys.cwd()", NULL);
#else
    if (!getcwd(buf, sizeof buf)) return sys_err(vm, "sys.cwd()", NULL);
#endif
    return lube->new_str(vm, buf, strlen(buf));
}

FN(f_chdir) {
    (void)argc;
    const char *p = lube->str(argv[0], NULL);
    if (!p) return lube->error(vm, "sys.chdir() expects a path str");
#ifdef _WIN32
    if (_chdir(p) != 0) return sys_err(vm, "sys.chdir()", p);
#else
    if (chdir(p) != 0) return sys_err(vm, "sys.chdir()", p);
#endif
    return lube->nothing();
}

FN(f_pid) {
    (void)vm; (void)argc; (void)argv;
#ifdef _WIN32
    return lube->sized_int(K_I32, (int32_t)_getpid(), 0);
#else
    return lube->sized_int(K_I32, (int32_t)getpid(), 0);
#endif
}

FN(f_ppid) {
    (void)vm; (void)argc; (void)argv;
#ifdef _WIN32
    return lube->sized_int(K_I32, 0, 0);
#else
    return lube->sized_int(K_I32, (int32_t)getppid(), 0);
#endif
}

FN(f_uid) {
    (void)vm; (void)argc; (void)argv;
#ifdef _WIN32
    return lube->sized_int(K_U32, 0, 0);
#else
    return lube->sized_int(K_U32, 0, (uint32_t)getuid());
#endif
}

FN(f_gid) {
    (void)vm; (void)argc; (void)argv;
#ifdef _WIN32
    return lube->sized_int(K_U32, 0, 0);
#else
    return lube->sized_int(K_U32, 0, (uint32_t)getgid());
#endif
}

FN(f_platform) {
    (void)argc; (void)argv;
#if defined(_WIN32)
    const char *s = "windows";
#elif defined(__APPLE__)
    const char *s = "macos";
#elif defined(__linux__)
    const char *s = "linux";
#else
    const char *s = "unix";
#endif
    return lube->new_str(vm, s, strlen(s));
}

FN(f_arch) {
    (void)argc; (void)argv;
#if defined(__aarch64__) || defined(_M_ARM64)
    const char *s = "arm64";
#elif defined(__x86_64__) || defined(_M_X64)
    const char *s = "x86_64";
#elif defined(__i386__) || defined(_M_IX86)
    const char *s = "x86";
#elif defined(__arm__) || defined(_M_ARM)
    const char *s = "arm";
#elif defined(__riscv)
    const char *s = "riscv";
#else
    const char *s = "unknown";
#endif
    return lube->new_str(vm, s, strlen(s));
}

FN(f_hostname) {
    (void)argc; (void)argv;
    char buf[256];
#ifdef _WIN32
    DWORD sz = sizeof buf;
    if (!GetComputerNameA(buf, &sz)) return lube->new_str(vm, "localhost", 9);
#else
    if (gethostname(buf, sizeof buf) != 0) return sys_err(vm, "sys.hostname()", NULL);
    buf[sizeof buf - 1] = '\0';
#endif
    return lube->new_str(vm, buf, strlen(buf));
}

FN(f_clock_ns) {
    (void)vm; (void)argc; (void)argv;
    uint64_t ns = 0;
#if defined(_WIN32)
    LARGE_INTEGER freq, cnt;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&cnt);
    ns = (uint64_t)cnt.QuadPart * 1000000000ULL / (uint64_t)freq.QuadPart;
#elif defined(__APPLE__)
    static mach_timebase_info_data_t tb;
    if (tb.denom == 0) mach_timebase_info(&tb);
    uint64_t t = mach_absolute_time();
    ns = (t / tb.denom) * tb.numer + ((t % tb.denom) * tb.numer) / tb.denom;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    ns = (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
#endif
    return lube->sized_int(K_U64, 0, ns);
}

FN(f_wall_ns) {
    (void)vm; (void)argc; (void)argv;
    uint64_t ns = 0;
#ifdef _WIN32
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    uint64_t t = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    ns = (t - 116444736000000000ULL) * 100ULL;
#else
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ns = (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
#endif
    return lube->sized_int(K_U64, 0, ns);
}

FN(f_sleep_ns) {
    (void)argc;
    uint64_t ns = 0;
    if (!lube->uint64(argv[0], &ns)) return lube->error(vm, "sys.sleep_ns() expects a non-negative integer");
#ifdef _WIN32
    Sleep((DWORD)(ns / 1000000ULL));
#else
    struct timespec req, rem;
    req.tv_sec = (time_t)(ns / 1000000000ULL);
    req.tv_nsec = (long)(ns % 1000000000ULL);
    while (nanosleep(&req, &rem) == -1 && errno == EINTR) req = rem;
#endif
    return lube->nothing();
}

/* ======================================================================
 * Filesystem Metadata, Permissions & Symlinks
 * ==================================================================== */

static LubeValue stat_to_obj(LubeVM *vm, const struct stat *st) {
    LubeValue o = lube->new_object(vm);
    lube->object_set(vm, o, "size", lube->sized_int(K_I64, (int64_t)st->st_size, 0));
    lube->object_set(vm, o, "mode", lube->sized_int(K_U32, 0, (uint32_t)(st->st_mode & 07777)));
    lube->object_set(vm, o, "is_file", lube->boolean(S_ISREG(st->st_mode)));
    lube->object_set(vm, o, "is_dir", lube->boolean(S_ISDIR(st->st_mode)));
#ifdef S_ISLNK
    lube->object_set(vm, o, "is_link", lube->boolean(S_ISLNK(st->st_mode)));
#else
    lube->object_set(vm, o, "is_link", lube->boolean(0));
#endif
    lube->object_set(vm, o, "uid", lube->sized_int(K_U32, 0, (uint32_t)st->st_uid));
    lube->object_set(vm, o, "gid", lube->sized_int(K_U32, 0, (uint32_t)st->st_gid));
    lube->object_set(vm, o, "ino", lube->sized_int(K_U64, 0, (uint64_t)st->st_ino));
    lube->object_set(vm, o, "nlink", lube->sized_int(K_U64, 0, (uint64_t)st->st_nlink));
    lube->object_set(vm, o, "mtime", lube->number_value((double)st->st_mtime));
    lube->object_set(vm, o, "atime", lube->number_value((double)st->st_atime));
    lube->object_set(vm, o, "ctime", lube->number_value((double)st->st_ctime));
    return o;
}

FN(f_stat) {
    (void)argc;
    const char *p = lube->str(argv[0], NULL);
    if (!p) return lube->error(vm, "sys.stat() expects a path str");
    struct stat st;
    if (stat(p, &st) != 0) return sys_err(vm, "sys.stat()", p);
    return stat_to_obj(vm, &st);
}

FN(f_lstat) {
    (void)argc;
    const char *p = lube->str(argv[0], NULL);
    if (!p) return lube->error(vm, "sys.lstat() expects a path str");
    struct stat st;
#ifdef _WIN32
    if (stat(p, &st) != 0) return sys_err(vm, "sys.lstat()", p);
#else
    if (lstat(p, &st) != 0) return sys_err(vm, "sys.lstat()", p);
#endif
    return stat_to_obj(vm, &st);
}

FN(f_chmod) {
    (void)argc;
    const char *p = lube->str(argv[0], NULL);
    uint64_t mode = 0;
    if (!p || !lube->uint64(argv[1], &mode)) return lube->error(vm, "sys.chmod() expects (path: str, mode: int)");
#ifdef _WIN32
    if (_chmod(p, (int)mode) != 0) return sys_err(vm, "sys.chmod()", p);
#else
    if (chmod(p, (mode_t)mode) != 0) return sys_err(vm, "sys.chmod()", p);
#endif
    return lube->nothing();
}

FN(f_symlink) {
    (void)argc;
    const char *target = lube->str(argv[0], NULL);
    const char *linkp = lube->str(argv[1], NULL);
    if (!target || !linkp) return lube->error(vm, "sys.symlink() expects (target: str, linkpath: str)");
#ifdef _WIN32
    return lube->error(vm, "sys.symlink() is not supported on Windows");
#else
    if (symlink(target, linkp) != 0) return sys_err(vm, "sys.symlink()", linkp);
    return lube->nothing();
#endif
}

FN(f_readlink) {
    (void)argc;
    const char *p = lube->str(argv[0], NULL);
    if (!p) return lube->error(vm, "sys.readlink() expects a path str");
#ifdef _WIN32
    return lube->error(vm, "sys.readlink() is not supported on Windows");
#else
    char buf[4096];
    ssize_t n = readlink(p, buf, sizeof buf - 1);
    if (n < 0) return sys_err(vm, "sys.readlink()", p);
    buf[n] = '\0';
    return lube->new_str(vm, buf, (size_t)n);
#endif
}

FN(f_realpath) {
    (void)argc;
    const char *p = lube->str(argv[0], NULL);
    if (!p) return lube->error(vm, "sys.realpath() expects a path str");
#ifdef _WIN32
    char buf[4096];
    if (!_fullpath(buf, p, sizeof buf)) return sys_err(vm, "sys.realpath()", p);
    return lube->new_str(vm, buf, strlen(buf));
#else
    char *r = realpath(p, NULL);
    if (!r) return sys_err(vm, "sys.realpath()", p);
    LubeValue v = lube->new_str(vm, r, strlen(r));
    free(r);
    return v;
#endif
}

FN(f_umask) {
    (void)argc;
    uint64_t m = 0;
    if (!lube->uint64(argv[0], &m)) return lube->error(vm, "sys.umask() expects an integer mask");
#ifdef _WIN32
    return lube->sized_int(K_U32, 0, (uint32_t)_umask((int)m));
#else
    return lube->sized_int(K_U32, 0, (uint32_t)umask((mode_t)m));
#endif
}

/* ======================================================================
 * Low-level File Descriptors (Fd) & poll()
 * ==================================================================== */

typedef struct {
    int fd;
    int owned;
} FdObj;

static LubeValue make_fd(LubeVM *vm, int fd, int owned) {
    void *data = NULL;
    LubeValue v = lube->new_foreign(vm, FdType, &data);
    FdObj *f = (FdObj *)data;
    f->fd = fd;
    f->owned = owned;
    return v;
}

static void fd_release(void *data) {
    FdObj *f = (FdObj *)data;
    if (f->fd >= 0 && f->owned) {
#ifdef _WIN32
        _close(f->fd);
#else
        close(f->fd);
#endif
    }
    f->fd = -1;
}

static int fd_describe(const void *data, char *buf, size_t size) {
    const FdObj *f = (const FdObj *)data;
    if (f->fd < 0) return snprintf(buf, size, "Fd(closed)");
    return snprintf(buf, size, "Fd(%d)", f->fd);
}

FN(f_isatty) {
    (void)argc;
    int fd = -1;
    FdObj *fo = (FdObj *)lube->foreign(argv[0], FdType);
    if (fo) {
        fd = fo->fd;
    } else {
        int64_t n = 0;
        if (!lube->int64(argv[0], &n)) return lube->error(vm, "sys.isatty() expects an Fd or integer fd");
        fd = (int)n;
    }
    if (fd < 0) return lube->boolean(0);
#ifdef _WIN32
    return lube->boolean(_isatty(fd) != 0);
#else
    return lube->boolean(isatty(fd) != 0);
#endif
}

FN(f_open_fd) {
    const char *path = lube->str(argv[0], NULL);
    if (!path) return lube->error(vm, "sys.open_fd() expects a path str");
    int flags = 0;
    const char *fstr = lube->str(argv[1], NULL);
    if (fstr) {
        if (!strcmp(fstr, "r")) flags = O_RDONLY;
        else if (!strcmp(fstr, "w")) flags = O_WRONLY | O_CREAT | O_TRUNC;
        else if (!strcmp(fstr, "a")) flags = O_WRONLY | O_CREAT | O_APPEND;
        else if (!strcmp(fstr, "rw") || !strcmp(fstr, "r+")) flags = O_RDWR;
        else if (!strcmp(fstr, "w+")) flags = O_RDWR | O_CREAT | O_TRUNC;
        else if (!strcmp(fstr, "a+")) flags = O_RDWR | O_CREAT | O_APPEND;
        else return lube->error(vm, "sys.open_fd(): unknown flag mode '%s'", fstr);
    } else {
        int64_t fi = 0;
        if (!lube->int64(argv[1], &fi)) return lube->error(vm, "sys.open_fd() expects flags str or integer bitmask");
        flags = (int)fi;
    }
    int mode = 0666;
    if (argc >= 3) {
        uint64_t m = 0;
        if (!lube->uint64(argv[2], &m)) return lube->error(vm, "sys.open_fd() mode must be an integer");
        mode = (int)m;
    }
#ifdef _WIN32
    int fd = _open(path, flags | _O_BINARY, mode);
#else
    int fd = open(path, flags, (mode_t)mode);
#endif
    if (fd < 0) return sys_err(vm, "sys.open_fd()", path);
    return make_fd(vm, fd, 1);
}

FN(f_fd_from_raw) {
    NEED_UNSAFE("sys.fd_from_raw()");
    int64_t num = 0;
    if (!lube->int64(argv[0], &num) || num < 0) return lube->error(vm, "sys.fd_from_raw() expects a non-negative integer fd");
    int owned = argc >= 2 ? lube->truthy(argv[1]) : 0;
    return make_fd(vm, (int)num, owned);
}

FN(f_pipe) {
    (void)argc; (void)argv;
    int fds[2];
#ifdef _WIN32
    if (_pipe(fds, 4096, _O_BINARY) != 0) return sys_err(vm, "sys.pipe()", NULL);
#else
    if (pipe(fds) != 0) return sys_err(vm, "sys.pipe()", NULL);
#endif
    LubeValue list = lube->new_list(vm);
    lube->list_push(list, make_fd(vm, fds[0], 1));
    lube->list_push(list, make_fd(vm, fds[1], 1));
    return list;
}

FN(p_fd_num) { (void)vm; (void)argc; return lube->number_value((double)((FdObj *)lube->foreign(argv[0], FdType))->fd); }
FN(p_fd_open) { (void)vm; (void)argc; return lube->boolean(((FdObj *)lube->foreign(argv[0], FdType))->fd >= 0); }

FN(m_fd_read) {
    (void)argc;
    FdObj *f = (FdObj *)lube->foreign(argv[0], FdType);
    if (f->fd < 0) return lube->error(vm, "Fd.read(): descriptor is closed");
    size_t n = 0; LubeValue err;
    if (!get_size(vm, argv[1], "Fd.read()", &n, &err)) return err;
    if (n == 0) return lube->new_bytes(vm, NULL, 0);
    LubeValue out = lube->new_bytes(vm, NULL, n);
    unsigned char *buf = lube->bytes_buffer(out);
#ifdef _WIN32
    int got = _read(f->fd, buf, (unsigned)n);
#else
    ssize_t got;
    do { got = read(f->fd, buf, n); } while (got < 0 && errno == EINTR);
#endif
    if (got < 0) {
        lube->release(out);
        return sys_err(vm, "Fd.read()", NULL);
    }
    lube->bytes_resize(out, (size_t)got);
    return out;
}

FN(m_fd_write) {
    (void)argc;
    FdObj *f = (FdObj *)lube->foreign(argv[0], FdType);
    if (f->fd < 0) return lube->error(vm, "Fd.write(): descriptor is closed");
    size_t len = 0;
    const unsigned char *data = lube->bytes(argv[1], &len);
    if (!data) data = (const unsigned char *)lube->str(argv[1], &len);
    if (!data) {
        unsigned char *bd = NULL;
        if (mem_api && mem_api->get_buf(argv[1], &bd, &len)) data = bd;
    }
    if (!data) return lube->error(vm, "Fd.write() expects Bytes, str, Buffer or Slice");
    if (len == 0) return lube->number_value(0);
#ifdef _WIN32
    int w = _write(f->fd, data, (unsigned)len);
#else
    ssize_t w;
    do { w = write(f->fd, data, len); } while (w < 0 && errno == EINTR);
#endif
    if (w < 0) return sys_err(vm, "Fd.write()", NULL);
    return lube->number_value((double)w);
}

FN(m_fd_seek) {
    FdObj *f = (FdObj *)lube->foreign(argv[0], FdType);
    if (f->fd < 0) return lube->error(vm, "Fd.seek(): descriptor is closed");
    int64_t off = 0; LubeValue err;
    if (!get_i64(vm, argv[1], "Fd.seek()", &off, &err)) return err;
    int whence = SEEK_SET;
    if (argc >= 3) {
        const char *ws = lube->str(argv[2], NULL);
        if (ws) {
            if (!strcmp(ws, "start") || !strcmp(ws, "set")) whence = SEEK_SET;
            else if (!strcmp(ws, "cur") || !strcmp(ws, "current")) whence = SEEK_CUR;
            else if (!strcmp(ws, "end")) whence = SEEK_END;
            else return lube->error(vm, "Fd.seek(): unknown whence '%s'", ws);
        } else {
            int64_t wi = 0;
            if (!get_i64(vm, argv[2], "Fd.seek()", &wi, &err)) return err;
            whence = (int)wi;
        }
    }
#ifdef _WIN32
    __int64 pos = _lseeki64(f->fd, off, whence);
#else
    off_t pos = lseek(f->fd, (off_t)off, whence);
#endif
    if (pos < 0) return sys_err(vm, "Fd.seek()", NULL);
    return lube->sized_int(K_I64, (int64_t)pos, 0);
}

FN(m_fd_sync) {
    (void)argc;
    FdObj *f = (FdObj *)lube->foreign(argv[0], FdType);
    if (f->fd < 0) return lube->error(vm, "Fd.sync(): descriptor is closed");
#ifdef _WIN32
    if (_commit(f->fd) != 0) return sys_err(vm, "Fd.sync()", NULL);
#else
    if (fsync(f->fd) != 0) return sys_err(vm, "Fd.sync()", NULL);
#endif
    return lube->nothing();
}

FN(m_fd_truncate) {
    (void)argc;
    FdObj *f = (FdObj *)lube->foreign(argv[0], FdType);
    if (f->fd < 0) return lube->error(vm, "Fd.truncate(): descriptor is closed");
    size_t sz = 0; LubeValue err;
    if (!get_size(vm, argv[1], "Fd.truncate()", &sz, &err)) return err;
#ifdef _WIN32
    if (_chsize_s(f->fd, (__int64)sz) != 0) return sys_err(vm, "Fd.truncate()", NULL);
#else
    if (ftruncate(f->fd, (off_t)sz) != 0) return sys_err(vm, "Fd.truncate()", NULL);
#endif
    return lube->nothing();
}

FN(m_fd_dup) {
    (void)argc;
    FdObj *f = (FdObj *)lube->foreign(argv[0], FdType);
    if (f->fd < 0) return lube->error(vm, "Fd.dup(): descriptor is closed");
#ifdef _WIN32
    int nd = _dup(f->fd);
#else
    int nd = dup(f->fd);
#endif
    if (nd < 0) return sys_err(vm, "Fd.dup()", NULL);
    return make_fd(vm, nd, 1);
}

FN(m_fd_close) {
    (void)vm; (void)argc;
    FdObj *f = (FdObj *)lube->foreign(argv[0], FdType);
    if (f->fd >= 0) {
        if (f->owned) {
#ifdef _WIN32
            _close(f->fd);
#else
            close(f->fd);
#endif
        }
        f->fd = -1;
    }
    return lube->nothing();
}

FN(f_poll) {
#ifdef _WIN32
    (void)argc; (void)argv;
    return lube->error(vm, "sys.poll() is not supported on Windows");
#else
    if (lube->kind(argv[0]) != LUBE_LIST) return lube->error(vm, "sys.poll() expects a list of Fd objects");
    int timeout_ms = 0;
    if (argc >= 2) {
        int64_t t = 0; LubeValue err;
        if (!get_i64(vm, argv[1], "sys.poll()", &t, &err)) return err;
        timeout_ms = (int)t;
    }
    size_t n = lube->list_len(argv[0]);
    struct pollfd *pfds = n ? (struct pollfd *)calloc(n, sizeof(struct pollfd)) : NULL;
    for (size_t i = 0; i < n; i++) {
        LubeValue item = lube->list_get(argv[0], i);
        FdObj *fo = (FdObj *)lube->foreign(item, FdType);
        if (!fo || fo->fd < 0) {
            free(pfds);
            return lube->error(vm, "sys.poll(): item %zu is not an open Fd", i);
        }
        pfds[i].fd = fo->fd;
        pfds[i].events = POLLIN | POLLOUT;
    }
    int r;
    do { r = poll(pfds, (nfds_t)n, timeout_ms); } while (r < 0 && errno == EINTR);
    if (r < 0) {  /* LCOV_EXCL_START: OS poll failure */
        free(pfds);
        return sys_err(vm, "sys.poll()", NULL);
    }  /* LCOV_EXCL_STOP */
    LubeValue out = lube->new_list(vm);
    for (size_t i = 0; i < n; i++) {
        if (pfds[i].revents == 0) continue;
        LubeValue ev = lube->new_object(vm);
        lube->object_set(vm, ev, "index", lube->number_value((double)i));
        lube->object_set(vm, ev, "fd", lube->number_value((double)pfds[i].fd));
        lube->object_set(vm, ev, "readable", lube->boolean((pfds[i].revents & POLLIN) != 0));
        lube->object_set(vm, ev, "writable", lube->boolean((pfds[i].revents & POLLOUT) != 0));
        lube->object_set(vm, ev, "error", lube->boolean((pfds[i].revents & (POLLERR | POLLNVAL)) != 0));
        lube->object_set(vm, ev, "hup", lube->boolean((pfds[i].revents & POLLHUP) != 0));
        lube->list_push(out, ev);
    }
    free(pfds);
    return out;
#endif
}

/* ======================================================================
 * Subprocesses: sys.run() and sys.spawn() -> Process
 * ==================================================================== */

#ifndef _WIN32
typedef struct {
    pid_t pid;
    int stdin_fd;
    int stdout_fd;
    int stderr_fd;
    int exited;
    int exit_code;
} ProcObj;

static void proc_close_fds(ProcObj *p) {
    if (p->stdin_fd >= 0) { close(p->stdin_fd); p->stdin_fd = -1; }
    if (p->stdout_fd >= 0) { close(p->stdout_fd); p->stdout_fd = -1; }
    if (p->stderr_fd >= 0) { close(p->stderr_fd); p->stderr_fd = -1; }
}

static void proc_release(void *data) {
    ProcObj *p = (ProcObj *)data;
    proc_close_fds(p);
    if (p->pid > 0 && !p->exited) {
        int st = 0;
        waitpid(p->pid, &st, WNOHANG);
    }
}

static int proc_describe(const void *data, char *buf, size_t size) {
    const ProcObj *p = (const ProcObj *)data;
    return snprintf(buf, size, "Process(pid=%d%s)", (int)p->pid, p->exited ? ", exited" : "");
}

static int decode_status(int st) {
    if (WIFEXITED(st)) return WEXITSTATUS(st);
    if (WIFSIGNALED(st)) return 128 + WTERMSIG(st);
    return -1;  /* LCOV_EXCL_LINE: blocking waitpid without WUNTRACED */
}

static int spawn_child(LubeVM *vm, LubeValue cmd_list, int has_opts, LubeValue opts,
                       pid_t *pid_out, int *in_fd, int *out_fd, int *err_fd, LubeValue *err_out) {
    if (lube->kind(cmd_list) != LUBE_LIST || lube->list_len(cmd_list) == 0) {
        *err_out = lube->error(vm, "command must be a non-empty list of strings");
        return 0;
    }
    size_t n = lube->list_len(cmd_list);
    char **cargv = (char **)calloc(n + 1, sizeof(char *));
    for (size_t i = 0; i < n; i++) {
        const char *s = lube->str(lube->list_get(cmd_list, i), NULL);
        if (!s) {
            for (size_t j = 0; j < i; j++) free(cargv[j]);
            free(cargv);
            *err_out = lube->error(vm, "command argument %zu must be a str", i);
            return 0;
        }
        size_t sl = strlen(s);
        cargv[i] = (char *)malloc(sl + 1);
        memcpy(cargv[i], s, sl + 1);
    }
    const char *cwd = NULL;
    char **env_pairs = NULL;
    size_t nenv = 0;
    if (has_opts && lube->kind(opts) == LUBE_OBJECT) {
        LubeValue v;
        if (lube->object_get(vm, opts, "cwd", &v)) cwd = lube->str(v, NULL);
        if (lube->object_get(vm, opts, "env", &v) && lube->kind(v) == LUBE_OBJECT) {
            LubeValue keys = lube->object_keys(vm, v);
            size_t nk = lube->list_len(keys);
            env_pairs = (char **)calloc(nk, sizeof(char *));
            for (size_t i = 0; i < nk; i++) {
                const char *ks = lube->str(lube->list_get(keys, i), NULL);
                LubeValue ev;
                if (ks && lube->object_get(vm, v, ks, &ev)) {
                    const char *vs = lube->str(ev, NULL);
                    if (vs) {
                        size_t kl = strlen(ks), vl = strlen(vs);
                        char *pair = (char *)malloc(kl + vl + 2);
                        memcpy(pair, ks, kl);
                        pair[kl] = '=';
                        memcpy(pair + kl + 1, vs, vl + 1);
                        env_pairs[nenv++] = pair;
                    }
                }
            }
            lube->release(keys);
        }
    }

    int pin[2] = {-1, -1}, pout[2] = {-1, -1}, perr[2] = {-1, -1};
    if (pipe(pin) != 0 || pipe(pout) != 0 || pipe(perr) != 0) {  /* LCOV_EXCL_START: OS pipe exhaustion */
        if (pin[0] >= 0) { close(pin[0]); close(pin[1]); }
        if (pout[0] >= 0) { close(pout[0]); close(pout[1]); }
        if (perr[0] >= 0) { close(perr[0]); close(perr[1]); }
        for (size_t i = 0; i < n; i++) free(cargv[i]);
        free(cargv);
        for (size_t i = 0; i < nenv; i++) free(env_pairs[i]);
        free(env_pairs);
        *err_out = sys_err(vm, "pipe()", NULL);
        return 0;
    }  /* LCOV_EXCL_STOP */

    pid_t pid = fork();
    if (pid < 0) {  /* LCOV_EXCL_START: OS fork failure */
        close(pin[0]); close(pin[1]); close(pout[0]); close(pout[1]); close(perr[0]); close(perr[1]);
        for (size_t i = 0; i < n; i++) free(cargv[i]);
        free(cargv);
        for (size_t i = 0; i < nenv; i++) free(env_pairs[i]);
        free(env_pairs);
        *err_out = sys_err(vm, "fork()", NULL);
        return 0;
    }  /* LCOV_EXCL_STOP */
    if (pid == 0) {  /* LCOV_EXCL_START: child process runs after fork() and execvp()s */
        dup2(pin[0], STDIN_FILENO);
        dup2(pout[1], STDOUT_FILENO);
        dup2(perr[1], STDERR_FILENO);
        close(pin[0]); close(pin[1]);
        close(pout[0]); close(pout[1]);
        close(perr[0]); close(perr[1]);
        if (cwd && chdir(cwd) != 0) _exit(126);
        for (size_t i = 0; i < nenv; i++) putenv(env_pairs[i]);
        execvp(cargv[0], cargv);
        _exit(127);
    }  /* LCOV_EXCL_STOP */
    close(pin[0]);
    close(pout[1]);
    close(perr[1]);
    for (size_t i = 0; i < n; i++) free(cargv[i]);
    free(cargv);
    for (size_t i = 0; i < nenv; i++) free(env_pairs[i]);
    free(env_pairs);
    *pid_out = pid;
    *in_fd = pin[1];
    *out_fd = pout[0];
    *err_fd = perr[0];
    return 1;
}

FN(f_run) {
    pid_t pid = 0;
    int infd = -1, outfd = -1, errfd = -1;
    LubeValue err;
    if (!spawn_child(vm, argv[0], argc >= 2, argc >= 2 ? argv[1] : lube->nothing(),
                     &pid, &infd, &outfd, &errfd, &err))
        return err;

    /* Optional stdin payload */
    const unsigned char *indata = NULL;
    size_t inlen = 0, inpos = 0;
    if (argc >= 2 && lube->kind(argv[1]) == LUBE_OBJECT) {
        LubeValue iv;
        if (lube->object_get(vm, argv[1], "stdin", &iv)) {
            indata = lube->bytes(iv, &inlen);
            if (!indata) indata = (const unsigned char *)lube->str(iv, &inlen);
        }
    }
    if (!indata || inlen == 0) {
        close(infd);
        infd = -1;
    } else {
        fcntl(infd, F_SETFL, fcntl(infd, F_GETFL, 0) | O_NONBLOCK);
    }
    fcntl(outfd, F_SETFL, fcntl(outfd, F_GETFL, 0) | O_NONBLOCK);
    fcntl(errfd, F_SETFL, fcntl(errfd, F_GETFL, 0) | O_NONBLOCK);

    ByteBuf ob = {0}, eb = {0};
    unsigned char tmp[4096];
    while (infd >= 0 || outfd >= 0 || errfd >= 0) {
        struct pollfd pfds[3];
        int map[3], cnt = 0;
        if (infd >= 0) { pfds[cnt].fd = infd; pfds[cnt].events = POLLOUT; map[cnt++] = 0; }
        if (outfd >= 0) { pfds[cnt].fd = outfd; pfds[cnt].events = POLLIN; map[cnt++] = 1; }
        if (errfd >= 0) { pfds[cnt].fd = errfd; pfds[cnt].events = POLLIN; map[cnt++] = 2; }
        int pr = poll(pfds, (nfds_t)cnt, -1);
        if (pr < 0) {  /* LCOV_EXCL_START: OS poll failure / signal race */
            if (errno == EINTR) continue;
            break;
        }  /* LCOV_EXCL_STOP */
        for (int i = 0; i < cnt; i++) {
            if (pfds[i].revents == 0) continue;
            if (map[i] == 0) {
                ssize_t w = write(infd, indata + inpos, inlen - inpos);
                if (w > 0) {
                    inpos += (size_t)w;
                    if (inpos >= inlen) { close(infd); infd = -1; }
                } else if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                    close(infd); infd = -1;
                }
            } else {
                int fd = map[i] == 1 ? outfd : errfd;
                ByteBuf *dst = map[i] == 1 ? &ob : &eb;
                ssize_t r = read(fd, tmp, sizeof tmp);
                if (r > 0) {
                    bb_add(dst, tmp, (size_t)r);
                } else if (r == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                    close(fd);
                    if (map[i] == 1) outfd = -1; else errfd = -1;
                }
            }
        }
    }
    if (infd >= 0) close(infd);
    if (outfd >= 0) close(outfd);
    if (errfd >= 0) close(errfd);
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    LubeValue res = lube->new_object(vm);
    lube->object_set(vm, res, "code", lube->number_value((double)decode_status(st)));
    lube->object_set(vm, res, "stdout", lube->new_str(vm, ob.data ? (const char *)ob.data : "", ob.len));
    lube->object_set(vm, res, "stderr", lube->new_str(vm, eb.data ? (const char *)eb.data : "", eb.len));
    lube->object_set(vm, res, "stdout_bytes", lube->new_bytes(vm, ob.data, ob.len));
    lube->object_set(vm, res, "stderr_bytes", lube->new_bytes(vm, eb.data, eb.len));
    free(ob.data);
    free(eb.data);
    return res;
}

FN(f_spawn) {
    pid_t pid = 0;
    int infd = -1, outfd = -1, errfd = -1;
    LubeValue err;
    if (!spawn_child(vm, argv[0], argc >= 2, argc >= 2 ? argv[1] : lube->nothing(),
                     &pid, &infd, &outfd, &errfd, &err))
        return err;
    void *data = NULL;
    LubeValue v = lube->new_foreign(vm, ProcType, &data);
    ProcObj *p = (ProcObj *)data;
    p->pid = pid;
    p->stdin_fd = infd;
    p->stdout_fd = outfd;
    p->stderr_fd = errfd;
    return v;
}

FN(p_proc_pid) { (void)vm; (void)argc; return lube->sized_int(K_I32, (int32_t)((ProcObj *)lube->foreign(argv[0], ProcType))->pid, 0); }

FN(m_proc_write) {
    (void)argc;
    ProcObj *p = (ProcObj *)lube->foreign(argv[0], ProcType);
    if (p->stdin_fd < 0) return lube->error(vm, "Process.write(): stdin is closed");
    size_t len = 0;
    const unsigned char *d = lube->bytes(argv[1], &len);
    if (!d) d = (const unsigned char *)lube->str(argv[1], &len);
    if (!d) return lube->error(vm, "Process.write() expects str or Bytes");
    size_t pos = 0;
    while (pos < len) {
        ssize_t w = write(p->stdin_fd, d + pos, len - pos);
        if (w < 0) {
            if (errno == EINTR) continue;  /* LCOV_EXCL_LINE: signal race */
            return sys_err(vm, "Process.write()", NULL);
        }
        pos += (size_t)w;
    }
    return lube->number_value((double)pos);
}

FN(m_proc_close_stdin) {
    (void)vm; (void)argc;
    ProcObj *p = (ProcObj *)lube->foreign(argv[0], ProcType);
    if (p->stdin_fd >= 0) { close(p->stdin_fd); p->stdin_fd = -1; }
    return lube->nothing();
}

static LubeValue proc_read_fd(LubeVM *vm, int *fdp, int argc, const LubeValue *argv, const char *what) {
    if (*fdp < 0) return lube->new_str(vm, "", 0);
    if (argc >= 2) {
        size_t n = 0; LubeValue err;
        if (!get_size(vm, argv[1], what, &n, &err)) return err;
        LubeValue out = lube->new_bytes(vm, NULL, n);
        unsigned char *b = lube->bytes_buffer(out);
        ssize_t r;
        do { r = read(*fdp, b, n); } while (r < 0 && errno == EINTR);
        if (r < 0) { lube->release(out); return sys_err(vm, what, NULL); }
        lube->bytes_resize(out, (size_t)r);
        return out;
    }
    ByteBuf bb = {0};
    unsigned char tmp[4096];
    for (;;) {
        ssize_t r = read(*fdp, tmp, sizeof tmp);
        if (r > 0) bb_add(&bb, tmp, (size_t)r);
        else if (r == 0) break;
        else if (errno != EINTR) { free(bb.data); return sys_err(vm, what, NULL); }  /* LCOV_EXCL_LINE: OS pipe read error */
    }
    LubeValue s = lube->new_str(vm, bb.data ? (const char *)bb.data : "", bb.len);
    free(bb.data);
    return s;
}

FN(m_proc_read) {
    ProcObj *p = (ProcObj *)lube->foreign(argv[0], ProcType);
    return proc_read_fd(vm, &p->stdout_fd, argc, argv, "Process.read()");
}

FN(m_proc_read_err) {
    ProcObj *p = (ProcObj *)lube->foreign(argv[0], ProcType);
    return proc_read_fd(vm, &p->stderr_fd, argc, argv, "Process.read_err()");
}

FN(m_proc_wait) {
    (void)argc;
    ProcObj *p = (ProcObj *)lube->foreign(argv[0], ProcType);
    if (!p->exited) {
        int st = 0;
        while (waitpid(p->pid, &st, 0) < 0 && errno == EINTR) {}
        p->exited = 1;
        p->exit_code = decode_status(st);
    }
    proc_close_fds(p);
    return lube->number_value((double)p->exit_code);
}

FN(m_proc_poll) {
    (void)vm; (void)argc;
    ProcObj *p = (ProcObj *)lube->foreign(argv[0], ProcType);
    if (p->exited) return lube->number_value((double)p->exit_code);
    int st = 0;
    pid_t r = waitpid(p->pid, &st, WNOHANG);
    if (r == p->pid) {
        p->exited = 1;
        p->exit_code = decode_status(st);
        return lube->number_value((double)p->exit_code);
    }
    return lube->number_value(-1);
}

FN(m_proc_kill) {
    ProcObj *p = (ProcObj *)lube->foreign(argv[0], ProcType);
    int sig = SIGTERM;
    if (argc >= 2) {
        int64_t s = 0; LubeValue err;
        if (!get_i64(vm, argv[1], "Process.kill()", &s, &err)) return err;
        sig = (int)s;
    }
    if (!p->exited && kill(p->pid, sig) != 0 && errno != ESRCH)
        return sys_err(vm, "Process.kill()", NULL);
    return lube->nothing();
}
#else
typedef struct { int unused; } ProcObj;
static void proc_release(void *d) { (void)d; }
static int proc_describe(const void *d, char *b, size_t s) { (void)d; return snprintf(b, s, "Process()"); }
FN(f_run) { (void)argc; (void)argv; return lube->error(vm, "sys.run() is not supported on Windows"); }
FN(f_spawn) { (void)argc; (void)argv; return lube->error(vm, "sys.spawn() is not supported on Windows"); }
#endif

/* ======================================================================
 * Memory-Mapped Memory (Mmap — shareable across isolates!)
 * ==================================================================== */

typedef struct {
    unsigned char *addr;
    size_t len;
    int writable;
    int closed;
#ifdef _WIN32
    int is_view;
#endif
    size_t refs;
} MmapShared;

typedef struct {
    MmapShared *m;
} MmapObj;

static void mmap_unmap_raw(MmapShared *m) {
    if (m->addr && !m->closed) {
#ifndef _WIN32
        munmap(m->addr, m->len);
#else
        if (m->is_view) UnmapViewOfFile(m->addr);
        else free(m->addr);
#endif
        m->addr = NULL;
        m->closed = 1;
    }
}

static void mmap_shared_release(void *handle) {
    MmapShared *m = (MmapShared *)handle;
    if (m && atomic_dec(&m->refs) == 0) {
        mmap_unmap_raw(m);
        free(m);
    }
}

static void *mmap_share(const void *data) {
    MmapShared *m = ((const MmapObj *)data)->m;
    atomic_inc(&m->refs);
    return m;
}
static void *mmap_retain_h(void *handle) {
    atomic_inc(&((MmapShared *)handle)->refs);
    return handle;
}
static void mmap_attach(void *data, void *handle) { ((MmapObj *)data)->m = (MmapShared *)handle; }
static void mmap_release(void *data) { mmap_shared_release(((MmapObj *)data)->m); }

static int mmap_describe(const void *data, char *buf, size_t size) {
    const MmapShared *m = ((const MmapObj *)data)->m;
    if (!m || m->closed) return snprintf(buf, size, "Mmap(closed)");
    return snprintf(buf, size, "Mmap(%zu bytes%s)", m->len, m->writable ? ", rw" : ", ro");
}

static LubeValue wrap_mmap(LubeVM *vm, void *addr, size_t len, int writable) {
    MmapShared *m = (MmapShared *)calloc(1, sizeof(MmapShared));
    m->addr = (unsigned char *)addr;
    m->len = len;
    m->writable = writable;
    m->refs = 1;
    void *data = NULL;
    LubeValue v = lube->new_foreign(vm, MmapType, &data);
    ((MmapObj *)data)->m = m;
    return v;
}

FN(f_mmap) {
    (void)argc;
    size_t len = 0; LubeValue err;
    if (!get_size(vm, argv[0], "sys.mmap()", &len, &err)) return err;
    if (len == 0) return lube->error(vm, "sys.mmap(): size must be > 0");
#ifdef _WIN32
    void *p = calloc(1, len);
    if (!p) return lube->error(vm, "sys.mmap(): out of memory");
    return wrap_mmap(vm, p, len, 1);
#else
    int flags = MAP_PRIVATE | MAP_ANON;
    void *p = mmap(NULL, len, PROT_READ | PROT_WRITE, flags, -1, 0);
    if (p == MAP_FAILED) return sys_err(vm, "sys.mmap()", NULL);  /* LCOV_EXCL_LINE: OS mmap failure */
    return wrap_mmap(vm, p, len, 1);
#endif
}

FN(f_mmap_file) {
    const char *path = lube->str(argv[0], NULL);
    if (!path) return lube->error(vm, "sys.mmap_file() expects a path str");
    int writable = 0, shared = 0;
    size_t offset = 0, length = 0;
    int has_len = 0;
    if (argc >= 2 && lube->kind(argv[1]) == LUBE_OBJECT) {
        LubeValue v; LubeValue err;
        if (lube->object_get(vm, argv[1], "writable", &v)) writable = lube->truthy(v);
        if (lube->object_get(vm, argv[1], "shared", &v)) shared = lube->truthy(v);
        if (lube->object_get(vm, argv[1], "offset", &v) && !get_size(vm, v, "sys.mmap_file(offset)", &offset, &err)) return err;
        if (lube->object_get(vm, argv[1], "length", &v)) {
            if (!get_size(vm, v, "sys.mmap_file(length)", &length, &err)) return err;
            has_len = 1;
        }
    }
#ifdef _WIN32
    DWORD access = writable ? (GENERIC_READ | GENERIC_WRITE) : GENERIC_READ;
    HANDLE fh = CreateFileA(path, access, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (fh == INVALID_HANDLE_VALUE) return lube->error(vm, "sys.mmap_file(%s): cannot open file", path);
    LARGE_INTEGER li;
    if (!GetFileSizeEx(fh, &li)) { CloseHandle(fh); return lube->error(vm, "sys.mmap_file(%s): cannot stat file", path); }
    size_t fsize = (size_t)li.QuadPart;
    if (!has_len) {
        if (offset >= fsize) { CloseHandle(fh); return lube->error(vm, "sys.mmap_file(): file is empty or offset past end"); }
        length = fsize - offset;
    }
    if (length == 0) { CloseHandle(fh); return lube->error(vm, "sys.mmap_file(): cannot map 0 bytes"); }
    DWORD flprot = writable ? (shared ? PAGE_READWRITE : PAGE_WRITECOPY) : PAGE_READONLY;
    DWORD view_acc = writable ? (shared ? FILE_MAP_WRITE : FILE_MAP_COPY) : FILE_MAP_READ;
    HANDLE mh = CreateFileMappingA(fh, NULL, flprot, 0, 0, NULL);
    CloseHandle(fh);
    if (!mh) return lube->error(vm, "sys.mmap_file(%s): CreateFileMapping failed", path);
    void *p = MapViewOfFile(mh, view_acc, (DWORD)((uint64_t)offset >> 32), (DWORD)(offset & 0xffffffffULL), length);
    CloseHandle(mh);
    if (!p) return lube->error(vm, "sys.mmap_file(%s): MapViewOfFile failed", path);
    LubeValue mv = wrap_mmap(vm, p, length, writable);
    ((MmapObj *)lube->foreign(mv, MmapType))->m->is_view = 1;
    return mv;
#else
    int fd = open(path, writable ? O_RDWR : O_RDONLY);
    if (fd < 0) return sys_err(vm, "sys.mmap_file()", path);
    struct stat st;
    if (fstat(fd, &st) != 0) { close(fd); return sys_err(vm, "sys.mmap_file()", path); }  /* LCOV_EXCL_LINE: OS fstat failure */
    size_t fsize = (size_t)st.st_size;
    if (!has_len) {
        if (offset >= fsize) { close(fd); return lube->error(vm, "sys.mmap_file(): file is empty or offset past end"); }
        length = fsize - offset;
    }
    if (length == 0) { close(fd); return lube->error(vm, "sys.mmap_file(): cannot map 0 bytes"); }
    int prot = PROT_READ | (writable ? PROT_WRITE : 0);
    int flags = shared ? MAP_SHARED : MAP_PRIVATE;
    void *p = mmap(NULL, length, prot, flags, fd, (off_t)offset);
    close(fd);
    if (p == MAP_FAILED) return sys_err(vm, "sys.mmap_file()", path);  /* LCOV_EXCL_LINE: OS mmap failure */
    return wrap_mmap(vm, p, length, writable);
#endif
}

static MmapShared *mmap_live(LubeVM *vm, LubeValue v, int need_write, LubeValue *err) {
    MmapObj *o = (MmapObj *)lube->foreign(v, MmapType);
    if (!o || !o->m || o->m->closed || !o->m->addr) {
        *err = lube->error(vm, "Mmap is closed");
        return NULL;
    }
    if (need_write && !o->m->writable) {
        *err = lube->error(vm, "Mmap is read-only");
        return NULL;
    }
    return o->m;
}

FN(op_mmap_len) {
    (void)argc;
    MmapShared *m = ((MmapObj *)lube->foreign(argv[0], MmapType))->m;
    return lube->number_value((double)(m && !m->closed ? m->len : 0));
}

FN(op_mmap_get) {
    (void)argc; LubeValue err;
    MmapShared *m = mmap_live(vm, argv[0], 0, &err);
    if (!m) return err;
    int64_t i = 0;
    if (!get_i64(vm, argv[1], "Mmap[]", &i, &err)) return err;
    if (i < 0) i += (int64_t)m->len;
    if (i < 0 || (uint64_t)i >= (uint64_t)m->len) return lube->error(vm, "Mmap index %lld out of bounds (%zu)", (long long)i, m->len);
    return lube->number_value((double)m->addr[i]);
}

FN(op_mmap_set) {
    (void)argc; LubeValue err;
    MmapShared *m = mmap_live(vm, argv[0], 1, &err);
    if (!m) return err;
    int64_t i = 0; uint64_t b = 0;
    if (!get_i64(vm, argv[1], "Mmap[]=", &i, &err)) return err;
    if (i < 0) i += (int64_t)m->len;
    if (i < 0 || (uint64_t)i >= (uint64_t)m->len) return lube->error(vm, "Mmap index %lld out of bounds (%zu)", (long long)i, m->len);
    if (!lube->uint64(argv[2], &b) || b > 255) return lube->error(vm, "Mmap byte must be 0..255");
    m->addr[i] = (unsigned char)b;
    return lube->nothing();
}

FN(m_mmap_read_bytes) {
    (void)argc; LubeValue err;
    MmapShared *m = mmap_live(vm, argv[0], 0, &err);
    if (!m) return err;
    size_t off = 0, n = 0;
    if (!get_size(vm, argv[1], "Mmap.read_bytes()", &off, &err) || !get_size(vm, argv[2], "Mmap.read_bytes()", &n, &err))
        return err;
    if (off > m->len || n > m->len - off) return lube->error(vm, "Mmap.read_bytes() out of bounds");
    return lube->new_bytes(vm, m->addr + off, n);
}

FN(m_mmap_write_bytes) {
    (void)argc; LubeValue err;
    MmapShared *m = mmap_live(vm, argv[0], 1, &err);
    if (!m) return err;
    size_t off = 0, slen = 0;
    if (!get_size(vm, argv[1], "Mmap.write_bytes()", &off, &err)) return err;
    const unsigned char *src = lube->bytes(argv[2], &slen);
    if (!src) src = (const unsigned char *)lube->str(argv[2], &slen);
    if (!src) return lube->error(vm, "Mmap.write_bytes() expects Bytes or str");
    if (off > m->len || slen > m->len - off) return lube->error(vm, "Mmap.write_bytes() out of bounds");
    if (slen) memcpy(m->addr + off, src, slen);
    return lube->nothing();
}

FN(m_mmap_get_u32) {
    (void)argc; LubeValue err;
    MmapShared *m = mmap_live(vm, argv[0], 0, &err);
    if (!m) return err;
    size_t off = 0;
    if (!get_size(vm, argv[1], "Mmap.get_u32()", &off, &err)) return err;
    if (off > m->len || 4 > m->len - off) return lube->error(vm, "Mmap.get_u32() out of bounds");
    uint32_t v; memcpy(&v, m->addr + off, 4);
    return lube->sized_int(K_U32, 0, v);
}

FN(m_mmap_set_u32) {
    (void)argc; LubeValue err;
    MmapShared *m = mmap_live(vm, argv[0], 1, &err);
    if (!m) return err;
    size_t off = 0; uint64_t u = 0;
    if (!get_size(vm, argv[1], "Mmap.set_u32()", &off, &err)) return err;
    if (off > m->len || 4 > m->len - off) return lube->error(vm, "Mmap.set_u32() out of bounds");
    if (!lube->uint64(argv[2], &u) || u > UINT32_MAX) return lube->error(vm, "Mmap.set_u32(): value out of uint32 range");
    uint32_t v = (uint32_t)u; memcpy(m->addr + off, &v, 4);
    return lube->nothing();
}

FN(m_mmap_get_i64) {
    (void)argc; LubeValue err;
    MmapShared *m = mmap_live(vm, argv[0], 0, &err);
    if (!m) return err;
    size_t off = 0;
    if (!get_size(vm, argv[1], "Mmap.get_i64()", &off, &err)) return err;
    if (off > m->len || 8 > m->len - off) return lube->error(vm, "Mmap.get_i64() out of bounds");
    int64_t v; memcpy(&v, m->addr + off, 8);
    return lube->sized_int(K_I64, v, 0);
}

FN(m_mmap_set_i64) {
    (void)argc; LubeValue err;
    MmapShared *m = mmap_live(vm, argv[0], 1, &err);
    if (!m) return err;
    size_t off = 0; int64_t v = 0;
    if (!get_size(vm, argv[1], "Mmap.set_i64()", &off, &err) || !get_i64(vm, argv[2], "Mmap.set_i64()", &v, &err))
        return err;
    if (off > m->len || 8 > m->len - off) return lube->error(vm, "Mmap.set_i64() out of bounds");
    memcpy(m->addr + off, &v, 8);
    return lube->nothing();
}

FN(m_mmap_sync) {
    (void)argc; LubeValue err;
    MmapShared *m = mmap_live(vm, argv[0], 0, &err);
    if (!m) return err;
#ifdef _WIN32
    if (m->is_view && !FlushViewOfFile(m->addr, m->len)) return lube->error(vm, "Mmap.sync(): FlushViewOfFile failed");
#else
    if (msync(m->addr, m->len, MS_SYNC) != 0) return sys_err(vm, "Mmap.sync()", NULL);  /* LCOV_EXCL_LINE: OS msync failure */
#endif
    return lube->nothing();
}

FN(m_mmap_close) {
    (void)vm; (void)argc;
    MmapShared *m = ((MmapObj *)lube->foreign(argv[0], MmapType))->m;
    if (m) mmap_unmap_raw(m);
    return lube->nothing();
}

FN(m_mmap_ptr) {
    (void)argc;
    NEED_UNSAFE("Mmap.ptr()");
    LubeValue err;
    MmapShared *m = mmap_live(vm, argv[0], 0, &err);
    if (!m) return err;
    return mem_api->make_ptr(vm, m->addr, m->len, 0);
}

/* ======================================================================
 * Signals (async-signal-safe trap counter table)
 * ==================================================================== */

#define MAX_SIG 64
static volatile sig_atomic_t sig_counts[MAX_SIG];

static void sig_trap_handler(int sig) {
    if (sig > 0 && sig < MAX_SIG) sig_counts[sig]++;
}

FN(f_kill) {
#ifdef _WIN32
    (void)argc; (void)argv;
    return lube->error(vm, "sys.kill() is not supported on Windows");
#else
    int64_t pid = 0, sig = SIGTERM; LubeValue err;
    if (!get_i64(vm, argv[0], "sys.kill()", &pid, &err)) return err;
    if (argc >= 2 && !get_i64(vm, argv[1], "sys.kill()", &sig, &err)) return err;
    if (kill((pid_t)pid, (int)sig) != 0) return sys_err(vm, "sys.kill()", NULL);
    return lube->nothing();
#endif
}

FN(f_signal_trap) {
    (void)argc;
    int64_t sig = 0; LubeValue err;
    if (!get_i64(vm, argv[0], "sys.signal_trap()", &sig, &err)) return err;
    if (sig <= 0 || sig >= MAX_SIG) return lube->error(vm, "sys.signal_trap(): invalid signal %lld", (long long)sig);
    sig_counts[sig] = 0;
#ifdef _WIN32
    if (signal((int)sig, sig_trap_handler) == SIG_ERR) return sys_err(vm, "sys.signal_trap()", NULL);
#else
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = sig_trap_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    if (sigaction((int)sig, &sa, NULL) != 0) return sys_err(vm, "sys.signal_trap()", NULL);
#endif
    return lube->nothing();
}

FN(f_signal_poll) {
    (void)argc;
    int64_t sig = 0; LubeValue err;
    if (!get_i64(vm, argv[0], "sys.signal_poll()", &sig, &err)) return err;
    if (sig <= 0 || sig >= MAX_SIG) return lube->error(vm, "sys.signal_poll(): invalid signal %lld", (long long)sig);
    sig_atomic_t c = sig_counts[sig];
    sig_counts[sig] = 0;
    return lube->number_value((double)c);
}

/* ======================================================================
 * Plugin registration
 * ==================================================================== */

LUBE_PLUGIN(sys) {
    lube = api;
    mem_api = (const LubeMemAPI *)api->require(plugin, "mem");
    if (!mem_api) return -1;

    FdType = api->type(plugin, "Fd", sizeof(FdObj), fd_release, fd_describe);
    ProcType = api->type(plugin, "Process", sizeof(ProcObj), proc_release, proc_describe);
    MmapType = api->type(plugin, "Mmap", sizeof(MmapObj), mmap_release, mmap_describe);
    api->shareable(MmapType, mmap_share, mmap_retain_h, mmap_shared_release, mmap_attach);

    /* Fd */
    api->property(FdType, "num", p_fd_num);
    api->property(FdType, "is_open", p_fd_open);
    api->method(FdType, "read", m_fd_read, 2, 2);
    api->method(FdType, "write", m_fd_write, 2, 2);
    api->method(FdType, "seek", m_fd_seek, 2, 3);
    api->method(FdType, "sync", m_fd_sync, 1, 1);
    api->method(FdType, "truncate", m_fd_truncate, 2, 2);
    api->method(FdType, "dup", m_fd_dup, 1, 1);
    api->method(FdType, "close", m_fd_close, 1, 1);

    /* Process */
#ifndef _WIN32
    api->property(ProcType, "pid", p_proc_pid);
    api->method(ProcType, "write", m_proc_write, 2, 2);
    api->method(ProcType, "close_stdin", m_proc_close_stdin, 1, 1);
    api->method(ProcType, "read", m_proc_read, 1, 2);
    api->method(ProcType, "read_err", m_proc_read_err, 1, 2);
    api->method(ProcType, "wait", m_proc_wait, 1, 1);
    api->method(ProcType, "poll", m_proc_poll, 1, 1);
    api->method(ProcType, "kill", m_proc_kill, 1, 2);
#endif

    /* Mmap */
    api->op(MmapType, "len", op_mmap_len);
    api->op(MmapType, "[]", op_mmap_get);
    api->op(MmapType, "[]=", op_mmap_set);
    api->method(MmapType, "read_bytes", m_mmap_read_bytes, 3, 3);
    api->method(MmapType, "write_bytes", m_mmap_write_bytes, 3, 3);
    api->method(MmapType, "get_u32", m_mmap_get_u32, 2, 2);
    api->method(MmapType, "set_u32", m_mmap_set_u32, 3, 3);
    api->method(MmapType, "get_i64", m_mmap_get_i64, 2, 2);
    api->method(MmapType, "set_i64", m_mmap_set_i64, 3, 3);
    api->method(MmapType, "sync", m_mmap_sync, 1, 1);
    api->method(MmapType, "close", m_mmap_close, 1, 1);
    api->method(MmapType, "ptr", m_mmap_ptr, 1, 1);

    /* Functions */
    api->function(plugin, "env", f_env, 1, 2);
    api->function(plugin, "has_env", f_has_env, 1, 1);
    api->function(plugin, "set_env", f_set_env, 2, 2);
    api->function(plugin, "unset_env", f_unset_env, 1, 1);
    api->function(plugin, "env_all", f_env_all, 0, 0);
    api->function(plugin, "cwd", f_cwd, 0, 0);
    api->function(plugin, "chdir", f_chdir, 1, 1);
    api->function(plugin, "pid", f_pid, 0, 0);
    api->function(plugin, "ppid", f_ppid, 0, 0);
    api->function(plugin, "uid", f_uid, 0, 0);
    api->function(plugin, "gid", f_gid, 0, 0);
    api->function(plugin, "platform", f_platform, 0, 0);
    api->function(plugin, "arch", f_arch, 0, 0);
    api->function(plugin, "hostname", f_hostname, 0, 0);
    api->function(plugin, "clock_ns", f_clock_ns, 0, 0);
    api->function(plugin, "wall_ns", f_wall_ns, 0, 0);
    api->function(plugin, "sleep_ns", f_sleep_ns, 1, 1);

    api->function(plugin, "stat", f_stat, 1, 1);
    api->function(plugin, "lstat", f_lstat, 1, 1);
    api->function(plugin, "chmod", f_chmod, 2, 2);
    api->function(plugin, "symlink", f_symlink, 2, 2);
    api->function(plugin, "readlink", f_readlink, 1, 1);
    api->function(plugin, "realpath", f_realpath, 1, 1);
    api->function(plugin, "umask", f_umask, 1, 1);
    api->function(plugin, "isatty", f_isatty, 1, 1);

    api->function(plugin, "open_fd", f_open_fd, 2, 3);
    api->function(plugin, "fd_from_raw", f_fd_from_raw, 1, 2);
    api->function(plugin, "pipe", f_pipe, 0, 0);
    api->function(plugin, "poll", f_poll, 1, 2);

    api->function(plugin, "run", f_run, 1, 2);
    api->function(plugin, "spawn", f_spawn, 1, 2);

    api->function(plugin, "mmap", f_mmap, 1, 1);
    api->function(plugin, "mmap_file", f_mmap_file, 1, 2);

    api->function(plugin, "kill", f_kill, 1, 2);
    api->function(plugin, "signal_trap", f_signal_trap, 1, 1);
    api->function(plugin, "signal_poll", f_signal_poll, 1, 1);

    /* Constants */
#ifndef _WIN32
    signal(SIGPIPE, SIG_IGN);
#endif
    api->constant(plugin, "STDIN", 0);
    api->constant(plugin, "STDOUT", 1);
    api->constant(plugin, "STDERR", 2);
    api->constant(plugin, "O_RDONLY", (double)O_RDONLY);
    api->constant(plugin, "O_WRONLY", (double)O_WRONLY);
    api->constant(plugin, "O_RDWR", (double)O_RDWR);
    api->constant(plugin, "O_CREAT", (double)O_CREAT);
    api->constant(plugin, "O_TRUNC", (double)O_TRUNC);
    api->constant(plugin, "O_APPEND", (double)O_APPEND);
    api->constant(plugin, "O_EXCL", (double)O_EXCL);
#ifdef O_NONBLOCK
    api->constant(plugin, "O_NONBLOCK", (double)O_NONBLOCK);
#endif
    api->constant(plugin, "SEEK_SET", (double)SEEK_SET);
    api->constant(plugin, "SEEK_CUR", (double)SEEK_CUR);
    api->constant(plugin, "SEEK_END", (double)SEEK_END);
    api->constant(plugin, "SIGINT", (double)SIGINT);
    api->constant(plugin, "SIGTERM", (double)SIGTERM);
#ifdef SIGHUP
    api->constant(plugin, "SIGHUP", (double)SIGHUP);
#endif
#ifdef SIGUSR1
    api->constant(plugin, "SIGUSR1", (double)SIGUSR1);
#endif
#ifdef SIGUSR2
    api->constant(plugin, "SIGUSR2", (double)SIGUSR2);
#endif
#ifdef SIGKILL
    api->constant(plugin, "SIGKILL", (double)SIGKILL);
#endif
    return LUBE_PLUGIN_API;
}
