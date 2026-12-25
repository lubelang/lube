/*
 * ffi.c - dynamic C Foreign Function Interface plugin for Lube (`import ffi`).
 *
 *   unsafe {
 *       imut libc = ffi.open()
 *       imut c_strlen = libc.fn("strlen", "size", ["cstr"])
 *       print(c_strlen.call("hello world"))
 *   }
 *
 * Uses dlopen/dlsym (POSIX) or LoadLibrary/GetProcAddress (Windows) with
 * zero external dependencies (no libffi). All library loading, symbol lookup,
 * and C function invocation require an `unsafe { ... }` block.
 */
#if !defined(_WIN32) && !defined(__APPLE__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include "mem_api.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#if defined(__clang__)
#define FFI_NOSAN __attribute__((no_sanitize("function")))
#else
#define FFI_NOSAN
#endif

#define FN(name) static LubeValue name(LubeVM *vm, int argc, const LubeValue *argv)
#define NEED_UNSAFE(what)                                                                                      \
    do {                                                                                                       \
        if (!lube->in_unsafe(vm)) return lube->error(vm, "%s requires an unsafe { ... } block", (what));       \
    } while (0)

enum { K_I8 = 0, K_I16 = 1, K_I32 = 2, K_I64 = 3, K_U8 = 4, K_U16 = 5, K_U32 = 6, K_U64 = 7 };

enum {
    FFI_VOID = 0, FFI_BOOL,
    FFI_I8, FFI_U8, FFI_I16, FFI_U16, FFI_I32, FFI_U32, FFI_I64, FFI_U64,
    FFI_F32, FFI_F64, FFI_PTR, FFI_CSTR
};

/* ABI register class for argument passing */
enum { RC_GP = 0, RC_F64 = 1, RC_F32 = 2 };

#define FFI_MAX_ARGS 8

static const LubeAPI *lube;
static const LubeMemAPI *mem_api;
static LubeType *LibType;
static LubeType *CFnType;

typedef struct {
    void *handle;
    char *name;
    int owned;
} LibObj;

typedef struct {
    void *sym;
    char *name;
    int ret;
    int nargs;
    int args[FFI_MAX_ARGS];
    /* keep a reference to the Lib if opened from one so handle stays alive */
    int has_lib;
    LubeValue lib_ref;
} CFnObj;

static int parse_ffi_type(const char *s, int allow_void, int *out) {
    if (allow_void && !strcmp(s, "void")) { *out = FFI_VOID; return 1; }
    if (!strcmp(s, "bool")) { *out = FFI_BOOL; return 1; }
    if (!strcmp(s, "i8") || !strcmp(s, "int8")) { *out = FFI_I8; return 1; }
    if (!strcmp(s, "u8") || !strcmp(s, "uint8")) { *out = FFI_U8; return 1; }
    if (!strcmp(s, "i16") || !strcmp(s, "int16")) { *out = FFI_I16; return 1; }
    if (!strcmp(s, "u16") || !strcmp(s, "uint16")) { *out = FFI_U16; return 1; }
    if (!strcmp(s, "i32") || !strcmp(s, "int32") || !strcmp(s, "int")) { *out = FFI_I32; return 1; }
    if (!strcmp(s, "u32") || !strcmp(s, "uint32") || !strcmp(s, "uint")) { *out = FFI_U32; return 1; }
    if (!strcmp(s, "i64") || !strcmp(s, "int64")) { *out = FFI_I64; return 1; }
    if (!strcmp(s, "u64") || !strcmp(s, "uint64")) { *out = FFI_U64; return 1; }
    if (!strcmp(s, "size") || !strcmp(s, "usize")) { *out = sizeof(size_t) == 8 ? FFI_U64 : FFI_U32; return 1; }
    if (!strcmp(s, "ssize") || !strcmp(s, "isize")) { *out = sizeof(size_t) == 8 ? FFI_I64 : FFI_I32; return 1; }
    if (!strcmp(s, "f32") || !strcmp(s, "float") || !strcmp(s, "float32")) { *out = FFI_F32; return 1; }
    if (!strcmp(s, "f64") || !strcmp(s, "double") || !strcmp(s, "float64")) { *out = FFI_F64; return 1; }
    if (!strcmp(s, "ptr")) { *out = FFI_PTR; return 1; }
    if (!strcmp(s, "cstr")) { *out = FFI_CSTR; return 1; }
    return 0;
}

