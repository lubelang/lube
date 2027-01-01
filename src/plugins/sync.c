/*
 * sync.c - shared-memory concurrency & atomics plugin for Lube (`import sync`).
 *
 * Every type here is shareable across isolates (`spawn` and `Channel`):
 *   - AtomicInt(init?)    lock-free atomic 64-bit signed integer
 *   - AtomicBool(init?)   lock-free atomic boolean
 *   - Mutex()             mutual exclusion lock with exception-safe .with(fn)
 *   - RwLock()            readers-writer lock with .with_read(fn) and .with_write(fn)
 *   - CondVar()           condition variable paired with Mutex
 *   - WaitGroup()         Go-style counter barrier (.add, .done, .wait)
 *   - Barrier(n)          N-thread rendezvous barrier (.wait -> leader Bool)
 *   - SharedBuf(size)     zero-copy shared byte buffer with atomic typed ops & unsafe .ptr()
 *   - sync.fence()        full sequentially consistent memory barrier
 *   - sync.yield()        yield current OS thread
 */
#if !defined(_WIN32) && !defined(__APPLE__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "mem_api.h"

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <pthread.h>
#include <sched.h>
#endif

#define FN(name) static LubeValue name(LubeVM *vm, int argc, const LubeValue *argv)
#define NEED_UNSAFE(what)                                                                                      \
    do {                                                                                                       \
        if (!lube->in_unsafe(vm)) return lube->error(vm, "%s requires an unsafe { ... } block", (what));       \
    } while (0)

enum { K_I8 = 0, K_I16 = 1, K_I32 = 2, K_I64 = 3, K_U8 = 4, K_U16 = 5, K_U32 = 6, K_U64 = 7 };

static const LubeAPI *lube;
static const LubeMemAPI *mem_api;

static LubeType *AtomicIntType;
static LubeType *AtomicBoolType;
static LubeType *MutexType;
static LubeType *RwLockType;
static LubeType *CondVarType;
static LubeType *WaitGroupType;
static LubeType *BarrierType;
static LubeType *SharedBufType;

/* ======================================================================
 * Atomic helpers (C99 + GCC/Clang __atomic builtins, TSan-clean)
 * ==================================================================== */

#if defined(__GNUC__) || defined(__clang__)
#define A_INC(p)         __atomic_add_fetch((p), 1, __ATOMIC_RELAXED)
#define A_DEC(p)         __atomic_sub_fetch((p), 1, __ATOMIC_ACQ_REL)
#define A_LOAD(p)        __atomic_load_n((p), __ATOMIC_SEQ_CST)
#define A_STORE(p, v)    __atomic_store_n((p), (v), __ATOMIC_SEQ_CST)
#define A_XCHG(p, v)     __atomic_exchange_n((p), (v), __ATOMIC_SEQ_CST)
#define A_ADD(p, v)      __atomic_fetch_add((p), (v), __ATOMIC_SEQ_CST)
#define A_SUB(p, v)      __atomic_fetch_sub((p), (v), __ATOMIC_SEQ_CST)
#define A_AND(p, v)      __atomic_fetch_and((p), (v), __ATOMIC_SEQ_CST)
#define A_OR(p, v)       __atomic_fetch_or((p), (v), __ATOMIC_SEQ_CST)
#define A_XOR(p, v)      __atomic_fetch_xor((p), (v), __ATOMIC_SEQ_CST)
#define A_CAS(p, e, d)   __atomic_compare_exchange_n((p), (e), (d), 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)
#if defined(__SANITIZE_THREAD__)
#define LUBE_TSAN 1
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define LUBE_TSAN 1
#endif
#endif
#ifdef LUBE_TSAN
static int tsan_fence_var;
#define A_FENCE()        ((void)__atomic_fetch_add(&tsan_fence_var, 0, __ATOMIC_SEQ_CST))
#else
#define A_FENCE()        __atomic_thread_fence(__ATOMIC_SEQ_CST)
#endif
#else
static size_t A_INC(size_t *p) { return ++(*p); }
static size_t A_DEC(size_t *p) { return --(*p); }
#define A_LOAD(p)        (*(p))
#define A_STORE(p, v)    (*(p) = (v))
#define A_FENCE()        ((void)0)
#endif

static int get_i64(LubeVM *vm, LubeValue v, const char *what, int64_t *out, LubeValue *err) {
    if (!lube->int64(v, out)) {
        *err = lube->error(vm, "%s expects a whole 64-bit integer, got %s", what, lube->type_name(v));
        return 0;
    }
    return 1;
}

static int get_u64(LubeVM *vm, LubeValue v, const char *what, uint64_t *out, LubeValue *err) {
    if (!lube->uint64(v, out)) {
        *err = lube->error(vm, "%s expects a non-negative integer, got %s", what, lube->type_name(v));
        return 0;
    }
    return 1;
}

static int get_size(LubeVM *vm, LubeValue v, const char *what, size_t *out, LubeValue *err) {
    uint64_t u = 0;
    if (!lube->uint64(v, &u) || u > (uint64_t)SIZE_MAX) {
        *err = lube->error(vm, "%s expects a non-negative size, got %s", what, lube->type_name(v));
        return 0;
    }
    *out = (size_t)u;
    return 1;
}

