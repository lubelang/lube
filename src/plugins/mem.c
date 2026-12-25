/*
 * mem.c - systems-level memory plugin for Lube:
 *   - Ptr:        raw pointers (alloc/calloc/realloc/free, offset, typed read/write, copy/move/set/cmp) -- requires `unsafe`
 *   - Buffer:     safe zero-copy mutable byte buffer (refcounted, bounds-checked, typed get/set, slicing)
 *   - Slice:      safe zero-copy view over a Buffer or Arena (generation-checked for Arena.reset())
 *   - Arena:      fast deterministic bump allocator (safe generation-checked slices, unsafe raw Ptr)
 *   - Struct:     fixed-layout C-compatible structs (natural alignment or packed, pack/unpack, zero-copy StructView)
 */
#if !defined(_WIN32) && !defined(__APPLE__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "mem_api.h"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <unistd.h>
#endif

#define FN(name) static LubeValue name(LubeVM *vm, int argc, const LubeValue *argv)
#define FNAME (__func__ + 2)

/* Sized integer kind constants matching lube.h IntKind */
enum { K_I8 = 0, K_I16 = 1, K_I32 = 2, K_I64 = 3, K_U8 = 4, K_U16 = 5, K_U32 = 6, K_U64 = 7 };

static const LubeAPI *lube;
static LubeType *PtrType;
static LubeType *BufType;
static LubeType *SliceType;
static LubeType *ArenaType;
static LubeType *StructType;
static LubeType *ViewType;

#define NEED_UNSAFE(what)                                                                                      \
    do {                                                                                                       \
        if (!lube->in_unsafe(vm)) return lube->error(vm, "%s requires an unsafe { ... } block", (what));       \
    } while (0)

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
        *err = lube->error(vm, "%s expects a whole 64-bit signed integer, got %s", what, lube->type_name(v));
        return 0;
    }
    return 1;
}

static int get_u64(LubeVM *vm, LubeValue v, const char *what, uint64_t *out, LubeValue *err) {
    if (!lube->uint64(v, out)) {
        *err = lube->error(vm, "%s expects a whole 64-bit unsigned integer, got %s", what, lube->type_name(v));
        return 0;
    }
    return 1;
}

static int is_little_endian(void) {
    uint16_t x = 1;
    unsigned char b[2];
    memcpy(b, &x, 2);
    return b[0] == 1;
}

static uint16_t bswap16(uint16_t x) { return (uint16_t)((x >> 8) | (x << 8)); }
static uint32_t bswap32(uint32_t x) {
    return ((x & 0xffU) << 24) | ((x & 0xff00U) << 8) | ((x >> 8) & 0xff00U) | ((x >> 24) & 0xffU);
}
static uint64_t bswap64(uint64_t x) {
    return ((x & 0xffULL) << 56) | ((x & 0xff00ULL) << 40) | ((x & 0xff0000ULL) << 24) |
           ((x & 0xff000000ULL) << 8) | ((x >> 8) & 0xff000000ULL) | ((x >> 24) & 0xff0000ULL) |
           ((x >> 40) & 0xff00ULL) | ((x >> 56) & 0xffULL);
}

/* ======================================================================
 * Ptr: raw memory pointer
 * ==================================================================== */

typedef struct {
    void *addr;
    size_t len;    /* hint size if allocated by mem.alloc/calloc, else 0 */
    int owned;     /* 1 if heap-allocated via mem.alloc/calloc/realloc */
} PtrObj;

static LubeValue make_ptr_val(LubeVM *vm, void *addr, size_t len, int owned) {
    void *data = NULL;
    LubeValue v = lube->new_foreign(vm, PtrType, &data);
    PtrObj *p = (PtrObj *)data;
    p->addr = addr;
    p->len = len;
    p->owned = owned;
    return v;
}

static int ptr_describe(const void *data, char *buf, size_t size) {
    const PtrObj *p = (const PtrObj *)data;
    if (!p->addr) return snprintf(buf, size, "Ptr(null)");
    return snprintf(buf, size, "Ptr(0x%llx)", (unsigned long long)(uintptr_t)p->addr);
}

static PtrObj *as_ptr(LubeValue v) { return (PtrObj *)lube->foreign(v, PtrType); }

static int ptr_check_rw(LubeVM *vm, const PtrObj *p, const char *what, int64_t off, unsigned char **out, LubeValue *err) {
    if (!lube->in_unsafe(vm)) {
        *err = lube->error(vm, "%s requires an unsafe { ... } block", what);
        return 0;
    }
    if (!p->addr) {
        *err = lube->error(vm, "%s: null pointer dereference", what);
        return 0;
    }
    *out = (unsigned char *)p->addr + off;
    return 1;
}

FN(f_ptr_size) { (void)vm; (void)argc; (void)argv; return lube->number_value((double)sizeof(void *)); }

FN(f_page_size) {
    (void)vm; (void)argc; (void)argv;
#ifdef _WIN32
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return lube->number_value((double)si.dwPageSize);
#else
    long ps = sysconf(_SC_PAGESIZE);
    return lube->number_value((double)(ps > 0 ? ps : 4096));
#endif
}

FN(f_endian) {
    (void)argc; (void)argv;
    return is_little_endian() ? lube->new_str(vm, "little", 6) : lube->new_str(vm, "big", 3);
}

FN(f_null) { (void)argc; (void)argv; return make_ptr_val(vm, NULL, 0, 0); }

FN(f_alloc) {
    (void)argc;
    NEED_UNSAFE("mem.alloc()");
    size_t n = 0; LubeValue err;
    if (!get_size(vm, argv[0], "mem.alloc()", &n, &err)) return err;
    void *p = malloc(n ? n : 1);
    if (!p) return lube->error(vm, "mem.alloc(): out of memory (%zu bytes)", n);
    return make_ptr_val(vm, p, n, 1);
}

FN(f_calloc) {
    (void)argc;
    NEED_UNSAFE("mem.calloc()");
    size_t count = 0, esz = 0; LubeValue err;
    if (!get_size(vm, argv[0], "mem.calloc()", &count, &err) || !get_size(vm, argv[1], "mem.calloc()", &esz, &err))
        return err;
    if (esz && count > SIZE_MAX / esz) return lube->error(vm, "mem.calloc(): size overflow");
    void *p = calloc(count ? count : 1, esz ? esz : 1);
    if (!p) return lube->error(vm, "mem.calloc(): out of memory");
    return make_ptr_val(vm, p, count * esz, 1);
}

FN(f_realloc) {
    (void)argc;
    NEED_UNSAFE("mem.realloc()");
    PtrObj *p = as_ptr(argv[0]);
    if (!p) return lube->error(vm, "mem.realloc() expects a Ptr as argument 1, got %s", lube->type_name(argv[0]));
    if (p->addr && !p->owned) return lube->error(vm, "mem.realloc(): pointer was not allocated with mem.alloc()");
    size_t n = 0; LubeValue err;
    if (!get_size(vm, argv[1], "mem.realloc()", &n, &err)) return err;
    void *np = realloc(p->addr, n ? n : 1);
    if (!np) return lube->error(vm, "mem.realloc(): out of memory (%zu bytes)", n);
    p->addr = NULL;
    p->len = 0;
    p->owned = 0;
    return make_ptr_val(vm, np, n, 1);
}

FN(f_from_addr) {
    (void)argc;
    NEED_UNSAFE("mem.from_addr()");
    uint64_t u = 0; LubeValue err;
    if (!get_u64(vm, argv[0], "mem.from_addr()", &u, &err)) return err;
    return make_ptr_val(vm, (void *)(uintptr_t)u, 0, 0);
}

FN(m_ptr_free) {
    (void)argc;
    NEED_UNSAFE("Ptr.free()");
    PtrObj *p = as_ptr(argv[0]);
    if (!p->addr) return lube->error(vm, "Ptr.free(): pointer is null or already freed");
    if (!p->owned) return lube->error(vm, "Ptr.free(): pointer is not owned (borrowed or arena pointer)");
    free(p->addr);
    p->addr = NULL;
    p->len = 0;
    p->owned = 0;
    return lube->nothing();
}

FN(m_ptr_is_null) { (void)vm; (void)argc; return lube->boolean(as_ptr(argv[0])->addr == NULL); }

FN(m_ptr_addr) {
    (void)vm; (void)argc;
    return lube->sized_int(K_U64, 0, (uint64_t)(uintptr_t)as_ptr(argv[0])->addr);
}

FN(m_ptr_offset) {
    (void)argc;
    NEED_UNSAFE("Ptr.offset()");
    PtrObj *p = as_ptr(argv[0]);
    if (!p->addr) return lube->error(vm, "Ptr.offset(): cannot offset a null pointer");
    int64_t off = 0; LubeValue err;
    if (!get_i64(vm, argv[1], "Ptr.offset()", &off, &err)) return err;
    return make_ptr_val(vm, (unsigned char *)p->addr + off, 0, 0);
}

FN(m_ptr_diff) {
    (void)argc;
    NEED_UNSAFE("Ptr.diff()");
    PtrObj *a = as_ptr(argv[0]), *b = as_ptr(argv[1]);
    if (!b) return lube->error(vm, "Ptr.diff() expects a Ptr, got %s", lube->type_name(argv[1]));
    intptr_t d = (intptr_t)((uintptr_t)a->addr - (uintptr_t)b->addr);
    return lube->sized_int(K_I64, (int64_t)d, 0);
}