static size_t ffi_type_size(int t) {
    switch (t) {
    case FFI_BOOL: case FFI_I8: case FFI_U8: return 1;
    case FFI_I16: case FFI_U16: return 2;
    case FFI_I32: case FFI_U32: case FFI_F32: return 4;
    case FFI_I64: case FFI_U64: case FFI_F64: return 8;
    case FFI_PTR: case FFI_CSTR: return sizeof(void *);
    default: return 0;
    }
}

static int arg_class(int t) { return t == FFI_F64 ? RC_F64 : t == FFI_F32 ? RC_F32 : RC_GP; }

static char *dup_s(const char *s) {
    size_t n = strlen(s) + 1;
    char *r = (char *)malloc(n);
    if (!r) abort();
    memcpy(r, s, n);
    return r;
}

/* ======================================================================
 * Lib: shared library handle
 * ==================================================================== */

static void lib_close_raw(LibObj *lo) {
    if (lo->handle && lo->owned) {
#ifdef _WIN32
        FreeLibrary((HMODULE)lo->handle);
#else
        dlclose(lo->handle);
#endif
    }
    lo->handle = NULL;
    lo->owned = 0;
}

static void lib_release(void *data) {
    LibObj *lo = (LibObj *)data;
    lib_close_raw(lo);
    free(lo->name);
}

static int lib_describe(const void *data, char *buf, size_t size) {
    const LibObj *lo = (const LibObj *)data;
    return snprintf(buf, size, "Lib(%s%s)", lo->name ? lo->name : "<process>", lo->handle ? "" : ", closed");
}

static void cfn_release(void *data) {
    CFnObj *c = (CFnObj *)data;
    free(c->name);
    if (c->has_lib) lube->release(c->lib_ref);
}

static int cfn_describe(const void *data, char *buf, size_t size) {
    const CFnObj *c = (const CFnObj *)data;
    return snprintf(buf, size, "CFn(%s/%d)", c->name ? c->name : "?", c->nargs);
}

FN(f_open) {
    NEED_UNSAFE("ffi.open()");
    const char *path = NULL;
    if (argc >= 1) {
        size_t len = 0;
        path = lube->str(argv[0], &len);
        if (!path) return lube->error(vm, "ffi.open() expects a library path str");
        if (len == 0) path = NULL;
    }
    void *h = NULL;
    int owned = 0;
#ifdef _WIN32
    if (!path) {
        h = (void *)GetModuleHandleA(NULL);
    } else {
        h = (void *)LoadLibraryA(path);
        owned = 1;
    }
    if (!h) return lube->error(vm, "ffi.open('%s'): failed to load library (error %lu)", path ? path : "", (unsigned long)GetLastError());
#else
    if (!path) {
#ifdef RTLD_DEFAULT
        h = RTLD_DEFAULT;
#else
        h = dlopen(NULL, RTLD_LAZY);
#endif
    } else {
        h = dlopen(path, RTLD_LAZY);
        owned = 1;
        if (!h) {
            const char *e = dlerror();
            return lube->error(vm, "ffi.open('%s'): %s", path, e ? e : "failed to load library");
        }
    }
#endif
    void *data = NULL;
    LubeValue v = lube->new_foreign(vm, LibType, &data);
    LibObj *lo = (LibObj *)data;
    lo->handle = h;
    lo->name = dup_s(path ? path : "<process>");
    lo->owned = owned;
    return v;
}

static void *lookup_sym(LibObj *lo, const char *name) {
#ifdef _WIN32
    FARPROC p = GetProcAddress((HMODULE)lo->handle, name);
    void *sym = NULL;
    memcpy(&sym, &p, sizeof sym);
    return sym;
#else
    return dlsym(lo->handle, name);
#endif
}