/* Helper macro to wire standard atomic-refcounted shareable foreign wrapper */
#define DEFINE_SHARED(Prefix, SharedT, ObjT, DestroyFn)                                            \
    static void Prefix##_shared_release(void *h) {                                                 \
        SharedT *s = (SharedT *)h;                                                                 \
        if (s && A_DEC(&s->refs) == 0) { DestroyFn(s); free(s); }                                  \
    }                                                                                              \
    static void *Prefix##_share(const void *data) {                                                \
        SharedT *s = ((const ObjT *)data)->s;                                                      \
        A_INC(&s->refs);                                                                           \
        return s;                                                                                  \
    }                                                                                              \
    static void *Prefix##_retain_h(void *h) { A_INC(&((SharedT *)h)->refs); return h; }            \
    static void Prefix##_attach(void *data, void *h) { ((ObjT *)data)->s = (SharedT *)h; }         \
    static void Prefix##_release(void *data) { Prefix##_shared_release(((ObjT *)data)->s); }

/* ======================================================================
 * AtomicInt
 * ==================================================================== */

typedef struct { size_t refs; int64_t val; } AtomicIntS;
typedef struct { AtomicIntS *s; } AtomicIntObj;
static void ai_destroy(AtomicIntS *s) { (void)s; }
DEFINE_SHARED(ai, AtomicIntS, AtomicIntObj, ai_destroy)

static int ai_describe(const void *data, char *buf, size_t size) {
    const AtomicIntS *s = ((const AtomicIntObj *)data)->s;
    return snprintf(buf, size, "AtomicInt(%lld)", (long long)A_LOAD(&s->val));
}

FN(ctor_ai) {
    int64_t init = 0; LubeValue err;
    if (argc >= 1 && !get_i64(vm, argv[0], "AtomicInt()", &init, &err)) return err;
    AtomicIntS *s = (AtomicIntS *)calloc(1, sizeof(AtomicIntS));
    s->refs = 1;
    A_STORE(&s->val, init);
    void *data = NULL;
    LubeValue v = lube->new_foreign(vm, AtomicIntType, &data);
    ((AtomicIntObj *)data)->s = s;
    return v;
}

FN(m_ai_load) { (void)vm; (void)argc; return lube->sized_int(K_I64, A_LOAD(&((AtomicIntObj *)lube->foreign(argv[0], AtomicIntType))->s->val), 0); }
FN(m_ai_store) {
    (void)argc; int64_t v = 0; LubeValue err;
    if (!get_i64(vm, argv[1], "AtomicInt.store()", &v, &err)) return err;
    A_STORE(&((AtomicIntObj *)lube->foreign(argv[0], AtomicIntType))->s->val, v);
    return lube->nothing();
}
FN(m_ai_add) {
    (void)argc; int64_t d = 0; LubeValue err;
    if (!get_i64(vm, argv[1], "AtomicInt.add()", &d, &err)) return err;
    return lube->sized_int(K_I64, A_ADD(&((AtomicIntObj *)lube->foreign(argv[0], AtomicIntType))->s->val, d), 0);
}
FN(m_ai_sub) {
    (void)argc; int64_t d = 0; LubeValue err;
    if (!get_i64(vm, argv[1], "AtomicInt.sub()", &d, &err)) return err;
    return lube->sized_int(K_I64, A_SUB(&((AtomicIntObj *)lube->foreign(argv[0], AtomicIntType))->s->val, d), 0);
}
FN(m_ai_swap) {
    (void)argc; int64_t v = 0; LubeValue err;
    if (!get_i64(vm, argv[1], "AtomicInt.swap()", &v, &err)) return err;
    return lube->sized_int(K_I64, A_XCHG(&((AtomicIntObj *)lube->foreign(argv[0], AtomicIntType))->s->val, v), 0);
}
FN(m_ai_cas) {
    (void)argc; int64_t exp = 0, des = 0; LubeValue err;
    if (!get_i64(vm, argv[1], "AtomicInt.cas()", &exp, &err) || !get_i64(vm, argv[2], "AtomicInt.cas()", &des, &err))
        return err;
    int ok = A_CAS(&((AtomicIntObj *)lube->foreign(argv[0], AtomicIntType))->s->val, &exp, des);
    return lube->boolean(ok);
}
FN(m_ai_band) {
    (void)argc; int64_t m = 0; LubeValue err;
    if (!get_i64(vm, argv[1], "AtomicInt.band()", &m, &err)) return err;
    return lube->sized_int(K_I64, A_AND(&((AtomicIntObj *)lube->foreign(argv[0], AtomicIntType))->s->val, m), 0);
}
FN(m_ai_bor) {
    (void)argc; int64_t m = 0; LubeValue err;
    if (!get_i64(vm, argv[1], "AtomicInt.bor()", &m, &err)) return err;
    return lube->sized_int(K_I64, A_OR(&((AtomicIntObj *)lube->foreign(argv[0], AtomicIntType))->s->val, m), 0);
}
FN(m_ai_bxor) {
    (void)argc; int64_t m = 0; LubeValue err;
    if (!get_i64(vm, argv[1], "AtomicInt.bxor()", &m, &err)) return err;
    return lube->sized_int(K_I64, A_XOR(&((AtomicIntObj *)lube->foreign(argv[0], AtomicIntType))->s->val, m), 0);
}
FN(m_ai_min) {
    (void)argc; int64_t v = 0; LubeValue err;
    if (!get_i64(vm, argv[1], "AtomicInt.min()", &v, &err)) return err;
    int64_t *p = &((AtomicIntObj *)lube->foreign(argv[0], AtomicIntType))->s->val;
    int64_t cur = A_LOAD(p);
    while (v < cur && !A_CAS(p, &cur, v)) {}
    return lube->sized_int(K_I64, cur, 0);
}
FN(m_ai_max) {
    (void)argc; int64_t v = 0; LubeValue err;
    if (!get_i64(vm, argv[1], "AtomicInt.max()", &v, &err)) return err;
    int64_t *p = &((AtomicIntObj *)lube->foreign(argv[0], AtomicIntType))->s->val;
    int64_t cur = A_LOAD(p);
    while (v > cur && !A_CAS(p, &cur, v)) {}
    return lube->sized_int(K_I64, cur, 0);
}

