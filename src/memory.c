/*
 * memory.c - object allocation and freeing. There is no garbage collector.
 *
 * Every object counts its owners (retain/release in lube.h). Because values
 * have value semantics and closures capture copies, an object can never end
 * up owning itself, so a count of zero always means "unreachable" and the
 * object is freed right away, together with anything only it owned.
 *
 * lube_live_objects counts objects currently alive. Built with
 * -DLUBE_CHECK_LEAKS, the interpreter verifies at exit that it is zero.
 */
#include "lube.h"

#include <stdlib.h>
#include <string.h>
#ifdef __APPLE__
#include <sys/mman.h>
#endif

size_t lube_max_items = LUBE_DEFAULT_MAX_ITEMS;
size_t lube_max_bytes = LUBE_DEFAULT_MAX_BYTES;

/* Small objects (up to POOL_CLASSES * 16 bytes) come from free lists of
 * this thread, one per size in steps of 16 bytes, and go back to them:
 * quicker than malloc and free, for the many small lists, strings and
 * objects programs make (an object of up to 8 fields has its entries and
 * their index here). (Built with LUBE_CHECK_LEAKS, every object has a malloc
 * of its own instead, for AddressSanitizer to watch.) */
#ifdef LUBE_CHECK_LEAKS
#define POOL_CLASSES 0
#else
#define POOL_CLASSES 20
#endif
typedef struct {
    void *pool[POOL_CLASSES + 1];  /* each free block holds the next */
    void *slabs;                   /* the memory they come from (4 KB first slab per class, 32 KB after) */
    size_t live;                   /* objects currently alive in this thread */
    size_t vms;                    /* interpreters currently open in this thread */
#ifdef __APPLE__
#define KEPT 2
    void *kept[KEPT];              /* large blocks of Bytes that were let go, newest first (see big_alloc) */
#endif
    unsigned char cold[POOL_CLASSES + 1];  /* first 4 slabs per size class stay <= 960 B (TINY) */
#if POOL_CLASSES > 0
    ObjList empty_list;            /* per-thread COW-shared empty [] (anchor rc=1, not counted in live) */
#endif
} MemPool;

static LUBE_THREAD_LOCAL MemPool mem_pool;  /* one TLS lookup per operation instead of one per field */
#define SLAB 32768

size_t lube_live_count(void) { return mem_pool.live; }

static inline void *pool_get_from(MemPool *mp, size_t size, unsigned char *cls) {
    size_t c = (size + 15) / 16;
    if (c == 0 || c > POOL_CLASSES) {
        *cls = 0;
        return xmalloc(size);
    }
    *cls = (unsigned char)c;
    void *p = mp->pool[c];
    if (!p) {  /* a new slab, cut into blocks of this size (its first 16 bytes: the list of slabs) */
        size_t slab_sz = mp->cold[c] < 4 ? (mp->cold[c]++, (size_t)960) : SLAB;
        char *slab = xmalloc(slab_sz);
        *(void **)slab = mp->slabs;
        mp->slabs = slab;
        size_t size_c = c * 16, n = (slab_sz - 16) / size_c;
        for (size_t i = n; i > 1; i--) {
            void *b = slab + 16 + (i - 1) * size_c;
            *(void **)b = mp->pool[c];
            mp->pool[c] = b;
        }
        return slab + 16;
    }
    mp->pool[c] = *(void **)p;
    return p;
}

static inline void pool_put_to(MemPool *mp, void *p, unsigned char cls) {
    if (!cls) {
        free(p);
        return;
    }
    *(void **)p = mp->pool[cls];
    mp->pool[cls] = p;
}

/* Memory for a list's items (size bytes): small arrays come from the free
 * lists too. lube_block_free is given the same size back. */
void *lube_block_alloc(size_t size) {
    unsigned char cls;
    return pool_get_from(&mem_pool, size, &cls);
}

static inline void block_free_to(MemPool *mp, void *p, size_t size) {
    size_t c = (size + 15) / 16;
    pool_put_to(mp, p, c > POOL_CLASSES ? 0 : (unsigned char)c);
}

void lube_block_free(void *p, size_t size) {
    block_free_to(&mem_pool, p, size);
}