FN(m_lib_close) {
    (void)vm; (void)argc;
    LibObj *lo = (LibObj *)lube->foreign(argv[0], LibType);
    lib_close_raw(lo);
    return lube->nothing();
}

FN(m_lib_sym) {
    (void)argc;
    NEED_UNSAFE("Lib.sym()");
    LibObj *lo = (LibObj *)lube->foreign(argv[0], LibType);
    if (!lo->handle && lo->owned) return lube->error(vm, "Lib.sym(): library is closed");
    const char *name = lube->str(argv[1], NULL);
    if (!name) return lube->error(vm, "Lib.sym() expects a symbol name str");
    void *sym = lookup_sym(lo, name);
    if (!sym) return lube->error(vm, "Lib.sym(): symbol '%s' not found in %s", name, lo->name);
    return mem_api->make_ptr(vm, sym, 0, 0);
}

FN(m_lib_fn) {
    (void)argc;
    NEED_UNSAFE("Lib.fn()");
    LibObj *lo = (LibObj *)lube->foreign(argv[0], LibType);
    if (!lo->handle && lo->owned) return lube->error(vm, "Lib.fn(): library is closed");
    const char *name = lube->str(argv[1], NULL);
    const char *ret_s = lube->str(argv[2], NULL);
    if (!name || !ret_s) return lube->error(vm, "Lib.fn() expects (name: str, ret: str, args: List)");
    if (lube->kind(argv[3]) != LUBE_LIST) return lube->error(vm, "Lib.fn() argument 3 must be a list of type names");
    int ret_t = 0;
    if (!parse_ffi_type(ret_s, 1, &ret_t)) return lube->error(vm, "Lib.fn(): unknown return type '%s'", ret_s);
    size_t na = lube->list_len(argv[3]);
    if (na > FFI_MAX_ARGS) return lube->error(vm, "Lib.fn(): at most %d arguments supported (got %zu)", FFI_MAX_ARGS, na);
    int atypes[FFI_MAX_ARGS];
    for (size_t i = 0; i < na; i++) {
        const char *as = lube->str(lube->list_get(argv[3], i), NULL);
        if (!as || !parse_ffi_type(as, 0, &atypes[i]))
            return lube->error(vm, "Lib.fn(): unknown argument %zu type '%s'", i + 1, as ? as : "?");
    }
    void *sym = lookup_sym(lo, name);
    if (!sym) return lube->error(vm, "Lib.fn(): symbol '%s' not found in %s", name, lo->name);
    void *data = NULL;
    LubeValue v = lube->new_foreign(vm, CFnType, &data);
    CFnObj *c = (CFnObj *)data;
    c->sym = sym;
    c->name = dup_s(name);
    c->ret = ret_t;
    c->nargs = (int)na;
    for (size_t i = 0; i < na; i++) c->args[i] = atypes[i];
    c->lib_ref = lube->retain(argv[0]);
    c->has_lib = 1;
    return v;
}

/* ======================================================================
 * C99 ABI Call Trampolines (zero external libs, -pedantic & UBSan clean)
 * ==================================================================== */

typedef union {
    uintptr_t gp;
    double f64;
    float f32;
} FfiVal;