/* ======================================================================
 * AtomicBool
 * ==================================================================== */

typedef struct { size_t refs; int val; } AtomicBoolS;
typedef struct { AtomicBoolS *s; } AtomicBoolObj;
static void ab_destroy(AtomicBoolS *s) { (void)s; }
DEFINE_SHARED(ab, AtomicBoolS, AtomicBoolObj, ab_destroy)

static int ab_describe(const void *data, char *buf, size_t size) {
    const AtomicBoolS *s = ((const AtomicBoolObj *)data)->s;
    return snprintf(buf, size, "AtomicBool(%s)", A_LOAD(&s->val) ? "true" : "false");
}

FN(ctor_ab) {
    int init = argc >= 1 ? lube->truthy(argv[0]) : 0;
    AtomicBoolS *s = (AtomicBoolS *)calloc(1, sizeof(AtomicBoolS));
    s->refs = 1;
    A_STORE(&s->val, init ? 1 : 0);
    void *data = NULL;
    LubeValue v = lube->new_foreign(vm, AtomicBoolType, &data);
    ((AtomicBoolObj *)data)->s = s;
    return v;
}

FN(m_ab_load) { (void)vm; (void)argc; return lube->boolean(A_LOAD(&((AtomicBoolObj *)lube->foreign(argv[0], AtomicBoolType))->s->val) != 0); }
FN(m_ab_store) {
    (void)vm; (void)argc;
    A_STORE(&((AtomicBoolObj *)lube->foreign(argv[0], AtomicBoolType))->s->val, lube->truthy(argv[1]) ? 1 : 0);
    return lube->nothing();
}
FN(m_ab_swap) {
    (void)vm; (void)argc;
    int prev = A_XCHG(&((AtomicBoolObj *)lube->foreign(argv[0], AtomicBoolType))->s->val, lube->truthy(argv[1]) ? 1 : 0);
    return lube->boolean(prev != 0);
}
FN(m_ab_cas) {
    (void)vm; (void)argc;
    int exp = lube->truthy(argv[1]) ? 1 : 0, des = lube->truthy(argv[2]) ? 1 : 0;
    return lube->boolean(A_CAS(&((AtomicBoolObj *)lube->foreign(argv[0], AtomicBoolType))->s->val, &exp, des));
}

/* ======================================================================
 * Mutex, RwLock, CondVar, WaitGroup, Barrier
 * ==================================================================== */

#ifdef _WIN32
typedef CRITICAL_SECTION SysMutex;
typedef SRWLOCK SysRwLock;
typedef CONDITION_VARIABLE SysCond;
#define M_INIT(m)     InitializeCriticalSection(m)
#define M_DESTROY(m)  DeleteCriticalSection(m)
#define M_LOCK(m)     EnterCriticalSection(m)
#define M_TRYLOCK(m)  (TryEnterCriticalSection(m) != 0)
#define M_UNLOCK(m)   LeaveCriticalSection(m)
#define RW_INIT(r)    InitializeSRWLock(r)
#define RW_DESTROY(r) ((void)(r))
#define RW_RLOCK(r)   AcquireSRWLockShared(r)
#define RW_RUNLOCK(r) ReleaseSRWLockShared(r)
#define RW_WLOCK(r)   AcquireSRWLockExclusive(r)
#define RW_WUNLOCK(r) ReleaseSRWLockExclusive(r)
#define C_INIT(c)     InitializeConditionVariable(c)
#define C_DESTROY(c)  ((void)(c))
#define C_WAIT(c, m)  SleepConditionVariableCS((c), (m), INFINITE)
#define C_ONE(c)      WakeConditionVariable(c)
#define C_ALL(c)      WakeAllConditionVariable(c)
#else
typedef pthread_mutex_t SysMutex;
typedef pthread_rwlock_t SysRwLock;
typedef pthread_cond_t SysCond;
#define M_INIT(m)     pthread_mutex_init((m), NULL)
#define M_DESTROY(m)  pthread_mutex_destroy(m)
#define M_LOCK(m)     pthread_mutex_lock(m)
#define M_TRYLOCK(m)  (pthread_mutex_trylock(m) == 0)
#define M_UNLOCK(m)   pthread_mutex_unlock(m)
#define RW_INIT(r)    pthread_rwlock_init((r), NULL)
#define RW_DESTROY(r) pthread_rwlock_destroy(r)
#define RW_RLOCK(r)   pthread_rwlock_rdlock(r)
#define RW_RUNLOCK(r) pthread_rwlock_unlock(r)
#define RW_WLOCK(r)   pthread_rwlock_wrlock(r)
#define RW_WUNLOCK(r) pthread_rwlock_unlock(r)
#define C_INIT(c)     pthread_cond_init((c), NULL)
#define C_DESTROY(c)  pthread_cond_destroy(c)
#define C_WAIT(c, m)  pthread_cond_wait((c), (m))
#define C_ONE(c)      pthread_cond_signal(c)
#define C_ALL(c)      pthread_cond_broadcast(c)
#endif

/* --- Mutex --- */
typedef struct { size_t refs; SysMutex mu; } MutexS;
typedef struct { MutexS *s; } MutexObj;
static void mu_destroy(MutexS *s) { M_DESTROY(&s->mu); }
DEFINE_SHARED(mu, MutexS, MutexObj, mu_destroy)
static int mu_describe(const void *d, char *b, size_t sz) { (void)d; return snprintf(b, sz, "Mutex"); }