void *lube_block_realloc(void *p, size_t old, size_t size) {
    if (old > POOL_CLASSES * 16 && size > POOL_CLASSES * 16) return xrealloc(p, size);
    MemPool *mp = &mem_pool;
    unsigned char cls;
    void *n = pool_get_from(mp, size, &cls);
    if (old) memcpy(n, p, old < size ? old : size);
    size_t oc = (old + 15) / 16;
    pool_put_to(mp, p, oc > POOL_CLASSES ? 0 : (unsigned char)oc);
    return n;
}

/* ---- what Bytes hold: a block, or (large ones, on macOS) pages of their own ----
 * macOS's malloc keeps large freed blocks resident for later, without much of a limit: a program
 * that reads a big file in pieces would seem to hold most of it. These pages go back to the system,
 * but for the last few that were let go: mapping pages anew for each one costs more than a loop that
 * makes Bytes should pay. */
#ifdef __APPLE__
#define BIG_BYTES ((size_t)256 << 10)
#define HOT_KEEP  ((size_t)512 << 10)
#define KEPT_MOST ((size_t)2 << 20)
#define GROW_ROOM ((size_t)256 << 20)
typedef struct { size_t room, most, dirty, reusable_len; } BigBlock;  /* 32B before the bytes: fit and high-water marks */

/* (room more than size: Bytes that are growing. They start small, so how much of a kept block was used says nothing
 * about how well it fits: any with that much room will do. A new one would have to be mapped page by page again.) */
static void *big_alloc(MemPool *mp, size_t size, size_t room, int zero) {
    for (int i = 0; i < KEPT; i++) {
        BigBlock *b = (BigBlock *)mp->kept[i];
        if (b && b->room >= size && (b->most / 2 <= size || (room > size && b->room >= room))) {
            for (; i > 0; i--) mp->kept[i] = mp->kept[i - 1];
            mp->kept[0] = NULL;
#ifdef MADV_FREE_REUSE
            if (b->reusable_len) {
                madvise((char *)b + 16384, b->reusable_len, MADV_FREE_REUSE);
                b->reusable_len = 0;
            }
#endif
            b->dirty = b->most;
            if (zero && b->dirty) {
                memset(b + 1, 0, size < b->dirty ? size : b->dirty);
                if (size >= b->dirty) b->dirty = 0;
            }
            if (size > b->most) b->most = size;
            return b + 1;
        }
    }
    size_t all = (room + sizeof(BigBlock) + 16383) & ~(size_t)16383;
    BigBlock *b = (BigBlock *)lube_pages(all);
    b->room = all - sizeof(BigBlock);
    b->most = size;
    b->dirty = 0;
    b->reusable_len = 0;
    return b + 1;
}

static void big_reclaim_pages(BigBlock *b) {
#ifdef MADV_FREE_REUSABLE
    if (b && !b->reusable_len && b->most > HOT_KEEP) {
        size_t span = b->most + sizeof(BigBlock);
        size_t aligned_end = (span + 16383) & ~(size_t)16383;
        size_t full = b->room + sizeof(BigBlock);
        if (aligned_end > full) aligned_end = full;
        if (aligned_end > 16384) {
            b->reusable_len = aligned_end - 16384;
            madvise((char *)b + 16384, b->reusable_len, MADV_FREE_REUSABLE);
        }
    }
#else
    (void)b;
#endif
}

static void big_unmap(void *block) {
    if (block) lube_pages_free(block, ((BigBlock *)block)->room + sizeof(BigBlock));
}

static void big_free(MemPool *mp, void *p) {
    BigBlock *b = (BigBlock *)p - 1;
    b->dirty = b->most;
    if (b->most <= KEPT_MOST) {  /* in place of the one kept longest */
        if (mp->kept[0]) big_reclaim_pages((BigBlock *)mp->kept[0]);
        void *old = mp->kept[KEPT - 1];
        for (int i = KEPT - 1; i > 0; i--) mp->kept[i] = mp->kept[i - 1];
        mp->kept[0] = b;
        b = (BigBlock *)old;
    }
    big_unmap(b);
}
#endif

void *lube_bytes_alloc(size_t size) {
#ifdef __APPLE__
    if (size >= BIG_BYTES) return big_alloc(&mem_pool, size, size, 0);
#endif
    return lube_block_alloc(size);
}