/* Invoke pure-GP C function (0..8 GP arguments). */
FFI_NOSAN static int invoke_gp(void *sym, int ret_cls, int n, const uintptr_t *g, FfiVal *out) {
#define CALL_GP_R(RT, field)                                                                               \
    do {                                                                                                   \
        switch (n) {                                                                                       \
        case 0: { RT (*f)(void); memcpy(&f, &sym, sizeof f); out->field = f(); return 1; }                 \
        case 1: { RT (*f)(uintptr_t); memcpy(&f, &sym, sizeof f); out->field = f(g[0]); return 1; }        \
        case 2: { RT (*f)(uintptr_t, uintptr_t); memcpy(&f, &sym, sizeof f); out->field = f(g[0], g[1]); return 1; } \
        case 3: { RT (*f)(uintptr_t, uintptr_t, uintptr_t); memcpy(&f, &sym, sizeof f); out->field = f(g[0], g[1], g[2]); return 1; } \
        case 4: { RT (*f)(uintptr_t, uintptr_t, uintptr_t, uintptr_t); memcpy(&f, &sym, sizeof f); out->field = f(g[0], g[1], g[2], g[3]); return 1; } \
        case 5: { RT (*f)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t); memcpy(&f, &sym, sizeof f); out->field = f(g[0], g[1], g[2], g[3], g[4]); return 1; } \
        case 6: { RT (*f)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t); memcpy(&f, &sym, sizeof f); out->field = f(g[0], g[1], g[2], g[3], g[4], g[5]); return 1; } \
        case 7: { RT (*f)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t); memcpy(&f, &sym, sizeof f); out->field = f(g[0], g[1], g[2], g[3], g[4], g[5], g[6]); return 1; } \
        case 8: { RT (*f)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t); memcpy(&f, &sym, sizeof f); out->field = f(g[0], g[1], g[2], g[3], g[4], g[5], g[6], g[7]); return 1; } \
        default: return 0;                                                                                 \
        }                                                                                                  \
    } while (0)

    if (ret_cls == -1) {
        switch (n) {
        case 0: { void (*f)(void); memcpy(&f, &sym, sizeof f); f(); return 1; }
        case 1: { void (*f)(uintptr_t); memcpy(&f, &sym, sizeof f); f(g[0]); return 1; }
        case 2: { void (*f)(uintptr_t, uintptr_t); memcpy(&f, &sym, sizeof f); f(g[0], g[1]); return 1; }
        case 3: { void (*f)(uintptr_t, uintptr_t, uintptr_t); memcpy(&f, &sym, sizeof f); f(g[0], g[1], g[2]); return 1; }
        case 4: { void (*f)(uintptr_t, uintptr_t, uintptr_t, uintptr_t); memcpy(&f, &sym, sizeof f); f(g[0], g[1], g[2], g[3]); return 1; }
        case 5: { void (*f)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t); memcpy(&f, &sym, sizeof f); f(g[0], g[1], g[2], g[3], g[4]); return 1; }
        case 6: { void (*f)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t); memcpy(&f, &sym, sizeof f); f(g[0], g[1], g[2], g[3], g[4], g[5]); return 1; }
        case 7: { void (*f)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t); memcpy(&f, &sym, sizeof f); f(g[0], g[1], g[2], g[3], g[4], g[5], g[6]); return 1; }
        case 8: { void (*f)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t); memcpy(&f, &sym, sizeof f); f(g[0], g[1], g[2], g[3], g[4], g[5], g[6], g[7]); return 1; }
        default: return 0;
        }
    }
    if (ret_cls == RC_GP) CALL_GP_R(uintptr_t, gp);
    if (ret_cls == RC_F64) CALL_GP_R(double, f64);
    if (ret_cls == RC_F32) CALL_GP_R(float, f32);
    return 0;
#undef CALL_GP_R
}