FN(op_ptr_add) {
    (void)argc;
    PtrObj *p = as_ptr(argv[0]);
    LubeValue nval = argv[1];
    if (!p) { p = as_ptr(argv[1]); nval = argv[0]; }
    NEED_UNSAFE("Ptr + offset");
    if (!p->addr) return lube->error(vm, "Ptr + offset: null pointer");
    int64_t off = 0; LubeValue err;
    if (!get_i64(vm, nval, "Ptr + offset", &off, &err)) return err;
    return make_ptr_val(vm, (unsigned char *)p->addr + off, 0, 0);
}

FN(op_ptr_sub) {
    (void)argc;
    PtrObj *a = as_ptr(argv[0]);
    if (!a) return lube->error(vm, "cannot subtract Ptr from %s", lube->type_name(argv[0]));
    NEED_UNSAFE("Ptr - offset");
    PtrObj *b = as_ptr(argv[1]);
    if (b) {
        intptr_t d = (intptr_t)((uintptr_t)a->addr - (uintptr_t)b->addr);
        return lube->sized_int(K_I64, (int64_t)d, 0);
    }
    if (!a->addr) return lube->error(vm, "Ptr - offset: null pointer");
    int64_t off = 0; LubeValue err;
    if (!get_i64(vm, argv[1], "Ptr - offset", &off, &err)) return err;
    return make_ptr_val(vm, (unsigned char *)a->addr - off, 0, 0);
}

FN(op_ptr_eq) {
    (void)vm; (void)argc;
    PtrObj *a = as_ptr(argv[0]), *b = as_ptr(argv[1]);
    return lube->boolean(a && b && a->addr == b->addr);
}

FN(op_ptr_ne) {
    (void)vm; (void)argc;
    PtrObj *a = as_ptr(argv[0]), *b = as_ptr(argv[1]);
    return lube->boolean(!a || !b || a->addr != b->addr);
}

/* Generic typed scalar load/store at raw pointer address (alignment-safe via memcpy). */
static LubeValue raw_load(LubeVM *vm, const unsigned char *p, int kind, int be) {
    int swap = be ? is_little_endian() : !is_little_endian();
    switch (kind) {
    case K_I8: { int8_t x; memcpy(&x, p, 1); return lube->sized_int(K_I8, x, 0); }
    case K_U8: { uint8_t x; memcpy(&x, p, 1); return lube->sized_int(K_U8, 0, x); }
    case K_I16: { uint16_t u; memcpy(&u, p, 2); if (swap) u = bswap16(u); int16_t x; memcpy(&x, &u, 2); return lube->sized_int(K_I16, x, 0); }
    case K_U16: { uint16_t u; memcpy(&u, p, 2); if (swap) u = bswap16(u); return lube->sized_int(K_U16, 0, u); }
    case K_I32: { uint32_t u; memcpy(&u, p, 4); if (swap) u = bswap32(u); int32_t x; memcpy(&x, &u, 4); return lube->sized_int(K_I32, x, 0); }
    case K_U32: { uint32_t u; memcpy(&u, p, 4); if (swap) u = bswap32(u); return lube->sized_int(K_U32, 0, u); }
    case K_I64: { uint64_t u; memcpy(&u, p, 8); if (swap) u = bswap64(u); int64_t x; memcpy(&x, &u, 8); return lube->sized_int(K_I64, x, 0); }
    case K_U64: { uint64_t u; memcpy(&u, p, 8); if (swap) u = bswap64(u); return lube->sized_int(K_U64, 0, u); }
    case 8: { uint32_t u; memcpy(&u, p, 4); if (swap) u = bswap32(u); float f; memcpy(&f, &u, 4); return lube->number_value((double)f); }
    case 9: { uint64_t u; memcpy(&u, p, 8); if (swap) u = bswap64(u); double d; memcpy(&d, &u, 8); return lube->number_value(d); }
    default: { void *q; memcpy(&q, p, sizeof q); return make_ptr_val(vm, q, 0, 0); }
    }
}

static int raw_store(LubeVM *vm, unsigned char *p, int kind, LubeValue v, int be, const char *what, LubeValue *err) {
    int swap = be ? is_little_endian() : !is_little_endian();
    switch (kind) {
    case K_I8: {
        int64_t s;
        if (!get_i64(vm, v, what, &s, err)) return 0;
        if (s < INT8_MIN || s > INT8_MAX) { *err = lube->error(vm, "%s: value out of int8 range", what); return 0; }
        int8_t x = (int8_t)s; memcpy(p, &x, 1); return 1;
    }
    case K_U8: {
        uint64_t u;
        if (!get_u64(vm, v, what, &u, err)) return 0;
        if (u > UINT8_MAX) { *err = lube->error(vm, "%s: value out of uint8 range", what); return 0; }
        uint8_t x = (uint8_t)u; memcpy(p, &x, 1); return 1;
    }
    case K_I16: {
        int64_t s;
        if (!get_i64(vm, v, what, &s, err)) return 0;
        if (s < INT16_MIN || s > INT16_MAX) { *err = lube->error(vm, "%s: value out of int16 range", what); return 0; }
        int16_t x = (int16_t)s; uint16_t u; memcpy(&u, &x, 2); if (swap) u = bswap16(u); memcpy(p, &u, 2); return 1;
    }
    case K_U16: {
        uint64_t u;
        if (!get_u64(vm, v, what, &u, err)) return 0;
        if (u > UINT16_MAX) { *err = lube->error(vm, "%s: value out of uint16 range", what); return 0; }
        uint16_t x = (uint16_t)u; if (swap) x = bswap16(x); memcpy(p, &x, 2); return 1;
    }
    case K_I32: {
        int64_t s;
        if (!get_i64(vm, v, what, &s, err)) return 0;
        if (s < INT32_MIN || s > INT32_MAX) { *err = lube->error(vm, "%s: value out of int32 range", what); return 0; }
        int32_t x = (int32_t)s; uint32_t u; memcpy(&u, &x, 4); if (swap) u = bswap32(u); memcpy(p, &u, 4); return 1;
    }
    case K_U32: {
        uint64_t u;
        if (!get_u64(vm, v, what, &u, err)) return 0;
        if (u > UINT32_MAX) { *err = lube->error(vm, "%s: value out of uint32 range", what); return 0; }
        uint32_t x = (uint32_t)u; if (swap) x = bswap32(x); memcpy(p, &x, 4); return 1;
    }
    case K_I64: {
        int64_t s;
        if (!get_i64(vm, v, what, &s, err)) return 0;
        uint64_t u;
        memcpy(&u, &s, 8);
        if (swap) u = bswap64(u);
        memcpy(p, &u, 8);
        return 1;
    }
    case K_U64: {
        uint64_t u;
        if (!get_u64(vm, v, what, &u, err)) return 0;
        if (swap) u = bswap64(u);
        memcpy(p, &u, 8);
        return 1;
    }
    case 8: {
        if (lube->kind(v) != LUBE_NUMBER) { *err = lube->error(vm, "%s expects a Number", what); return 0; }
        float f = (float)lube->number(v);
        uint32_t u;
        memcpy(&u, &f, 4);
        if (swap) u = bswap32(u);
        memcpy(p, &u, 4);
        return 1;
    }
    case 9: {
        if (lube->kind(v) != LUBE_NUMBER) { *err = lube->error(vm, "%s expects a Number", what); return 0; }
        double d = lube->number(v);
        uint64_t u;
        memcpy(&u, &d, 8);
        if (swap) u = bswap64(u);
        memcpy(p, &u, 8);
        return 1;
    }
    default: {
        PtrObj *q = as_ptr(v);
        if (!q) { *err = lube->error(vm, "%s expects a Ptr", what); return 0; }
        memcpy(p, &q->addr, sizeof q->addr);
        return 1;
    }
    }
}