void *lube_bytes_zalloc(size_t size) {
#ifdef __APPLE__
    if (size >= BIG_BYTES) return big_alloc(&mem_pool, size, size, 1);
#endif
    if (size >= 32768) {
        void *p = calloc(1, size);
        if (!p) lube_out_of_memory();
        return p;
    }
    void *p = lube_block_alloc(size);
    if (size) memset(p, 0, size);
    return p;
}

void lube_bytes_zero_gap(void *p, size_t cap, size_t from, size_t to) {
    if (from >= to) return;
#ifdef __APPLE__
    if (cap >= BIG_BYTES) {
        BigBlock *b = (BigBlock *)p - 1;
        size_t end = to < b->dirty ? to : b->dirty;
        if (from < end) memset((unsigned char *)p + from, 0, end - from);
        return;
    }
#endif
    (void)cap;
    memset((unsigned char *)p + from, 0, to - from);
}

void lube_bytes_mark_dirty(void *p, size_t cap) {
#ifdef __APPLE__
    if (p && cap >= BIG_BYTES) {
        BigBlock *b = (BigBlock *)p - 1;
        if (cap > b->dirty) b->dirty = cap;
        if (b->most > b->dirty) b->dirty = b->most;
    }
#else
    (void)p;
    (void)cap;
#endif
}

static inline void bytes_free_to(MemPool *mp, void *p, size_t size) {
#ifdef __APPLE__
    if (size >= BIG_BYTES) {
        big_free(mp, p);
        return;
    }
#endif
    block_free_to(mp, p, size);
}

void lube_bytes_free(void *p, size_t size) {
    bytes_free_to(&mem_pool, p, size);
}

/* (`size` is never less than `old`.) */
void *lube_bytes_realloc(void *p, size_t old, size_t size) {
#ifdef __APPLE__
    if (size >= BIG_BYTES) {
        BigBlock *b = old >= BIG_BYTES ? (BigBlock *)p - 1 : NULL;
        if (b && b->room >= size) {
            if (size > b->most) b->most = size;
            return p;
        }
        void *q = big_alloc(&mem_pool, size, size < GROW_ROOM ? GROW_ROOM : size, 0);
        BigBlock *qb = (BigBlock *)q - 1;
        if (old) {
            memcpy(q, p, old);
            if (old > qb->dirty) qb->dirty = old;
        }
        bytes_free_to(&mem_pool, p, old);
        return q;
    }
#endif
    return lube_block_realloc(p, old, size);
}

/* Frees this thread's slabs (when its interpreter ends: none of its
 * objects is left, and none went to another thread: isolates send copies). */
void lube_pool_drain(void) {
    MemPool *mp = &mem_pool;
#if POOL_CLASSES > 0
    mp->empty_list.obj.rc = 0;
#endif
    memset(mp->cold, 0, sizeof mp->cold);
#ifdef __APPLE__
    for (int i = 0; i < KEPT; i++) {
        big_unmap(mp->kept[i]);
        mp->kept[i] = NULL;
    }
#endif
    for (int c = 1; c <= POOL_CLASSES; c++) mp->pool[c] = NULL;
    while (mp->slabs) {
        void *next = *(void **)mp->slabs;
        free(mp->slabs);
        mp->slabs = next;
    }
}

void lube_pool_vm_open(void) { mem_pool.vms++; }

void lube_pool_vm_close(void) {
    if (mem_pool.vms > 0 && --mem_pool.vms == 0 && mem_pool.live == 0) lube_pool_drain();
}

void *lube_pool_current(void) { return &mem_pool; }

Value lube_nv_empty(void *mp_ptr) {
#if POOL_CLASSES > 0
    MemPool *mp = (MemPool *)mp_ptr;
    ObjList *l = &mp->empty_list;
    if (LUBE_UNLIKELY(l->obj.rc == 0)) {
        l->obj.rc = 1;
        l->obj.type = OBJ_LIST;
        l->obj.pool = 0;
        l->count = 0;
        l->capacity = 2;
        l->items = l->inline_items;
        l->elem = TT_ANY;
    }
    l->obj.rc++;
    return OBJ_VAL(l);
#else
    (void)mp_ptr;
    return OBJ_VAL(new_list());
#endif
}