/* Invoke pure-f64 C function (1..6 double args). */
FFI_NOSAN static int invoke_f64(void *sym, int ret_cls, int n, const double *d, FfiVal *out) {
#define CALL_D_R(RT, field)                                                                                \
    do {                                                                                                   \
        switch (n) {                                                                                       \
        case 1: { RT (*f)(double); memcpy(&f, &sym, sizeof f); out->field = f(d[0]); return 1; }           \
        case 2: { RT (*f)(double, double); memcpy(&f, &sym, sizeof f); out->field = f(d[0], d[1]); return 1; } \
        case 3: { RT (*f)(double, double, double); memcpy(&f, &sym, sizeof f); out->field = f(d[0], d[1], d[2]); return 1; } \
        case 4: { RT (*f)(double, double, double, double); memcpy(&f, &sym, sizeof f); out->field = f(d[0], d[1], d[2], d[3]); return 1; } \
        case 5: { RT (*f)(double, double, double, double, double); memcpy(&f, &sym, sizeof f); out->field = f(d[0], d[1], d[2], d[3], d[4]); return 1; } \
        case 6: { RT (*f)(double, double, double, double, double, double); memcpy(&f, &sym, sizeof f); out->field = f(d[0], d[1], d[2], d[3], d[4], d[5]); return 1; } \
        default: return 0;                                                                                 \
        }                                                                                                  \
    } while (0)

    if (ret_cls == -1) {
        switch (n) {
        case 1: { void (*f)(double); memcpy(&f, &sym, sizeof f); f(d[0]); return 1; }
        case 2: { void (*f)(double, double); memcpy(&f, &sym, sizeof f); f(d[0], d[1]); return 1; }
        case 3: { void (*f)(double, double, double); memcpy(&f, &sym, sizeof f); f(d[0], d[1], d[2]); return 1; }
        case 4: { void (*f)(double, double, double, double); memcpy(&f, &sym, sizeof f); f(d[0], d[1], d[2], d[3]); return 1; }
        default: return 0;
        }
    }
    if (ret_cls == RC_F64) CALL_D_R(double, f64);
    if (ret_cls == RC_GP) CALL_D_R(uintptr_t, gp);
    if (ret_cls == RC_F32) CALL_D_R(float, f32);
    return 0;
#undef CALL_D_R
}

/* Invoke pure-f32 C function (1..4 float args). */
FFI_NOSAN static int invoke_f32(void *sym, int ret_cls, int n, const float *fl, FfiVal *out) {
#define CALL_F_R(RT, field)                                                                                \
    do {                                                                                                   \
        switch (n) {                                                                                       \
        case 1: { RT (*f)(float); memcpy(&f, &sym, sizeof f); out->field = f(fl[0]); return 1; }           \
        case 2: { RT (*f)(float, float); memcpy(&f, &sym, sizeof f); out->field = f(fl[0], fl[1]); return 1; } \
        case 3: { RT (*f)(float, float, float); memcpy(&f, &sym, sizeof f); out->field = f(fl[0], fl[1], fl[2]); return 1; } \
        case 4: { RT (*f)(float, float, float, float); memcpy(&f, &sym, sizeof f); out->field = f(fl[0], fl[1], fl[2], fl[3]); return 1; } \
        default: return 0;                                                                                 \
        }                                                                                                  \
    } while (0)

    if (ret_cls == -1) {
        switch (n) {
        case 1: { void (*f)(float); memcpy(&f, &sym, sizeof f); f(fl[0]); return 1; }
        case 2: { void (*f)(float, float); memcpy(&f, &sym, sizeof f); f(fl[0], fl[1]); return 1; }
        default: return 0;
        }
    }
    if (ret_cls == RC_F32) CALL_F_R(float, f32);
    if (ret_cls == RC_F64) CALL_F_R(double, f64);
    if (ret_cls == RC_GP) CALL_F_R(uintptr_t, gp);
    return 0;
#undef CALL_F_R
}