FN(ctor_mu) {
    (void)argc; (void)argv;
    MutexS *s = (MutexS *)calloc(1, sizeof(MutexS));
    s->refs = 1;
    M_INIT(&s->mu);
    void *data = NULL;
    LubeValue v = lube->new_foreign(vm, MutexType, &data);
    ((MutexObj *)data)->s = s;
    return v;
}
FN(m_mu_lock) { (void)vm; (void)argc; M_LOCK(&((MutexObj *)lube->foreign(argv[0], MutexType))->s->mu); return lube->nothing(); }
FN(m_mu_trylock) { (void)vm; (void)argc; return lube->boolean(M_TRYLOCK(&((MutexObj *)lube->foreign(argv[0], MutexType))->s->mu)); }
FN(m_mu_unlock) { (void)vm; (void)argc; M_UNLOCK(&((MutexObj *)lube->foreign(argv[0], MutexType))->s->mu); return lube->nothing(); }
FN(m_mu_with) {
    (void)argc;
    MutexS *s = ((MutexObj *)lube->foreign(argv[0], MutexType))->s;
    M_LOCK(&s->mu);
    LubeValue r = lube->call(vm, argv[1], 0, NULL);
    M_UNLOCK(&s->mu);
    return r;
}

/* --- RwLock --- */
typedef struct { size_t refs; SysRwLock rw; } RwLockS;
typedef struct { RwLockS *s; } RwLockObj;
static void rw_destroy(RwLockS *s) { RW_DESTROY(&s->rw); }
DEFINE_SHARED(rw, RwLockS, RwLockObj, rw_destroy)
static int rw_describe(const void *d, char *b, size_t sz) { (void)d; return snprintf(b, sz, "RwLock"); }

FN(ctor_rw) {
    (void)argc; (void)argv;
    RwLockS *s = (RwLockS *)calloc(1, sizeof(RwLockS));
    s->refs = 1;
    RW_INIT(&s->rw);
    void *data = NULL;
    LubeValue v = lube->new_foreign(vm, RwLockType, &data);
    ((RwLockObj *)data)->s = s;
    return v;
}
FN(m_rw_rlock) { (void)vm; (void)argc; RW_RLOCK(&((RwLockObj *)lube->foreign(argv[0], RwLockType))->s->rw); return lube->nothing(); }
FN(m_rw_runlock) { (void)vm; (void)argc; RW_RUNLOCK(&((RwLockObj *)lube->foreign(argv[0], RwLockType))->s->rw); return lube->nothing(); }
FN(m_rw_wlock) { (void)vm; (void)argc; RW_WLOCK(&((RwLockObj *)lube->foreign(argv[0], RwLockType))->s->rw); return lube->nothing(); }
FN(m_rw_wunlock) { (void)vm; (void)argc; RW_WUNLOCK(&((RwLockObj *)lube->foreign(argv[0], RwLockType))->s->rw); return lube->nothing(); }
FN(m_rw_with_read) {
    (void)argc;
    RwLockS *s = ((RwLockObj *)lube->foreign(argv[0], RwLockType))->s;
    RW_RLOCK(&s->rw);
    LubeValue r = lube->call(vm, argv[1], 0, NULL);
    RW_RUNLOCK(&s->rw);
    return r;
}
FN(m_rw_with_write) {
    (void)argc;
    RwLockS *s = ((RwLockObj *)lube->foreign(argv[0], RwLockType))->s;
    RW_WLOCK(&s->rw);
    LubeValue r = lube->call(vm, argv[1], 0, NULL);
    RW_WUNLOCK(&s->rw);
    return r;
}

/* --- CondVar --- */
typedef struct { size_t refs; SysCond cv; } CondS;
typedef struct { CondS *s; } CondObj;
static void cv_destroy(CondS *s) { C_DESTROY(&s->cv); }
DEFINE_SHARED(cv, CondS, CondObj, cv_destroy)
static int cv_describe(const void *d, char *b, size_t sz) { (void)d; return snprintf(b, sz, "CondVar"); }

FN(ctor_cv) {
    (void)argc; (void)argv;
    CondS *s = (CondS *)calloc(1, sizeof(CondS));
    s->refs = 1;
    C_INIT(&s->cv);
    void *data = NULL;
    LubeValue v = lube->new_foreign(vm, CondVarType, &data);
    ((CondObj *)data)->s = s;
    return v;
}
FN(m_cv_wait) {
    (void)argc;
    CondS *cv = ((CondObj *)lube->foreign(argv[0], CondVarType))->s;
    MutexObj *mo = (MutexObj *)lube->foreign(argv[1], MutexType);
    if (!mo) return lube->error(vm, "CondVar.wait() expects a Mutex, got %s", lube->type_name(argv[1]));
    C_WAIT(&cv->cv, &mo->s->mu);
    return lube->nothing();
}
FN(m_cv_one) { (void)vm; (void)argc; C_ONE(&((CondObj *)lube->foreign(argv[0], CondVarType))->s->cv); return lube->nothing(); }
FN(m_cv_all) { (void)vm; (void)argc; C_ALL(&((CondObj *)lube->foreign(argv[0], CondVarType))->s->cv); return lube->nothing(); }

/* --- WaitGroup --- */
typedef struct { size_t refs; SysMutex mu; SysCond cv; int64_t count; } WaitGroupS;
typedef struct { WaitGroupS *s; } WaitGroupObj;
static void wg_destroy(WaitGroupS *s) { C_DESTROY(&s->cv); M_DESTROY(&s->mu); }
DEFINE_SHARED(wg, WaitGroupS, WaitGroupObj, wg_destroy)
static int wg_describe(const void *d, char *b, size_t sz) { (void)d; return snprintf(b, sz, "WaitGroup"); }