Value lube_nv_list2(void *mp_ptr, Value a, Value b) {
#if POOL_CLASSES > 0
    MemPool *mp = (MemPool *)mp_ptr;
    unsigned char cls;
    ObjList *l = (ObjList *)pool_get_from(mp, sizeof(ObjList), &cls);
    l->obj.rc = 1;
    l->obj.type = OBJ_LIST;
    l->obj.pool = cls;
    mp->live++;
#else
    (void)mp_ptr;
    ObjList *l = (ObjList *)alloc_object(sizeof(ObjList), OBJ_LIST);
#endif
    l->count = 2;
    l->capacity = 2;
    l->items = l->inline_items;
    l->elem = TT_ANY;
    l->inline_items[0] = a;
    l->inline_items[1] = b;
    return OBJ_VAL(l);
}

ObjMap *lube_alloc_instance(void *mp_ptr, size_t entry_cap) {
    int inline_ent = entry_cap > 0 && sizeof(ObjMap) + entry_cap * sizeof(Value) <= 20 * 16;
    size_t obj_sz = inline_ent ? sizeof(ObjMap) + entry_cap * sizeof(Value) : sizeof(ObjMap);
#if POOL_CLASSES > 0
    MemPool *mp = (MemPool *)mp_ptr;
    unsigned char cls, ecls;
    ObjMap *m = (ObjMap *)pool_get_from(mp, obj_sz, &cls);
    m->obj.rc = 1;
    m->obj.type = OBJ_MAP;
    m->obj.pool = cls;
    mp->live++;
    m->entries = inline_ent ? (MapEntry *)(void *)(m + 1)
                            : (entry_cap ? (MapEntry *)pool_get_from(mp, entry_cap * sizeof(Value), &ecls) : NULL);
#else
    (void)mp_ptr;
    ObjMap *m = (ObjMap *)alloc_object(obj_sz, OBJ_MAP);
    m->entries = inline_ent ? (MapEntry *)(void *)(m + 1)
                            : (entry_cap ? (MapEntry *)lube_block_alloc(entry_cap * sizeof(Value)) : NULL);
#endif
    m->used = m->count = 0;
    m->entry_cap = (uint32_t)entry_cap;
    m->index = NULL;
    m->index_cap = 0;
    m->dict = 0;
    m->ktype = m->vtype = TT_ANY;
    m->internal = 0;
    m->shared_index = inline_ent ? 2 : 0;
    m->klass = NULL;
    return m;
}

Obj *alloc_object(size_t size, ObjType type) {
    MemPool *mp = &mem_pool;
    unsigned char cls;
    Obj *o = pool_get_from(mp, size, &cls);
    o->rc = 1;
    o->type = type;
    o->pool = cls;
    mp->live++;
    return o;
}

/* Object o (of old_size bytes) made size bytes, perhaps moved. */
Obj *realloc_object(Obj *o, size_t old_size, size_t size) {
    if (!o->pool) return xrealloc(o, size);  /* (malloc's stays malloc's) */
    MemPool *mp = &mem_pool;
    unsigned char cls;
    Obj *n = pool_get_from(mp, size, &cls);
    memcpy(n, o, old_size < size ? old_size : size);
    pool_put_to(mp, o, o->pool);
    n->pool = cls;
    return n;
}

/* A growable stack of objects waiting to be freed. Freeing works through
 * this list instead of recursing, so even a list nested a million levels
 * deep cannot overflow the C stack. */
typedef struct {
    Obj **items;
    size_t count, cap;
    Obj *small[64];
} FreeList;

static void push_dead(FreeList *fl, Obj *o) {
    if (fl->count == fl->cap) {
        size_t cap = fl->cap * 2;
        if (fl->items == fl->small) {
            fl->items = xmalloc(cap * sizeof(Obj *));
            for (size_t i = 0; i < fl->count; i++) fl->items[i] = fl->small[i];
        } else {
            fl->items = xrealloc(fl->items, cap * sizeof(Obj *));
        }
        fl->cap = cap;
    }
    fl->items[fl->count++] = o;
}

static void drop(FreeList *fl, Value v) {
    if (v.type == VAL_OBJ && --v.as.obj->rc == 0) push_dead(fl, v.as.obj);
}