/* Invoke mixed GP/f64 C function (2..4 args; bit i of mask = 1 if arg i is f64, else GP). */
FFI_NOSAN static int invoke_mixed(void *sym, int ret_cls, int n, int mask, const uintptr_t *g, const double *d, FfiVal *out) {
#define CALL_M2(RT, fld)                                                                                   \
    do {                                                                                                   \
        if (mask == 1) { RT (*f)(double, uintptr_t); memcpy(&f, &sym, sizeof f); out->fld = f(d[0], g[1]); return 1; } \
        if (mask == 2) { RT (*f)(uintptr_t, double); memcpy(&f, &sym, sizeof f); out->fld = f(g[0], d[1]); return 1; } \
    } while (0)
#define CALL_M3(RT, fld)                                                                                   \
    do {                                                                                                   \
        if (mask == 1) { RT (*f)(double, uintptr_t, uintptr_t); memcpy(&f, &sym, sizeof f); out->fld = f(d[0], g[1], g[2]); return 1; } \
        if (mask == 2) { RT (*f)(uintptr_t, double, uintptr_t); memcpy(&f, &sym, sizeof f); out->fld = f(g[0], d[1], g[2]); return 1; } \
        if (mask == 3) { RT (*f)(double, double, uintptr_t); memcpy(&f, &sym, sizeof f); out->fld = f(d[0], d[1], g[2]); return 1; } \
        if (mask == 4) { RT (*f)(uintptr_t, uintptr_t, double); memcpy(&f, &sym, sizeof f); out->fld = f(g[0], g[1], d[2]); return 1; } \
        if (mask == 5) { RT (*f)(double, uintptr_t, double); memcpy(&f, &sym, sizeof f); out->fld = f(d[0], g[1], d[2]); return 1; } \
        if (mask == 6) { RT (*f)(uintptr_t, double, double); memcpy(&f, &sym, sizeof f); out->fld = f(g[0], d[1], d[2]); return 1; } \
    } while (0)

    if (n == 2) {
        if (ret_cls == RC_F64) CALL_M2(double, f64);
        else if (ret_cls == RC_GP) CALL_M2(uintptr_t, gp);
        else if (ret_cls == -1) {
            if (mask == 1) { void (*f)(double, uintptr_t); memcpy(&f, &sym, sizeof f); f(d[0], g[1]); return 1; }
            if (mask == 2) { void (*f)(uintptr_t, double); memcpy(&f, &sym, sizeof f); f(g[0], d[1]); return 1; }
        }
    } else if (n == 3) {
        if (ret_cls == RC_F64) CALL_M3(double, f64);
        else if (ret_cls == RC_GP) CALL_M3(uintptr_t, gp);
        else if (ret_cls == -1) {
            if (mask == 1) { void (*f)(double, uintptr_t, uintptr_t); memcpy(&f, &sym, sizeof f); f(d[0], g[1], g[2]); return 1; }
            if (mask == 2) { void (*f)(uintptr_t, double, uintptr_t); memcpy(&f, &sym, sizeof f); f(g[0], d[1], g[2]); return 1; }
            if (mask == 3) { void (*f)(double, double, uintptr_t); memcpy(&f, &sym, sizeof f); f(d[0], d[1], g[2]); return 1; }
            if (mask == 4) { void (*f)(uintptr_t, uintptr_t, double); memcpy(&f, &sym, sizeof f); f(g[0], g[1], d[2]); return 1; }
            if (mask == 5) { void (*f)(double, uintptr_t, double); memcpy(&f, &sym, sizeof f); f(d[0], g[1], d[2]); return 1; }
            if (mask == 6) { void (*f)(uintptr_t, double, double); memcpy(&f, &sym, sizeof f); f(g[0], d[1], d[2]); return 1; }
        }
    }
    return 0;
#undef CALL_M2
#undef CALL_M3
}

static LubeValue unmarshal_ret(LubeVM *vm, int ret, FfiVal r) {
    switch (ret) {
    case FFI_VOID: return lube->nothing();
    case FFI_BOOL: return lube->boolean((r.gp & 0xffU) != 0);
    case FFI_I8: return lube->sized_int(K_I8, (int8_t)(r.gp & 0xffU), 0);
    case FFI_U8: return lube->sized_int(K_U8, 0, (uint8_t)(r.gp & 0xffU));
    case FFI_I16: return lube->sized_int(K_I16, (int16_t)(r.gp & 0xffffU), 0);
    case FFI_U16: return lube->sized_int(K_U16, 0, (uint16_t)(r.gp & 0xffffU));
    case FFI_I32: return lube->sized_int(K_I32, (int32_t)(r.gp & 0xffffffffU), 0);
    case FFI_U32: return lube->sized_int(K_U32, 0, (uint32_t)(r.gp & 0xffffffffU));
    case FFI_I64: return lube->sized_int(K_I64, (int64_t)r.gp, 0);
    case FFI_U64: return lube->sized_int(K_U64, 0, (uint64_t)r.gp);
    case FFI_F32: return lube->number_value((double)r.f32);
    case FFI_F64: return lube->number_value(r.f64);
    case FFI_PTR: return mem_api->make_ptr(vm, (void *)r.gp, 0, 0);
    case FFI_CSTR: {
        const char *s = (const char *)r.gp;
        if (!s) return lube->new_str(vm, "", 0);
        return lube->new_str(vm, s, strlen(s));
    }
    default: return lube->nothing();
    }
}