FN(ctor_wg) {
    int64_t init = 0; LubeValue err;
    if (argc >= 1 && !get_i64(vm, argv[0], "WaitGroup()", &init, &err)) return err;
    if (init < 0) return lube->error(vm, "WaitGroup() count cannot be negative");
    WaitGroupS *s = (WaitGroupS *)calloc(1, sizeof(WaitGroupS));
    s->refs = 1;
    s->count = init;
    M_INIT(&s->mu);
    C_INIT(&s->cv);
    void *data = NULL;
    LubeValue v = lube->new_foreign(vm, WaitGroupType, &data);
    ((WaitGroupObj *)data)->s = s;
    return v;
}
FN(m_wg_add) {
    (void)argc; int64_t n = 0; LubeValue err;
    if (!get_i64(vm, argv[1], "WaitGroup.add()", &n, &err)) return err;
    WaitGroupS *s = ((WaitGroupObj *)lube->foreign(argv[0], WaitGroupType))->s;
    M_LOCK(&s->mu);
    if (s->count + n < 0) { M_UNLOCK(&s->mu); return lube->error(vm, "WaitGroup count became negative"); }
    s->count += n;
    if (s->count == 0) C_ALL(&s->cv);
    M_UNLOCK(&s->mu);
    return lube->nothing();
}
FN(m_wg_done) {
    (void)argc;
    WaitGroupS *s = ((WaitGroupObj *)lube->foreign(argv[0], WaitGroupType))->s;
    M_LOCK(&s->mu);
    if (s->count <= 0) { M_UNLOCK(&s->mu); return lube->error(vm, "WaitGroup.done(): count already zero"); }
    if (--s->count == 0) C_ALL(&s->cv);
    M_UNLOCK(&s->mu);
    return lube->nothing();
}
FN(m_wg_wait) {
    (void)vm; (void)argc;
    WaitGroupS *s = ((WaitGroupObj *)lube->foreign(argv[0], WaitGroupType))->s;
    M_LOCK(&s->mu);
    while (s->count > 0) C_WAIT(&s->cv, &s->mu);
    M_UNLOCK(&s->mu);
    return lube->nothing();
}

/* --- Barrier --- */
typedef struct { size_t refs; SysMutex mu; SysCond cv; size_t parties, arrived, gen; } BarrierS;
typedef struct { BarrierS *s; } BarrierObj;
static void bar_destroy(BarrierS *s) { C_DESTROY(&s->cv); M_DESTROY(&s->mu); }
DEFINE_SHARED(bar, BarrierS, BarrierObj, bar_destroy)
static int bar_describe(const void *d, char *b, size_t sz) {
    const BarrierS *s = ((const BarrierObj *)d)->s;
    return snprintf(b, sz, "Barrier(%zu)", s->parties);
}

FN(ctor_bar) {
    (void)argc; size_t n = 0; LubeValue err;
    if (!get_size(vm, argv[0], "Barrier()", &n, &err)) return err;
    if (n == 0) return lube->error(vm, "Barrier() parties must be >= 1");
    BarrierS *s = (BarrierS *)calloc(1, sizeof(BarrierS));
    s->refs = 1;
    s->parties = n;
    M_INIT(&s->mu);
    C_INIT(&s->cv);
    void *data = NULL;
    LubeValue v = lube->new_foreign(vm, BarrierType, &data);
    ((BarrierObj *)data)->s = s;
    return v;
}
FN(m_bar_wait) {
    (void)vm; (void)argc;
    BarrierS *s = ((BarrierObj *)lube->foreign(argv[0], BarrierType))->s;
    M_LOCK(&s->mu);
    size_t g = s->gen;
    int leader = 0;
    if (++s->arrived == s->parties) {
        s->arrived = 0;
        s->gen++;
        leader = 1;
        C_ALL(&s->cv);
    } else {
        while (s->gen == g) C_WAIT(&s->cv, &s->mu);
    }
    M_UNLOCK(&s->mu);
    return lube->boolean(leader);
}

/* ======================================================================
 * SharedBuf: zero-copy shared mutable byte buffer across isolates
 * ==================================================================== */

typedef struct {
    size_t refs;
    unsigned char *data;
    size_t len;
} SharedBufS;
typedef struct { SharedBufS *s; } SharedBufObj;
static void sb_destroy(SharedBufS *s) { free(s->data); }
DEFINE_SHARED(sb, SharedBufS, SharedBufObj, sb_destroy)

/* Copies n bytes out of, or into, a shared buffer: whole words where the shared side is aligned, each of them read or
 * written at once (so it is no data race when another isolate changes them, and not slower than a plain copy by much). */
#if defined(__GNUC__) || defined(__clang__)
typedef uint64_t __attribute__((may_alias)) SharedWord;
static void copy_out(unsigned char *to, const unsigned char *from, size_t n) {
    size_t i = 0;
    for (; i < n && ((uintptr_t)(from + i) & 7); i++) to[i] = __atomic_load_n(from + i, __ATOMIC_RELAXED);
    for (; n - i >= 8; i += 8) {
        uint64_t w = __atomic_load_n((const SharedWord *)(const void *)(from + i), __ATOMIC_RELAXED);
        memcpy(to + i, &w, 8);
    }
    for (; i < n; i++) to[i] = __atomic_load_n(from + i, __ATOMIC_RELAXED);
}
static void copy_in(unsigned char *to, const unsigned char *from, size_t n) {
    size_t i = 0;
    for (; i < n && ((uintptr_t)(to + i) & 7); i++) __atomic_store_n(to + i, from[i], __ATOMIC_RELAXED);
    for (; n - i >= 8; i += 8) {
        uint64_t w;
        memcpy(&w, from + i, 8);
        __atomic_store_n((SharedWord *)(void *)(to + i), w, __ATOMIC_RELAXED);
    }
    for (; i < n; i++) __atomic_store_n(to + i, from[i], __ATOMIC_RELAXED);
}
#else
#define copy_out memcpy
#define copy_in memcpy
#endif

