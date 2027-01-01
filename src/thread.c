/*
 * thread.c - the little of the operating system that plain C lacks: threads
 * and a lock with a condition to wait on (for isolates), and listing a
 * folder (for packages); on Windows, also the path of the running program
 * (for lube --build). POSIX on macOS, Linux, iOS and Android; Win32 on
 * Windows. Both are part of the system's own C library.
 */
#if !defined(_WIN32) && !defined(__APPLE__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE  /* pthreads and sysconf(_SC_NPROCESSORS_ONLN) under -std=c99 (macOS shows them anyway) */
#endif
#include "lube.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int by_name(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* Adds `name` to a list of file names if it ends in `ext`. */
static void add_named(char ***names, int *n, int *cap, const char *name, const char *ext) {
    size_t len = strlen(name), elen = strlen(ext);
    if (len <= elen || strcmp(name + len - elen, ext)) return;
    if (*n == *cap) {
        *cap = *cap ? *cap * 2 : 8;
        *names = xrealloc(*names, sizeof(char *) * (size_t)*cap);
    }
    (*names)[(*n)++] = xstrndup(name, len);
}

#ifdef _WIN32
#define TokenType WinTokenType  /* winnt.h has a TokenType of its own */
#include <windows.h>
#undef TokenType

struct LubeLock {
    CRITICAL_SECTION cs;
    CONDITION_VARIABLE cv;
};

LubeLock *lock_new(void) {
    LubeLock *l = xmalloc(sizeof(LubeLock));
    InitializeCriticalSection(&l->cs);
    InitializeConditionVariable(&l->cv);
    return l;
}

static INIT_ONCE init_once = INIT_ONCE_STATIC_INIT;
static CRITICAL_SECTION init_cs;
static uint64_t next_id;
static int main_vm_busy;

static BOOL CALLBACK init_cs_fn(PINIT_ONCE o, PVOID p, PVOID *ctx) {
    (void)o;
    (void)p;
    (void)ctx;
    InitializeCriticalSection(&init_cs);
    return TRUE;
}

LubeLock *lube_lock_once(LubeLock **slot) {
    InitOnceExecuteOnce(&init_once, init_cs_fn, NULL, NULL);
    EnterCriticalSection(&init_cs);
    LubeLock *l = *slot;
    if (!l) *slot = l = lock_new();
    LeaveCriticalSection(&init_cs);
    return l;
}

uint64_t lube_next_id(int *claim_main) {
    InitOnceExecuteOnce(&init_once, init_cs_fn, NULL, NULL);
    EnterCriticalSection(&init_cs);
    uint64_t id = ++next_id;
    *claim_main = !main_vm_busy;
    if (!main_vm_busy) main_vm_busy = 1;
    LeaveCriticalSection(&init_cs);
    return id;
}

void lube_release_main_vm(void) {
    EnterCriticalSection(&init_cs);
    main_vm_busy = 0;
    LeaveCriticalSection(&init_cs);
}

void lock_acquire(LubeLock *l) { EnterCriticalSection(&l->cs); }
void lock_release(LubeLock *l) { LeaveCriticalSection(&l->cs); }
void lock_wait(LubeLock *l) { SleepConditionVariableCS(&l->cv, &l->cs, INFINITE); }
void lock_notify(LubeLock *l) { WakeAllConditionVariable(&l->cv); }

struct LubeCond { CONDITION_VARIABLE cv; };
LubeCond *cond_new(void) {
    LubeCond *c = xmalloc(sizeof(LubeCond));
    InitializeConditionVariable(&c->cv);
    return c;
}
void cond_free(LubeCond *c) { free(c); }
void cond_wait(LubeCond *c, LubeLock *l) { SleepConditionVariableCS(&c->cv, &l->cs, INFINITE); }
void cond_signal(LubeCond *c) { WakeConditionVariable(&c->cv); }
void cond_broadcast(LubeCond *c) { WakeAllConditionVariable(&c->cv); }

typedef struct {
    void (*fn)(void *);
    void *arg;
} Start;

static DWORD WINAPI thread_main(LPVOID p) {
    Start s = *(Start *)p;
    free(p);
    s.fn(s.arg);
    return 0;
}

int thread_start(void (*fn)(void *), void *arg, size_t stack_size) {
    Start *s = xmalloc(sizeof(Start));
    s->fn = fn;
    s->arg = arg;
    HANDLE h = CreateThread(NULL, stack_size, thread_main, s, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (!h) {
        free(s);
        return 0;
    }
    CloseHandle(h);  /* detached: isolates report back through their own lock */
    return 1;
}

/* The files in a folder whose names end in ext, sorted (NULL with *n = -1
 * if it is not a folder). */
char **os_files(const char *dir, const char *ext, int *n) {
    char pattern[4096];
    WIN32_FIND_DATAA fd;
    snprintf(pattern, sizeof pattern, "%s\\*", dir);
    HANDLE h = FindFirstFileA(pattern, &fd);
    *n = -1;
    if (h == INVALID_HANDLE_VALUE) return NULL;
    char **names = NULL;
    int cap = 0;
    *n = 0;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) add_named(&names, n, &cap, fd.cFileName, ext);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    if (*n) qsort(names, (size_t)*n, sizeof(char *), by_name);
    return names;
}

/* The running program's path (malloc'd), or NULL. */
char *os_self_path(void) {
    char buf[4096];
    DWORD n = GetModuleFileNameA(NULL, buf, sizeof buf);
    return n > 0 && n < sizeof buf ? xstrndup(buf, n) : NULL;
}