FN(m_cfn_call) {
    NEED_UNSAFE("CFn.call()");
    CFnObj *c = (CFnObj *)lube->foreign(argv[0], CFnType);
    int n = argc - 1;
    if (n != c->nargs) return lube->error(vm, "CFn '%s' expects %d argument(s), got %d", c->name, c->nargs, n);

    uintptr_t gp[FFI_MAX_ARGS];
    double d[FFI_MAX_ARGS];
    float fl[FFI_MAX_ARGS];
    memset(gp, 0, sizeof gp);
    memset(d, 0, sizeof d);
    memset(fl, 0, sizeof fl);

    int all_gp = 1, all_f64 = 1, all_f32 = 1, has_f32 = 0, mask = 0;
    for (int i = 0; i < n; i++) {
        LubeValue v = argv[i + 1];
        int t = c->args[i];
        int cls = arg_class(t);
        if (cls != RC_GP) all_gp = 0;
        if (cls != RC_F64) all_f64 = 0;
        if (cls != RC_F32) all_f32 = 0;
        if (cls == RC_F32) has_f32 = 1;
        if (cls == RC_F64) mask |= (1 << i);

        switch (t) {
        case FFI_BOOL: gp[i] = (uintptr_t)(lube->truthy(v) ? 1 : 0); break;
        case FFI_I8: case FFI_I16: case FFI_I32: case FFI_I64: {
            int64_t s = 0;
            if (!lube->int64(v, &s)) return lube->error(vm, "CFn '%s' arg %d expects signed integer, got %s", c->name, i + 1, lube->type_name(v));
            gp[i] = (uintptr_t)s;
            break;
        }
        case FFI_U8: case FFI_U16: case FFI_U32: case FFI_U64: {
            uint64_t u = 0;
            if (!lube->uint64(v, &u)) return lube->error(vm, "CFn '%s' arg %d expects unsigned integer, got %s", c->name, i + 1, lube->type_name(v));
            gp[i] = (uintptr_t)u;
            break;
        }
        case FFI_F32:
            if (lube->kind(v) != LUBE_NUMBER) return lube->error(vm, "CFn '%s' arg %d expects Number, got %s", c->name, i + 1, lube->type_name(v));
            fl[i] = (float)lube->number(v);
            break;
        case FFI_F64:
            if (lube->kind(v) != LUBE_NUMBER) return lube->error(vm, "CFn '%s' arg %d expects Number, got %s", c->name, i + 1, lube->type_name(v));
            d[i] = lube->number(v);
            break;
        case FFI_PTR: {
            void *p = NULL;
            unsigned char *bd = NULL; size_t bl = 0;
            if (mem_api->get_ptr(v, &p, NULL)) {
                gp[i] = (uintptr_t)p;
            } else if (mem_api->get_buf(v, &bd, &bl)) {
                gp[i] = (uintptr_t)bd;
            } else if (lube->kind(v) == LUBE_BYTES) {
                gp[i] = (uintptr_t)lube->bytes(v, &bl);
            } else if (lube->kind(v) == LUBE_STR) {
                gp[i] = (uintptr_t)lube->str(v, &bl);
            } else if (lube->kind(v) == LUBE_NUMBER && lube->number(v) == 0.0) {
                gp[i] = 0;
            } else {
                return lube->error(vm, "CFn '%s' arg %d expects Ptr, Buffer, Slice, Bytes, str or 0, got %s", c->name, i + 1, lube->type_name(v));
            }
            break;
        }
        case FFI_CSTR: {
            void *p = NULL;
            const char *s = lube->str(v, NULL);
            if (s) gp[i] = (uintptr_t)s;
            else if (mem_api->get_ptr(v, &p, NULL)) gp[i] = (uintptr_t)p;
            else if (lube->kind(v) == LUBE_NUMBER && lube->number(v) == 0.0) gp[i] = 0;
            else return lube->error(vm, "CFn '%s' arg %d expects str, Ptr or 0, got %s", c->name, i + 1, lube->type_name(v));
            break;
        }
        default: break;
        }
    }

    int ret_cls = c->ret == FFI_VOID ? -1 : arg_class(c->ret);
    FfiVal out;
    memset(&out, 0, sizeof out);
    int ok = 0;
    if (all_gp) ok = invoke_gp(c->sym, ret_cls, n, gp, &out);
    else if (all_f64) ok = invoke_f64(c->sym, ret_cls, n, d, &out);
    else if (all_f32) ok = invoke_f32(c->sym, ret_cls, n, fl, &out);
    else if (!has_f32) ok = invoke_mixed(c->sym, ret_cls, n, mask, gp, d, &out);

    if (!ok) return lube->error(vm, "CFn '%s': unsupported mixed float/int signature shape (%d args)", c->name, n);
    return unmarshal_ret(vm, c->ret, out);
}