static int sb_describe(const void *d, char *b, size_t sz) {
    const SharedBufS *s = ((const SharedBufObj *)d)->s;
    return snprintf(b, sz, "SharedBuf(%zu bytes)", s ? s->len : 0);
}

FN(ctor_sb) {
    (void)argc; size_t n = 0; LubeValue err;
    if (!get_size(vm, argv[0], "SharedBuf()", &n, &err)) return err;
    unsigned char *mem = (unsigned char *)calloc(n ? n : 8, 1);
    if (!mem) return lube->error(vm, "SharedBuf(): out of memory (%zu bytes)", n);
    SharedBufS *s = (SharedBufS *)calloc(1, sizeof(SharedBufS));
    s->refs = 1;
    s->data = mem;
    s->len = n;
    void *data = NULL;
    LubeValue v = lube->new_foreign(vm, SharedBufType, &data);
    ((SharedBufObj *)data)->s = s;
    return v;
}

FN(op_sb_len) { (void)vm; (void)argc; return lube->number_value((double)((SharedBufObj *)lube->foreign(argv[0], SharedBufType))->s->len); }

FN(op_sb_get) {
    (void)argc;
    SharedBufS *s = ((SharedBufObj *)lube->foreign(argv[0], SharedBufType))->s;
    int64_t i = 0; LubeValue err;
    if (!get_i64(vm, argv[1], "SharedBuf[]", &i, &err)) return err;
    if (i < 0) i += (int64_t)s->len;
    if (i < 0 || (uint64_t)i >= (uint64_t)s->len) return lube->error(vm, "SharedBuf index %lld out of bounds (%zu)", (long long)i, s->len);
    unsigned char b = A_LOAD(&s->data[i]);
    return lube->number_value((double)b);
}

FN(op_sb_set) {
    (void)argc;
    SharedBufS *s = ((SharedBufObj *)lube->foreign(argv[0], SharedBufType))->s;
    int64_t i = 0; uint64_t b = 0; LubeValue err;
    if (!get_i64(vm, argv[1], "SharedBuf[]=", &i, &err)) return err;
    if (i < 0) i += (int64_t)s->len;
    if (i < 0 || (uint64_t)i >= (uint64_t)s->len) return lube->error(vm, "SharedBuf index %lld out of bounds (%zu)", (long long)i, s->len);
    if (!get_u64(vm, argv[2], "SharedBuf[]=", &b, &err)) return err;
    if (b > 255) return lube->error(vm, "SharedBuf byte must be 0..255");
    A_STORE(&s->data[i], (unsigned char)b);
    return lube->nothing();
}

FN(m_sb_read_bytes) {
    (void)argc;
    SharedBufS *s = ((SharedBufObj *)lube->foreign(argv[0], SharedBufType))->s;
    size_t off = 0, n = 0; LubeValue err;
    if (!get_size(vm, argv[1], "SharedBuf.read_bytes()", &off, &err) || !get_size(vm, argv[2], "SharedBuf.read_bytes()", &n, &err))
        return err;
    if (off > s->len || n > s->len - off) return lube->error(vm, "SharedBuf.read_bytes() out of bounds");
    LubeValue out = lube->new_bytes(vm, NULL, n);
    unsigned char *dst = lube->bytes_buffer(out);
    copy_out(dst, s->data + off, n);
    A_FENCE();
    return out;
}

FN(m_sb_write_bytes) {
    (void)argc;
    SharedBufS *s = ((SharedBufObj *)lube->foreign(argv[0], SharedBufType))->s;
    size_t off = 0, slen = 0; LubeValue err;
    if (!get_size(vm, argv[1], "SharedBuf.write_bytes()", &off, &err)) return err;
    const unsigned char *src = lube->bytes(argv[2], &slen);
    if (!src) src = (const unsigned char *)lube->str(argv[2], &slen);
    if (!src) return lube->error(vm, "SharedBuf.write_bytes() expects Bytes or str");
    if (off > s->len || slen > s->len - off) return lube->error(vm, "SharedBuf.write_bytes() out of bounds");
    A_FENCE();
    copy_in(s->data + off, src, slen);
    A_FENCE();
    return lube->nothing();
}

static int sb_aligned(LubeVM *vm, SharedBufS *s, LubeValue voff, size_t sz, const char *what, size_t *off_out, LubeValue *err) {
    size_t off = 0;
    if (!get_size(vm, voff, what, &off, err)) return 0;
    if ((off & (sz - 1)) != 0) {
        *err = lube->error(vm, "%s: offset %zu must be %zu-byte aligned", what, off, sz);
        return 0;
    }
    if (off > s->len || sz > s->len - off) {
        *err = lube->error(vm, "%s: offset %zu out of bounds for length %zu", what, off, s->len);
        return 0;
    }
    *off_out = off;
    return 1;
}