void obj_destroy(Obj *first) {
    FreeList fl;
    fl.items = fl.small;
    fl.count = 0;
    fl.cap = sizeof fl.small / sizeof fl.small[0];
    push_dead(&fl, first);

    MemPool *mp = &mem_pool;
    size_t freed = 0;
    while (fl.count > 0) {
        Obj *o = fl.items[--fl.count];
        if (o->type == OBJ_STRING) {
            /* a str owns nothing else (the most of what dies: looked at first) */
        } else if (o->type == OBJ_LIST) {
            ObjList *l = (ObjList *)o;
            if (l->count <= 16 || lube_any_objects(l->items, l->count))  /* (Numbers, Bools and short strs own nothing) */
                for (size_t i = 0; i < l->count; i++) drop(&fl, l->items[i]);
            if (l->items != l->inline_items) block_free_to(mp, l->items, l->capacity * sizeof(Value));
        } else if (o->type == OBJ_MAP) {
            ObjMap *m = (ObjMap *)o;
            if (m->shared_index) {
                Value *vals = MAP_CVALS(m);
                for (size_t i = 0; i < m->used; i++) drop(&fl, vals[i]);
                if (m->shared_index == 1) block_free_to(mp, m->entries, (size_t)m->entry_cap * sizeof(Value));
            } else {
                for (size_t i = 0; i < m->used; i++) {
                    if (!MAP_LIVE(m->entries[i])) continue;
                    drop(&fl, m->entries[i].key);
                    drop(&fl, m->entries[i].value);
                }
                block_free_to(mp, m->entries, (size_t)m->entry_cap * sizeof(MapEntry));
                block_free_to(mp, m->index, m->index_cap ? MAP_INDEX_BYTES((size_t)m->index_cap) : 0);
            }
        } else if (o->type == OBJ_FUNCTION) {
            ObjFunction *f = (ObjFunction *)o;
            for (int i = 0; i < f->ncaptures; i++) drop(&fl, f->captures[i]);
        } else if (o->type == OBJ_STROBJ) {
            drop(&fl, OBJ_VAL(((ObjStrObj *)o)->text));
        } else if (o->type == OBJ_CLASS) {  /* only at shutdown: classes live until then */
            ObjClass *c = (ObjClass *)o;
            for (int i = 0; i < c->nfields; i++) drop(&fl, c->field_defaults[i]);
            drop(&fl, OBJ_VAL(c->methods));
            drop(&fl, c->constructor);
            free(c->field_names);
            free(c->field_defaults);
            free(c->field_types);
            if (c->proto_index) free((ObjString **)(void *)c->proto_index - c->proto_entry_cap);
            void **op = (void **)c->old_protos;
            while (op) {
                void **next = (void **)op[0];
                free(op[1]);
                free(op);
                op = next;
            }
        } else if (o->type == OBJ_BYTES) {
            ObjBytes *b = (ObjBytes *)o;
            bytes_free_to(mp, b->data, b->cap);
        } else if (o->type == OBJ_FOREIGN) {  /* a plugin's: it lets go of what it holds (a file closes) */
            lube_foreign_free((ObjForeign *)o);
        } else if (o->type == OBJ_CHANNEL) {  /* shared between isolates: counted apart */
            channel_release(((ObjChannel *)o)->ch);
        } else if (o->type == OBJ_ISOLATE) {
            isolate_release(((ObjIsolate *)o)->iso);
        } else if (o->type == OBJ_PACKAGE) {
            drop(&fl, OBJ_VAL(((ObjPackage *)o)->name));
        } else if (o->type == OBJ_COMPONENT) {  /* its frame's slots and blocks; its handlers find it gone */
            ObjComponent *c = (ObjComponent *)o;
            if (c->prev) c->prev->next = c->next;
            else if (c->owner) c->owner->components = c->next;
            if (c->next) c->next->prev = c->prev;
            c->owner = NULL;
            for (int i = 0; c->slots && i < c->decl->nslots; i++) drop(&fl, c->slots[i]);
            for (int i = 0; i < c->nblocks; i++) drop(&fl, c->blocks[i].token);
            drop(&fl, OBJ_VAL(c->fn));
            free(c->slots);
            free(c->types);
            free(c->blocks);
            c->cell->comp = NULL;
            lube_cell_release(c->cell);
        } else if (o->type == OBJ_NATIVE && ((ObjNative *)o)->cell) {  /* a component's handler */
            lube_cell_release(((ObjNative *)o)->cell);
        }  /* strs, natives and ranges own nothing else */
        pool_put_to(mp, o, o->pool);
        freed++;
    }
    mp->live -= freed;  /* (once: each use of a thread's own variable is a call, on macOS) */
    if (fl.items != fl.small) free(fl.items);
}