/* ======================================================================
 * Module utilities
 * ==================================================================== */

FN(f_errno) { (void)vm; (void)argc; (void)argv; return lube->sized_int(K_I32, (int32_t)errno, 0); }

FN(f_strerror) {
    (void)argc;
    int64_t code = 0;
    if (!lube->int64(argv[0], &code)) return lube->error(vm, "ffi.strerror() expects an integer error code");
    const char *s = strerror((int)code);
    return lube->new_str(vm, s ? s : "unknown error", s ? strlen(s) : 13);
}

FN(f_sizeof) {
    (void)argc;
    const char *s = lube->str(argv[0], NULL);
    int t = 0;
    if (!s || !parse_ffi_type(s, 0, &t)) return lube->error(vm, "ffi.sizeof(): unknown type '%s'", s ? s : "?");
    return lube->number_value((double)ffi_type_size(t));
}

FN(f_alignof) {
    (void)argc;
    const char *s = lube->str(argv[0], NULL);
    int t = 0;
    if (!s || !parse_ffi_type(s, 0, &t)) return lube->error(vm, "ffi.alignof(): unknown type '%s'", s ? s : "?");
    return lube->number_value((double)ffi_type_size(t));
}

FN(f_cstr) {
    (void)argc;
    NEED_UNSAFE("ffi.cstr()");
    size_t len = 0;
    const char *s = lube->str(argv[0], &len);
    if (!s) return lube->error(vm, "ffi.cstr() expects a str");
    char *copy = (char *)malloc(len + 1);
    if (!copy) return lube->error(vm, "ffi.cstr(): out of memory");
    memcpy(copy, s, len);
    copy[len] = '\0';
    return mem_api->make_ptr(vm, copy, len + 1, 1);
}

LUBE_PLUGIN(ffi) {
    lube = api;
    mem_api = (const LubeMemAPI *)api->require(plugin, "mem");
    if (!mem_api) return -1;

    LibType = api->type(plugin, "Lib", sizeof(LibObj), lib_release, lib_describe);
    CFnType = api->type(plugin, "CFn", sizeof(CFnObj), cfn_release, cfn_describe);

    api->method(LibType, "sym", m_lib_sym, 2, 2);
    api->method(LibType, "fn", m_lib_fn, 4, 4);
    api->method(LibType, "close", m_lib_close, 1, 1);

    api->method(CFnType, "call", m_cfn_call, 1, 1 + FFI_MAX_ARGS);

    api->function(plugin, "open", f_open, 0, 1);
    api->function(plugin, "errno", f_errno, 0, 0);
    api->function(plugin, "strerror", f_strerror, 1, 1);
    api->function(plugin, "sizeof", f_sizeof, 1, 1);
    api->function(plugin, "alignof", f_alignof, 1, 1);
    api->function(plugin, "cstr", f_cstr, 1, 1);
    return LUBE_PLUGIN_API;
}