FN(m_sb_aload_i64) {
    (void)argc; size_t off = 0; LubeValue err;
    SharedBufS *s = ((SharedBufObj *)lube->foreign(argv[0], SharedBufType))->s;
    if (!sb_aligned(vm, s, argv[1], 8, "SharedBuf.atomic_load_i64()", &off, &err)) return err;
    int64_t *p = (int64_t *)(void *)(s->data + off);
    return lube->sized_int(K_I64, A_LOAD(p), 0);
}
FN(m_sb_astore_i64) {
    (void)argc; size_t off = 0; int64_t v = 0; LubeValue err;
    SharedBufS *s = ((SharedBufObj *)lube->foreign(argv[0], SharedBufType))->s;
    if (!sb_aligned(vm, s, argv[1], 8, "SharedBuf.atomic_store_i64()", &off, &err) ||
        !get_i64(vm, argv[2], "SharedBuf.atomic_store_i64()", &v, &err)) return err;
    int64_t *p = (int64_t *)(void *)(s->data + off);
    A_STORE(p, v);
    return lube->nothing();
}
FN(m_sb_aadd_i64) {
    (void)argc; size_t off = 0; int64_t d = 0; LubeValue err;
    SharedBufS *s = ((SharedBufObj *)lube->foreign(argv[0], SharedBufType))->s;
    if (!sb_aligned(vm, s, argv[1], 8, "SharedBuf.atomic_add_i64()", &off, &err) ||
        !get_i64(vm, argv[2], "SharedBuf.atomic_add_i64()", &d, &err)) return err;
    int64_t *p = (int64_t *)(void *)(s->data + off);
    return lube->sized_int(K_I64, A_ADD(p, d), 0);
}
FN(m_sb_acas_i64) {
    (void)argc; size_t off = 0; int64_t exp = 0, des = 0; LubeValue err;
    SharedBufS *s = ((SharedBufObj *)lube->foreign(argv[0], SharedBufType))->s;
    if (!sb_aligned(vm, s, argv[1], 8, "SharedBuf.atomic_cas_i64()", &off, &err) ||
        !get_i64(vm, argv[2], "SharedBuf.atomic_cas_i64()", &exp, &err) ||
        !get_i64(vm, argv[3], "SharedBuf.atomic_cas_i64()", &des, &err)) return err;
    int64_t *p = (int64_t *)(void *)(s->data + off);
    return lube->boolean(A_CAS(p, &exp, des));
}

FN(m_sb_aload_u32) {
    (void)argc; size_t off = 0; LubeValue err;
    SharedBufS *s = ((SharedBufObj *)lube->foreign(argv[0], SharedBufType))->s;
    if (!sb_aligned(vm, s, argv[1], 4, "SharedBuf.atomic_load_u32()", &off, &err)) return err;
    uint32_t *p = (uint32_t *)(void *)(s->data + off);
    return lube->sized_int(K_U32, 0, A_LOAD(p));
}
FN(m_sb_astore_u32) {
    (void)argc; size_t off = 0; uint64_t v = 0; LubeValue err;
    SharedBufS *s = ((SharedBufObj *)lube->foreign(argv[0], SharedBufType))->s;
    if (!sb_aligned(vm, s, argv[1], 4, "SharedBuf.atomic_store_u32()", &off, &err) ||
        !get_u64(vm, argv[2], "SharedBuf.atomic_store_u32()", &v, &err)) return err;
    if (v > UINT32_MAX) return lube->error(vm, "SharedBuf.atomic_store_u32(): value out of uint32 range");
    uint32_t *p = (uint32_t *)(void *)(s->data + off);
    A_STORE(p, (uint32_t)v);
    return lube->nothing();
}
FN(m_sb_aadd_u32) {
    (void)argc; size_t off = 0; uint64_t d = 0; LubeValue err;
    SharedBufS *s = ((SharedBufObj *)lube->foreign(argv[0], SharedBufType))->s;
    if (!sb_aligned(vm, s, argv[1], 4, "SharedBuf.atomic_add_u32()", &off, &err) ||
        !get_u64(vm, argv[2], "SharedBuf.atomic_add_u32()", &d, &err)) return err;
    if (d > UINT32_MAX) return lube->error(vm, "SharedBuf.atomic_add_u32(): delta out of uint32 range");
    uint32_t *p = (uint32_t *)(void *)(s->data + off);
    return lube->sized_int(K_U32, 0, A_ADD(p, (uint32_t)d));
}

FN(m_sb_ptr) {
    (void)argc;
    NEED_UNSAFE("SharedBuf.ptr()");
    SharedBufS *s = ((SharedBufObj *)lube->foreign(argv[0], SharedBufType))->s;
    return mem_api->make_ptr(vm, s->data, s->len, 0);
}

/* ======================================================================
 * Module utilities
 * ==================================================================== */

FN(f_fence) { (void)vm; (void)argc; (void)argv; A_FENCE(); return lube->nothing(); }
FN(f_yield) {
    (void)vm; (void)argc; (void)argv;
#ifdef _WIN32
    SwitchToThread();
#else
    sched_yield();
#endif
    return lube->nothing();
}

/* ======================================================================
 * Plugin registration
 * ==================================================================== */