#define PTR_READ_FN(sname, kind)                                                                           \
    FN(m_ptr_read_##sname) {                                                                               \
        int64_t off = 0; LubeValue err;                                                                    \
        if (argc >= 2 && !get_i64(vm, argv[1], "Ptr.read_" #sname "()", &off, &err)) return err;           \
        int be = argc >= 3 ? lube->truthy(argv[2]) : 0;                                                    \
        unsigned char *at = NULL;                                                                          \
        if (!ptr_check_rw(vm, as_ptr(argv[0]), "Ptr.read_" #sname "()", off, &at, &err)) return err;       \
        return raw_load(vm, at, (kind), be);                                                               \
    }

#define PTR_WRITE_FN(sname, kind)                                                                          \
    FN(m_ptr_write_##sname) {                                                                              \
        int64_t off = 0; LubeValue err;                                                                    \
        if (!get_i64(vm, argv[1], "Ptr.write_" #sname "()", &off, &err)) return err;                       \
        int be = argc >= 4 ? lube->truthy(argv[3]) : 0;                                                    \
        unsigned char *at = NULL;                                                                          \
        if (!ptr_check_rw(vm, as_ptr(argv[0]), "Ptr.write_" #sname "()", off, &at, &err)) return err;      \
        if (!raw_store(vm, at, (kind), argv[2], be, "Ptr.write_" #sname "()", &err)) return err;           \
        return lube->nothing();                                                                            \
    }

PTR_READ_FN(i8, K_I8)   PTR_READ_FN(u8, K_U8)   PTR_READ_FN(i16, K_I16) PTR_READ_FN(u16, K_U16)
PTR_READ_FN(i32, K_I32) PTR_READ_FN(u32, K_U32) PTR_READ_FN(i64, K_I64) PTR_READ_FN(u64, K_U64)
PTR_READ_FN(f32, 8)     PTR_READ_FN(f64, 9)     PTR_READ_FN(ptr, 10)

PTR_WRITE_FN(i8, K_I8)   PTR_WRITE_FN(u8, K_U8)   PTR_WRITE_FN(i16, K_I16) PTR_WRITE_FN(u16, K_U16)
PTR_WRITE_FN(i32, K_I32) PTR_WRITE_FN(u32, K_U32) PTR_WRITE_FN(i64, K_I64) PTR_WRITE_FN(u64, K_U64)
PTR_WRITE_FN(f32, 8)     PTR_WRITE_FN(f64, 9)     PTR_WRITE_FN(ptr, 10)

FN(m_ptr_read_bytes) {
    (void)argc;
    int64_t off = 0; size_t n = 0; LubeValue err;
    if (!get_i64(vm, argv[1], "Ptr.read_bytes()", &off, &err) || !get_size(vm, argv[2], "Ptr.read_bytes()", &n, &err))
        return err;
    unsigned char *at = NULL;
    if (!ptr_check_rw(vm, as_ptr(argv[0]), "Ptr.read_bytes()", off, &at, &err)) return err;
    return lube->new_bytes(vm, at, n);
}

FN(m_ptr_write_bytes) {
    (void)argc;
    int64_t off = 0; LubeValue err;
    if (!get_i64(vm, argv[1], "Ptr.write_bytes()", &off, &err)) return err;
    unsigned char *at = NULL;
    if (!ptr_check_rw(vm, as_ptr(argv[0]), "Ptr.write_bytes()", off, &at, &err)) return err;
    size_t n = 0;
    const unsigned char *b = lube->bytes(argv[2], &n);
    if (b) { if (n) memcpy(at, b, n); return lube->nothing(); }
    const char *s = lube->str(argv[2], &n);
    if (s) { if (n) memcpy(at, s, n); return lube->nothing(); }
    return lube->error(vm, "Ptr.write_bytes() expects Bytes or str, got %s", lube->type_name(argv[2]));
}

FN(m_ptr_read_cstr) {
    int64_t off = 0; LubeValue err;
    if (argc >= 2 && !get_i64(vm, argv[1], "Ptr.read_cstr()", &off, &err)) return err;
    size_t limit = SIZE_MAX;
    if (argc >= 3 && !get_size(vm, argv[2], "Ptr.read_cstr()", &limit, &err)) return err;
    unsigned char *at = NULL;
    if (!ptr_check_rw(vm, as_ptr(argv[0]), "Ptr.read_cstr()", off, &at, &err)) return err;
    const char *s = (const char *)at;
    size_t n = 0;
    while (n < limit && s[n] != '\0') n++;
    return lube->new_str(vm, s, n);
}

FN(m_ptr_write_cstr) {
    (void)argc;
    int64_t off = 0; LubeValue err;
    if (!get_i64(vm, argv[1], "Ptr.write_cstr()", &off, &err)) return err;
    size_t n = 0;
    const char *s = lube->str(argv[2], &n);
    if (!s) return lube->error(vm, "Ptr.write_cstr() expects a str, got %s", lube->type_name(argv[2]));
    unsigned char *at = NULL;
    if (!ptr_check_rw(vm, as_ptr(argv[0]), "Ptr.write_cstr()", off, &at, &err)) return err;
    memcpy(at, s, n);
    at[n] = '\0';
    return lube->nothing();
}

FN(f_copy) {
    (void)argc;
    NEED_UNSAFE("mem.copy()");
    PtrObj *dst = as_ptr(argv[0]), *src = as_ptr(argv[1]);
    if (!dst || !src) return lube->error(vm, "mem.copy() expects (Ptr, Ptr, size)");
    size_t n = 0; LubeValue err;
    if (!get_size(vm, argv[2], "mem.copy()", &n, &err)) return err;
    if (n > 0) {
        if (!dst->addr || !src->addr) return lube->error(vm, "mem.copy(): null pointer");
        memmove(dst->addr, src->addr, n);
    }
    return lube->nothing();
}

FN(f_move) {
    (void)argc;
    NEED_UNSAFE("mem.move()");
    PtrObj *dst = as_ptr(argv[0]), *src = as_ptr(argv[1]);
    if (!dst || !src) return lube->error(vm, "mem.move() expects (Ptr, Ptr, size)");
    size_t n = 0; LubeValue err;
    if (!get_size(vm, argv[2], "mem.move()", &n, &err)) return err;
    if (n > 0) {
        if (!dst->addr || !src->addr) return lube->error(vm, "mem.move(): null pointer");
        memmove(dst->addr, src->addr, n);
    }
    return lube->nothing();
}

FN(f_set) {
    (void)argc;
    NEED_UNSAFE("mem.set()");
    PtrObj *dst = as_ptr(argv[0]);
    if (!dst) return lube->error(vm, "mem.set() expects (Ptr, byte, size)");
    uint64_t b = 0; size_t n = 0; LubeValue err;
    if (!get_u64(vm, argv[1], "mem.set()", &b, &err)) return err;
    if (b > 255) return lube->error(vm, "mem.set(): byte must be 0..255");
    if (!get_size(vm, argv[2], "mem.set()", &n, &err)) return err;
    if (n > 0) {
        if (!dst->addr) return lube->error(vm, "mem.set(): null pointer");
        memset(dst->addr, (int)b, n);
    }
    return lube->nothing();
}

FN(f_zero) {
    (void)argc;
    NEED_UNSAFE("mem.zero()");
    PtrObj *dst = as_ptr(argv[0]);
    if (!dst) return lube->error(vm, "mem.zero() expects (Ptr, size)");
    size_t n = 0; LubeValue err;
    if (!get_size(vm, argv[1], "mem.zero()", &n, &err)) return err;
    if (n > 0) {
        if (!dst->addr) return lube->error(vm, "mem.zero(): null pointer");
        memset(dst->addr, 0, n);
    }
    return lube->nothing();
}

FN(f_cmp) {
    (void)argc;
    NEED_UNSAFE("mem.cmp()");
    PtrObj *a = as_ptr(argv[0]), *b = as_ptr(argv[1]);
    if (!a || !b) return lube->error(vm, "mem.cmp() expects (Ptr, Ptr, size)");
    size_t n = 0; LubeValue err;
    if (!get_size(vm, argv[2], "mem.cmp()", &n, &err)) return err;
    if (n == 0) return lube->number_value(0);
    if (!a->addr || !b->addr) return lube->error(vm, "mem.cmp(): null pointer");
    int r = memcmp(a->addr, b->addr, n);
    return lube->number_value(r < 0 ? -1 : r > 0 ? 1 : 0);
}

/* ======================================================================
 * Buffer, Arena & Slice: safe zero-copy mutable memory
 * ==================================================================== */

typedef struct {
    unsigned char *data;
    size_t len;
    size_t refs;
} MemBuf;

typedef struct ArenaChunk {
    struct ArenaChunk *next;
    size_t cap;
    size_t used;
    unsigned char data[1];
} ArenaChunk;

typedef struct {
    ArenaChunk *head;
    size_t chunk_size;
    size_t total_used;
    size_t total_cap;
    uint64_t gen;
    size_t refs;
} MemArena;

typedef struct { MemBuf *buf; } BufObj;
typedef struct { MemArena *arena; } ArenaObj;
typedef struct {
    MemBuf *buf;       /* non-NULL if backed by Buffer */
    MemArena *arena;   /* non-NULL if backed by Arena */
    uint64_t gen;      /* Arena generation when created */
    unsigned char *data;
    size_t len;
} SliceObj;

static void membuf_release(MemBuf *b) {
    if (b && --b->refs == 0) {
        free(b->data);
        free(b);
    }
}

static void memarena_release(MemArena *a) {
    if (a && --a->refs == 0) {
        ArenaChunk *c = a->head;
        while (c) {
            ArenaChunk *nx = c->next;
            free(c);
            c = nx;
        }
        free(a);
    }
}

static void buf_release(void *data) { membuf_release(((BufObj *)data)->buf); }
static int buf_describe(const void *data, char *buf, size_t size) {
    const BufObj *b = (const BufObj *)data;
    return snprintf(buf, size, "Buffer(%zu bytes)", b->buf ? b->buf->len : 0);
}

static void slice_release(void *data) {
    SliceObj *s = (SliceObj *)data;
    membuf_release(s->buf);
    memarena_release(s->arena);
}
static int slice_describe(const void *data, char *buf, size_t size) {
    const SliceObj *s = (const SliceObj *)data;
    return snprintf(buf, size, "Slice(%zu bytes)", s->len);
}

static void arena_release(void *data) { memarena_release(((ArenaObj *)data)->arena); }
static int arena_describe(const void *data, char *buf, size_t size) {
    const ArenaObj *a = (const ArenaObj *)data;
    return snprintf(buf, size, "Arena(%zu/%zu bytes)", a->arena ? a->arena->total_used : 0, a->arena ? a->arena->total_cap : 0);
}

/* Extracts (data, len) from a Buffer or Slice; returns 0 (setting *err if vm != NULL) if invalid/stale. */
static int span_of(LubeVM *vm, LubeValue v, unsigned char **data_out, size_t *len_out, LubeValue *err) {
    BufObj *b = (BufObj *)lube->foreign(v, BufType);
    if (b && b->buf) {
        *data_out = b->buf->data;
        *len_out = b->buf->len;
        return 1;
    }
    SliceObj *s = (SliceObj *)lube->foreign(v, SliceType);
    if (s) {
        if (s->arena && s->arena->gen != s->gen) {
            if (vm && err) *err = lube->error(vm, "Slice was invalidated by Arena.reset()");
            return 0;
        }
        *data_out = s->data;
        *len_out = s->len;
        return 1;
    }
    if (vm && err) *err = lube->error(vm, "expected a Buffer or Slice, got %s", lube->type_name(v));
    return 0;
}

static LubeValue make_slice_from_buf(LubeVM *vm, MemBuf *b, size_t off, size_t len) {
    void *data = NULL;
    LubeValue v = lube->new_foreign(vm, SliceType, &data);
    SliceObj *s = (SliceObj *)data;
    s->buf = b;
    b->refs++;
    s->data = b->data + off;
    s->len = len;
    return v;
}

static LubeValue make_slice_from_arena(LubeVM *vm, MemArena *a, unsigned char *ptr, size_t len) {
    void *data = NULL;
    LubeValue v = lube->new_foreign(vm, SliceType, &data);
    SliceObj *s = (SliceObj *)data;
    s->arena = a;
    a->refs++;
    s->gen = a->gen;
    s->data = ptr;
    s->len = len;
    return v;
}

FN(ctor_buf) {
    if (argc == 0) {
        MemBuf *mb = (MemBuf *)calloc(1, sizeof(MemBuf));
        mb->refs = 1;
        void *data = NULL;
        LubeValue v = lube->new_foreign(vm, BufType, &data);
        ((BufObj *)data)->buf = mb;
        return v;
    }
    size_t n = 0;
    const unsigned char *src = lube->bytes(argv[0], &n);
    if (!src) src = (const unsigned char *)lube->str(argv[0], &n);
    if (src) {
        unsigned char *mem = (unsigned char *)malloc(n ? n : 1);
        if (!mem) return lube->error(vm, "Buffer(): out of memory");
        if (n) memcpy(mem, src, n);
        MemBuf *mb = (MemBuf *)calloc(1, sizeof(MemBuf));
        mb->data = mem; mb->len = n; mb->refs = 1;
        void *data = NULL;
        LubeValue v = lube->new_foreign(vm, BufType, &data);
        ((BufObj *)data)->buf = mb;
        return v;
    }
    LubeValue err;
    if (!get_size(vm, argv[0], "Buffer()", &n, &err)) return err;
    unsigned char *mem = (unsigned char *)calloc(n ? n : 1, 1);
    if (!mem) return lube->error(vm, "Buffer(): out of memory (%zu bytes)", n);
    MemBuf *mb = (MemBuf *)calloc(1, sizeof(MemBuf));
    mb->data = mem; mb->len = n; mb->refs = 1;
    void *data = NULL;
    LubeValue v = lube->new_foreign(vm, BufType, &data);
    ((BufObj *)data)->buf = mb;
    return v;
}

FN(op_span_len) {
    (void)argc;
    unsigned char *d = NULL; size_t n = 0; LubeValue err;
    if (!span_of(vm, argv[0], &d, &n, &err)) return err;
    return lube->number_value((double)n);
}

static int resolve_idx(LubeVM *vm, LubeValue idx, size_t n, size_t *out, LubeValue *err) {
    int64_t i = 0;
    if (!get_i64(vm, idx, "index", &i, err)) return 0;
    if (i < 0) i += (int64_t)n;
    if (i < 0 || (uint64_t)i >= (uint64_t)n) {
        *err = lube->error(vm, "index %lld out of bounds for length %zu", (long long)i, n);
        return 0;
    }
    *out = (size_t)i;
    return 1;
}

FN(op_span_get) {
    (void)argc;
    unsigned char *d = NULL; size_t n = 0; LubeValue err;
    if (!span_of(vm, argv[0], &d, &n, &err)) return err;
    double rs, re, rstep; int rinc;
    if (lube->range(argv[1], &rs, &re, &rstep, &rinc)) {
        if (rstep != 1.0) return lube->error(vm, "Buffer/Slice range slicing requires step 1");
        int64_t s = (int64_t)rs, e = isinf(re) ? (int64_t)n : (int64_t)re + (rinc ? 1 : 0);
        if (s < 0) s += (int64_t)n;
        if (e < 0) e += (int64_t)n;
        if (s < 0) s = 0;
        if (e > (int64_t)n) e = (int64_t)n;
        if (e < s) e = s;
        BufObj *bo = (BufObj *)lube->foreign(argv[0], BufType);
        if (bo) return make_slice_from_buf(vm, bo->buf, (size_t)s, (size_t)(e - s));
        SliceObj *so = (SliceObj *)lube->foreign(argv[0], SliceType);
        if (so->buf) return make_slice_from_buf(vm, so->buf, (size_t)(so->data - so->buf->data) + (size_t)s, (size_t)(e - s));
        return make_slice_from_arena(vm, so->arena, so->data + s, (size_t)(e - s));
    }
    size_t i = 0;
    if (!resolve_idx(vm, argv[1], n, &i, &err)) return err;
    return lube->number_value((double)d[i]);
}

FN(op_span_set) {
    (void)argc;
    unsigned char *d = NULL; size_t n = 0; LubeValue err;
    if (!span_of(vm, argv[0], &d, &n, &err)) return err;
    size_t i = 0; uint64_t b = 0;
    if (!resolve_idx(vm, argv[1], n, &i, &err)) return err;
    if (!get_u64(vm, argv[2], "Buffer/Slice assignment", &b, &err)) return err;
    if (b > 255) return lube->error(vm, "Buffer/Slice byte value must be 0..255");
    d[i] = (unsigned char)b;
    return lube->nothing();
}

FN(m_span_slice) {
    unsigned char *d = NULL; size_t n = 0; LubeValue err;
    if (!span_of(vm, argv[0], &d, &n, &err)) return err;
    size_t start = 0, end = n;
    if (!get_size(vm, argv[1], "slice()", &start, &err)) return err;
    if (argc >= 3 && !get_size(vm, argv[2], "slice()", &end, &err)) return err;
    if (start > end || end > n) return lube->error(vm, "slice(%zu, %zu) out of bounds for length %zu", start, end, n);
    BufObj *bo = (BufObj *)lube->foreign(argv[0], BufType);
    if (bo) return make_slice_from_buf(vm, bo->buf, start, end - start);
    SliceObj *so = (SliceObj *)lube->foreign(argv[0], SliceType);
    if (so->buf) return make_slice_from_buf(vm, so->buf, (size_t)(so->data - so->buf->data) + start, end - start);
    return make_slice_from_arena(vm, so->arena, so->data + start, end - start);
}

static const size_t KIND_SIZE[] = {1, 2, 4, 8, 1, 2, 4, 8, 4, 8, sizeof(void *)};

#define SPAN_GET_FN(sname, kind)                                                                      \
    FN(m_span_get_##sname) {                                                                          \
        unsigned char *d = NULL; size_t n = 0; LubeValue err;                                         \
        if (!span_of(vm, argv[0], &d, &n, &err)) return err;                                          \
        size_t off = 0;                                                                               \
        if (!get_size(vm, argv[1], "get_" #sname "()", &off, &err)) return err;                       \
        size_t sz = KIND_SIZE[kind];                                                                  \
        if (off > n || sz > n - off)                                                                  \
            return lube->error(vm, "get_" #sname "(%zu) out of bounds for length %zu", off, n);       \
        int be = argc >= 3 ? lube->truthy(argv[2]) : 0;                                               \
        return raw_load(vm, d + off, (kind), be);                                                     \
    }

#define SPAN_SET_FN(sname, kind)                                                                      \
    FN(m_span_set_##sname) {                                                                          \
        unsigned char *d = NULL; size_t n = 0; LubeValue err;                                         \
        if (!span_of(vm, argv[0], &d, &n, &err)) return err;                                          \
        size_t off = 0;                                                                               \
        if (!get_size(vm, argv[1], "set_" #sname "()", &off, &err)) return err;                       \
        size_t sz = KIND_SIZE[kind];                                                                  \
        if (off > n || sz > n - off)                                                                  \
            return lube->error(vm, "set_" #sname "(%zu) out of bounds for length %zu", off, n);       \
        int be = argc >= 4 ? lube->truthy(argv[3]) : 0;                                               \
        if (!raw_store(vm, d + off, (kind), argv[2], be, "set_" #sname "()", &err)) return err;       \
        return lube->nothing();                                                                       \
    }

SPAN_GET_FN(i8, K_I8)   SPAN_GET_FN(u8, K_U8)   SPAN_GET_FN(i16, K_I16) SPAN_GET_FN(u16, K_U16)
SPAN_GET_FN(i32, K_I32) SPAN_GET_FN(u32, K_U32) SPAN_GET_FN(i64, K_I64) SPAN_GET_FN(u64, K_U64)
SPAN_GET_FN(f32, 8)     SPAN_GET_FN(f64, 9)

SPAN_SET_FN(i8, K_I8)   SPAN_SET_FN(u8, K_U8)   SPAN_SET_FN(i16, K_I16) SPAN_SET_FN(u16, K_U16)
SPAN_SET_FN(i32, K_I32) SPAN_SET_FN(u32, K_U32) SPAN_SET_FN(i64, K_I64) SPAN_SET_FN(u64, K_U64)
SPAN_SET_FN(f32, 8)     SPAN_SET_FN(f64, 9)

FN(m_span_read_bytes) {
    (void)argc;
    unsigned char *d = NULL; size_t n = 0; LubeValue err;
    if (!span_of(vm, argv[0], &d, &n, &err)) return err;
    size_t off = 0, cnt = 0;
    if (!get_size(vm, argv[1], "read_bytes()", &off, &err) || !get_size(vm, argv[2], "read_bytes()", &cnt, &err))
        return err;
    if (off > n || cnt > n - off) return lube->error(vm, "read_bytes(%zu, %zu) out of bounds for length %zu", off, cnt, n);
    return lube->new_bytes(vm, d + off, cnt);
}

FN(m_span_write_bytes) {
    (void)argc;
    unsigned char *d = NULL; size_t n = 0; LubeValue err;
    if (!span_of(vm, argv[0], &d, &n, &err)) return err;
    size_t off = 0;
    if (!get_size(vm, argv[1], "write_bytes()", &off, &err)) return err;
    size_t slen = 0;
    const unsigned char *src = lube->bytes(argv[2], &slen);
    if (!src) src = (const unsigned char *)lube->str(argv[2], &slen);
    if (!src) {
        unsigned char *sd = NULL;
        if (span_of(NULL, argv[2], &sd, &slen, NULL)) src = sd;
    }
    if (!src) return lube->error(vm, "write_bytes() expects Bytes, str, Buffer or Slice");
    if (off > n || slen > n - off) return lube->error(vm, "write_bytes(%zu, %zu) out of bounds for length %zu", off, slen, n);
    if (slen) memmove(d + off, src, slen);
    return lube->nothing();
}

FN(m_span_to_bytes) {
    (void)argc;
    unsigned char *d = NULL; size_t n = 0; LubeValue err;
    if (!span_of(vm, argv[0], &d, &n, &err)) return err;
    return lube->new_bytes(vm, d, n);
}

FN(m_span_fill) {
    (void)argc;
    unsigned char *d = NULL; size_t n = 0; LubeValue err;
    if (!span_of(vm, argv[0], &d, &n, &err)) return err;
    uint64_t b = 0;
    if (!get_u64(vm, argv[1], "fill()", &b, &err)) return err;
    if (b > 255) return lube->error(vm, "fill(): byte must be 0..255");
    if (n) memset(d, (int)b, n);
    return lube->nothing();
}

FN(m_span_zero) {
    (void)argc;
    unsigned char *d = NULL; size_t n = 0; LubeValue err;
    if (!span_of(vm, argv[0], &d, &n, &err)) return err;
    if (n) memset(d, 0, n);
    return lube->nothing();
}

FN(m_span_copy_from) {
    unsigned char *d = NULL; size_t n = 0; LubeValue err;
    if (!span_of(vm, argv[0], &d, &n, &err)) return err;
    size_t sn = 0;
    const unsigned char *sd = lube->bytes(argv[1], &sn);
    if (!sd) {
        unsigned char *sbuf = NULL;
        if (span_of(NULL, argv[1], &sbuf, &sn, NULL)) sd = sbuf;
    }
    if (!sd) return lube->error(vm, "copy_from() expects Buffer, Slice or Bytes as argument 1");
    size_t doff = 0, soff = 0;
    if (argc >= 3 && !get_size(vm, argv[2], "copy_from()", &doff, &err)) return err;
    if (argc >= 4 && !get_size(vm, argv[3], "copy_from()", &soff, &err)) return err;
    if (doff > n || soff > sn) return lube->error(vm, "copy_from(): offset out of bounds");
    size_t cnt = sn - soff;
    if (n - doff < cnt) cnt = n - doff;
    if (argc >= 5 && !get_size(vm, argv[4], "copy_from()", &cnt, &err)) return err;
    if (cnt > n - doff || cnt > sn - soff) return lube->error(vm, "copy_from(): count out of bounds");
    if (cnt) memmove(d + doff, sd + soff, cnt);
    return lube->number_value((double)cnt);
}

FN(m_span_ptr) {
    (void)argc;
    NEED_UNSAFE("Buffer/Slice.ptr()");
    unsigned char *d = NULL; size_t n = 0; LubeValue err;
    if (!span_of(vm, argv[0], &d, &n, &err)) return err;
    return make_ptr_val(vm, d, n, 0);
}

/* --- Arena --- */

static unsigned char *arena_bump(MemArena *a, size_t size, size_t align) {
    if (align == 0) align = 8;
    ArenaChunk *c = a->head;
    if (c) {
        uintptr_t cur = (uintptr_t)(c->data + c->used);
        size_t mis = (size_t)(cur & (align - 1));
        size_t pad = mis ? (align - mis) : 0;
        if (pad <= c->cap - c->used && size <= c->cap - c->used - pad) {
            unsigned char *p = c->data + c->used + pad;
            a->total_used += pad + size;
            c->used += pad + size;
            return p;
        }
    }
    size_t cap = a->chunk_size;
    if (size + align > cap) cap = size + align;
    ArenaChunk *nc = (ArenaChunk *)malloc(sizeof(ArenaChunk) + cap);
    if (!nc) return NULL;
    nc->next = a->head;
    nc->cap = cap;
    size_t base = (uintptr_t)nc->data;
    size_t mis = base & (align - 1);
    size_t pad = mis ? (align - mis) : 0;
    nc->used = pad + size;
    a->head = nc;
    a->total_cap += cap;
    a->total_used += size;
    return nc->data + pad;
}

FN(ctor_arena) {
    size_t csz = 65536; LubeValue err;
    if (argc >= 1 && !get_size(vm, argv[0], "Arena()", &csz, &err)) return err;
    if (csz < 64) csz = 64;
    MemArena *ma = (MemArena *)calloc(1, sizeof(MemArena));
    if (!ma) return lube->error(vm, "Arena(): out of memory");
    ma->chunk_size = csz;
    ma->gen = 1;
    ma->refs = 1;
    void *data = NULL;
    LubeValue v = lube->new_foreign(vm, ArenaType, &data);
    ((ArenaObj *)data)->arena = ma;
    return v;
}

FN(m_arena_alloc) {
    NEED_UNSAFE("Arena.alloc()");
    ArenaObj *ao = (ArenaObj *)lube->foreign(argv[0], ArenaType);
    size_t sz = 0, align = 8; LubeValue err;
    if (!get_size(vm, argv[1], "Arena.alloc()", &sz, &err)) return err;
    if (argc >= 3 && !get_size(vm, argv[2], "Arena.alloc()", &align, &err)) return err;
    if (align == 0 || (align & (align - 1)) != 0 || align > 4096)
        return lube->error(vm, "Arena.alloc(): alignment must be a power of 2 (1..4096)");
    unsigned char *p = arena_bump(ao->arena, sz ? sz : 1, align);
    if (!p) return lube->error(vm, "Arena.alloc(): out of memory");
    memset(p, 0, sz);
    return make_ptr_val(vm, p, sz, 0);
}

FN(m_arena_slice) {
    ArenaObj *ao = (ArenaObj *)lube->foreign(argv[0], ArenaType);
    size_t sz = 0, align = 8; LubeValue err;
    if (!get_size(vm, argv[1], "Arena.slice()", &sz, &err)) return err;
    if (argc >= 3 && !get_size(vm, argv[2], "Arena.slice()", &align, &err)) return err;
    if (align == 0 || (align & (align - 1)) != 0 || align > 4096)
        return lube->error(vm, "Arena.slice(): alignment must be a power of 2 (1..4096)");
    unsigned char *p = arena_bump(ao->arena, sz ? sz : 1, align);
    if (!p) return lube->error(vm, "Arena.slice(): out of memory");
    if (sz) memset(p, 0, sz);
    return make_slice_from_arena(vm, ao->arena, p, sz);
}

FN(m_arena_reset) {
    (void)vm; (void)argc;
    MemArena *a = ((ArenaObj *)lube->foreign(argv[0], ArenaType))->arena;
    /* Keep the newest chunk for fast reuse; free older chunks so peak spikes shrink back. */
    if (a->head) {
        ArenaChunk *c = a->head->next;
        while (c) {
            ArenaChunk *nx = c->next;
            free(c);
            c = nx;
        }
        a->head->next = NULL;
        a->head->used = 0;
        a->total_cap = a->head->cap;
    } else {
        a->total_cap = 0;
    }
    a->total_used = 0;
    a->gen++;
    return lube->nothing();
}

FN(m_arena_used) { (void)vm; (void)argc; return lube->number_value((double)((ArenaObj *)lube->foreign(argv[0], ArenaType))->arena->total_used); }
FN(m_arena_cap) { (void)vm; (void)argc; return lube->number_value((double)((ArenaObj *)lube->foreign(argv[0], ArenaType))->arena->total_cap); }

/* ======================================================================
 * Struct & StructView: fixed-layout C-compatible binary structs
 * ==================================================================== */

enum {
    FT_I8 = K_I8, FT_I16 = K_I16, FT_I32 = K_I32, FT_I64 = K_I64,
    FT_U8 = K_U8, FT_U16 = K_U16, FT_U32 = K_U32, FT_U64 = K_U64,
    FT_F32 = 8, FT_F64 = 9, FT_PTR = 10, FT_BOOL = 11, FT_STRUCT = 12
};

typedef struct StructDef StructDef;

typedef struct {
    char *name;
    char *type_name;
    int kind;
    size_t offset;
    size_t elem_size;
    size_t count;      /* 1 for scalar, >1 for fixed array */
    StructDef *sub;    /* non-NULL when kind == FT_STRUCT */
} StructField;

struct StructDef {
    StructField *fields;
    int nfields;
    size_t size;
    size_t align;
    int packed;
    int big_endian;
    size_t refs;
};

typedef struct { StructDef *def; } StructObj;

typedef struct {
    StructDef *def;
    MemBuf *buf;
    MemArena *arena;
    uint64_t gen;
    unsigned char *data;
    int is_raw;        /* 1 if backed by raw Ptr: reads/writes require `unsafe` */
} ViewObj;

static void structdef_release(StructDef *d) {
    if (d && --d->refs == 0) {
        for (int i = 0; i < d->nfields; i++) {
            free(d->fields[i].name);
            free(d->fields[i].type_name);
            structdef_release(d->fields[i].sub);
        }
        free(d->fields);
        free(d);
    }
}

static void struct_release(void *data) { structdef_release(((StructObj *)data)->def); }
static int struct_describe(const void *data, char *buf, size_t size) {
    const StructDef *d = ((const StructObj *)data)->def;
    return snprintf(buf, size, "Struct(%d fields, %zu bytes, align %zu)", d->nfields, d->size, d->align);
}

static void view_release(void *data) {
    ViewObj *v = (ViewObj *)data;
    structdef_release(v->def);
    membuf_release(v->buf);
    memarena_release(v->arena);
}
static int view_describe(const void *data, char *buf, size_t size) {
    const ViewObj *v = (const ViewObj *)data;
    return snprintf(buf, size, "StructView(%zu bytes)", v->def ? v->def->size : 0);
}

static int parse_field_type(const char *s, int *kind, size_t *sz, size_t *al) {
    if (!strcmp(s, "i8") || !strcmp(s, "int8")) { *kind = FT_I8; *sz = *al = 1; return 1; }
    if (!strcmp(s, "u8") || !strcmp(s, "uint8")) { *kind = FT_U8; *sz = *al = 1; return 1; }
    if (!strcmp(s, "bool")) { *kind = FT_BOOL; *sz = *al = 1; return 1; }
    if (!strcmp(s, "i16") || !strcmp(s, "int16")) { *kind = FT_I16; *sz = *al = 2; return 1; }
    if (!strcmp(s, "u16") || !strcmp(s, "uint16")) { *kind = FT_U16; *sz = *al = 2; return 1; }
    if (!strcmp(s, "i32") || !strcmp(s, "int32")) { *kind = FT_I32; *sz = *al = 4; return 1; }
    if (!strcmp(s, "u32") || !strcmp(s, "uint32")) { *kind = FT_U32; *sz = *al = 4; return 1; }
    if (!strcmp(s, "i64") || !strcmp(s, "int64")) { *kind = FT_I64; *sz = *al = 8; return 1; }
    if (!strcmp(s, "u64") || !strcmp(s, "uint64")) { *kind = FT_U64; *sz = *al = 8; return 1; }
    if (!strcmp(s, "f32") || !strcmp(s, "float32")) { *kind = FT_F32; *sz = *al = 4; return 1; }
    if (!strcmp(s, "f64") || !strcmp(s, "float64")) { *kind = FT_F64; *sz = *al = 8; return 1; }
    if (!strcmp(s, "ptr")) { *kind = FT_PTR; *sz = *al = sizeof(void *); return 1; }
    if (!strcmp(s, "size") || !strcmp(s, "usize")) { *kind = sizeof(size_t) == 8 ? FT_U64 : FT_U32; *sz = *al = sizeof(size_t); return 1; }
    if (!strcmp(s, "ssize") || !strcmp(s, "isize")) { *kind = sizeof(size_t) == 8 ? FT_I64 : FT_I32; *sz = *al = sizeof(size_t); return 1; }
    return 0;
}

static char *dup_str(const char *s, size_t n) {
    char *r = (char *)malloc(n + 1);
    if (!r) abort();
    memcpy(r, s, n);
    r[n] = '\0';
    return r;
}

static LubeValue unpack_struct_at(LubeVM *vm, const StructDef *def, const unsigned char *base);
static int pack_struct_at(LubeVM *vm, const StructDef *def, unsigned char *base, LubeValue obj, LubeValue *err);

static LubeValue read_field_val(LubeVM *vm, const StructDef *def, const StructField *f, const unsigned char *base) {
    const unsigned char *p = base + f->offset;
    if (f->count == 1) {
        if (f->kind == FT_BOOL) return lube->boolean(p[0] != 0);
        if (f->kind == FT_STRUCT) return unpack_struct_at(vm, f->sub, p);
        return raw_load(vm, p, f->kind, def->big_endian);
    }
    LubeValue list = lube->new_list(vm);
    for (size_t i = 0; i < f->count; i++) {
        const unsigned char *ep = p + i * f->elem_size;
        LubeValue item = f->kind == FT_BOOL ? lube->boolean(ep[0] != 0)
                       : f->kind == FT_STRUCT ? unpack_struct_at(vm, f->sub, ep)
                                              : raw_load(vm, ep, f->kind, def->big_endian);
        if (lube->failed(item)) { lube->release(list); return item; }
        lube->list_push(list, item);
    }
    return list;
}

static int write_field_val(LubeVM *vm, const StructDef *def, const StructField *f, unsigned char *base, LubeValue val, LubeValue *err) {
    unsigned char *p = base + f->offset;
    if (f->count == 1) {
        if (f->kind == FT_BOOL) { p[0] = (unsigned char)(lube->truthy(val) ? 1 : 0); return 1; }
        if (f->kind == FT_STRUCT) return pack_struct_at(vm, f->sub, p, val, err);
        return raw_store(vm, p, f->kind, val, def->big_endian, f->name, err);
    }
    if (lube->kind(val) == LUBE_BYTES && (f->kind == FT_U8 || f->kind == FT_I8)) {
        size_t blen = 0;
        const unsigned char *bd = lube->bytes(val, &blen);
        size_t n = blen < f->count ? blen : f->count;
        if (n) memcpy(p, bd, n);
        if (n < f->count) memset(p + n, 0, f->count - n);
        return 1;
    }
    if (lube->kind(val) != LUBE_LIST) {
        *err = lube->error(vm, "struct array field '%s' expects a List (or Bytes for u8/i8)", f->name);
        return 0;
    }
    size_t n = lube->list_len(val);
    if (n > f->count) {
        *err = lube->error(vm, "struct array field '%s' holds at most %zu items, got %zu", f->name, f->count, n);
        return 0;
    }
    for (size_t i = 0; i < n; i++) {
        unsigned char *ep = p + i * f->elem_size;
        LubeValue it = lube->list_get(val, i);
        if (f->kind == FT_BOOL) ep[0] = (unsigned char)(lube->truthy(it) ? 1 : 0);
        else if (f->kind == FT_STRUCT) { if (!pack_struct_at(vm, f->sub, ep, it, err)) return 0; }
        else if (!raw_store(vm, ep, f->kind, it, def->big_endian, f->name, err)) return 0;
    }
    if (n < f->count) memset(p + n * f->elem_size, 0, (f->count - n) * f->elem_size);
    return 1;
}

static LubeValue unpack_struct_at(LubeVM *vm, const StructDef *def, const unsigned char *base) {
    LubeValue obj = lube->new_object(vm);
    for (int i = 0; i < def->nfields; i++) {
        LubeValue v = read_field_val(vm, def, &def->fields[i], base);
        if (lube->failed(v)) { lube->release(obj); return v; }
        lube->object_set(vm, obj, def->fields[i].name, v);
    }
    return obj;
}

static int pack_struct_at(LubeVM *vm, const StructDef *def, unsigned char *base, LubeValue obj, LubeValue *err) {
    if (lube->kind(obj) != LUBE_OBJECT) {
        *err = lube->error(vm, "Struct.pack() expects an Object, got %s", lube->type_name(obj));
        return 0;
    }
    memset(base, 0, def->size);
    for (int i = 0; i < def->nfields; i++) {
        LubeValue fv;
        if (lube->object_get(vm, obj, def->fields[i].name, &fv)) {
            if (!write_field_val(vm, def, &def->fields[i], base, fv, err)) return 0;
        }
    }
    return 1;
}

FN(ctor_struct) {
    if (lube->kind(argv[0]) != LUBE_LIST)
        return lube->error(vm, "Struct() expects a list of [name, type] field specs");
    int packed = 0, big_endian = 0;
    if (argc >= 2) {
        if (lube->kind(argv[1]) != LUBE_OBJECT) return lube->error(vm, "Struct() options must be an Object");
        LubeValue v;
        if (lube->object_get(vm, argv[1], "packed", &v)) packed = lube->truthy(v);
        if (lube->object_get(vm, argv[1], "big_endian", &v)) big_endian = lube->truthy(v);
    }
    size_t nf = lube->list_len(argv[0]);
    StructDef *def = (StructDef *)calloc(1, sizeof(StructDef));
    def->packed = packed;
    def->big_endian = big_endian;
    def->align = 1;
    def->refs = 1;
    def->fields = nf ? (StructField *)calloc(nf, sizeof(StructField)) : NULL;
    size_t off = 0;
    for (size_t i = 0; i < nf; i++) {
        LubeValue spec = lube->list_get(argv[0], i);
        if (lube->kind(spec) != LUBE_LIST || lube->list_len(spec) < 2 || lube->list_len(spec) > 3) {
            structdef_release(def);
            return lube->error(vm, "Struct() field %zu must be [name, type] or [name, type, count]", i);
        }
        size_t nlen = 0;
        const char *fname = lube->str(lube->list_get(spec, 0), &nlen);
        if (!fname || nlen == 0) {
            structdef_release(def);
            return lube->error(vm, "Struct() field %zu name must be a non-empty str", i);
        }
        for (int j = 0; j < def->nfields; j++) {
            if (!strcmp(def->fields[j].name, fname)) {
                structdef_release(def);
                return lube->error(vm, "Struct(): duplicate field '%s'", fname);
            }
        }
        LubeValue tval = lube->list_get(spec, 1);
        int kind = 0; size_t esz = 0, al = 1;
        StructDef *sub = NULL;
        char *tname = NULL;
        StructObj *so = (StructObj *)lube->foreign(tval, StructType);
        if (so) {
            kind = FT_STRUCT;
            sub = so->def;
            sub->refs++;
            esz = sub->size;
            al = sub->align;
            tname = dup_str("Struct", 6);
        } else {
            size_t tlen = 0;
            const char *ts = lube->str(tval, &tlen);
            if (!ts || !parse_field_type(ts, &kind, &esz, &al)) {
                structdef_release(def);
                return lube->error(vm, "Struct(): unknown field type '%s' for field '%s'", ts ? ts : "?", fname);
            }
            tname = dup_str(ts, tlen);
        }
        size_t cnt = 1;
        if (lube->list_len(spec) == 3) {
            LubeValue cerr;
            if (!get_size(vm, lube->list_get(spec, 2), "Struct() array count", &cnt, &cerr) || cnt == 0) {
                free(tname);
                structdef_release(sub);
                structdef_release(def);
                return lube->error(vm, "Struct(): array count for '%s' must be >= 1", fname);
            }
        }
        size_t use_al = packed ? 1 : al;
        off = (off + (use_al - 1)) & ~(use_al - 1);
        if (use_al > def->align) def->align = use_al;
        StructField *f = &def->fields[def->nfields++];
        f->name = dup_str(fname, nlen);
        f->type_name = tname;
        f->kind = kind;
        f->offset = off;
        f->elem_size = esz;
        f->count = cnt;
        f->sub = sub;
        off += esz * cnt;
    }
    def->size = (off + (def->align - 1)) & ~(def->align - 1);
    void *data = NULL;
    LubeValue v = lube->new_foreign(vm, StructType, &data);
    ((StructObj *)data)->def = def;
    return v;
}

static const StructField *find_field(const StructDef *def, const char *name) {
    for (int i = 0; i < def->nfields; i++)
        if (!strcmp(def->fields[i].name, name)) return &def->fields[i];
    return NULL;
}

FN(p_struct_size) { (void)vm; (void)argc; return lube->number_value((double)((StructObj *)lube->foreign(argv[0], StructType))->def->size); }
FN(p_struct_align) { (void)vm; (void)argc; return lube->number_value((double)((StructObj *)lube->foreign(argv[0], StructType))->def->align); }

FN(p_struct_fields) {
    (void)argc;
    const StructDef *def = ((StructObj *)lube->foreign(argv[0], StructType))->def;
    LubeValue list = lube->new_list(vm);
    for (int i = 0; i < def->nfields; i++) {
        const StructField *f = &def->fields[i];
        LubeValue o = lube->new_object(vm);
        lube->object_set(vm, o, "name", lube->new_str(vm, f->name, strlen(f->name)));
        lube->object_set(vm, o, "type", lube->new_str(vm, f->type_name, strlen(f->type_name)));
        lube->object_set(vm, o, "offset", lube->number_value((double)f->offset));
        lube->object_set(vm, o, "size", lube->number_value((double)(f->elem_size * f->count)));
        lube->object_set(vm, o, "count", lube->number_value((double)f->count));
        lube->list_push(list, o);
    }
    return list;
}

FN(m_struct_offset) {
    (void)argc;
    const StructDef *def = ((StructObj *)lube->foreign(argv[0], StructType))->def;
    const char *name = lube->str(argv[1], NULL);
    if (!name) return lube->error(vm, "Struct.offset() expects a field name str");
    const StructField *f = find_field(def, name);
    if (!f) return lube->error(vm, "Struct has no field '%s'", name);
    return lube->number_value((double)f->offset);
}

FN(m_struct_pack) {
    (void)argc;
    const StructDef *def = ((StructObj *)lube->foreign(argv[0], StructType))->def;
    LubeValue out = lube->new_bytes(vm, NULL, def->size);
    unsigned char *buf = lube->bytes_buffer(out);
    LubeValue err;
    if (!pack_struct_at(vm, def, buf, argv[1], &err)) {
        lube->release(out);
        return err;
    }
    return out;
}

FN(m_struct_unpack) {
    const StructDef *def = ((StructObj *)lube->foreign(argv[0], StructType))->def;
    size_t off = 0, len = 0; LubeValue err;
    if (argc >= 3 && !get_size(vm, argv[2], "Struct.unpack()", &off, &err)) return err;
    const unsigned char *base = lube->bytes(argv[1], &len);
    if (!base) {
        unsigned char *sd = NULL;
        if (span_of(NULL, argv[1], &sd, &len, NULL)) base = sd;
    }
    if (!base) return lube->error(vm, "Struct.unpack() expects Bytes, Buffer or Slice");
    if (off > len || def->size > len - off)
        return lube->error(vm, "Struct.unpack(): need %zu bytes at offset %zu, have %zu", def->size, off, len);
    return unpack_struct_at(vm, def, base + off);
}

FN(m_struct_view) {
    StructDef *def = ((StructObj *)lube->foreign(argv[0], StructType))->def;
    unsigned char *d = NULL; size_t len = 0; LubeValue err;
    if (!span_of(vm, argv[1], &d, &len, &err)) return err;
    size_t off = 0;
    if (argc >= 3 && !get_size(vm, argv[2], "Struct.view()", &off, &err)) return err;
    if (off > len || def->size > len - off)
        return lube->error(vm, "Struct.view(): need %zu bytes at offset %zu, have %zu", def->size, off, len);
    void *data = NULL;
    LubeValue v = lube->new_foreign(vm, ViewType, &data);
    ViewObj *vo = (ViewObj *)data;
    vo->def = def; def->refs++;
    vo->data = d + off;
    BufObj *bo = (BufObj *)lube->foreign(argv[1], BufType);
    if (bo) { vo->buf = bo->buf; bo->buf->refs++; }
    else {
        SliceObj *so = (SliceObj *)lube->foreign(argv[1], SliceType);
        if (so->buf) { vo->buf = so->buf; so->buf->refs++; }
        else { vo->arena = so->arena; so->arena->refs++; vo->gen = so->gen; }
    }
    return v;
}

FN(m_struct_at) {
    NEED_UNSAFE("Struct.at()");
    StructDef *def = ((StructObj *)lube->foreign(argv[0], StructType))->def;
    PtrObj *p = as_ptr(argv[1]);
    if (!p || !p->addr) return lube->error(vm, "Struct.at() expects a non-null Ptr");
    int64_t off = 0; LubeValue err;
    if (argc >= 3 && !get_i64(vm, argv[2], "Struct.at()", &off, &err)) return err;
    void *data = NULL;
    LubeValue v = lube->new_foreign(vm, ViewType, &data);
    ViewObj *vo = (ViewObj *)data;
    vo->def = def; def->refs++;
    vo->data = (unsigned char *)p->addr + off;
    vo->is_raw = 1;
    return v;
}

static int view_check(LubeVM *vm, ViewObj *vo, const char *what, LubeValue *err) {
    if (vo->is_raw && !lube->in_unsafe(vm)) {
        *err = lube->error(vm, "%s on a raw Ptr StructView requires an unsafe { ... } block", what);
        return 0;
    }
    if (vo->arena && vo->arena->gen != vo->gen) {
        *err = lube->error(vm, "StructView was invalidated by Arena.reset()");
        return 0;
    }
    return 1;
}

FN(m_view_get) {
    (void)argc;
    ViewObj *vo = (ViewObj *)lube->foreign(argv[0], ViewType);
    LubeValue err;
    if (!view_check(vm, vo, "StructView.get()", &err)) return err;
    const char *name = lube->str(argv[1], NULL);
    if (!name) return lube->error(vm, "StructView field name must be a str");
    const StructField *f = find_field(vo->def, name);
    if (!f) return lube->error(vm, "Struct has no field '%s'", name);
    return read_field_val(vm, vo->def, f, vo->data);
}

FN(m_view_set) {
    (void)argc;
    ViewObj *vo = (ViewObj *)lube->foreign(argv[0], ViewType);
    LubeValue err;
    if (!view_check(vm, vo, "StructView.set()", &err)) return err;
    const char *name = lube->str(argv[1], NULL);
    if (!name) return lube->error(vm, "StructView field name must be a str");
    const StructField *f = find_field(vo->def, name);
    if (!f) return lube->error(vm, "Struct has no field '%s'", name);
    if (!write_field_val(vm, vo->def, f, vo->data, argv[2], &err)) return err;
    return lube->nothing();
}

FN(m_view_to_object) {
    (void)argc;
    ViewObj *vo = (ViewObj *)lube->foreign(argv[0], ViewType);
    LubeValue err;
    if (!view_check(vm, vo, "StructView.to_object()", &err)) return err;
    return unpack_struct_at(vm, vo->def, vo->data);
}

/* ======================================================================
 * Exported C API for ffi, sys, sync plugins
 * ==================================================================== */

static int api_get_ptr(LubeValue v, void **addr_out, size_t *len_out) {
    PtrObj *p = as_ptr(v);
    if (!p) return 0;
    if (addr_out) *addr_out = p->addr;
    if (len_out) *len_out = p->len;
    return 1;
}

static int api_is_ptr(LubeValue v) { return as_ptr(v) != NULL; }

static int api_get_buf(LubeValue v, unsigned char **data_out, size_t *len_out) {
    return span_of(NULL, v, data_out, len_out, NULL);
}

static LubeMemAPI MEM_EXPORTS;

static void register_span_methods(LubeType *T) {
    lube->op(T, "len", op_span_len);
    lube->op(T, "[]", op_span_get);
    lube->op(T, "[]=", op_span_set);
    lube->method(T, "slice", m_span_slice, 2, 3);
    lube->method(T, "get_i8", m_span_get_i8, 2, 3);
    lube->method(T, "get_u8", m_span_get_u8, 2, 3);
    lube->method(T, "get_i16", m_span_get_i16, 2, 3);
    lube->method(T, "get_u16", m_span_get_u16, 2, 3);
    lube->method(T, "get_i32", m_span_get_i32, 2, 3);
    lube->method(T, "get_u32", m_span_get_u32, 2, 3);
    lube->method(T, "get_i64", m_span_get_i64, 2, 3);
    lube->method(T, "get_u64", m_span_get_u64, 2, 3);
    lube->method(T, "get_f32", m_span_get_f32, 2, 3);
    lube->method(T, "get_f64", m_span_get_f64, 2, 3);
    lube->method(T, "set_i8", m_span_set_i8, 3, 4);
    lube->method(T, "set_u8", m_span_set_u8, 3, 4);
    lube->method(T, "set_i16", m_span_set_i16, 3, 4);
    lube->method(T, "set_u16", m_span_set_u16, 3, 4);
    lube->method(T, "set_i32", m_span_set_i32, 3, 4);
    lube->method(T, "set_u32", m_span_set_u32, 3, 4);
    lube->method(T, "set_i64", m_span_set_i64, 3, 4);
    lube->method(T, "set_u64", m_span_set_u64, 3, 4);
    lube->method(T, "set_f32", m_span_set_f32, 3, 4);
    lube->method(T, "set_f64", m_span_set_f64, 3, 4);
    lube->method(T, "read_bytes", m_span_read_bytes, 3, 3);
    lube->method(T, "write_bytes", m_span_write_bytes, 3, 3);
    lube->method(T, "to_bytes", m_span_to_bytes, 1, 1);
    lube->method(T, "fill", m_span_fill, 2, 2);
    lube->method(T, "zero", m_span_zero, 1, 1);
    lube->method(T, "copy_from", m_span_copy_from, 2, 5);
    lube->method(T, "ptr", m_span_ptr, 1, 1);
}

LUBE_PLUGIN(mem) {
    lube = api;
    PtrType = api->type(plugin, "Ptr", sizeof(PtrObj), NULL, ptr_describe);
    BufType = api->type(plugin, "Buffer", sizeof(BufObj), buf_release, buf_describe);
    SliceType = api->type(plugin, "Slice", sizeof(SliceObj), slice_release, slice_describe);
    ArenaType = api->type(plugin, "Arena", sizeof(ArenaObj), arena_release, arena_describe);
    StructType = api->type(plugin, "Struct", sizeof(StructObj), struct_release, struct_describe);
    ViewType = api->type(plugin, "StructView", sizeof(ViewObj), view_release, view_describe);

    /* Ptr methods & operators */
    api->op(PtrType, "+", op_ptr_add);
    api->op(PtrType, "-", op_ptr_sub);
    api->op(PtrType, "==", op_ptr_eq);
    api->op(PtrType, "!=", op_ptr_ne);
    api->method(PtrType, "free", m_ptr_free, 1, 1);
    api->method(PtrType, "is_null", m_ptr_is_null, 1, 1);
    api->method(PtrType, "addr", m_ptr_addr, 1, 1);
    api->method(PtrType, "offset", m_ptr_offset, 2, 2);
    api->method(PtrType, "diff", m_ptr_diff, 2, 2);
    api->method(PtrType, "read_i8", m_ptr_read_i8, 1, 3);
    api->method(PtrType, "read_u8", m_ptr_read_u8, 1, 3);
    api->method(PtrType, "read_i16", m_ptr_read_i16, 1, 3);
    api->method(PtrType, "read_u16", m_ptr_read_u16, 1, 3);
    api->method(PtrType, "read_i32", m_ptr_read_i32, 1, 3);
    api->method(PtrType, "read_u32", m_ptr_read_u32, 1, 3);
    api->method(PtrType, "read_i64", m_ptr_read_i64, 1, 3);
    api->method(PtrType, "read_u64", m_ptr_read_u64, 1, 3);
    api->method(PtrType, "read_f32", m_ptr_read_f32, 1, 3);
    api->method(PtrType, "read_f64", m_ptr_read_f64, 1, 3);
    api->method(PtrType, "read_ptr", m_ptr_read_ptr, 1, 3);
    api->method(PtrType, "read_bytes", m_ptr_read_bytes, 3, 3);
    api->method(PtrType, "read_cstr", m_ptr_read_cstr, 1, 3);
    api->method(PtrType, "write_i8", m_ptr_write_i8, 3, 4);
    api->method(PtrType, "write_u8", m_ptr_write_u8, 3, 4);
    api->method(PtrType, "write_i16", m_ptr_write_i16, 3, 4);
    api->method(PtrType, "write_u16", m_ptr_write_u16, 3, 4);
    api->method(PtrType, "write_i32", m_ptr_write_i32, 3, 4);
    api->method(PtrType, "write_u32", m_ptr_write_u32, 3, 4);
    api->method(PtrType, "write_i64", m_ptr_write_i64, 3, 4);
    api->method(PtrType, "write_u64", m_ptr_write_u64, 3, 4);
    api->method(PtrType, "write_f32", m_ptr_write_f32, 3, 4);
    api->method(PtrType, "write_f64", m_ptr_write_f64, 3, 4);
    api->method(PtrType, "write_ptr", m_ptr_write_ptr, 3, 4);
    api->method(PtrType, "write_bytes", m_ptr_write_bytes, 3, 3);
    api->method(PtrType, "write_cstr", m_ptr_write_cstr, 3, 3);

    /* Buffer & Slice */
    api->constructor(BufType, ctor_buf, 0, 1);
    register_span_methods(BufType);
    register_span_methods(SliceType);

    /* Arena */
    api->constructor(ArenaType, ctor_arena, 0, 1);
    api->method(ArenaType, "alloc", m_arena_alloc, 2, 3);
    api->method(ArenaType, "slice", m_arena_slice, 2, 3);
    api->method(ArenaType, "reset", m_arena_reset, 1, 1);
    api->method(ArenaType, "used", m_arena_used, 1, 1);
    api->method(ArenaType, "capacity", m_arena_cap, 1, 1);

    /* Struct & StructView */
    api->constructor(StructType, ctor_struct, 1, 2);
    api->property(StructType, "size", p_struct_size);
    api->property(StructType, "align", p_struct_align);
    api->property(StructType, "fields", p_struct_fields);
    api->method(StructType, "offset", m_struct_offset, 2, 2);
    api->method(StructType, "pack", m_struct_pack, 2, 2);
    api->method(StructType, "unpack", m_struct_unpack, 2, 3);
    api->method(StructType, "view", m_struct_view, 2, 3);
    api->method(StructType, "at", m_struct_at, 2, 3);

    api->op(ViewType, "[]", m_view_get);
    api->op(ViewType, "[]=", m_view_set);
    api->method(ViewType, "get", m_view_get, 2, 2);
    api->method(ViewType, "set", m_view_set, 3, 3);
    api->method(ViewType, "to_object", m_view_to_object, 1, 1);

    /* Module functions */
    api->function(plugin, "ptr_size", f_ptr_size, 0, 0);
    api->function(plugin, "page_size", f_page_size, 0, 0);
    api->function(plugin, "endian", f_endian, 0, 0);
    api->function(plugin, "null", f_null, 0, 0);
    api->function(plugin, "alloc", f_alloc, 1, 1);
    api->function(plugin, "calloc", f_calloc, 2, 2);
    api->function(plugin, "realloc", f_realloc, 2, 2);
    api->function(plugin, "from_addr", f_from_addr, 1, 1);
    api->function(plugin, "copy", f_copy, 3, 3);
    api->function(plugin, "move", f_move, 3, 3);
    api->function(plugin, "set", f_set, 3, 3);
    api->function(plugin, "zero", f_zero, 2, 2);
    api->function(plugin, "cmp", f_cmp, 3, 3);

    MEM_EXPORTS.ptr_type = PtrType;
    MEM_EXPORTS.make_ptr = make_ptr_val;
    MEM_EXPORTS.get_ptr = api_get_ptr;
    MEM_EXPORTS.is_ptr = api_is_ptr;
    MEM_EXPORTS.get_buf = api_get_buf;
    api->provide(plugin, &MEM_EXPORTS);
    return LUBE_PLUGIN_API;
}