int lube_cores(void) {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return si.dwNumberOfProcessors > 0 ? (int)si.dwNumberOfProcessors : 1;
}

void *lube_pages(size_t n) {
    void *p = VirtualAlloc(NULL, n, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!p) lube_out_of_memory();
    return p;
}

void lube_pages_free(void *p, size_t n) {
    (void)n;
    if (p) VirtualFree(p, 0, MEM_RELEASE);
}

#else
#include <dirent.h>
#include <pthread.h>
#include <sys/mman.h>
#include <unistd.h>

/* The files in a folder whose names end in ext, sorted (NULL with *n = -1
 * if it is not a folder). */
char **os_files(const char *dir, const char *ext, int *n) {
    DIR *d = opendir(dir);
    *n = -1;
    if (!d) return NULL;
    char **names = NULL;
    int cap = 0;
    struct dirent *e;
    *n = 0;
    while ((e = readdir(d))) add_named(&names, n, &cap, e->d_name, ext);
    closedir(d);
    if (*n) qsort(names, (size_t)*n, sizeof(char *), by_name);
    return names;
}

struct LubeLock {
    pthread_mutex_t mutex;
    pthread_cond_t cond;
};

LubeLock *lock_new(void) {
    LubeLock *l = xmalloc(sizeof(LubeLock));
    pthread_mutex_init(&l->mutex, NULL);
    pthread_cond_init(&l->cond, NULL);
    return l;
}

static pthread_mutex_t init_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t next_id;
static int main_vm_busy;

LubeLock *lube_lock_once(LubeLock **slot) {
    pthread_mutex_lock(&init_mu);
    LubeLock *l = *slot;
    if (!l) *slot = l = lock_new();
    pthread_mutex_unlock(&init_mu);
    return l;
}

uint64_t lube_next_id(int *claim_main) {
    pthread_mutex_lock(&init_mu);
    uint64_t id = ++next_id;
    *claim_main = !main_vm_busy;
    if (!main_vm_busy) main_vm_busy = 1;
    pthread_mutex_unlock(&init_mu);
    return id;
}

void lube_release_main_vm(void) {
    pthread_mutex_lock(&init_mu);
    main_vm_busy = 0;
    pthread_mutex_unlock(&init_mu);
}

void lock_acquire(LubeLock *l) { pthread_mutex_lock(&l->mutex); }
void lock_release(LubeLock *l) { pthread_mutex_unlock(&l->mutex); }
void lock_wait(LubeLock *l) { pthread_cond_wait(&l->cond, &l->mutex); }
void lock_notify(LubeLock *l) { pthread_cond_broadcast(&l->cond); }

struct LubeCond { pthread_cond_t cond; };
LubeCond *cond_new(void) {
    LubeCond *c = xmalloc(sizeof(LubeCond));
    pthread_cond_init(&c->cond, NULL);
    return c;
}
void cond_free(LubeCond *c) {
    if (!c) return;
    pthread_cond_destroy(&c->cond);
    free(c);
}
void cond_wait(LubeCond *c, LubeLock *l) { pthread_cond_wait(&c->cond, &l->mutex); }
void cond_signal(LubeCond *c) { pthread_cond_signal(&c->cond); }
void cond_broadcast(LubeCond *c) { pthread_cond_broadcast(&c->cond); }

typedef struct {
    void (*fn)(void *);
    void *arg;
} Start;

static void *thread_main(void *p) {
    Start s = *(Start *)p;
    free(p);
    s.fn(s.arg);
    return NULL;
}

/* Starts fn(arg) on a new thread with its own stack. Returns 0 if the
 * system would not start one. */
int thread_start(void (*fn)(void *), void *arg, size_t stack_size) {
    pthread_attr_t attr;
    pthread_t t;
    Start *s = xmalloc(sizeof(Start));
    s->fn = fn;
    s->arg = arg;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, stack_size);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);  /* isolates report back through their own lock */
    int ok = pthread_create(&t, &attr, thread_main, s) == 0;
    pthread_attr_destroy(&attr);
    if (!ok) free(s); /* LCOV_EXCL_LINE: only when the system has no threads left */
    return ok;
}

int lube_cores(void) {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (int)n : 1;
}

void *lube_pages(size_t n) {
    void *p = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) lube_out_of_memory(); /* LCOV_EXCL_LINE: only if the system has no memory left */
    return p;
}

void lube_pages_free(void *p, size_t n) {
    if (p) munmap(p, n);
}
#endif

/* How many bytes of C stack this thread has below `here`. */
size_t lube_stack_room(char *here) {
    char *low = NULL;
#if defined(__APPLE__)
    pthread_t t = pthread_self();
    low = (char *)pthread_get_stackaddr_np(t) - pthread_get_stacksize_np(t);
#elif defined(_WIN32)
    MEMORY_BASIC_INFORMATION m;  /* (the stack is one reservation: its base is its end) */
    if (VirtualQuery(here, &m, sizeof m)) low = (char *)m.AllocationBase;
#elif defined(__linux__)
    pthread_attr_t a;
    void *addr;
    size_t size;
    if (pthread_getattr_np(pthread_self(), &a) == 0) {
        if (pthread_attr_getstack(&a, &addr, &size) == 0) low = (char *)addr;
        pthread_attr_destroy(&a);
    }
#endif
    if (!low || low >= here) return 256u * 1024u;  /* LCOV_EXCL_LINE: the system would not say: be modest */
    return (size_t)(here - low);
}