LUBE_PLUGIN(sync) {
    lube = api;
    mem_api = (const LubeMemAPI *)api->require(plugin, "mem");
    if (!mem_api) return -1;

    AtomicIntType = api->type(plugin, "AtomicInt", sizeof(AtomicIntObj), ai_release, ai_describe);
    AtomicBoolType = api->type(plugin, "AtomicBool", sizeof(AtomicBoolObj), ab_release, ab_describe);
    MutexType = api->type(plugin, "Mutex", sizeof(MutexObj), mu_release, mu_describe);
    RwLockType = api->type(plugin, "RwLock", sizeof(RwLockObj), rw_release, rw_describe);
    CondVarType = api->type(plugin, "CondVar", sizeof(CondObj), cv_release, cv_describe);
    WaitGroupType = api->type(plugin, "WaitGroup", sizeof(WaitGroupObj), wg_release, wg_describe);
    BarrierType = api->type(plugin, "Barrier", sizeof(BarrierObj), bar_release, bar_describe);
    SharedBufType = api->type(plugin, "SharedBuf", sizeof(SharedBufObj), sb_release, sb_describe);

    /* Every sync primitive is shareable across isolates! */
    api->shareable(AtomicIntType, ai_share, ai_retain_h, ai_shared_release, ai_attach);
    api->shareable(AtomicBoolType, ab_share, ab_retain_h, ab_shared_release, ab_attach);
    api->shareable(MutexType, mu_share, mu_retain_h, mu_shared_release, mu_attach);
    api->shareable(RwLockType, rw_share, rw_retain_h, rw_shared_release, rw_attach);
    api->shareable(CondVarType, cv_share, cv_retain_h, cv_shared_release, cv_attach);
    api->shareable(WaitGroupType, wg_share, wg_retain_h, wg_shared_release, wg_attach);
    api->shareable(BarrierType, bar_share, bar_retain_h, bar_shared_release, bar_attach);
    api->shareable(SharedBufType, sb_share, sb_retain_h, sb_shared_release, sb_attach);

    /* AtomicInt */
    api->constructor(AtomicIntType, ctor_ai, 0, 1);
    api->method(AtomicIntType, "load", m_ai_load, 1, 1);
    api->method(AtomicIntType, "store", m_ai_store, 2, 2);
    api->method(AtomicIntType, "add", m_ai_add, 2, 2);
    api->method(AtomicIntType, "sub", m_ai_sub, 2, 2);
    api->method(AtomicIntType, "swap", m_ai_swap, 2, 2);
    api->method(AtomicIntType, "cas", m_ai_cas, 3, 3);
    api->method(AtomicIntType, "band", m_ai_band, 2, 2);
    api->method(AtomicIntType, "bor", m_ai_bor, 2, 2);
    api->method(AtomicIntType, "bxor", m_ai_bxor, 2, 2);
    api->method(AtomicIntType, "min", m_ai_min, 2, 2);
    api->method(AtomicIntType, "max", m_ai_max, 2, 2);

    /* AtomicBool */
    api->constructor(AtomicBoolType, ctor_ab, 0, 1);
    api->method(AtomicBoolType, "load", m_ab_load, 1, 1);
    api->method(AtomicBoolType, "store", m_ab_store, 2, 2);
    api->method(AtomicBoolType, "swap", m_ab_swap, 2, 2);
    api->method(AtomicBoolType, "cas", m_ab_cas, 3, 3);

    /* Mutex */
    api->constructor(MutexType, ctor_mu, 0, 0);
    api->method(MutexType, "lock", m_mu_lock, 1, 1);
    api->method(MutexType, "try_lock", m_mu_trylock, 1, 1);
    api->method(MutexType, "unlock", m_mu_unlock, 1, 1);
    api->method(MutexType, "with", m_mu_with, 2, 2);

    /* RwLock */
    api->constructor(RwLockType, ctor_rw, 0, 0);
    api->method(RwLockType, "read_lock", m_rw_rlock, 1, 1);
    api->method(RwLockType, "read_unlock", m_rw_runlock, 1, 1);
    api->method(RwLockType, "write_lock", m_rw_wlock, 1, 1);
    api->method(RwLockType, "write_unlock", m_rw_wunlock, 1, 1);
    api->method(RwLockType, "with_read", m_rw_with_read, 2, 2);
    api->method(RwLockType, "with_write", m_rw_with_write, 2, 2);

    /* CondVar */
    api->constructor(CondVarType, ctor_cv, 0, 0);
    api->method(CondVarType, "wait", m_cv_wait, 2, 2);
    api->method(CondVarType, "notify_one", m_cv_one, 1, 1);
    api->method(CondVarType, "notify_all", m_cv_all, 1, 1);

    /* WaitGroup */
    api->constructor(WaitGroupType, ctor_wg, 0, 1);
    api->method(WaitGroupType, "add", m_wg_add, 2, 2);
    api->method(WaitGroupType, "done", m_wg_done, 1, 1);
    api->method(WaitGroupType, "wait", m_wg_wait, 1, 1);

    /* Barrier */
    api->constructor(BarrierType, ctor_bar, 1, 1);
    api->method(BarrierType, "wait", m_bar_wait, 1, 1);

    /* SharedBuf */
    api->constructor(SharedBufType, ctor_sb, 1, 1);
    api->op(SharedBufType, "len", op_sb_len);
    api->op(SharedBufType, "[]", op_sb_get);
    api->op(SharedBufType, "[]=", op_sb_set);
    api->method(SharedBufType, "read_bytes", m_sb_read_bytes, 3, 3);
    api->method(SharedBufType, "write_bytes", m_sb_write_bytes, 3, 3);
    api->method(SharedBufType, "atomic_load_i64", m_sb_aload_i64, 2, 2);
    api->method(SharedBufType, "atomic_store_i64", m_sb_astore_i64, 3, 3);
    api->method(SharedBufType, "atomic_add_i64", m_sb_aadd_i64, 3, 3);
    api->method(SharedBufType, "atomic_cas_i64", m_sb_acas_i64, 4, 4);
    api->method(SharedBufType, "atomic_load_u32", m_sb_aload_u32, 2, 2);
    api->method(SharedBufType, "atomic_store_u32", m_sb_astore_u32, 3, 3);
    api->method(SharedBufType, "atomic_add_u32", m_sb_aadd_u32, 3, 3);
    api->method(SharedBufType, "ptr", m_sb_ptr, 1, 1);

    /* Module functions */
    api->function(plugin, "fence", f_fence, 0, 0);
    api->function(plugin, "yield", f_yield, 0, 0);
    return LUBE_PLUGIN_API;
}
