/*
 * native.c - lube --build --native: typed functions compiled to machine code.
 *
 * A top-level fn whose parameters and result are Numbers and Bools, and whose
 * body only computes with them (arithmetic, comparisons, and/or/not, if,
 * while, for over a range, calls to other such functions and to the math
 * built-ins), is translated to C and compiled, together with Lube's own
 * sources, by the system's C compiler. The VM then calls its machine code
 * instead of running its bytecode; everything else runs as before.
 *
 * The machine code computes exactly what the bytecode would: the same
 * double arithmetic, Lube's own %, the same range lengths. It never reports
 * an error itself. Where one would happen (division by zero, a fn that ends
 * without returning its value, calls nested too deeply) it gives up, and the
 * VM runs the whole call again, which raises the error as usual. That is
 * safe because these functions change nothing outside themselves.
 *
 * Records (objects whose Number fields a fn uses, and lists of them) go in
 * as arrays of those fields, laid out alike in fns that pass them to each
 * other (see Gen.shapes). Methods are such fns, `this` a record of exactly
 * their class. A loop at the top level of a file is one too: the globals it
 * uses are its parameters, which its wrapper takes in and writes back when
 * it is done (OP_NATIVE_LOOP runs it, and its bytecode when it gives up).
 *
 * Each such fn has two versions. The first works on doubles, as the VM
 * does. The second, used when every Number it is given is a whole number,
 * works on 64-bit integers wherever the numbers are whole: they are exact
 * while within 2^53 (as in a double), so it checks that bound, gives up past
 * it, and never makes -0 (which a double can be and an integer cannot). When
 * the whole-number version gives up, the double version runs, then the VM.
 */
#include "lube.h"

#include <fenv.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const LubeNative *build_natives;
static int build_nnatives;

#ifndef LUBE_RUNTIME  /* (translating to C: not in a program built with --small; its runtime part is at the end) */
#include <stdarg.h>
#ifdef __APPLE__
#include <TargetConditionals.h>
#endif

/* Runs the C compiler (a command line): not on a phone, which has none (and iOS no system()). */
static int run_compiler(const char *command) {
#if defined(__APPLE__) && TARGET_OS_IPHONE
    (void)command;
    return -1;
#else
    return system(command);
#endif
}

/* snprintf for the short pieces of C this file writes (names and small
 * expressions, far below size): through vsnprintf, which compilers do not
 * second-guess; a piece that does not fit would be a bug, so it stops. */
static void cfmt(char *out, size_t size, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(out, size, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= size) {  /* LCOV_EXCL_START */
        fprintf(stderr, "lube: internal error: a piece of C too long (%s)\n", fmt);
        abort();
    }  /* LCOV_EXCL_STOP */
}

/* Types: NT_INT is a whole Number within 2^53 (held in an int64_t), NT_NUM
 * any Number (a double), NT_NONE a fn's result when it returns nothing.
 * NT_LNUM and NT_LBOOL are lists of Numbers and of Bools that the fn makes
 * itself and only indexes, changes, pushes to and measures: they never
 * leave it, so they are plain C arrays (Ln and Lb), freed when it returns. */
enum { NT_NONE, NT_NUM, NT_BOOL, NT_INT, NT_LNUM, NT_LBOOL, NT_TLNUM, NT_TLBOOL,  /* (TL: typed, Number[]) */
       NT_RLIST, NT_REC, NT_VAL };
/* NT_VAL: any Lube value (a C Value), for fns on lists of lists and the
 * like: a parameter's is borrowed, read with len(v) and v[i] (borrowed
 * too), passed on, and unboxed where a Number or Bool is wanted; a list
 * literal makes a new one, and a fn without a written result type may
 * return one. The ones a fn makes are its own (vt<k>, released on its way
 * out unless given away: returned, or put in a list). */
/* NT_RLIST and NT_REC: an untyped parameter used as a list of records
 * (xs[i].x, len(xs), for r in xs) or as a record (p.x): objects whose
 * fields it uses all hold Numbers. The wrapper the VM calls copies those
 * fields into an array (R, Bp), checking every object has them, and after
 * the machine code is done writes back to a & parameter the fields that
 * changed. A record taken out of one (let r = xs[i], or a loop's) is a copy. */
#define RECORD(t) ((t) == NT_RLIST || (t) == NT_REC)
#define UNTYPED (-2)  /* a parameter's type until its uses say which record it is */
#define NUMERIC(t) ((t) == NT_NUM || (t) == NT_INT)
#define LIST_NUM(t) ((t) == NT_LNUM || (t) == NT_TLNUM)  /* (a var keeps its list's kind: typed or not) */
#define LCHAR(t) (LIST_NUM(t) ? 'n' : 'b')
#define LTYPE(t) (LIST_NUM(t) ? "LubeNNum" : "LubeNBool")
#define IS_ILIST(g, s, t) ((g)->mode == 1 && !(g)->cur->loop && (s) >= (g)->cur->d->nparams && LIST_NUM(t))
#define LCHAR_S(g, s, t) (IS_ILIST(g, s, t) ? 'i' : LCHAR(t))
#define LTYPE_S(g, s, t) (IS_ILIST(g, s, t) ? "LubeNInt" : LTYPE(t))
#define NATIVE_MAX_PARAMS 8

typedef struct {
    FuncDecl *d;
    ObjString *key;     /* the fn's global */
    uint64_t hash;      /* of its file's text */
    int params[NATIVE_MAX_PARAMS], ret;
    int shape[NATIVE_MAX_PARAMS];  /* a record parameter's fields (Gen.shapes) */
    int ok;             /* native: its double version compiles (a fixpoint: callees must be native too) */
    int ok_int;         /* ...and its whole-number version */
    int ok_mixed;       /* ...or whole-number parameters with a double body/return (e.g. matmul) */
    int why;            /* not native: the line where translating it stopped */
    int loop;           /* a top-level loop (key @N: the program's statement N): its parameters are the
                           globals it uses (loaded and written back by its wrapper), Numbers by pointer */
    int hint[NATIVE_MAX_PARAMS];     /* a loop's global: Bool or Number when used as a value */
    int hint_len[NATIVE_MAX_PARAMS]; /* a loop's global record list: initial literal length (1..16), or 0 */
    int written[NATIVE_MAX_PARAMS];  /* ...that it may change */
    int fixed[NATIVE_MAX_PARAMS];    /* ...declared with let */
    int method;         /* a method (key Class.name): parameter 0 is `this`, a record of exactly that class */
    int vals;           /* its untyped parameters are values (NT_VAL): tried when they cannot be records */
    int cls[NATIVE_MAX_PARAMS];      /* a record parameter's class + 1 (0: any), when methods are called on it
                                        (a list's: its records'): its wrapper checks it */
    int no_alloc;       /* body uses no lists or NT_VAL */
    int jmp_bail;       /* no_alloc and no caller/callee allocates or has records/loops: bails via longjmp */
    int depth_bounded;  /* jmp_bail && ok_int: base case p0 <= B and all calls decrease p0 */
    int dag_depth;      /* 0: recursive/non-DAG; 1..17: acyclic DAG call depth + 1 (1 = true leaf) */
    int has_caller;     /* called by at least one other native Cand */
    int req_left;       /* entry checks left <= req_left so bounded-DAG callees receive constant left */
    int uses_div0;      /* body or callee deferred float division-by-zero to hardware FPSR/MXCSR sticky flags */
} Cand;

typedef struct {
    ObjString *key;     /* the global it is in */
    Node *node;         /* N_CLASS */
} ClassInfo;

#define NATIVE_MAX_HOIST 8
typedef struct {
    int kind;   /* 1: LubeNNum/LubeNBool, 2: NT_RLIST */
    int slot;   /* list or record-list slot */
    int base;   /* >=0: index is base + ws; -1: index is ws (or fixed) */
    int fixed;  /* >=0: index is loop-invariant slot; -1: uses ws */
    int ltype;  /* kind==1: NT_LNUM..NT_TLBOOL */
    int use_hp; /* 1: use restrict Hp_<slot> pointer (innermost loops only) */
} HoistCheck;

typedef struct {
    FuncDecl *d;
    ObjString *key;
    uint64_t hash;
    int params[NATIVE_MAX_PARAMS], ret;  /* SysType: 0=none, 1..8=i8..u64, 9=bool, 10=num, 12=bytes */
    int ok;
    int why;
} SysCand;

typedef struct {
    Cand *cands;
    int ncands;
    SysCand *scands;
    int nscands;
    ObjMap *declared;   /* every global the program's files declare: key -> how many times */
    ObjMap *vars;       /* the globals that are variables (let and var, not fns): key -> Bool or Number (+ 16: let) */
    ObjMap *consts;     /* top-level immutable numeric constants declared before any runnable statement */
    ClassInfo *classes; /* the program's classes */
    int nclasses;
    Cand *cur;          /* the fn being translated */
    int mode;           /* 0: double; 1: whole-number; 2: whole-number params, double body/return */
    StrBuf *out;
    int tmp;            /* temporaries: t0, t1, ... */
    /* types belong to declarations (a var, a let, a loop's variable, a parameter: keyed by its VarRef or
     * name), over the whole fn (see gen_function); live[slot]: the declaration a slot holds now (-1: none) */
    void **dkeys;
    int *dtypes, ndecls, capdecls;
    int *dshape;        /* a record declaration's shape */
    unsigned char *dneg;  /* a whole-number declaration may be negative (else, so far, every value it got was not) */
    int64_t *dlen;      /* a local list declaration's compile-time constant length (-2: unset, -1: dynamic) */
    unsigned char *tnn;   /* tnn[k]: temporary t<k> is a whole number that is not negative */
    int captnn;
    int nvt;            /* the values this fn makes: vt0, vt1, ... */
    int fast;           /* lube --build --native --fast: whole numbers wrap around past 2^63, unchecked (not
                           2^53), and the C compiler may reorder sums: not always the VM's bits, quicker */
    int *live;
    int *acc;           /* acc[slot]: an accumulator of the loop with flag ovf<acc - 1> (see loop_accs), else 0 */
    /* shapes: the fields a record parameter's uses need, found as it is translated. A record
     * passed to another fn is laid out as that fn's parameter is: their shapes join (parent:
     * the shape it joined, or itself), and shape_changes counts what grew */
    struct { ObjString *fields[LUBE_REC_MAX]; int n, parent; } *shapes;
    int nshapes, shape_changes;
    int widened;        /* a slot's type changed in this pass: translate again */
    int failed;
    int has_alloc;      /* this pass used a list or NT_VAL */
    int uses_nlist;     /* this pass used Lnt/Lbt/Ln/Lb */
    int uses_bs;        /* this pass used Bs[LUBE_REC_MAX] local record copies */
    int uses_div0;      /* this pass deferred float y == 0 check into div0_fn */
    int omit_left;      /* translating ni_k_fast without int left */
    int u32_slot;       /* loop counter slot currently narrowed to uint32_t (-1: none) */
    int u32_for_slot;   /* N_FOR range slot known to fit in uint32_t (-1: none) */
    int u32_defer_ovf;  /* inside non-negative u32 loop: check accumulator LUBE_OUT once after loop */
    int u32_defer_div0; /* inside hoisted loop: accumulate div0_fn |= (y == 0) without breaking SIMD */
    HoistCheck hoist[NATIVE_MAX_HOIST];
    int nhoist;         /* hoisted bounds checks active in the current counted loop */
    int line;           /* of the code being translated (failed: where it stopped) */
} Gen;

static int find_hoist(Gen *g, int kind, int slot, Node *idx);
static int emit_hoist_index(Gen *g, int hi);

static int gen_expr(Gen *g, Node *n, char *res);
static void gen_stmt(Gen *g, Node *n);
static int writes_to(Node *n, int s);
static int is_value(Gen *g, Node *n);
static int gen_invoke(Gen *g, Cand *c, const char *fn, Node **argv, int argc, int self, char *res, int need);

#endif

uint64_t lube_hash_text(const char *text, size_t len) {
    uint64_t h = 1469598103934665603ull;  /* FNV-1a */
    for (size_t i = 0; i < len; i++) h = (h ^ (unsigned char)text[i]) * 1099511628211ull;
    return h;
}

#ifndef LUBE_RUNTIME

static int ann_type(const TypeAnn *t) {
    if (!t->set) return NT_NONE;
    return t->d.kind == TD_NUM ? NT_NUM : t->d.kind == TD_BOOL ? NT_BOOL : -1;
}

static Cand *cand_for(Gen *g, ObjString *key) {
    for (int i = 0; i < g->ncands; i++)
        if (g->cands[i].key == key && g->cands[i].ok) return &g->cands[i];
    return NULL;
}

static int fail(Gen *g) {
    g->failed = 1;  /* (g->line stays where it stopped: nothing below runs on) */
    return 0;
}

static const char *bail(Gen *g) { return g->cur && g->cur->jmp_bail ? "lube_nbail();" : "goto done;"; }
static int new_tmp(Gen *g) {
    if (g->tmp == g->captnn) {
        g->captnn = g->captnn ? g->captnn * 2 : 64;
        g->tnn = xrealloc(g->tnn, (size_t)g->captnn);
    }
    g->tnn[g->tmp] = 0;
    return g->tmp++;
}
static char letter(int t) { return t == NT_NUM ? 'd' : t == NT_INT ? 'i' : 'b'; }
static const char *ctype(int t) { return t == NT_NUM ? "double" : t == NT_INT ? "int64_t" : "int"; }

/* e (of type t) as a double. */
static void as_double(int t, const char *e, char *out) { cfmt(out, 64, t == NT_INT ? "((double)%s)" : "%s", e); }

/* From here on, slot holds the declaration `key` (a slot is reused by
 * variables of blocks that have ended: each has a type of its own). */
static void declare(Gen *g, void *key, int slot) {
    int i = 0;
    while (i < g->ndecls && g->dkeys[i] != key) i++;
    if (i == g->ndecls) {
        if (g->ndecls == g->capdecls) {
            g->capdecls = g->capdecls ? g->capdecls * 2 : 16;
            g->dkeys = xrealloc(g->dkeys, sizeof(void *) * (size_t)g->capdecls);
            g->dtypes = xrealloc(g->dtypes, sizeof(int) * (size_t)g->capdecls);
            g->dshape = xrealloc(g->dshape, sizeof(int) * (size_t)g->capdecls);
            g->dneg = xrealloc(g->dneg, (size_t)g->capdecls);
            g->dlen = xrealloc(g->dlen, sizeof(int64_t) * (size_t)g->capdecls);
        }
        g->dkeys[i] = key;
        g->dtypes[i] = 0;
        g->dshape[i] = -1;
        g->dneg[i] = 0;  /* (none yet: see nonneg) */
        g->dlen[i] = -2;
        g->ndecls++;
    }
    g->live[slot] = i;
}

static int64_t const_list_len(Gen *g, int slot) {
    return slot >= g->cur->d->nparams && g->live[slot] >= 0 ? g->dlen[g->live[slot]] : -1;
}

/* The type slot's variable holds (0: none yet). */
static int type_of(Gen *g, int slot) { return g->live[slot] >= 0 ? g->dtypes[g->live[slot]] : 0; }

/* Is whole-number C expression e (a literal, a slot, a temporary, a
 * length) known not to be negative? A slot is while every value it gets is
 * not: an inductive guess, dropped (and the fn translated again) when one
 * might be (mark_neg). */
static int nonneg(Gen *g, const char *e) {
    if (e[0] == '(' && e[1] >= '0' && e[1] <= '9') return 1;  /* (5LL) */
    if (e[0] == 'k' && e[1] >= '0' && e[1] <= '9' && !strchr(e, ' ')) return 1;  /* (a position: checked, or counted from 0) */
    if ((e[0] == 'i' || e[0] == 't' || e[0] == 'u') && e[1] >= '0' && e[1] <= '9') {
        char *end;
        long k = strtol(e + 1, &end, 10);
        if (*end) return 0;
        if (e[0] == 'u') return k == g->u32_slot;
        return e[0] == 't' ? k < g->tmp && g->tnn[k] : g->live[k] >= 0 && type_of(g, (int)k) == NT_INT && !g->dneg[g->live[k]];
    }
    return (e[0] == 'L' && strstr(e, ".n") && !strchr(e, ' ')) || (e[0] == 'R' && e[1] == 'n');  /* (lengths) */
}

/* Is whole-number C expression e known to fit in uint32_t (0..UINT32_MAX)? */
static int is_u32_expr(Gen *g, const char *e) {
    if ((e[0] == 'u' || e[0] == 'i') && e[1] >= '0' && e[1] <= '9') {
        char *end;
        long k = strtol(e + 1, &end, 10);
        return !*end && (int)k == (e[0] == 'u' ? g->u32_slot : g->u32_for_slot);
    }
    if (e[0] == 't' && e[1] >= '0' && e[1] <= '9') {
        char *end;
        long k = strtol(e + 1, &end, 10);
        return !*end && k < g->tmp && g->tnn[k] == 2;
    }
    if (e[0] != '(' || e[1] < '0' || e[1] > '9') return 0;
    char *end;
    unsigned long long v = strtoull(e + 1, &end, 10);
    return !strcmp(end, "LL)") && v <= UINT32_MAX;
}

static void mark_neg(Gen *g, int slot) {
    int d = g->live[slot];
    if (d >= 0 && !g->dneg[d]) {
        g->dneg[d] = 1;
        g->widened = 1;  /* (what relied on it: translated again) */
    }
}

/* In a loop: slot is a global whose kind is not known yet (UNTYPED), now
 * used as a Number or Bool: it is one from here on. Returns its type, or 0
 * when slot is not such a global. */
static int loop_scalar(Gen *g, int slot, int t) {
    if (!g->cur->loop || slot >= g->cur->d->nparams || type_of(g, slot) != UNTYPED || g->cur->hint[slot] >= NT_LNUM) return 0;
    t = t == NT_BOOL ? NT_BOOL : NT_NUM;
    g->dtypes[g->live[slot]] = g->cur->params[slot] = t;
    g->widened = 1;
    return t;
}

/* The shape sh is now part of (the one whose fields every record of it has). */
static int shape_root(Gen *g, int sh) {
    while (g->shapes[sh].parent != sh) sh = g->shapes[sh].parent;
    return sh;
}
#define SHAPE(g, sh) (&(g)->shapes[shape_root(g, sh)])

/* Shapes a and b become one, with the fields of both (0 if too many). */
static int shape_join(Gen *g, int a, int b) {
    int ra = shape_root(g, a), rb = shape_root(g, b);
    if (ra == rb) return 1;
    for (int f = 0; f < g->shapes[rb].n; f++) {
        int e = 0;
        while (e < g->shapes[ra].n && g->shapes[ra].fields[e] != g->shapes[rb].fields[f]) e++;
        if (e < g->shapes[ra].n) continue;
        if (g->shapes[ra].n == LUBE_REC_MAX) return fail(g);
        g->shapes[ra].fields[g->shapes[ra].n++] = g->shapes[rb].fields[f];
    }
    g->shapes[rb].parent = ra;
    g->widened = 1;
    g->shape_changes++;
    return 1;
}

/* n is a record parameter, or a record taken out of one, of kind `want`
 * (NT_RLIST or NT_REC): its slot, + 1; else 0. An untyped parameter takes
 * the kind of its first use. */
static int record(Gen *g, Node *n, int want) {
    if (n->kind != N_VAR || n->as.var.kind != VAR_LOCAL || g->live[n->as.var.index] < 0) return 0;
    int d = g->live[n->as.var.index], *t = &g->dtypes[d];
    if (*t == UNTYPED && g->cur->loop && g->cur->hint[n->as.var.index] >= NT_LNUM) return 0;  /* (a loop's list) */
    if (*t == UNTYPED) {  /* (its parameter now has a kind: the fn's signature changes) */
        *t = want;
        g->cur->params[n->as.var.index] = want;
        g->widened = 1;
    }
    return *t == want && g->dshape[d] >= 0 ? n->as.var.index + 1 : 0;
}

/* Where field `name` is in the record in slot s (added to its shape when new). */
static int field_of(Gen *g, int s, ObjString *name) {
    int sh = shape_root(g, g->dshape[g->live[s]]), f = 0;
    while (f < g->shapes[sh].n && g->shapes[sh].fields[f] != name) f++;
    if (f == g->shapes[sh].n) {
        if (f == LUBE_REC_MAX) return fail(g) - 1;
        g->shapes[sh].fields[g->shapes[sh].n++] = name;
        g->widened = 1;  /* (the rows are wider: translate again) */
        g->shape_changes++;
    }
    return f;
}

/* xs[i], xs a record list: the C for its row's first number (0 if not). */
static int row_place(Gen *g, Node *n, char *place) {
    int s = record(g, n->as.index.object, NT_RLIST) - 1;
    if (s >= 0) {
        int hi = find_hoist(g, 2, s, n->as.index.index);
        if (hi >= 0) {
            int k = emit_hoist_index(g, hi);
            cfmt(place, 64, "R%d + k%d * %d", s, k, SHAPE(g, g->dshape[g->live[s]])->n);
            return 1;
        }
    }
    char i[64];
    int ti = s >= 0 ? gen_expr(g, n->as.index.index, i) : 0, k = new_tmp(g);
    if (ti == NT_INT) {
        if (nonneg(g, i))
            sb_printf(g->out, "int64_t k%d = %s;\nif (LUBE_UNLIKELY((uint64_t)k%d >= (uint64_t)Rn%d)) %s\n", k, i, k, s, bail(g));
        else
            sb_printf(g->out, "int64_t k%d = %s;\n"
                              "if (LUBE_UNLIKELY((uint64_t)k%d >= (uint64_t)Rn%d)) {\n"
                              "k%d = (int64_t)((uint64_t)k%d + (uint64_t)Rn%d);\n"
                              "if ((uint64_t)k%d >= (uint64_t)Rn%d) %s\n}\n",
                      k, i, k, s, k, k, s, k, s, bail(g));
    } else if (ti == NT_NUM) {
        sb_printf(g->out, "int64_t k%d;\nif (LUBE_UNLIKELY(lube_nidx(Rn%d, %s, &k%d))) %s\n", k, s, i, k, bail(g));
    } else {
        return fail(g);
    }
    cfmt(place, 64, "R%d + k%d * %d", s, k, SHAPE(g, g->dshape[g->live[s]])->n);
    return 1;
}

/* Slot s (just declared: let r = xs[i], or a loop's) becomes a copy of the
 * record at C address `from`, of shape sh. (Nothing else gives that
 * declaration a type: it holds this record kind only.) */
static void record_copy(Gen *g, int s, int sh, const char *from) {
    int d = g->live[s];
    g->uses_bs = 1;
    g->dtypes[d] = NT_REC;
    g->dshape[d] = sh;
    sb_printf(g->out, "memcpy(Bs%d, %s, sizeof(%s) * %d);\nBp%d = Bs%d;\n", s, from,
              g->mode == 1 ? "int64_t" : "double", SHAPE(g, sh)->n, s, s);
}

/* The C for a record's field (xs[i].f, r.f) read or written, in place; 0 if
 * it is not one. */
static int field_place(Gen *g, Node *n, char *place) {
    Node *obj = n->as.field.object;
    int s, f;
    if (obj->kind == N_INDEX && (s = record(g, obj->as.index.object, NT_RLIST))) {
        char row[64];
        if (!row_place(g, obj, row) || (f = field_of(g, s - 1, n->as.field.name)) < 0) return 0;
        cfmt(place, 64, "(%s)[%d]", row, f);
        return 1;
    }
    if (!(s = record(g, obj, NT_REC))) return fail(g);
    s--;
    if ((f = field_of(g, s, n->as.field.name)) < 0) return 0;
    cfmt(place, 64, "Bp%d[%d]", s, f);
    return 1;
}

/* A value of type t goes into slot: its variable's type joins t (a whole
 * number in a variable that also holds other Numbers is a double); sets
 * *how to the value converted to that type. 0 if they cannot share it. */
static int slot_store(Gen *g, int slot, int t, const char *v, char *how) {
    if (g->live[slot] < 0) return fail(g);  /* (a slot assigned with no declaration: not one of the fn's) */
    int *pt = &g->dtypes[g->live[slot]], st = *pt;
    if (st < 0 || st == NT_VAL || t == NT_VAL) return fail(g);  /* (a record parameter given another value; values: in parameters only) */
    if (!st) st = *pt = t;
    if (st >= NT_LNUM || t >= NT_LNUM) return st == t ? st : fail(g);  /* (handled by the caller) */
    if (st == NT_INT && t == NT_NUM) {
        st = *pt = NT_NUM;
        g->widened = 1;
    }
    if ((st == NT_BOOL) != (t == NT_BOOL)) return fail(g);
    if (st == NT_NUM) as_double(t, v, how);
    else cfmt(how, 64, "%s", v);
    return st;
}

static void store(Gen *g, int slot, int t, const char *v) {
    char how[64];
    int st = slot_store(g, slot, t, v, how);
    if (st == NT_INT && !nonneg(g, how)) mark_neg(g, slot);
    if (st) sb_printf(g->out, "%c%d = %s;\n", letter(st), slot, how);
}

/* ---------- expressions: each leaves its value in a C expression (res) ---------- */


static void number_literal(char *res, double x) {  /* (in parentheses: -x of -2.5 is not --2.5) */
    if (isnan(x)) { strcpy(res, "(NAN)"); return; }  /* LCOV_EXCL_LINE: defensive; tokens are never NaN */
    if (!isfinite(x)) {
        strcpy(res, x < 0 ? "(-HUGE_VAL)" : "(HUGE_VAL)");
        return;
    }
    cfmt(res, 64, "(%.17g", x);
    if (!strpbrk(res, ".eE")) strcat(res, ".0");  /* a double, never an int (1/2 is not 0) */
    strcat(res, ")");
}

/* A value of this fn's own, released on its way out unless given away (see NT_VAL). */
static int new_vt(Gen *g) { return g->nvt++; }

/* Done with value e: released, when it is this fn's own. */
static void done_with(Gen *g, const char *e) {
    if (!strncmp(e, "vt", 2)) sb_printf(g->out, "if (IS_OBJ(%s)) release(%s);\n%s = NIL_VAL;\n", e, e, e);
}

/* Value e (of type *t, NT_VAL) as a Number or a Bool (want), or the VM
 * runs the call: *t and e become those. */
static void unbox(Gen *g, int *t, char *e, int want) {
    if (*t != NT_VAL) return;
    int k = new_tmp(g);
    if (want == NT_BOOL) sb_printf(g->out, "int t%d;\nif (lube_nv_bool(%s, &t%d)) %s\n", k, e, k, bail(g));
    else sb_printf(g->out, "double t%d;\nif (lube_nv_num(%s, &t%d)) %s\n", k, e, k, bail(g));
    done_with(g, e);
    cfmt(e, 64, "t%d", k);
    *t = want == NT_BOOL ? NT_BOOL : NT_NUM;
}

/* Number, Bool or value e (of type t) as a value: res is e's own when it was. */
static int boxed(int t, const char *e, char *res) {
    if (t == NT_VAL) cfmt(res, 64, "%s", e);
    else if (NUMERIC(t)) cfmt(res, 64, t == NT_INT ? "NUM_VAL((double)%s)" : "NUM_VAL(%s)", e);
    else if (t == NT_BOOL) cfmt(res, 64, "BOOL_VAL(%s)", e);
    else return 0;
    return 1;
}

/* a op b (of types ta, tb, both Numbers or both Bools); returns the result's type. */
static int gen_binop(Gen *g, TokenType op, int ta, const char *a, int tb, const char *b, char *res) {
    static const char *const cmp[] = {"<", "<=", ">", ">=", "==", "!="};
    int c = op == T_LT ? 0 : op == T_LE ? 1 : op == T_GT ? 2 : op == T_GE ? 3 : op == T_EQ ? 4 : op == T_NEQ ? 5 : -1;
    int t = new_tmp(g);
    if (ta == NT_BOOL || tb == NT_BOOL) {
        if (ta != tb || c < 4) return fail(g);
        sb_printf(g->out, "int t%d = %s %s %s;\n", t, a, cmp[c], b);
    } else if (ta == NT_INT && tb == NT_INT && c >= 0) {
        sb_printf(g->out, "int t%d = %s %s %s;\n", t, a, cmp[c], b);
    } else if (ta == NT_INT && tb == NT_INT && (op == T_PLUS || op == T_MINUS)) {  /* exact while within 2^53 */
        if (g->fast || (op == T_MINUS && nonneg(g, a) && nonneg(g, b)))
            sb_printf(g->out, "int64_t t%d = (int64_t)((uint64_t)%s %c (uint64_t)%s);\n", t, a, op == T_PLUS ? '+' : '-', b);
        else sb_printf(g->out, "int64_t t%d = (int64_t)%s %c (int64_t)%s;\nif (LUBE_OUT(t%d)) %s\n", t, a, op == T_PLUS ? '+' : '-', b, t, bail(g));
        g->tnn[t] = op == T_PLUS && nonneg(g, a) && nonneg(g, b);
        cfmt(res, 64, "t%d", t);
        return NT_INT;
    } else if (ta == NT_INT && tb == NT_INT && op == T_STAR && g->fast) {  /* (wrapping 64-bit integer multiply) */
        sb_printf(g->out, "int64_t t%d = (int64_t)((uint64_t)%s * (uint64_t)%s);\n", t, a, b);
        g->tnn[t] = nonneg(g, a) && nonneg(g, b);
        cfmt(res, 64, "t%d", t);
        return NT_INT;
    } else if (ta == NT_INT && tb == NT_INT && op == T_STAR) {  /* (checked 64-bit integer multiply within 2^53; never -0) */
        sb_printf(g->out, "int64_t t%d;\nif (LUBE_UNLIKELY(lube_imul_ovf((int64_t)%s, (int64_t)%s, &t%d)", t, a, b, t);
        if (!nonneg(g, a) || !nonneg(g, b))
            sb_printf(g->out, " || (t%d == 0 && ((int64_t)%s < 0 || (int64_t)%s < 0))", t, a, b);
        sb_printf(g->out, ")) %s\n", bail(g));
        g->tnn[t] = nonneg(g, a) && nonneg(g, b);
        cfmt(res, 64, "t%d", t);
        return NT_INT;
    } else if (ta == NT_INT && tb == NT_INT && op == T_PERCENT && nonneg(g, a) && nonneg(g, b)) {
        if (b[0] == '(' && b[1] >= '1' && b[1] <= '9') {
            if (is_u32_expr(g, a) && is_u32_expr(g, b)) {
                sb_printf(g->out, "int64_t t%d = (int64_t)((uint32_t)%s %% (uint32_t)%s);\n", t, a, b);
                g->tnn[t] = 2;
            } else {
                sb_printf(g->out, "int64_t t%d = (int64_t)((uint64_t)%s %% (uint64_t)%s);\n", t, a, b);
                g->tnn[t] = is_u32_expr(g, b) ? 2 : 1;
            }
        } else {
            sb_printf(g->out, "uint64_t dv%d = (uint64_t)%s;\nif (dv%d == 0) %s\n", t, b, t, bail(g));
            if (is_u32_expr(g, a) && is_u32_expr(g, b)) {
                sb_printf(g->out, "int64_t t%d = (int64_t)((uint32_t)%s %% (uint32_t)dv%d);\n", t, a, t);
                g->tnn[t] = 2;
            } else {
                sb_printf(g->out, "int64_t t%d = (int64_t)((uint64_t)%s %% dv%d);\n", t, a, t);
                g->tnn[t] = is_u32_expr(g, b) ? 2 : 1;
            }
        }
        cfmt(res, 64, "t%d", t);
        return NT_INT;
    } else if (ta == NT_INT && tb == NT_INT && (op == T_AMP || op == T_CARET || op == T_SHL || op == T_SHR)) {
        if (op == T_AMP || op == T_CARET) {
            sb_printf(g->out, "uint64_t u%da = (uint64_t)%s, u%db = (uint64_t)%s;\n"
                              "int64_t t%d = (int64_t)(u%da %c u%db);\n",
                      t, a, t, b, t, t, op == T_AMP ? '&' : '^', t);
            if (!g->fast) sb_printf(g->out, "if (LUBE_OUT(t%d)) %s\n", t, bail(g));
            g->tnn[t] = (op == T_AMP && (nonneg(g, a) || nonneg(g, b))) || (op == T_CARET && nonneg(g, a) && nonneg(g, b));
        } else {
            sb_printf(g->out, "if ((uint64_t)%s >= 64ULL) %s\n", b, bail(g));
            if (op == T_SHL)
                sb_printf(g->out, "int64_t t%d = (int64_t)((uint64_t)%s << (unsigned)%s);\n", t, a, b);
            else
                sb_printf(g->out, "uint64_t u%da = (uint64_t)%s;\nunsigned u%ds = (unsigned)%s;\n"
                                  "int64_t t%d = (int64_t)((int64_t)%s < 0 && u%ds ? ((u%da >> u%ds) | (~0ULL << (64u - u%ds))) : (u%da >> u%ds));\n",
                          t, a, t, b, t, a, t, t, t, t, t, t);
            if (!g->fast) sb_printf(g->out, "if (LUBE_OUT(t%d)) %s\n", t, bail(g));
            g->tnn[t] = op == T_SHR && nonneg(g, a);
        }
        cfmt(res, 64, "t%d", t);
        return NT_INT;
    } else if (ta == NT_INT && tb == NT_INT && op == T_PERCENT) {  /* Lube's %: the sign of b; never -0 unless --fast */
        if (b[0] == '(' && b[1] >= '1' && b[1] <= '9') {
            sb_printf(g->out, "int64_t t%d;\nif (LUBE_LIKELY((int64_t)%s >= 0)) t%d = (int64_t)((uint64_t)%s %% (uint64_t)%s);\n"
                              "else {\nt%d = (int64_t)%s %% (int64_t)%s;\nif (t%d != 0) t%d += (int64_t)%s;\n",
                      t, a, t, a, b, t, a, b, t, t, b);
            if (!g->fast) sb_printf(g->out, "else %s\n", bail(g));
            sb_puts(g->out, "}\n");
        } else {
            sb_printf(g->out, "int64_t dv%d = (int64_t)%s;\nif (dv%d == 0) %s\n"
                              "int64_t t%d;\n"
                              "if (LUBE_LIKELY(((int64_t)%s | dv%d) >= 0)) t%d = (int64_t)((uint64_t)%s %% (uint64_t)dv%d);\n"
                              "else {\n", t, b, t, bail(g), t, a, t, t, a, t);
            if (g->fast)
                sb_printf(g->out, "t%d = dv%d == -1 ? 0 : (int64_t)%s %% dv%d;\n", t, t, a, t);
            else
                sb_printf(g->out, "t%d = (int64_t)%s %% dv%d;\n", t, a, t);
            sb_printf(g->out, "if (t%d != 0 && (t%d < 0) != (dv%d < 0)) t%d += dv%d;\n", t, t, t, t, t);
            if (!g->fast) sb_printf(g->out, "else if (t%d == 0 && (int64_t)%s < 0) %s\n", t, a, bail(g));
            sb_puts(g->out, "}\n");
        }
        cfmt(res, 64, "t%d", t);
        return NT_INT;
    } else {  /* doubles, as the VM computes */
        char x[64], y[64];
        as_double(ta, a, x);
        as_double(tb, b, y);
        if (c >= 0) {
            sb_printf(g->out, "int t%d = %s %s %s;\n", t, x, cmp[c], y);
        } else if (op == T_PLUS || op == T_MINUS || op == T_STAR) {
            sb_printf(g->out, "double t%d = %s %c %s;\n", t, x, op == T_PLUS ? '+' : op == T_MINUS ? '-' : '*', y);
            cfmt(res, 64, "t%d", t);
            return NT_NUM;
        } else if (op == T_SLASH || op == T_PERCENT) {  /* (by zero: the VM raises the error) */
            if (op == T_SLASH && g->u32_defer_div0) {
                g->uses_div0 = 1;
                sb_printf(g->out, "double t%d = %s / %s;\n", t, x, y);
            } else {
                sb_printf(g->out, "if (LUBE_UNLIKELY(%s == 0)) %s\ndouble t%d = ", y, bail(g), t);
                sb_printf(g->out, op == T_SLASH ? "%s / %s;\n" : "lube_nmod(%s, %s);\n", x, y);
            }
            cfmt(res, 64, "t%d", t);
            return NT_NUM;
        } else if (op == T_POW) {
            sb_printf(g->out, "double t%d = lube_m_pow(%s, %s);\n", t, x, y);
            cfmt(res, 64, "t%d", t);
            return NT_NUM;
        } else {
            return fail(g);
        }
    }
    cfmt(res, 64, "t%d", t);
    return NT_BOOL;
}

/* n is a local list of the fn's own (or a loop's global list, of the kind
 * it was declared as): its type (NT_LNUM, NT_LBOOL...); else 0. */
static int list_slot(Gen *g, Node *n) {
    int s = n->kind == N_VAR && n->as.var.kind == VAR_LOCAL ? n->as.var.index : -1, t = s >= 0 ? type_of(g, s) : 0;
    if (t == UNTYPED && g->cur->loop && s < g->cur->d->nparams && g->cur->hint[s] >= NT_LNUM) {
        t = g->dtypes[g->live[s]] = g->cur->params[s] = g->cur->hint[s];
        g->widened = 1;
    }
    return t >= NT_LNUM && t <= NT_TLBOOL ? t : 0;
}

/* The position index (an expression) names in list slot s, as the VM finds
 * it: whole, from the end when negative, in range (else the VM's error).
 * Returns n + 1 for the temporary k<n> holding it (0 if it cannot be native). */
static int gen_index(Gen *g, int s, int lt, Node *index, int *hoisted_out) {
    if (hoisted_out) *hoisted_out = 0;
    int hi = find_hoist(g, 1, s, index);
    if (hi >= 0) {
        if (hoisted_out) *hoisted_out = 1;
        return emit_hoist_index(g, hi) + 1;
    }
    char i[64], len_s[32];
    int ti = gen_expr(g, index, i), k = new_tmp(g);
    char L = LCHAR_S(g, s, lt);
    int64_t cl = const_list_len(g, s);
    if (cl >= 0) cfmt(len_s, sizeof len_s, "%lldLL", (long long)cl);
    else cfmt(len_s, sizeof len_s, "L%c%d.n", L, s);
    if (ti == NT_INT) {
        if (nonneg(g, i))
            sb_printf(g->out, "int64_t k%d = %s;\nif (LUBE_UNLIKELY((uint64_t)k%d >= (uint64_t)%s)) %s\n",
                      k, i, k, len_s, bail(g));
        else
            sb_printf(g->out, "int64_t k%d = %s;\n"
                              "if (LUBE_UNLIKELY((uint64_t)k%d >= (uint64_t)%s)) {\n"
                              "k%d = (int64_t)((uint64_t)k%d + (uint64_t)%s);\n"
                              "if ((uint64_t)k%d >= (uint64_t)%s) %s\n}\n",
                      k, i, k, len_s, k, k, len_s, k, len_s, bail(g));
    } else if (ti == NT_NUM) {
        sb_printf(g->out, "int64_t k%d;\nif (LUBE_UNLIKELY(lube_nidx(%s, %s, &k%d))) %s\n", k, len_s, i, k, bail(g));
    } else {
        return fail(g);
    }
    return k + 1;
}

/* A list literal's items ([a, b], Number[], Bool[a]) pushed into the
 * scratch list (Lnt, Lit or Lbt), emptied first; expect: the type it must be
 * (0: either). Returns its type, or 0. */
static int gen_items(Gen *g, int slot, Node *n, int expect) {
    g->uses_nlist = 1;
    NodeList *items = n->kind == N_LIST ? &n->as.items : n->kind == N_TYPED_LIST ? &n->as.tlist.items : NULL;
    int typed = n->kind == N_TYPED_LIST;
    int lt = !items ? -1 : !typed ? 0 : n->as.tlist.elem == TT_NUMBER ? NT_TLNUM : n->as.tlist.elem == TT_BOOL ? NT_TLBOOL : -1;
    if (lt < 0 || (expect && lt && lt != expect)) return fail(g);
    if (!typed && expect && expect != NT_LNUM && expect != NT_LBOOL) return fail(g);  /* (an untyped list into a typed one's var) */
    if (!lt) lt = expect;
    if (lt) sb_printf(g->out, "L%ct.n = 0;\n", LCHAR_S(g, slot, lt));
    for (int i = 0; i < items->count; i++) {
        char v[64], d[64];
        int t = gen_expr(g, items->items[i], v);
        int it = NUMERIC(t) ? (typed ? NT_TLNUM : NT_LNUM) : t == NT_BOOL ? (typed ? NT_TLBOOL : NT_LBOOL) : 0;
        if (!it || (lt && it != lt)) return fail(g);
        if (IS_ILIST(g, slot, it) && t != NT_INT) return fail(g);
        if (!lt) sb_printf(g->out, "L%ct.n = 0;\n", LCHAR_S(g, slot, it));  /* (the first item decides) */
        lt = it;
        if (LIST_NUM(lt) && !IS_ILIST(g, slot, lt)) as_double(t, v, d);
        else cfmt(d, sizeof d, "%s", v);
        sb_printf(g->out, "if (%s_push(&L%ct, %s)) %s\n", LTYPE_S(g, slot, lt), LCHAR_S(g, slot, lt), d, bail(g));
    }
    return lt ? lt : fail(g);  /* ([] alone: a list of what?) */
}

/* A list made into list slot s, its old items let go: a literal, or a
 * literal repeated ([x] * n, n * [x]). Returns its type, or 0. */
static int gen_list_into(Gen *g, int s, Node *n) {
    g->has_alloc = g->uses_nlist = 1;
    Node *lit = n, *count = NULL;
    if (n->kind == N_BINARY && n->as.binary.op == T_STAR) {
        int left = n->as.binary.left->kind == N_LIST || n->as.binary.left->kind == N_TYPED_LIST;
        lit = left ? n->as.binary.left : n->as.binary.right;
        count = left ? n->as.binary.right : n->as.binary.left;
    }
    int st = type_of(g, s), lt = gen_items(g, s, lit, st >= NT_LNUM ? st : 0);
    if (!lt || (st && st != lt) || g->live[s] < 0) return fail(g);
    NodeList *litems = lit->kind == N_LIST ? &lit->as.items : lit->kind == N_TYPED_LIST ? &lit->as.tlist.items : NULL;
    int64_t clen = -1;
    if (litems && !count) {
        clen = litems->count;
    } else if (litems && count) {
        double cd = -1.0;
        Value gv;
        if (count->kind == N_LITERAL && IS_NUM(count->as.literal)) cd = count->as.literal.as.number;
        else if (count->kind == N_VAR && count->as.var.kind == VAR_GLOBAL &&
                 map_get(g->consts, OBJ_VAL(count->as.var.name), &gv) && IS_NUM(gv))
            cd = gv.as.number;
        if (cd >= 0.0 && cd <= (double)(1LL << 30) && cd == (double)(int64_t)cd &&
            (uint64_t)litems->count * (uint64_t)(int64_t)cd <= (uint64_t)(1LL << 30))
            clen = (int64_t)litems->count * (int64_t)cd;
    }
    int d = g->live[s];
    if (g->dlen[d] == -2) {
        g->dlen[d] = clen;
    } else if (g->dlen[d] != clen) {
        if (g->dlen[d] >= 0) g->widened = 1;
        g->dlen[d] = -1;
    }
    char L = LCHAR_S(g, s, lt), times[64], v[64];
    const char *T = LTYPE_S(g, s, lt);
    if (count) {  /* (repeat lets go of what was in slot s) */
        int tc = gen_expr(g, count, times);
        if (!NUMERIC(tc)) return fail(g);
        if (tc == NT_INT) {
            sb_printf(g->out, "if (%s_repeat_i(&L%c%d, &L%ct, %s)) %s\n", T, L, s, L, times, bail(g));
        } else {
            as_double(tc, times, v);
            sb_printf(g->out, "if (%s_repeat(&L%c%d, &L%ct, %s)) %s\n", T, L, s, L, v, bail(g));
        }
    } else {  /* the scratch list's array moves into slot s */
        sb_printf(g->out, "free(L%c%d.a);\nL%c%d = L%ct;\nL%ct.a = 0;\nL%ct.n = L%ct.cap = 0;\n", L, s, L, s, L, L, L, L);
    }
    g->dtypes[g->live[s]] = lt;
    return lt;
}

/* xs.push(v) or push(&xs, v), xs a list of the fn's own. */
static void gen_push(Gen *g, Node *list, Node *value) {
    g->has_alloc = g->uses_nlist = 1;
    char v[64], d[64];
    int lt = list_slot(g, list), s = lt ? list->as.var.index : -1, t = lt ? gen_expr(g, value, v) : 0;
    if (s >= 0 && g->live[s] >= 0 && g->dlen[g->live[s]] != -1) {
        if (g->dlen[g->live[s]] >= 0) g->widened = 1;
        g->dlen[g->live[s]] = -1;
    }
    unbox(g, &t, v, LIST_NUM(lt) ? NT_NUM : NT_BOOL);
    if (!lt || (IS_ILIST(g, s, lt) ? t != NT_INT : LIST_NUM(lt) ? !NUMERIC(t) : t != NT_BOOL)) {
        fail(g);
        return;
    }
    if (LIST_NUM(lt) && !IS_ILIST(g, s, lt)) as_double(t, v, d);
    else cfmt(d, sizeof d, "%s", v);
    sb_printf(g->out, "if (%s_push(&L%c%d, %s)) %s\n", LTYPE_S(g, s, lt), LCHAR_S(g, s, lt), s, d, bail(g));
}

/* The built-in `name` (a global no file of the program declares): for len and push. */
static int is_builtin(Gen *g, Node *callee, const char *name) {
    return callee->kind == N_VAR && callee->as.var.kind == VAR_GLOBAL && !strcmp(callee->as.var.name->chars, name) &&
           !map_get(g->declared, OBJ_VAL(callee->as.var.name), NULL);
}

static int is_list_expr(Node *n) {
    if (n->kind == N_BINARY && n->as.binary.op == T_STAR) return is_list_expr(n->as.binary.left) || is_list_expr(n->as.binary.right);
    return n->kind == N_LIST || n->kind == N_TYPED_LIST;
}

/* A math built-in: its C, or NULL. */
static const char *builtin(ObjString *name, int nargs) {
    /* (those not exact to the last bit call Lube's: see lube_m_pow) */
    static const char *const one[][2] = {{"sqrt", "sqrt"}, {"sin", "lube_m_sin"}, {"cos", "lube_m_cos"},
                                         {"tan", "lube_m_tan"}, {"exp", "lube_m_exp"}, {"floor", "floor"},
                                         {"ceil", "ceil"}, {"abs", "fabs"}, {"log", "lube_m_log"},
                                         {"round", "lube_nround"}};
    static const char *const two[][2] = {{"pow", "lube_m_pow"}, {"atan2", "lube_m_atan2"}, {"log", "lube_nlog2"}};
    for (size_t i = 0; nargs == 1 && i < sizeof one / sizeof one[0]; i++)
        if (!strcmp(name->chars, one[i][0])) return one[i][1];
    for (size_t i = 0; nargs == 2 && i < sizeof two / sizeof two[0]; i++)
        if (!strcmp(name->chars, two[i][0])) return two[i][1];
    return NULL;
}

/* The root variable of a place (x of x, x[i], x.f, x[i].f), or NULL. */
static Node *place_var(Node *x) {
    while (x && (x->kind == N_INDEX || x->kind == N_FIELD)) x = x->kind == N_INDEX ? x->as.index.object : x->as.field.object;
    return x && x->kind == N_VAR && x->as.var.kind == VAR_LOCAL ? x : NULL;
}

/* x, given for c's record parameter p: a record (or list of them) of this
 * fn's, or a row of one (xs[i]), passed as it is: its C (a pointer, and a
 * list's length) in res, laid out as p is (their shapes join). Sets *slot to
 * the variable it is in. Returns its kind, or 0. */
static int gen_record_arg(Gen *g, Node *x, Cand *c, int p, char *res, int *slot) {
    Node *v = x->kind == N_INDEX ? x->as.index.object : x;
    int s = v->kind == N_VAR && v->as.var.kind == VAR_LOCAL ? v->as.var.index : -1;
    int st = s >= 0 ? type_of(g, s) : 0, want = c->params[p];
    if (s < 0 || !(st == UNTYPED || RECORD(st))) return fail(g);
    if (x->kind == N_INDEX) {  /* a row: a record */
        if (want == UNTYPED) want = c->params[p] = NT_REC, g->shape_changes++;  /* (the callee learns its kind) */
        if (want != NT_REC || !record(g, v, NT_RLIST) || !row_place(g, x, res)) return fail(g);
    } else {
        if (want == UNTYPED && st == UNTYPED) return fail(g);  /* (neither says which kind) */
        if (want == UNTYPED) want = c->params[p] = st, g->shape_changes++;
        if (!record(g, v, want)) return fail(g);
        if (want == NT_REC) cfmt(res, 64, "Bp%d", s);
        else cfmt(res, 64, "R%d, Rn%d", s, s);
    }
    *slot = s;
    if (c->cls[p] && g->cur->cls[s] != c->cls[p]) {  /* the callee calls methods on it: so it is of that class */
        if (s >= g->cur->d->nparams || g->cur->cls[s]) return fail(g);  /* (a copy's class is not known) */
        g->cur->cls[s] = c->cls[p];  /* (its wrapper checks it) */
        g->shape_changes++;
    }
    return shape_join(g, g->dshape[g->live[s]], c->shape[p]) ? want : 0;
}

/* A call; need: its value is used. */
static int gen_call(Gen *g, Node *n, char *res, int need) {
    Node *callee = n->as.call.callee;
    NodeList *args = &n->as.call.args;
    if (callee->kind != N_VAR || args->count > NATIVE_MAX_PARAMS) return fail(g);
    if (is_builtin(g, callee, "len") && args->count == 1 && list_slot(g, args->items[0])) {
        int lt = list_slot(g, args->items[0]), s = args->items[0]->as.var.index;
        int64_t cl = const_list_len(g, s);
        if (cl >= 0) {
            cfmt(res, 64, "(%lldLL)", (long long)cl);
            return NT_INT;
        }
        int k = new_tmp(g);
        sb_printf(g->out, "int64_t t%d = L%c%d.n;\n", k, LCHAR_S(g, s, lt), s);
        g->tnn[k] = 1;
        cfmt(res, 64, "t%d", k);
        return NT_INT;
    }
    int rs = is_builtin(g, callee, "len") && args->count == 1 ? record(g, args->items[0], NT_RLIST) : 0;
    if (rs) {
        cfmt(res, 64, "Rn%d", rs - 1);
        return NT_INT;
    }
    if (is_builtin(g, callee, "len") && args->count == 1 && is_value(g, args->items[0])) {  /* a list value's length */
        char v[64];
        gen_expr(g, args->items[0], v);
        int k = new_tmp(g);
        sb_printf(g->out, "int64_t t%d;\nif (lube_nv_len(%s, &t%d)) %s\n", k, v, k, bail(g));
        g->tnn[k] = 1;
        cfmt(res, 64, "t%d", k);
        return NT_INT;
    }
    if (is_builtin(g, callee, "push") && args->count == 2 && args->items[0]->kind == N_REF && !need) {
        gen_push(g, args->items[0]->as.expr, args->items[1]);
        res[0] = '\0';
        return g->failed ? 0 : NT_NONE;
    }
    VarRef *v = &callee->as.var;
    Cand *c = v->kind == VAR_SELF ? g->cur : v->kind == VAR_GLOBAL ? cand_for(g, v->name) : NULL;
    const char *fn = !c && v->kind == VAR_GLOBAL && !map_get(g->declared, OBJ_VAL(v->name), NULL)
                         ? builtin(v->name, args->count) : NULL;
    if (!c && !fn) return fail(g);
    if (fn && !strcmp(fn, "floor") && args->count == 1 &&
        args->items[0]->kind == N_BINARY && args->items[0]->as.binary.op == T_SLASH) {
        Node *bin = args->items[0];
        char al[64], ar[64], xl[64], xr[64];
        int tl = gen_expr(g, bin->as.binary.left, al);
        int tr = tl ? gen_expr(g, bin->as.binary.right, ar) : 0;
        unbox(g, &tl, al, NT_NUM);
        unbox(g, &tr, ar, NT_NUM);
        if (!NUMERIC(tl) || !NUMERIC(tr)) return fail(g);
        uint64_t ku = (ar[0] == '(' && ar[1] >= '1' && ar[1] <= '9') ? (uint64_t)strtoull(ar + 1, NULL, 10) : 0;
        uint64_t pow2_k = (ku > 0 && (ku & (ku - 1)) == 0) ? ku : 0;
        int t = new_tmp(g);
        if (tl == NT_INT && tr == NT_INT && (g->fast || pow2_k > 0)) {
            if (nonneg(g, al) && ku > 0) {
                sb_printf(g->out, "int64_t t%d = (int64_t)((uint64_t)%s / %lluULL);\n", t, al, (unsigned long long)ku);
                g->tnn[t] = is_u32_expr(g, al) ? 2 : 1;
            } else if (ku > 0) {
                sb_printf(g->out, "int64_t t%d = (int64_t)%s >= 0 ? (int64_t)((uint64_t)%s / %lluULL)"
                                  " : -1 - (int64_t)((~(uint64_t)%s) / %lluULL);\n",
                          t, al, al, (unsigned long long)ku, al, (unsigned long long)ku);
            } else if (nonneg(g, al) && nonneg(g, ar)) {
                sb_printf(g->out, "uint64_t dv%d = (uint64_t)%s;\nif (dv%d == 0) %s\n"
                                  "int64_t t%d = (int64_t)((uint64_t)%s / dv%d);\n",
                          t, ar, t, bail(g), t, al, t);
                g->tnn[t] = is_u32_expr(g, al) ? 2 : 1;
            } else {
                sb_printf(g->out, "int64_t dv%d = (int64_t)%s;\nif (dv%d == 0) %s\n"
                                  "int64_t t%d;\n"
                                  "if (LUBE_LIKELY(((int64_t)%s | dv%d) >= 0)) t%d = (int64_t)((uint64_t)%s / (uint64_t)dv%d);\n"
                                  "else {\n"
                                  "t%d = dv%d == -1 ? (int64_t)(0ULL - (uint64_t)%s) : (int64_t)%s / dv%d;\n"
                                  "int64_t rm%d = dv%d == -1 ? 0 : (int64_t)%s %% dv%d;\n"
                                  "if (rm%d != 0 && ((rm%d < 0) != (dv%d < 0))) t%d--;\n}\n",
                          t, ar, t, bail(g), t, al, t, t, al, t, t, t, al, al, t, t, t, al, t, t, t, t, t);
            }
            cfmt(res, 64, "t%d", t);
            return NT_INT;
        }
        as_double(tl, al, xl);
        as_double(tr, ar, xr);
        sb_printf(g->out, "if (LUBE_UNLIKELY(%s == 0)) %s\ndouble t%d = floor(%s / %s);\n", xr, bail(g), t, xl, xr);
        cfmt(res, 64, "t%d", t);
        return NT_NUM;
    }
    return gen_invoke(g, c, fn, args->items, args->count, 0, res, need);
}

/* Is c's parameter p lent to it (&, or a method's `this`)? */
static int lent_param(Cand *c, int p) { return c->d->modes[p] == PARAM_REF || (c->method && p == 0); }

/* Calls candidate c (or the math built-in fn) with the argc arguments in
 * argv; self: argv[0] is a method's receiver. need: its value is used. */
static int gen_invoke(Gen *g, Cand *c, const char *fn, Node **argv, int argc, int self, char *res, int need) {
    char a[NATIVE_MAX_PARAMS][64], x[2][64];
    int ta[NATIVE_MAX_PARAMS];
    int whole = 1;  /* every Number argument is whole: the callee's whole-number version can take them */
    int lent = 0, nrec = 0, rslots[NATIVE_MAX_PARAMS];
    for (int i = 0; i < argc; i++) {
        int want = !c ? NT_NUM : i < c->d->nparams ? c->params[i] : -1;
        if (c && i < c->d->nparams && (want == UNTYPED || RECORD(want))) {  /* a record: passed as it is */
            int ref = lent_param(c, i), recv = self && i == 0;
            Node *x = !ref || recv ? argv[i] : argv[i]->kind == N_REF ? argv[i]->as.expr : NULL;
            if (!x || (c->d->modes[i] == PARAM_VAR && !recv)) return fail(g);  /* (var: the callee's own copy, from the VM) */
            if (!(ta[i] = gen_record_arg(g, x, c, i, a[i], &rslots[nrec++]))) return 0;
            if (g->mode != 1) whole = 0;  /* (mode 0/2 holds double *, not int64_t *) */
            lent |= ref;
            continue;
        }
        ta[i] = gen_expr(g, argv[i], a[i]);
        if (want == NT_VAL) {  /* a value: as it is (borrowed by the callee), or a Number or Bool boxed */
            char bx[64];
            if (!boxed(ta[i], a[i], bx)) return fail(g);
            cfmt(a[i], 64, "%s", bx);
            ta[i] = NT_VAL;
            continue;
        }
        unbox(g, &ta[i], a[i], want);
        if (want < 0 || !ta[i] || (want == NT_NUM ? !NUMERIC(ta[i]) : ta[i] != want)) return fail(g);
        whole &= ta[i] != NT_NUM;
    }
    for (int i = 0; lent && i < nrec; i++)  /* (one changed through & is not also another argument) */
        for (int j = i + 1; j < nrec; j++)
            if (rslots[i] == rslots[j]) return fail(g);
    int t = new_tmp(g);
    if (fn) {  /* (a whole number's floor, ceil and round are itself, and its abs is whole) */
        if (ta[0] == NT_INT && (!strcmp(fn, "floor") || !strcmp(fn, "ceil") || !strcmp(fn, "lube_nround"))) {
            cfmt(res, 64, "%s", a[0]);
            return NT_INT;
        }
        if (ta[0] == NT_INT && !strcmp(fn, "fabs")) {
            sb_printf(g->out, "int64_t t%d = (int64_t)%s < 0 ? (int64_t)(0ULL - (uint64_t)%s) : (int64_t)%s;\n",
                      t, a[0], a[0], a[0]);
            if (g->fast) sb_printf(g->out, "if (LUBE_UNLIKELY(t%d < 0)) %s\n", t, bail(g));
            g->tnn[t] = 1;
            cfmt(res, 64, "t%d", t);
            return NT_INT;
        }
        as_double(ta[0], a[0], x[0]);
        if (argc > 1) as_double(ta[1], a[1], x[1]);
        sb_printf(g->out, "double t%d = %s(%s%s%s);\n", t, fn, x[0], argc > 1 ? ", " : "", argc > 1 ? x[1] : "");
        cfmt(res, 64, "t%d", t);
        return NT_NUM;
    }
    if (argc != c->d->nparams || (need && c->ret == NT_NONE)) return fail(g);
    int k = (int)(c - g->cands);
    char left_buf[16];
    const char *left_arg = "left - 1";
    if (c->dag_depth > 0) {
        cfmt(left_buf, sizeof left_buf, "%d", c->dag_depth);
        left_arg = left_buf;
    }
    if (whole && c->ok_int) {  /* its whole-number version */
        if (c->jmp_bail) {
            int fast_self = g->omit_left && c == g->cur;
            if (c->ret == NT_NONE) sb_printf(g->out, "ni_%d%s(", k, fast_self ? "_fast" : "");
            else sb_printf(g->out, "int64_t t%d = ni_%d%s(", t, k, fast_self ? "_fast" : "");
            for (int i = 0; i < argc; i++) sb_printf(g->out, "%s%s", a[i], i + 1 < argc || !fast_self ? ", " : "");
            if (fast_self) sb_puts(g->out, ");\n");
            else sb_printf(g->out, "%s);\n", left_arg);
            if (c->ret == NT_NONE) { res[0] = '\0'; return NT_NONE; }
        } else {
            sb_printf(g->out, "int64_t t%d = ni_%d(", t, k);
            for (int i = 0; i < argc; i++) sb_printf(g->out, "%s, ", a[i]);
            sb_printf(g->out, "%s);\nif (t%d == LUBE_FAIL) %s\n", left_arg, t, bail(g));
            for (int i = 0; i < argc; i++)
                if (ta[i] == NT_VAL) done_with(g, a[i]);
        }
        cfmt(res, 64, c->ret == NT_BOOL ? "((int)t%d)" : "t%d", t);
        return c->ret == NT_BOOL ? NT_BOOL : NT_INT;
    }
    if (g->mode == 1 && nrec > 0) return fail(g);  /* (mode 1 has int64_t *, cannot call mode 0 double *) */
    int vt = c->ret == NT_VAL ? new_vt(g) : -1;  /* (a value it returns: this fn's own) */
    if (c->ret == NT_VAL) g->has_alloc = 1;
    if (c->jmp_bail) {
        if (c->ret == NT_NONE) sb_printf(g->out, "nf_%d(", k);
        else sb_printf(g->out, "double t%d = nf_%d(", t, k);
        for (int i = 0; i < argc; i++) {
            as_double(ta[i], a[i], x[0]);
            sb_printf(g->out, "%s, ", x[0]);
        }
        sb_printf(g->out, "%s);\n", left_arg);
        if (c->ret == NT_NONE) { res[0] = '\0'; return NT_NONE; }
        cfmt(res, 64, c->ret == NT_BOOL ? "(t%d != 0)" : "t%d", t);
        return c->ret == NT_BOOL ? NT_BOOL : NT_NUM;
    }
    if (vt < 0) sb_printf(g->out, "double t%d;\n", t);
    sb_printf(g->out, "if (nf_%d(", k);
    for (int i = 0; i < argc; i++) {
        if (RECORD(ta[i]) || ta[i] == NT_VAL) {
            sb_printf(g->out, "%s, ", a[i]);
            continue;
        }
        as_double(ta[i], a[i], x[0]);
        sb_printf(g->out, "%s, ", x[0]);
    }
    if (vt >= 0) sb_printf(g->out, "&vt%d, %s, %s)) %s\n", vt,
                           g->cur->ret == NT_VAL && !g->mode ? "mp" : "lube_pool_current()", left_arg, bail(g));
    else sb_printf(g->out, "&t%d, %s)) %s\n", t, left_arg, bail(g));
    for (int i = 0; i < argc; i++)
        if (ta[i] == NT_VAL) done_with(g, a[i]);  /* (values it made for the call) */
    if (vt >= 0) {
        cfmt(res, 64, "vt%d", vt);
        return NT_VAL;
    }
    cfmt(res, 64, c->ret == NT_BOOL ? "(t%d != 0)" : "t%d", t);
    return c->ret == NT_BOOL ? NT_BOOL : NT_NUM;
}

/* Is n a borrowed value: a value parameter, or an item of one (v[i][j])? */
static int is_value(Gen *g, Node *n) {
    if (n->kind == N_INDEX) return is_value(g, n->as.index.object);
    return n->kind == N_VAR && n->as.var.kind == VAR_LOCAL && type_of(g, n->as.var.index) == NT_VAL;
}

/* Is a method named `name` one of class k's own? */
static FuncDecl *own_method(Gen *g, int k, ObjString *name) {
    NodeList *ms = &g->classes[k].node->as.klass.methods;
    for (int i = 0; i < ms->count; i++)
        if (ms->items[i]->as.func->name == name) return ms->items[i]->as.func;
    return NULL;
}

/* The method `name` of the records in slot s: those of a parameter (a list's: its records), of
 * one class (the wrapper checks it): the class it already has, or the one class with such a
 * method. Only the class's own methods (a parent's could call one the class overrides). */
static Cand *receiver_method(Gen *g, int s, ObjString *name) {
    Cand *c = g->cur;
    if (s >= c->d->nparams) return NULL;  /* (a copy: its class is not known) */
    int k = c->cls[s] - 1;
    for (int i = 0; k < 0 && i < g->nclasses; i++)
        if (own_method(g, i, name)) {
            for (int j = i + 1; j < g->nclasses; j++)
                if (own_method(g, j, name)) return NULL;  /* (two classes have one) */
            k = i;
            c->cls[s] = k + 1;
            g->shape_changes++;  /* (its callers learn it too) */
        }
    FuncDecl *d = k >= 0 ? own_method(g, k, name) : NULL;
    for (int i = 0; d && i < g->ncands; i++)
        if (g->cands[i].d == d && g->cands[i].ok) return &g->cands[i];
    return NULL;
}

/* May this fn change the record (or list) in slot s, as a method changing `this` would? */
static int changeable(Gen *g, int s) {
    Cand *c = g->cur;
    if (s >= c->d->nparams) return 0;  /* (copies: let r = xs[i], a loop's) */
    if (c->loop) return !c->fixed[s];
    return (c->method && s == 0) || c->d->modes[s] != PARAM_LET;
}

/* x.name(args), x a record (or a row of a list of them) whose class has that method, native. */
static int gen_method(Gen *g, Node *n, char *res, int need) {
    Node *obj = n->as.method.object, *argv[NATIVE_MAX_PARAMS];
    NodeList *args = &n->as.method.args;
    Node *v = obj->kind == N_INDEX ? obj->as.index.object : obj;
    if (args->count >= NATIVE_MAX_PARAMS || v->kind != N_VAR || v->as.var.kind != VAR_LOCAL) return fail(g);
    Cand *m = receiver_method(g, v->as.var.index, n->as.method.name);
    if (!m || (writes_to(m->d->body, 0) && !changeable(g, v->as.var.index))) return fail(g);  /* (the VM's error) */
    argv[0] = obj;
    for (int i = 0; i < args->count; i++) argv[i + 1] = args->items[i];
    return gen_invoke(g, m, NULL, argv, args->count + 1, 1, res, need);
}

/* n, where a Bool is wanted (a value unboxed). */
static int bool_expr(Gen *g, Node *n, char *res) {
    int t = gen_expr(g, n, res);
    unbox(g, &t, res, NT_BOOL);
    return t;
}

static int emit_num_lit(double x, char *res) {
    if (x >= -9007199254740992.0 && x <= 9007199254740992.0 && x == (double)(int64_t)x && !(x == 0 && signbit(x))) {
        cfmt(res, 64, "(%lldLL)", (long long)x);  /* a whole number */
        return NT_INT;
    }
    number_literal(res, x);
    return NT_NUM;
}

static int gen_expr(Gen *g, Node *n, char *res) {
    char a[64], b[64];
    if (!g->failed) g->line = n->line;
    switch (n->kind) {
    case N_LITERAL:
        if (IS_NUM(n->as.literal)) return emit_num_lit(n->as.literal.as.number, res);
        if (!IS_BOOL(n->as.literal)) return fail(g);
        strcpy(res, n->as.literal.as.boolean ? "1" : "0");
        return NT_BOOL;
    case N_VAR: {
        Value cv;
        if (n->as.var.kind == VAR_GLOBAL && g->consts && map_get(g->consts, OBJ_VAL(n->as.var.name), &cv))
            return emit_num_lit(cv.as.number, res);
        int t = n->as.var.kind == VAR_LOCAL ? type_of(g, n->as.var.index) : 0;
        if (t == NT_VAL) {  /* a parameter's value, or a variable's (borrowed) */
            cfmt(res, 64, "%c%d", n->as.var.index < g->cur->d->nparams ? 'p' : 'V', n->as.var.index);
            return NT_VAL;
        }
        if (t == UNTYPED && g->cur->loop) t = loop_scalar(g, n->as.var.index, g->cur->hint[n->as.var.index]);
        if (t <= 0 || t >= NT_LNUM) return fail(g);  /* (a list or record is not a value here: it never leaves the fn) */
        if (g->u32_slot == n->as.var.index) cfmt(res, 64, "u%d", g->u32_slot);
        else cfmt(res, 64, "%c%d", letter(t), n->as.var.index);
        return t;
    }
    case N_UNARY: {
        int t = gen_expr(g, n->as.unary.operand, a);
        unbox(g, &t, a, (n->as.unary.op == T_MINUS || n->as.unary.op == T_TILDE) ? NT_NUM : NT_BOOL);
        int k = new_tmp(g);
        if (n->as.unary.op == T_TILDE) {
            if (t != NT_INT) return fail(g);
            sb_printf(g->out, "int64_t t%d = (int64_t)(~(uint64_t)%s);\n", k, a);
            if (!g->fast) sb_printf(g->out, "if (LUBE_OUT(t%d)) %s\n", k, bail(g));
            cfmt(res, 64, "t%d", k);
            return NT_INT;
        }
        if (n->as.unary.op != T_MINUS) {  /* not */
            if (t != NT_BOOL) return fail(g);
            sb_printf(g->out, "int t%d = !%s;\n", k, a);
        } else if (t == NT_INT && g->mode == 1) {  /* (-0 is a double's unless --fast) */
            if (!g->fast) sb_printf(g->out, "if (%s == 0) %s\n", a, bail(g));
            sb_printf(g->out, "int64_t t%d = (int64_t)(0ULL - (uint64_t)%s);\n", k, a);
        } else if (NUMERIC(t)) {
            as_double(t, a, b);
            sb_printf(g->out, "double t%d = -%s;\n", k, b);
            t = NT_NUM;
        } else {
            return fail(g);
        }
        cfmt(res, 64, "t%d", k);
        return n->as.unary.op != T_MINUS ? NT_BOOL : t;
    }
    case N_BINARY: {
        int ta = gen_expr(g, n->as.binary.left, a);
        int tb = ta ? gen_expr(g, n->as.binary.right, b) : 0;  /* (values: unboxed as the other side is) */
        unbox(g, &ta, a, tb == NT_BOOL ? NT_BOOL : NT_NUM);
        unbox(g, &tb, b, ta == NT_BOOL ? NT_BOOL : NT_NUM);
        if (!ta || !tb) return fail(g);
        return gen_binop(g, n->as.binary.op, ta, a, tb, b, res);
    }
    case N_LIST: {  /* [a, b]: a new value (its items given to it) */
        g->has_alloc = 1;
        NodeList *items = &n->as.items;
        char it[64], bx[64], pair_e[2][96];
        int k = new_vt(g), owned[64], nowned = 0;
        const char *mpe = g->cur->ret == NT_VAL && !g->mode ? "mp" : "lube_pool_current()";
        StrBuf all;
        sb_init(&all);
        sb_putc(&all, ' ');
        for (int i = 0; i < items->count && !g->failed; i++) {
            int t = gen_expr(g, items->items[i], it);
            if (items->count > 64 || !boxed(t, it, bx)) {
                fail(g);
                break;
            }
            if (t == NT_VAL && !strncmp(it, "vt", 2)) owned[nowned++] = atoi(it + 2);
            int borrow = t == NT_VAL && strncmp(it, "vt", 2);
            if (i < 2) cfmt(pair_e[i], sizeof pair_e[i], borrow ? "retain(%s)" : "%s", bx);
            sb_printf(&all, borrow ? "retain(%s), " : "%s, ", bx);  /* (borrowed: one more owner) */
        }
        if (!g->failed && items->count == 0)
            sb_printf(g->out, "vt%d = lube_nv_empty(%s);\n", k, mpe);
        else if (!g->failed && items->count == 2)
            sb_printf(g->out, "vt%d = lube_nv_list2(%s, %s, %s);\n", k, mpe, pair_e[0], pair_e[1]);
        else if (!g->failed)
            sb_printf(g->out, "{\nValue it%d[] = {%s};\nvt%d = lube_nv_list(%d, it%d);\n}\n", k, all.data, k, items->count, k);
        for (int i = 0; i < nowned; i++) sb_printf(g->out, "vt%d = NIL_VAL;\n", owned[i]);  /* (the list's now) */
        sb_free(&all);
        if (g->failed) return 0;
        cfmt(res, 64, "vt%d", k);
        return NT_VAL;
    }
    case N_AND:
    case N_OR: {  /* both Bools; the right one only runs when it decides */
        if (bool_expr(g, n->as.binary.left, a) != NT_BOOL) return fail(g);
        int k = new_tmp(g);
        sb_printf(g->out, "int t%d = %s;\nif (%st%d) {\n", k, a, n->kind == N_AND ? "" : "!", k);
        if (bool_expr(g, n->as.binary.right, b) != NT_BOOL) return fail(g);
        sb_printf(g->out, "t%d = %s;\n}\n", k, b);
        cfmt(res, 64, "t%d", k);
        return NT_BOOL;
    }
    case N_CALL:
        return gen_call(g, n, res, 1);
    case N_METHOD:
        return gen_method(g, n, res, 1);
    case N_FIELD: {  /* xs[i].x, r.x: a record's field */
        char p[64];
        if (!field_place(g, n, p)) return fail(g);
        int t = new_tmp(g);
        sb_printf(g->out, "%s t%d = %s;\n", g->mode == 1 ? "int64_t" : "double", t, p);
        cfmt(res, 64, "t%d", t);
        return g->mode == 1 ? NT_INT : NT_NUM;
    }
    case N_INDEX: {  /* xs[i], xs a list of the fn's own */
        if (is_value(g, n->as.index.object)) {  /* v[i], v a value (borrowed): its item, borrowed too */
            char ix[64], dx[64];
            int to = gen_expr(g, n->as.index.object, a), ti = to ? gen_expr(g, n->as.index.index, ix) : 0;
            unbox(g, &ti, ix, NT_NUM);
            if (to != NT_VAL || !NUMERIC(ti)) return fail(g);
            int k = new_tmp(g);
            if (ti == NT_INT) {
                sb_printf(g->out, "Value vb%d;\nif (lube_nv_index_%s(%s, %s, &vb%d)) %s\n", k,
                          nonneg(g, ix) ? "nn" : "i", a, ix, k, bail(g));
            } else {
                as_double(ti, ix, dx);
                sb_printf(g->out, "Value vb%d;\nif (lube_nv_index(%s, %s, &vb%d)) %s\n", k, a, dx, k, bail(g));
            }
            cfmt(res, 64, "vb%d", k);
            return NT_VAL;
        }
        int lt = list_slot(g, n->as.index.object), k, s = lt ? n->as.index.object->as.var.index : -1;
        if (!lt || !(k = gen_index(g, s, lt, n->as.index.index, NULL))) return fail(g);
        k--;
        int t = new_tmp(g), hp = 0, il = IS_ILIST(g, s, lt);
        const char *et = il ? "int64_t" : LIST_NUM(lt) ? "double" : "int";
        for (int h = 0; h < g->nhoist; h++)
            if (g->hoist[h].kind == 1 && g->hoist[h].use_hp && g->hoist[h].slot == s) hp = 1;
        if (hp)
            sb_printf(g->out, "%s t%d = Hp_%d[k%d];\n", et, t, s, k);
        else
            sb_printf(g->out, "%s t%d = L%c%d.a[k%d];\n", et, t, LCHAR_S(g, s, lt), s, k);
        cfmt(res, 64, "t%d", t);
        return il ? NT_INT : LIST_NUM(lt) ? NT_NUM : NT_BOOL;
    }
    default:  /* text, objects, closures...: not native */
        return fail(g);
    }
}

/* ---------- statements ---------- */

/* xs[i] op= value, xs a list of the fn's own: the index first, then the value, as the VM does. */
static void gen_item_assign(Gen *g, Node *n) {
    Node *target = n->as.assign.target, *list = target->as.index.object;
    int lt = list_slot(g, list), s = lt ? list->as.var.index : -1, il = lt ? IS_ILIST(g, s, lt) : 0;
    int k = lt ? gen_index(g, s, lt, target->as.index.index, NULL) : 0;
    char v[64], d[64], cur[64], r[64], L = LCHAR_S(g, s, lt);
    int t = k ? gen_expr(g, n->as.assign.value, v) : 0;
    unbox(g, &t, v, LIST_NUM(lt) ? NT_NUM : NT_BOOL);
    TokenType op = n->as.assign.op;
    if (!t || (il ? t != NT_INT : LIST_NUM(lt) ? !NUMERIC(t) : t != NT_BOOL || op != T_ASSIGN)) {
        fail(g);
        return;
    }
    int hp = 0;
    for (int h = 0; h < g->nhoist; h++)
        if (g->hoist[h].kind == 1 && g->hoist[h].use_hp && g->hoist[h].slot == s) hp = 1;
    if (op != T_ASSIGN) {  /* (Numbers) */
        TokenType bin = op == T_PLUS_EQ ? T_PLUS : op == T_MINUS_EQ ? T_MINUS : op == T_STAR_EQ ? T_STAR
                      : op == T_SLASH_EQ ? T_SLASH : T_PERCENT;
        if (hp) cfmt(cur, sizeof cur, "Hp_%d[k%d]", s, k - 1);
        else cfmt(cur, sizeof cur, "L%c%d.a[k%d]", L, s, k - 1);
        t = gen_binop(g, bin, il ? NT_INT : NT_NUM, cur, t, v, r);
        if (il && t != NT_INT) {
            fail(g);
            return;
        }
        cfmt(v, sizeof v, "%s", r);
    }
    if (LIST_NUM(lt) && !il) as_double(t, v, d);
    else cfmt(d, sizeof d, "%s", v);
    if (hp) sb_printf(g->out, "Hp_%d[k%d] = %s;\n", s, k - 1, d);
    else sb_printf(g->out, "L%c%d.a[k%d] = %s;\n", L, s, k - 1, d);
}

/* xs[i].x op= value, r.x op= value: a record's field (a Number). */
static void gen_field_assign(Gen *g, Node *n) {
    char place[64], v[64], r[64];
    int t = field_place(g, n->as.assign.target, place) ? gen_expr(g, n->as.assign.value, v) : 0;
    unbox(g, &t, v, NT_NUM);
    TokenType op = n->as.assign.op;
    if (!NUMERIC(t)) {
        fail(g);
        return;
    }
    if (g->mode == 1) {
        if (t != NT_INT) {
            fail(g);
            return;
        }
        if (op != T_ASSIGN) {
            TokenType bin = op == T_PLUS_EQ ? T_PLUS : op == T_MINUS_EQ ? T_MINUS : op == T_STAR_EQ ? T_STAR
                          : op == T_SLASH_EQ ? T_SLASH : T_PERCENT;
            t = gen_binop(g, bin, NT_INT, place, t, v, r);
            if (t != NT_INT) {
                fail(g);
                return;
            }
            cfmt(v, sizeof v, "%s", r);
        }
        sb_printf(g->out, "%s = %s;\n", place, v);
        return;
    }
    if (op != T_ASSIGN) {
        TokenType bin = op == T_PLUS_EQ ? T_PLUS : op == T_MINUS_EQ ? T_MINUS : op == T_STAR_EQ ? T_STAR
                      : op == T_SLASH_EQ ? T_SLASH : T_PERCENT;
        t = gen_binop(g, bin, NT_NUM, place, t, v, r);
        cfmt(v, sizeof v, "%s", r);
    }
    as_double(t, v, r);
    sb_printf(g->out, "%s = %s;\n", place, r);
}

static void gen_assign(Gen *g, Node *n) {
    Node *target = n->as.assign.target;
    char v[64], r[64], cur[64];
    int t;
    if (target->kind == N_FIELD) {
        gen_field_assign(g, n);
        return;
    }
    if (target->kind == N_INDEX) {
        gen_item_assign(g, n);
        return;
    }
    if (target->kind == N_VAR && target->as.var.kind == VAR_LOCAL && n->as.assign.op == T_ASSIGN &&
        is_list_expr(n->as.assign.value)) {  /* xs = [..]: a list of the fn's own again */
        gen_list_into(g, target->as.var.index, n->as.assign.value);
        return;
    }
    if (target->kind != N_VAR || target->as.var.kind != VAR_LOCAL || !(t = gen_expr(g, n->as.assign.value, v))) {
        fail(g);
        return;
    }
    int slot = target->as.var.index, st = type_of(g, slot);
    TokenType op = n->as.assign.op;
    if (t == NT_VAL && st == NT_VAL && op == T_ASSIGN && strncmp(v, "vt", 2)) {  /* a value variable: another borrowed one */
        sb_printf(g->out, "%c%d = %s;\n", slot < g->cur->d->nparams ? 'p' : 'V', slot, v);
        return;
    }
    unbox(g, &t, v, st == NT_BOOL ? NT_BOOL : NT_NUM);
    if (st == UNTYPED) st = loop_scalar(g, slot, op == T_ASSIGN ? t : NT_NUM);  /* (a loop's global) */
    if (slot == g->u32_slot) {
        if (op == T_PLUS_EQ) sb_printf(g->out, "u%d += 1;\n", slot);
        else sb_printf(g->out, "u%d = (uint32_t)%s;\n", slot, v);
        return;
    }
    if (op == T_ASSIGN) {
        store(g, slot, t, v);
        return;
    }
    if (g->acc[slot] && st == NT_INT && t == NT_INT && (op == T_PLUS_EQ || op == T_MINUS_EQ)) {  /* (see loop_accs) */
        if (op == T_MINUS_EQ || !nonneg(g, v)) mark_neg(g, slot);
        sb_printf(g->out, "i%d = (int64_t)((uint64_t)i%d %c (uint64_t)%s);\n", slot, slot,
                  op == T_PLUS_EQ ? '+' : '-', v);
        if (!(g->u32_defer_ovf == g->acc[slot] && op == T_PLUS_EQ && is_u32_expr(g, v)))
            sb_printf(g->out, "ovf%d |= LUBE_OUT(i%d);\n", g->acc[slot] - 1, slot);
        return;
    }
    TokenType bin = op == T_PLUS_EQ ? T_PLUS : op == T_MINUS_EQ ? T_MINUS : op == T_STAR_EQ ? T_STAR
                  : op == T_SLASH_EQ ? T_SLASH : op == T_AMP_EQ ? T_AMP : op == T_CARET_EQ ? T_CARET
                  : op == T_SHL_EQ ? T_SHL : op == T_SHR_EQ ? T_SHR : T_PERCENT;
    cfmt(cur, sizeof cur, "%c%d", letter(st), slot);
    int rt = st && NUMERIC(st) && NUMERIC(t) ? gen_binop(g, bin, st, cur, t, v, r) : fail(g);
    if (rt) store(g, slot, rt, r);
}

static int writes_list(NodeList *l, int s);

/* Might code n change something in slot s (s = .., s.x = .., s[i].x = ..,
 * f(&s), f(&s[i]), s.method())? (Code that cannot be native says yes.) */
static int writes_to(Node *n, int s) {
    Node *v;
    if (!n) return 0;
    switch (n->kind) {
    case N_LITERAL: case N_VAR: case N_BREAK: case N_CONTINUE:
        return 0;
    case N_ASSIGN:
        v = place_var(n->as.assign.target);
        return (v && v->as.var.index == s) || writes_to(n->as.assign.target, s) || writes_to(n->as.assign.value, s);
    case N_REF:
        v = place_var(n->as.expr);
        return (v && v->as.var.index == s) || writes_to(n->as.expr, s);
    case N_METHOD:  /* (a method may change its object) */
        v = place_var(n->as.method.object);
        return (v && v->as.var.index == s) || writes_to(n->as.method.object, s) || writes_list(&n->as.method.args, s);
    case N_UNARY: return writes_to(n->as.unary.operand, s);
    case N_BINARY: case N_AND: case N_OR: return writes_to(n->as.binary.left, s) || writes_to(n->as.binary.right, s);
    case N_CALL: return writes_to(n->as.call.callee, s) || writes_list(&n->as.call.args, s);
    case N_INDEX: return writes_to(n->as.index.object, s) || writes_to(n->as.index.index, s);
    case N_FIELD: return writes_to(n->as.field.object, s);
    case N_RANGE: return writes_to(n->as.range.start, s) || writes_to(n->as.range.end, s);
    case N_LIST: return writes_list(&n->as.items, s);
    case N_TYPED_LIST: return writes_list(&n->as.tlist.items, s);
    case N_EXPR: case N_RETURN: return writes_to(n->as.expr, s);
    case N_LET:
        return (n->as.let.var.kind == VAR_LOCAL && n->as.let.var.index == s) ||
               (!n->as.let.is_fn && writes_to(n->as.let.value, s));
    case N_BLOCK: return writes_list(&n->as.block.stmts, s);
    case N_UNSAFE: return writes_to(n->as.unsafe_b.body, s);
    case N_IF:
        return writes_to(n->as.if_s.cond, s) || writes_to(n->as.if_s.then_branch, s) || writes_to(n->as.if_s.else_branch, s);
    case N_WHILE: return writes_to(n->as.while_s.cond, s) || writes_to(n->as.while_s.body, s);
    case N_FOR:
        return (n->as.for_s.first.kind == VAR_LOCAL && n->as.for_s.first.index == s) ||
               (n->as.for_s.two && n->as.for_s.second.kind == VAR_LOCAL && n->as.for_s.second.index == s) ||
               writes_to(n->as.for_s.iter, s) || writes_to(n->as.for_s.body, s);
    default: return 1;
    }
}

static int writes_list(NodeList *l, int s) {
    for (int i = 0; i < l->count; i++)
        if (writes_to(l->items[i], s)) return 1;
    return 0;
}

static int acc_list(NodeList *l, int s);

/* How code n uses slot s: only as an accumulator (s += x, s -= x, x not
 * reading s): how many times; -1 if any other way (or code it does not know). */
static int acc_uses(Node *n, int s) {
    int a, b;
    if (!n) return 0;
    switch (n->kind) {
    case N_LITERAL: case N_BREAK: case N_CONTINUE: return 0;
    case N_VAR: return n->as.var.kind == VAR_LOCAL && n->as.var.index == s ? -1 : 0;
    case N_ASSIGN: {
        Node *t = n->as.assign.target;
        if (t->kind == N_VAR && t->as.var.kind == VAR_LOCAL && t->as.var.index == s)
            return (n->as.assign.op == T_PLUS_EQ || n->as.assign.op == T_MINUS_EQ) && !acc_uses(n->as.assign.value, s) ? 1 : -1;
        a = acc_uses(t, s);
        b = acc_uses(n->as.assign.value, s);
        break;
    }
    case N_UNARY: return acc_uses(n->as.unary.operand, s);
    case N_BINARY: case N_AND: case N_OR:
        a = acc_uses(n->as.binary.left, s);
        b = acc_uses(n->as.binary.right, s);
        break;
    case N_CALL:
        a = acc_uses(n->as.call.callee, s);
        b = acc_list(&n->as.call.args, s);
        break;
    case N_METHOD:
        a = acc_uses(n->as.method.object, s);
        b = acc_list(&n->as.method.args, s);
        break;
    case N_INDEX:
        a = acc_uses(n->as.index.object, s);
        b = acc_uses(n->as.index.index, s);
        break;
    case N_FIELD: return acc_uses(n->as.field.object, s);
    case N_RANGE:
        a = acc_uses(n->as.range.start, s);
        b = acc_uses(n->as.range.end, s);
        break;
    case N_REF: case N_EXPR: case N_RETURN: return acc_uses(n->as.expr, s);
    case N_LIST: return acc_list(&n->as.items, s);
    case N_TYPED_LIST: return acc_list(&n->as.tlist.items, s);
    case N_LET:
        if (n->as.let.var.kind == VAR_LOCAL && n->as.let.var.index == s) return -1;
        return n->as.let.is_fn ? -1 : acc_uses(n->as.let.value, s);
    case N_BLOCK: return acc_list(&n->as.block.stmts, s);
    case N_UNSAFE: return acc_uses(n->as.unsafe_b.body, s);
    case N_IF:
        a = acc_uses(n->as.if_s.cond, s);
        b = acc_uses(n->as.if_s.then_branch, s);
        if (a < 0 || b < 0) return -1;
        a += b;
        b = acc_uses(n->as.if_s.else_branch, s);
        break;
    case N_WHILE:
        a = acc_uses(n->as.while_s.cond, s);
        b = acc_uses(n->as.while_s.body, s);
        break;
    case N_FOR:
        if ((n->as.for_s.first.kind == VAR_LOCAL && n->as.for_s.first.index == s) ||
            (n->as.for_s.two && n->as.for_s.second.kind == VAR_LOCAL && n->as.for_s.second.index == s))
            return -1;  /* LCOV_EXCL_LINE: gen_scoped_block cleared out-of-scope slots */
        a = acc_uses(n->as.for_s.iter, s);
        b = acc_uses(n->as.for_s.body, s);
        break;
    default: return -1;
    }
    return a < 0 || b < 0 ? -1 : a + b;
}

static int acc_list(NodeList *l, int s) {
    int c = 0;
    for (int i = 0; i < l->count; i++) {
        int k = acc_uses(l->items[i], s);
        if (k < 0) return -1;
        c += k;
    }
    return c;
}

/* Loop n's accumulators: whole-number variables it only adds to (total +=
 * x). Nothing in it depends on them, so their bound (2^53) is checked once,
 * after it (they add with wraparound meanwhile, sticking in ovf<k> when out
 * of bounds): a return in it cannot be using them. Returns k (-1: none). */
static int loop_accs(Gen *g, Node *n) {
    int k = -1, nslots = g->cur->d->nslots;
    if (g->fast) return -1;  /* (nothing checked: plain additions) */
    for (int s = 0; s < nslots; s++) {
        if (type_of(g, s) != NT_INT || g->acc[s] || acc_uses(n, s) <= 0) continue;
        if (k < 0) {
            k = new_tmp(g);
            sb_printf(g->out, "uint64_t ovf%d = 0;\n", k);
        }
        g->acc[s] = k + 1;
    }
    return k;
}

static void loop_accs_end(Gen *g, int k) {
    if (k < 0) return;
    for (int s = 0; s < g->cur->d->nslots; s++)
        if (g->acc[s] == k + 1) g->acc[s] = 0;
    sb_printf(g->out, "if (ovf%d) %s\n", k, bail(g));
}

/* Whole-number literal in [lo, hi], or -1. */
static int int_lit(Node *n, int64_t lo, int64_t hi) {
    if (!n || n->kind != N_LITERAL || !IS_NUM(n->as.literal)) return -1;
    double x = n->as.literal.as.number;
    if (x < (double)lo || x > (double)hi || x != (double)(int64_t)x || (x == 0 && signbit(x))) return -1;
    return 1;
}

static int is_local_slot(Node *n, int s) {
    return n && n->kind == N_VAR && n->as.var.kind == VAR_LOCAL && n->as.var.index == s;
}

/* Is stmt `i += 1` or `i = i + 1` on local slot s? */
static int is_inc1_stmt(Node *stmt, int s) {
    if (!stmt || stmt->kind != N_EXPR || stmt->as.expr->kind != N_ASSIGN) return 0;
    Node *a = stmt->as.expr, *v = a->as.assign.value;
    if (!is_local_slot(a->as.assign.target, s)) return 0;
    if (a->as.assign.op == T_PLUS_EQ) return int_lit(v, 1, 1) > 0;
    return a->as.assign.op == T_ASSIGN && v->kind == N_BINARY && v->as.binary.op == T_PLUS &&
           is_local_slot(v->as.binary.left, s) && int_lit(v->as.binary.right, 1, 1) > 0;
}

/* Pure math builtins (sqrt, abs, ...) have no side effects and cannot resize lists or mutate locals.
 * flags: bit 0 = forbid N_RETURN; bit 1 = allow nested N_WHILE. */
static int has_call_or_loop_u32(Gen *g, Node *n, int flags) {
    if (!n) return 0;
    switch (n->kind) {
    case N_LITERAL: case N_VAR: return 0;
    case N_WHILE:
        return (flags & 2) ? (has_call_or_loop_u32(g, n->as.while_s.cond, flags) ||
                              has_call_or_loop_u32(g, n->as.while_s.body, flags)) : 1;
    case N_BREAK: case N_CONTINUE: case N_METHOD: case N_FOR: return 1;
    case N_RETURN: return (flags & 1) || has_call_or_loop_u32(g, n->as.expr, flags);
    case N_CALL: {
        Node *callee = n->as.call.callee;
        NodeList *args = &n->as.call.args;
        if (callee->kind != N_VAR) return 1;
        int is_math = callee->as.var.kind == VAR_GLOBAL && !map_get(g->declared, OBJ_VAL(callee->as.var.name), NULL) &&
                      (builtin(callee->as.var.name, args->count) != NULL || !strcmp(callee->as.var.name->chars, "len"));
        Cand *cc = (!is_math && (flags & 2) && callee->as.var.kind == VAR_GLOBAL) ? cand_for(g, callee->as.var.name) : NULL;
        if (!is_math && (!cc || cc == g->cur)) return 1;
        for (int i = 0; i < args->count; i++)
            if (has_call_or_loop_u32(g, args->items[i], flags)) return 1;
        return 0;
    }
    case N_UNARY: return has_call_or_loop_u32(g, n->as.unary.operand, flags);
    case N_REF: case N_EXPR: return has_call_or_loop_u32(g, n->as.expr, flags);
    case N_BINARY: case N_AND: case N_OR:
        return has_call_or_loop_u32(g, n->as.binary.left, flags) || has_call_or_loop_u32(g, n->as.binary.right, flags);
    case N_ASSIGN:
        return has_call_or_loop_u32(g, n->as.assign.target, flags) || has_call_or_loop_u32(g, n->as.assign.value, flags);
    case N_LET: return n->as.let.is_fn || has_call_or_loop_u32(g, n->as.let.value, flags);
    case N_BLOCK:
        for (int i = 0; i < n->as.block.stmts.count; i++)
            if (has_call_or_loop_u32(g, n->as.block.stmts.items[i], flags)) return 1;
        return 0;
    case N_UNSAFE:
        return has_call_or_loop_u32(g, n->as.unsafe_b.body, flags);
    case N_IF:
        return has_call_or_loop_u32(g, n->as.if_s.cond, flags) || has_call_or_loop_u32(g, n->as.if_s.then_branch, flags) ||
               has_call_or_loop_u32(g, n->as.if_s.else_branch, flags);
    case N_INDEX: return has_call_or_loop_u32(g, n->as.index.object, flags) || has_call_or_loop_u32(g, n->as.index.index, flags);
    case N_FIELD: return has_call_or_loop_u32(g, n->as.field.object, flags);
    default: return 1;
    }
}

/* Might n (already verified by has_call_or_loop_u32) reassign list slot s? (Element writes s[i] = v do not resize.) */
static int resizes_slot(Node *n, int s) {
    if (!n) return 0;
    switch (n->kind) {
    case N_EXPR: return resizes_slot(n->as.expr, s);
    case N_ASSIGN: return is_local_slot(n->as.assign.target, s);
    case N_BLOCK:
        for (int i = 0; i < n->as.block.stmts.count; i++)
            if (resizes_slot(n->as.block.stmts.items[i], s)) return 1;
        return 0;
    case N_IF:
        return resizes_slot(n->as.if_s.then_branch, s) || resizes_slot(n->as.if_s.else_branch, s);
    case N_WHILE:
        return resizes_slot(n->as.while_s.body, s);
    default: return 0;
    }
}

static int match_hoist_idx(Gen *g, Node *idx, Node *body, int ws, int *base_out, int *fixed_out) {
    if (!idx) return 0;
    if (is_local_slot(idx, ws)) {
        *base_out = -1;
        *fixed_out = -1;
        return 1;
    }
    if (idx->kind == N_VAR && idx->as.var.kind == VAR_LOCAL) {
        int s = idx->as.var.index;
        if (s != ws && type_of(g, s) == NT_INT && !writes_to(body, s)) {
            *base_out = -1;
            *fixed_out = s;
            return 1;
        }
        return 0;
    }
    if (idx->kind == N_BINARY && idx->as.binary.op == T_PLUS) {
        Node *l = idx->as.binary.left, *r = idx->as.binary.right, *other = NULL;
        if (is_local_slot(l, ws)) other = r;
        else if (is_local_slot(r, ws)) other = l;
        if (other && other->kind == N_VAR && other->as.var.kind == VAR_LOCAL) {
            int b = other->as.var.index;
            if (b != ws && type_of(g, b) == NT_INT && !writes_to(body, b)) {
                *base_out = b;
                *fixed_out = -1;
                return 1;
            }
        }
    }
    return 0;
}

static int find_hoist(Gen *g, int kind, int slot, Node *idx) {
    if (g->nhoist <= 0 || g->u32_slot < 0 || !idx) return -1;
    int ws = g->u32_slot, base = -2, fixed = -2;
    if (is_local_slot(idx, ws)) base = -1, fixed = -1;
    else if (idx->kind == N_VAR && idx->as.var.kind == VAR_LOCAL) base = -1, fixed = idx->as.var.index;
    else if (idx->kind == N_BINARY && idx->as.binary.op == T_PLUS) {
        Node *l = idx->as.binary.left, *r = idx->as.binary.right, *other = NULL;
        if (is_local_slot(l, ws)) other = r;
        else if (is_local_slot(r, ws)) other = l;
        if (other && other->kind == N_VAR && other->as.var.kind == VAR_LOCAL) base = other->as.var.index, fixed = -1;
    }
    if (base == -2) return -1;
    for (int i = 0; i < g->nhoist; i++) {
        HoistCheck *h = &g->hoist[i];
        if (h->kind == kind && h->slot == slot && h->base == base && h->fixed == fixed) return i;
    }
    return -1;
}

static int emit_hoist_index(Gen *g, int hi) {
    HoistCheck *h = &g->hoist[hi];
    int k = new_tmp(g);
    if (h->fixed >= 0) sb_printf(g->out, "int64_t k%d = i%d;\n", k, h->fixed);
    else if (h->base >= 0) sb_printf(g->out, "int64_t k%d = i%d + (int64_t)u%d;\n", k, h->base, g->u32_slot);
    else sb_printf(g->out, "int64_t k%d = (int64_t)u%d;\n", k, g->u32_slot);
    return k;
}

static void add_hoist(HoistCheck *list, int *nh, int kind, int slot, int base, int fixed, int ltype) {
    for (int i = 0; i < *nh; i++)
        if (list[i].kind == kind && list[i].slot == slot && list[i].base == base && list[i].fixed == fixed) return;
    if (*nh >= NATIVE_MAX_HOIST) return;
    list[*nh].kind = kind;
    list[*nh].slot = slot;
    list[*nh].base = base;
    list[*nh].fixed = fixed;
    list[*nh].ltype = ltype;
    list[*nh].use_hp = 0;
    (*nh)++;
}

static void collect_hoists(Gen *g, Node *n, Node *body, int ws, HoistCheck *list, int *nh) {
    if (!n || *nh >= NATIVE_MAX_HOIST) return;
    switch (n->kind) {
    case N_INDEX: {
        int base = -1, fixed = -1;
        int lt = list_slot(g, n->as.index.object);
        if (lt) {
            int s = n->as.index.object->as.var.index;
            if (!resizes_slot(body, s) && match_hoist_idx(g, n->as.index.index, body, ws, &base, &fixed))
                add_hoist(list, nh, 1, s, base, fixed, lt);
        } else {
            int rs = record(g, n->as.index.object, NT_RLIST);
            if (rs && match_hoist_idx(g, n->as.index.index, body, ws, &base, &fixed))
                add_hoist(list, nh, 2, rs - 1, base, fixed, 0);
        }
        collect_hoists(g, n->as.index.object, body, ws, list, nh);
        collect_hoists(g, n->as.index.index, body, ws, list, nh);
    } break;
    case N_FIELD: collect_hoists(g, n->as.field.object, body, ws, list, nh); break;
    case N_UNARY: collect_hoists(g, n->as.unary.operand, body, ws, list, nh); break;
    case N_EXPR: case N_REF: case N_RETURN: collect_hoists(g, n->as.expr, body, ws, list, nh); break;
    case N_BINARY: case N_AND: case N_OR:
        collect_hoists(g, n->as.binary.left, body, ws, list, nh);
        collect_hoists(g, n->as.binary.right, body, ws, list, nh);
        break;
    case N_ASSIGN:
        collect_hoists(g, n->as.assign.target, body, ws, list, nh);
        collect_hoists(g, n->as.assign.value, body, ws, list, nh);
        break;
    case N_LET:
        if (!n->as.let.is_fn) collect_hoists(g, n->as.let.value, body, ws, list, nh);
        break;
    case N_BLOCK:
        for (int i = 0; i < n->as.block.stmts.count; i++) collect_hoists(g, n->as.block.stmts.items[i], body, ws, list, nh);
        break;
    case N_IF:
        collect_hoists(g, n->as.if_s.cond, body, ws, list, nh);
        collect_hoists(g, n->as.if_s.then_branch, body, ws, list, nh);
        collect_hoists(g, n->as.if_s.else_branch, body, ws, list, nh);
        break;
    case N_CALL:
        for (int i = 0; i < n->as.call.args.count; i++) collect_hoists(g, n->as.call.args.items[i], body, ws, list, nh);
        break;
    default: break;
    }
}

/* Is stmt `s += step` on local slot s with loop-invariant local NT_INT `step`? Returns step's slot, or -1. */
static int is_inc_var_stmt(Gen *g, Node *stmt, Node *body, int s) {
    Node *a = stmt && stmt->kind == N_EXPR && stmt->as.expr->kind == N_ASSIGN ? stmt->as.expr : NULL;
    Node *v = a && a->as.assign.op == T_PLUS_EQ && is_local_slot(a->as.assign.target, s) ? a->as.assign.value : NULL;
    int st = v && v->kind == N_VAR && v->as.var.kind == VAR_LOCAL ? v->as.var.index : -1;
    return (st >= 0 && st != s && type_of(g, st) == NT_INT && !writes_to(body, st)) ? st : -1;
}

/* Simple counting while loop (`i < lim` / `i <= lim`, body increments i once by +1 or +step with no calls/ctrl):
 * sets *slot, *lim_node, *inc (1 for <=, 0 for <), *inc_last, *step_slot (-1 for +1, else local step slot), and *has_nested. */
static int u32_while_parts(Gen *g, Node *n, int *slot, Node **lim_node, int *inc, int *inc_last, int *step_slot, int *has_nested) {
    Node *cond = n->as.while_s.cond, *body = n->as.while_s.body;
    if (!cond || cond->kind != N_BINARY || !body || body->kind != N_BLOCK) return 0;
    TokenType op = cond->as.binary.op;
    Node *idx, *lim;
    if (op == T_LT || op == T_LE) idx = cond->as.binary.left, lim = cond->as.binary.right, *inc = op == T_LE;
    else if (op == T_GT || op == T_GE) idx = cond->as.binary.right, lim = cond->as.binary.left, *inc = op == T_GE;
    else return 0;
    if (!idx || idx->kind != N_VAR || idx->as.var.kind != VAR_LOCAL) return 0;
    int s = idx->as.var.index, leaf = !has_call_or_loop_u32(g, body, 1);
    if (type_of(g, s) != NT_INT || (!leaf && has_call_or_loop_u32(g, body, 3))) return 0;
    if (lim->kind == N_LITERAL) {
        if (int_lit(lim, 0, (int64_t)UINT32_MAX - *inc) <= 0) return 0;
    } else if (lim->kind == N_VAR && lim->as.var.kind == VAR_LOCAL) {
        int ls = lim->as.var.index;
        if (type_of(g, ls) != NT_INT || ls == s || writes_to(body, ls)) return 0;
    } else {
        return 0;
    }
    int inc_pos = -1, step = -1;
    NodeList *stmts = &body->as.block.stmts;
    for (int i = 0; i < stmts->count; i++) {
        int st = -1;
        if (is_inc1_stmt(stmts->items[i], s) ||
            (leaf && i == stmts->count - 1 && (st = is_inc_var_stmt(g, stmts->items[i], body, s)) >= 0)) {
            if (inc_pos >= 0) return 0;
            inc_pos = i;
            step = st;
        } else if (writes_to(stmts->items[i], s)) return 0;
    }
    if (inc_pos < 0 || (!leaf && inc_pos != stmts->count - 1)) return 0;
    *slot = s;
    *lim_node = lim;
    *inc_last = inc_pos == stmts->count - 1;
    *step_slot = step;
    *has_nested = !leaf;
    return 1;
}

/* Detects `while i <(=) lim { if flags[i] { acc += 1; mut j = i * i; while j <(=) lim { ... } } i += 1 }`
 * where flags[i] is a hoisted Bool list: once i * i exceeds lim, the inner loop runs 0 times, so the tail
 * splits into a branchless SIMD-vectorizable popcount over flags[i..lim]. */
static int monotonic_quad_split(Gen *g, Node *n, int ws, Node *lim, int inc, const HoistCheck *hoists, int nh,
                                int *out_ls, int *out_acc) {
    NodeList *stmts = &n->as.while_s.body->as.block.stmts;
    Node *ifs = (g->mode == 1 && lim->kind == N_VAR && lim->as.var.kind == VAR_LOCAL && stmts->count == 2 &&
                 stmts->items[0]->kind == N_IF) ? stmts->items[0] : NULL;
    Node *cond = ifs && !ifs->as.if_s.else_branch ? ifs->as.if_s.cond : NULL;
    NodeList *ts = (cond && cond->kind == N_INDEX && ifs->as.if_s.then_branch &&
                    ifs->as.if_s.then_branch->kind == N_BLOCK) ? &ifs->as.if_s.then_branch->as.block.stmts : NULL;
    Node *s0 = ts && ts->count == 3 && ts->items[0]->kind == N_EXPR ? ts->items[0]->as.expr : NULL;
    Node *s1 = ts && ts->count == 3 ? ts->items[1] : NULL, *s2 = ts && ts->count == 3 ? ts->items[2] : NULL;
    int ls = (cond && cond->as.index.object->kind == N_VAR && cond->as.index.object->as.var.kind == VAR_LOCAL &&
              is_local_slot(cond->as.index.index, ws)) ? cond->as.index.object->as.var.index : -1;
    int acc_s = (s0 && s0->kind == N_ASSIGN && s0->as.assign.target->kind == N_VAR &&
                 s0->as.assign.target->as.var.kind == VAR_LOCAL) ? s0->as.assign.target->as.var.index : -1;
    int l_hoisted = 0;
    for (int h = 0; ls >= 0 && h < nh; h++)
        if (hoists[h].kind == 1 && hoists[h].slot == ls && hoists[h].base < 0 && hoists[h].fixed < 0) l_hoisted = 1;
    if (!(l_hoisted && (type_of(g, ls) == NT_LBOOL || type_of(g, ls) == NT_TLBOOL) &&
          acc_s >= 0 && acc_s != ws && acc_s != lim->as.var.index && type_of(g, acc_s) == NT_INT &&
          is_inc1_stmt(ts->items[0], acc_s) && s1->kind == N_LET && !s1->as.let.is_fn &&
          s1->as.let.value->kind == N_BINARY && s1->as.let.value->as.binary.op == T_STAR &&
          is_local_slot(s1->as.let.value->as.binary.left, ws) && is_local_slot(s1->as.let.value->as.binary.right, ws) &&
          s2->kind == N_WHILE && s2->as.while_s.cond && s2->as.while_s.cond->kind == N_BINARY &&
          s2->as.while_s.cond->as.binary.op == (inc ? T_LE : T_LT) &&
          is_local_slot(s2->as.while_s.cond->as.binary.left, s1->as.let.var.index) &&
          is_local_slot(s2->as.while_s.cond->as.binary.right, lim->as.var.index) &&
          !writes_to(s2->as.while_s.body, acc_s))) return 0;
    *out_ls = ls;
    *out_acc = acc_s;
    return 1;
}

static void gen_block(Gen *g, NodeList *stmts) {
    for (int i = 0; i < stmts->count && !g->failed; i++) gen_stmt(g, stmts->items[i]);
}

static void gen_scoped_block(Gen *g, NodeList *stmts) {
    int nslots = g->cur->d->nslots > 0 ? g->cur->d->nslots : 1;
    int *saved = xmalloc(sizeof(int) * (size_t)nslots);
    memcpy(saved, g->live, sizeof(int) * (size_t)nslots);
    gen_block(g, stmts);
    memcpy(g->live, saved, sizeof(int) * (size_t)nslots);
    free(saved);
}

static void gen_stmt(Gen *g, Node *n) {
    char v[64], e[64], x[64], y[64];
    v[0] = '\0';
    if (!g->failed) g->line = n->line;
    switch (n->kind) {
    case N_EXPR: {
        Node *x = n->as.expr;
        int t = 0;
        if (x->kind == N_ASSIGN) gen_assign(g, x);
        else if (x->kind == N_CALL) t = gen_call(g, x, v, 0);
        else if (x->kind == N_METHOD && !strcmp(x->as.method.name->chars, "push") && x->as.method.args.count == 1 &&
                 x->as.method.fallback.kind == VAR_GLOBAL && !map_get(g->declared, OBJ_VAL(x->as.method.fallback.name), NULL))
            gen_push(g, x->as.method.object, x->as.method.args.items[0]);  /* xs.push(v): the built-in push */
        else if (x->kind == N_METHOD) t = gen_method(g, x, v, 0);
        else t = gen_expr(g, x, v);
        if (t == NT_VAL) done_with(g, v);
        else if (t && v[0]) sb_printf(g->out, "(void)%s;\n", v);
    } break;
    case N_LET: {
        Node *val = n->as.let.value;
        int rs = !n->as.let.is_fn && val->kind == N_INDEX ? record(g, val->as.index.object, NT_RLIST) : 0;
        if (rs) {  /* let r = xs[i]: a copy of the record */
            char p[64];
            int s = n->as.let.var.index, sh = g->dshape[g->live[rs - 1]];
            if (!row_place(g, val, p)) break;
            declare(g, &n->as.let.var, s);
            record_copy(g, s, sh, p);
            break;
        }
        declare(g, &n->as.let.var, n->as.let.var.index);
        if (!n->as.let.is_fn && is_list_expr(n->as.let.value)) {  /* a list of the fn's own */
            gen_list_into(g, n->as.let.var.index, n->as.let.value);
            break;
        }
        int t = n->as.let.is_fn ? 0 : gen_expr(g, n->as.let.value, v), s = n->as.let.var.index;
        int *dt = &g->dtypes[g->live[s]];
        if (t == NT_VAL && strncmp(v, "vt", 2) && (!*dt || *dt == NT_VAL)) {  /* let x = v[i]: a borrowed value */
            *dt = NT_VAL;
            sb_printf(g->out, "V%d = %s;\n", s, v);
        } else if (t) {
            store(g, s, t, v);
        } else {
            fail(g);
        }
    } break;
    case N_BLOCK:
        sb_puts(g->out, "{\n");
        gen_scoped_block(g, &n->as.block.stmts);
        sb_puts(g->out, "}\n");
        break;
    case N_UNSAFE:
        sb_puts(g->out, "{\n");
        gen_scoped_block(g, &n->as.unsafe_b.body->as.block.stmts);
        sb_puts(g->out, "}\n");
        break;
    case N_IF:
        if (bool_expr(g, n->as.if_s.cond, v) != NT_BOOL) {
            fail(g);
            break;
        }
        sb_printf(g->out, "if (%s) ", v);
        gen_stmt(g, n->as.if_s.then_branch);
        if (n->as.if_s.else_branch) {
            sb_puts(g->out, "else {\n");
            gen_stmt(g, n->as.if_s.else_branch);
            sb_puts(g->out, "}\n");
        }
        break;
    case N_WHILE: {  /* the condition again on each turn (and after continue) */
        int acc = loop_accs(g, n), ws = -1, inc = 0, inc_last = 0, step_s = -1, has_nested = 0;
        Node *lim = NULL;
        if (u32_while_parts(g, n, &ws, &lim, &inc, &inc_last, &step_s, &has_nested)) {
            char lx[64];
            (void)gen_expr(g, lim, lx);
            HoistCheck hoists[NATIVE_MAX_HOIST];
            int nh = 0, q_ls = -1, q_acc = -1;
            if (inc_last) collect_hoists(g, n->as.while_s.body, n->as.while_s.body, ws, hoists, &nh);
            for (int h = 0; h < nh; h++) hoists[h].use_hp = !has_nested;
            int q_split = inc_last && step_s < 0 && has_nested &&
                          monotonic_quad_split(g, n, ws, lim, inc, hoists, nh, &q_ls, &q_acc);
            if (step_s >= 0) {
                sb_printf(g->out, "if (i%d %s %s) {\n"
                                  "if (LUBE_LIKELY(i%d >= 0 && i%d > 0 && (uint64_t)i%d <= (uint64_t)UINT32_MAX && "
                                  "(uint64_t)%s <= (uint64_t)UINT32_MAX - (uint64_t)i%d",
                          ws, inc ? "<=" : "<", lx, ws, step_s, step_s, lx, step_s);
            } else {
                sb_printf(g->out, "if (LUBE_LIKELY(i%d >= 0 && i%d <= %s && (uint64_t)%s <= (uint64_t)INT32_MAX - %dULL",
                          ws, ws, lx, lx, inc);
                if (q_split && !g->fast)
                    sb_printf(g->out, " && (uint64_t)i%d + (uint64_t)LUBE_BIG <= 2ULL * (uint64_t)LUBE_BIG - (uint64_t)INT32_MAX",
                              q_acc);
            }
            for (int s = 0; acc >= 0 && !has_nested && s < g->cur->d->nslots; s++)
                if (g->acc[s] == acc + 1) sb_printf(g->out, " && i%d >= 0", s);
            for (int h = 0; h < nh; h++) {
                char len_e[32];
                if (hoists[h].kind == 1) {
                    int64_t cl = const_list_len(g, hoists[h].slot);
                    if (cl >= 0) cfmt(len_e, sizeof len_e, "%lldLL", (long long)cl);
                    else cfmt(len_e, sizeof len_e, "L%c%d.n", LCHAR_S(g, hoists[h].slot, hoists[h].ltype), hoists[h].slot);
                } else {
                    cfmt(len_e, sizeof len_e, "Rn%d", hoists[h].slot);
                }
                if (hoists[h].fixed >= 0) {
                    sb_printf(g->out, " && (uint64_t)i%d < (uint64_t)%s", hoists[h].fixed, len_e);
                } else if (hoists[h].base >= 0) {
                    sb_printf(g->out, " && i%d >= 0 && (uint64_t)i%d < (uint64_t)%s && (uint64_t)%s <= (uint64_t)%s - (uint64_t)i%d - %dULL",
                              hoists[h].base, hoists[h].base, len_e, lx, len_e, hoists[h].base, inc);
                } else {
                    sb_printf(g->out, " && (uint64_t)%s %s (uint64_t)%s", lx, inc ? "<" : "<=", len_e);
                }
            }
            sb_puts(g->out, ")) {\n");
            /* Declare restrict pointers once per distinct hoisted list slot in innermost loops. */
            for (int h = 0; h < nh; h++) {
                if (hoists[h].kind != 1 || !hoists[h].use_hp) continue;
                int dup = 0;
                for (int p = 0; p < h; p++)
                    if (hoists[p].kind == 1 && hoists[p].use_hp && hoists[p].slot == hoists[h].slot) dup = 1;
                if (!dup)
                    sb_printf(g->out, "%s * restrict Hp_%d = L%c%d.a;\n",
                              IS_ILIST(g, hoists[h].slot, hoists[h].ltype) ? "int64_t" : LIST_NUM(hoists[h].ltype) ? "double" : "unsigned char",
                              hoists[h].slot, LCHAR_S(g, hoists[h].slot, hoists[h].ltype), hoists[h].slot);
            }
            int prev_u32 = g->u32_slot, prev_nh = g->nhoist;
            HoistCheck prev_hoist[NATIVE_MAX_HOIST];
            if (prev_nh > 0) memcpy(prev_hoist, g->hoist, sizeof(HoistCheck) * (size_t)prev_nh);
            g->u32_slot = ws;
            if (nh > 0) memcpy(g->hoist, hoists, sizeof(HoistCheck) * (size_t)nh);
            g->nhoist = nh;
            if (inc_last) {
                NodeList *stmts = &n->as.while_s.body->as.block.stmts;
                if (step_s >= 0) {
                    sb_printf(g->out, "uint32_t u%d = (uint32_t)i%d, ulim_%d = (uint32_t)%s, ustep_%d = (uint32_t)i%d;\n"
                                      "#if defined(__clang__)\n#pragma clang loop unroll(disable)\n#endif\n"
                                      "for (; u%d %s ulim_%d; u%d += ustep_%d) {\n",
                              ws, ws, ws, lx, ws, step_s, ws, inc ? "<=" : "<", ws, ws, ws);
                } else if (q_split) {
                    sb_printf(g->out, "uint32_t u%d = (uint32_t)i%d, ulim_%d = (uint32_t)%s;\n"
                                      "for (; u%d %s ulim_%d && (uint64_t)u%d * (uint64_t)u%d %s (uint64_t)ulim_%d; u%d++) {\n"
                                      "i%d = (int64_t)u%d;\n",
                              ws, ws, ws, lx, ws, inc ? "<=" : "<", ws, ws, ws, inc ? "<=" : "<", ws, ws, ws, ws);
                } else if (nh > 0 || has_nested) {
                    uint64_t lit_lim = (lx[0] == '(' && lx[1] >= '1' && lx[1] <= '9') ? (uint64_t)strtoull(lx + 1, NULL, 10) : 0;
                    int has_lnum_hoist = 0;
                    for (int h = 0; h < nh; h++) if (hoists[h].kind == 1) has_lnum_hoist = 1;
                    int do_unroll = (!has_nested || !nh) && !has_lnum_hoist && (lit_lim == 0 ? nh > 0 : lit_lim <= 16);
                    sb_printf(g->out, "int64_t u%d = i%d, ulim_%d = %s;\n", ws, ws, ws, lx);
                    if (do_unroll) sb_puts(g->out, "#if defined(__clang__)\n#pragma clang loop unroll(full)\n#endif\n");
                    sb_printf(g->out, "for (; u%d %s ulim_%d; u%d++) {\n", ws, inc ? "<=" : "<", ws, ws);
                    if (has_nested) sb_printf(g->out, "i%d = u%d;\n", ws, ws);
                } else {
                    sb_printf(g->out, "uint32_t u%d = (uint32_t)i%d, ulim_%d = (uint32_t)%s;\n"
                                      "#if defined(__clang__)\n#pragma clang loop vectorize_width(4) interleave_count(4)\n#endif\n"
                                      "for (; u%d %s ulim_%d; u%d++) {\n",
                              ws, ws, ws, lx, ws, inc ? "<=" : "<", ws, ws);
                }
                int can_defer_ovf = !has_nested && step_s < 0 && acc >= 0;
                for (int s = 0; can_defer_ovf && s < g->cur->d->nslots; s++)
                    if (g->acc[s] == acc + 1 && acc_uses(n->as.while_s.body, s) != 1) can_defer_ovf = 0;
                g->u32_defer_ovf = can_defer_ovf ? acc + 1 : 0;
#if defined(FE_DIVBYZERO) && defined(FE_INVALID) && defined(FE_OVERFLOW)
                int prev_div0 = g->uses_div0;
                g->u32_defer_div0 = !has_nested && !g->cur->jmp_bail && g->mode != 1;
#else
                int prev_div0 = 0;
                g->u32_defer_div0 = 0;
#endif
                int nslots_w = g->cur->d->nslots > 0 ? g->cur->d->nslots : 1;
                int *saved_w = xmalloc(sizeof(int) * (size_t)nslots_w);
                memcpy(saved_w, g->live, sizeof(int) * (size_t)nslots_w);
                for (int si = 0; si < stmts->count - 1 && !g->failed; si++) gen_stmt(g, stmts->items[si]);
                memcpy(g->live, saved_w, sizeof(int) * (size_t)nslots_w);
                free(saved_w);
                (void)prev_div0;
                g->u32_defer_ovf = g->u32_defer_div0 = 0;
                sb_puts(g->out, "}\n");
                if (q_split)
                    sb_printf(g->out, "unsigned char * restrict Hp_q%d = Lb%d.a;\n"
                                      "for (; u%d %s ulim_%d; u%d++) "
                                      "i%d = (int64_t)((uint64_t)i%d + (uint64_t)(Hp_q%d[u%d] != 0));\n",
                              q_ls, q_ls, ws, inc ? "<=" : "<", ws, ws, q_acc, q_acc, q_ls, ws);
                for (int s = 0; acc >= 0 && !has_nested && step_s < 0 && s < g->cur->d->nslots; s++)
                    if (g->acc[s] == acc + 1) sb_printf(g->out, "ovf%d |= LUBE_OUT(i%d);\n", acc, s);
                sb_printf(g->out, "i%d = (int64_t)u%d;\n} else {\n", ws, ws);
            } else {
                sb_printf(g->out, "uint32_t u%d = (uint32_t)i%d;\nfor (;;) {\nif (!(u%d %s (uint32_t)%s)) break;\n",
                          ws, ws, ws, inc ? "<=" : "<", lx);
                gen_stmt(g, n->as.while_s.body);
                sb_printf(g->out, "}\ni%d = (int64_t)u%d;\n} else {\n", ws, ws);
            }
            if (prev_nh > 0) memcpy(g->hoist, prev_hoist, sizeof(HoistCheck) * (size_t)prev_nh);
            g->nhoist = prev_nh;
            g->u32_slot = prev_u32;
#if defined(FE_DIVBYZERO) && defined(FE_INVALID) && defined(FE_OVERFLOW)
            if (g->uses_div0)
                sb_printf(g->out, "if (LUBE_UNLIKELY(fetestexcept(FE_DIVBYZERO | FE_INVALID | FE_OVERFLOW))) %s\n", bail(g));
#endif
            sb_puts(g->out, "for (;;) {\n");
            (void)bool_expr(g, n->as.while_s.cond, v);
            sb_printf(g->out, "if (!%s) break;\n", v);
            gen_stmt(g, n->as.while_s.body);
            sb_puts(g->out, "}\n}\n");
            if (step_s >= 0) sb_puts(g->out, "}\n");
            loop_accs_end(g, acc);
            break;
        }
#if defined(FE_DIVBYZERO) && defined(FE_INVALID) && defined(FE_OVERFLOW)
        if (g->uses_div0)
            sb_printf(g->out, "if (LUBE_UNLIKELY(fetestexcept(FE_DIVBYZERO | FE_INVALID | FE_OVERFLOW))) %s\n", bail(g));
#endif
        sb_puts(g->out, "for (;;) {\n");
        if (bool_expr(g, n->as.while_s.cond, v) != NT_BOOL) {
            fail(g);
            break;
        }
        sb_printf(g->out, "if (!%s) break;\n", v);
        gen_stmt(g, n->as.while_s.body);
        sb_puts(g->out, "}\n");
        loop_accs_end(g, acc);
        break;
    }
    case N_FOR: {  /* over a range: the same items as the VM's (see range_length); whole from a whole start */
        Node *it = n->as.for_s.iter;
        int nslots_f = g->cur->d->nslots > 0 ? g->cur->d->nslots : 1;
        int *saved_f = NULL;
        int rs = it->kind == N_VAR ? record(g, it, NT_RLIST) : 0;
        if (rs) {  /* for r in xs, xs a record list: each a copy (of xs as it was: it may not change in the loop) */
            int s = rs - 1, sh = g->dshape[g->live[s]], k = new_tmp(g), first = n->as.for_s.first.index;
            if (writes_to(n->as.for_s.body, s)) {
                fail(g);
                break;
            }
            saved_f = xmalloc(sizeof(int) * (size_t)nslots_f);
            memcpy(saved_f, g->live, sizeof(int) * (size_t)nslots_f);
            sb_printf(g->out, "for (int64_t k%d = 0; k%d < Rn%d; k%d++) {\n", k, k, s, k);
            declare(g, &n->as.for_s.first, first);
            if (n->as.for_s.two) {  /* for i, r in xs */
                cfmt(y, sizeof y, "k%d", k);
                store(g, first, NT_INT, y);
                first = n->as.for_s.second.index;
                declare(g, &n->as.for_s.second, first);
            }
            cfmt(x, sizeof x, "R%d + k%d * %d", s, k, SHAPE(g, sh)->n);
            record_copy(g, first, sh, x);
            gen_scoped_block(g, &n->as.for_s.body->as.block.stmts);
            sb_puts(g->out, "}\n");
            memcpy(g->live, saved_f, sizeof(int) * (size_t)nslots_f);
            free(saved_f);
            break;
        }
        int ts = it->kind == N_RANGE ? gen_expr(g, it->as.range.start, v) : 0;
        int te = NUMERIC(ts) ? gen_expr(g, it->as.range.end, e) : 0;
        if (!NUMERIC(te)) {
            fail(g);
            break;
        }
        int acc = loop_accs(g, n), k = new_tmp(g), inc = it->as.range.inclusive;
        saved_f = xmalloc(sizeof(int) * (size_t)nslots_f);
        memcpy(saved_f, g->live, sizeof(int) * (size_t)nslots_f);
        if (ts == NT_INT && te == NT_INT) {  /* integer range: exact count and loop without float ops */
            int const_u32 = int_lit(it->as.range.start, 0, (int64_t)UINT32_MAX - inc) > 0 &&
                            int_lit(it->as.range.end, 0, (int64_t)UINT32_MAX - inc) > 0;
            sb_printf(g->out, "{\nint64_t s%d = %s;\nint64_t e%d = %s;\n"
                              "uint64_t n%d = (e%d > s%d || (%d && e%d == s%d)) ? ((uint64_t)e%d - (uint64_t)s%d + %dULL) : 0;\n",
                      k, v, k, e, k, k, k, inc, k, k, k, k, inc);
            if (!g->fast && !const_u32)
                sb_printf(g->out, "if (n%d > (uint64_t)LUBE_BIG + 1ULL || (n%d > 0 && s%d + (int64_t)(n%d - 1ULL) > LUBE_BIG)) %s\n",
                          k, k, k, k, bail(g));
            if (const_u32)
                sb_puts(g->out, "#if defined(__clang__)\n#pragma clang loop vectorize_width(4) interleave_count(4)\n#endif\n");
            sb_printf(g->out, "for (uint64_t k%d = 0; k%d < n%d; k%d++) {\n", k, k, k, k);
            int u = new_tmp(g);
            sb_printf(g->out, "int64_t t%d = (int64_t)((uint64_t)s%d + k%d);\n", u, k, k);
            g->tnn[u] = const_u32 ? 2 : nonneg(g, v);
            cfmt(x, sizeof x, "t%d", u);
            declare(g, &n->as.for_s.first, n->as.for_s.first.index);
            if (n->as.for_s.two) declare(g, &n->as.for_s.second, n->as.for_s.second.index);
            int prev_u32_for = g->u32_for_slot;
            if (n->as.for_s.two) {
                int u0 = new_tmp(g);
                sb_printf(g->out, "int64_t t%d = (int64_t)k%d;\n", u0, k);
                g->tnn[u0] = 1;
                cfmt(y, sizeof y, "t%d", u0);
                store(g, n->as.for_s.first.index, NT_INT, y);
                store(g, n->as.for_s.second.index, NT_INT, x);
            } else {
                store(g, n->as.for_s.first.index, NT_INT, x);
                if (const_u32 && !writes_to(n->as.for_s.body, n->as.for_s.first.index))
                    g->u32_for_slot = n->as.for_s.first.index;
            }
            gen_scoped_block(g, &n->as.for_s.body->as.block.stmts);
            g->u32_for_slot = prev_u32_for;
            sb_puts(g->out, "}\n}\n");
            memcpy(g->live, saved_f, sizeof(int) * (size_t)nslots_f);
            free(saved_f);
            loop_accs_end(g, acc);
            break;
        }
        as_double(ts, v, x);
        as_double(te, e, y);
#if defined(FE_DIVBYZERO) && defined(FE_INVALID) && defined(FE_OVERFLOW)
        if (g->uses_div0)
            sb_printf(g->out, "if (LUBE_UNLIKELY(fetestexcept(FE_DIVBYZERO | FE_INVALID | FE_OVERFLOW))) %s\n", bail(g));
#endif
        sb_printf(g->out, "{\n%s s%d = %s;\ndouble n%d = lube_nrange(%s, %s, %d);\n", ctype(ts), k, v, k, x, y, inc);
        if (!g->fast && (ts == NT_INT || n->as.for_s.two))
            sb_printf(g->out, "if (n%d > LUBE_BIGD + 1.0%s) %s\n", k,
                      ts == NT_INT ? "" : "", bail(g));
        if (ts == NT_INT) sb_printf(g->out, "if ((double)s%d + n%d > LUBE_BIGD + 1.0) %s\n", k, k, bail(g));
        sb_printf(g->out, "for (int64_t k%d = 0; (double)k%d < n%d; k%d++) {\n", k, k, k, k);
        cfmt(x, sizeof x, ts == NT_INT ? "s%d + k%d" : "s%d + (double)k%d", k, k);
        if (ts == NT_INT) {  /* (as a temporary: not negative when the start is not) */
            int u = new_tmp(g);
            sb_printf(g->out, "int64_t t%d = %s;\n", u, x);
            g->tnn[u] = nonneg(g, v);
            cfmt(x, sizeof x, "t%d", u);
        }
        declare(g, &n->as.for_s.first, n->as.for_s.first.index);
        if (n->as.for_s.two) declare(g, &n->as.for_s.second, n->as.for_s.second.index);
        if (n->as.for_s.two) {  /* for i, x in a..b: the index, then the item */
            cfmt(y, sizeof y, "k%d", k);
            store(g, n->as.for_s.first.index, NT_INT, y);
            store(g, n->as.for_s.second.index, ts, x);
        } else {
            store(g, n->as.for_s.first.index, ts, x);
        }
        gen_scoped_block(g, &n->as.for_s.body->as.block.stmts);
        sb_puts(g->out, "}\n}\n");
        memcpy(g->live, saved_f, sizeof(int) * (size_t)nslots_f);
        free(saved_f);
        loop_accs_end(g, acc);
        break;
    }
    case N_RETURN: {
        Cand *c = g->cur;
        if (c->ret == NT_NONE && !c->d->ret.set && n->as.expr && !c->loop && !c->method) {
            c->ret = NT_VAL;  /* (no result type written, a value returned: a value it returns) */
            g->widened = 1;
        }
        int want = c->ret, t = n->as.expr ? gen_expr(g, n->as.expr, v) : NT_NONE;
        if (n->as.expr && !t) break;
        if (want == NT_VAL) {  /* (return alone: nothing, which the VM gives) */
            char bx[64];
            if (!n->as.expr) sb_printf(g->out, "%s\n", bail(g));
            else if (!boxed(t, v, bx)) fail(g);
            else if (t == NT_VAL && strncmp(v, "vt", 2)) sb_printf(g->out, "{\n*out = retain(%s);\nR = 0;\ngoto done;\n}\n", bx);
            else if (t == NT_VAL) sb_printf(g->out, "{\n*out = %s;\n%s = NIL_VAL;\nR = 0;\ngoto done;\n}\n", v, v);  /* (given away) */
            else sb_printf(g->out, "{\n*out = %s;\nR = 0;\ngoto done;\n}\n", bx);
            break;
        }
        unbox(g, &t, v, want);
        if (want == NT_NUM ? !NUMERIC(t) || (g->mode == 1 && t != NT_INT) : t != want) {  /* (whole: an int) */
            fail(g);
            break;
        }
        if (want == NT_NONE) {
            sb_puts(g->out, c->jmp_bail ? "return;\n" : "{\nR = 0;\ngoto done;\n}\n");
        } else if (g->mode == 1) {
            sb_printf(g->out, c->jmp_bail ? "return %s;\n" : "{\nR = %s;\ngoto done;\n}\n", v);
        } else if (as_double(t, v, x), 1) {
            sb_printf(g->out, c->jmp_bail ? "return %s;\n" : "{\n*out = %s;\nR = 0;\ngoto done;\n}\n", x);
        }
        break;
    }
    case N_BREAK:
        sb_puts(g->out, "break;\n");
        break;
    case N_CONTINUE:
        sb_puts(g->out, "continue;\n");
        break;
    default:  /* try, throw, on, ...: not native */
        fail(g);
        break;
    }
}

/* Helper to print parameter list for nf_k / ni_k / nm_k (decl: prototype without names, omit_left: omit left). */
static void emit_sig(Cand *c, int mode, int decl, int omit_left, StrBuf *out) {
    FuncDecl *d = c->d;
    int nrec = 0;
    for (int i = 0; i < d->nparams; i++) nrec += RECORD(c->params[i]);
    const char *rt = mode == 1 ? "int64_t" : "double";
    const char *pt = mode ? "int64_t" : "double";
    for (int i = 0; i < d->nparams; i++) {
        int t = c->params[i];
        const char *rr = (nrec == 1 || lent_param(c, i)) ? " restrict" : "";
        if (decl) {
            if (t == NT_REC) sb_printf(out, "%s *%s, ", rt, rr);
            else if (t == NT_RLIST) sb_printf(out, "%s *%s, int64_t, ", rt, rr);
            else if (t == NT_VAL) sb_puts(out, "Value, ");
            else if (t >= NT_LNUM) sb_printf(out, "%s * restrict, ", LTYPE(t));
            else if (c->loop) sb_printf(out, "%s * restrict, ", pt);
            else sb_printf(out, "%s, ", pt);
        } else {
            if (t == NT_REC) sb_printf(out, "%s *%s r%d, ", rt, rr, i);
            else if (t == NT_RLIST) sb_printf(out, "%s *%s r%d, int64_t rn%d, ", rt, rr, i, i);
            else if (t == NT_VAL) sb_printf(out, "Value p%d, ", i);
            else if (t >= NT_LNUM) sb_printf(out, "%s * restrict pl%d, ", LTYPE(t), i);
            else if (c->loop) sb_printf(out, "%s * restrict p%d, ", pt, i);
            else sb_printf(out, "%s p%d, ", pt, i);
        }
    }
    if (omit_left) {
        if (out->len >= 2 && out->data[out->len - 2] == ',') out->len -= 2;
        sb_putc(out, ')');
    } else if (c->jmp_bail) {
        sb_puts(out, "int left)");
    } else if (mode == 1) {
        sb_puts(out, "int left)");
    } else if (c->ret == NT_VAL) {
        sb_printf(out, "Value * restrict%s, void *%s, int left)", decl ? "" : " out", decl ? "" : "mp");
    } else {
        sb_printf(out, "double * restrict%s, int left)", decl ? "" : " out");
    }
}

/* Is e a non-negative integer recursive summand (literal >= 0, sum of such, or valid self-call to c)? */
static int is_nonneg_rec_term(Gen *g, Cand *c, Node *e, int64_t min_rec) {
    if (!e) return 0;
    if (int_lit(e, 0, 1000000) > 0) return 1;
    if (e->kind == N_BINARY && e->as.binary.op == T_PLUS)
        return is_nonneg_rec_term(g, c, e->as.binary.left, min_rec) && is_nonneg_rec_term(g, c, e->as.binary.right, min_rec);
    if (e->kind == N_CALL && e->as.call.callee->kind == N_VAR && e->as.call.args.count == 1) {
        VarRef *v = &e->as.call.callee->as.var;
        Cand *rc = v->kind == VAR_SELF ? c : v->kind == VAR_GLOBAL ? cand_for(g, v->name) : NULL;
        Node *a0 = e->as.call.args.items[0];
        if (rc == c)
            return c->params[0] == NT_VAL ? is_value(g, a0)
                                          : (c->depth_bounded && int_lit(a0->as.binary.right, 1, min_rec) > 0);
    }
    return 0;
}

/* Associative self-tail-recursion elimination for `if (<cond>) { return <base>; } return <lhs> + self(<arg>);`
 * in mode 1 (exact 2^53 overflow parity preserved by non-negative monotonicity). */
static int try_assoc_tail_rec(Gen *g, Cand *c) {
    FuncDecl *d = c->d;
    if (g->mode != 1 || c->ret != NT_NUM || c->loop || c->method || d->nparams != 1 || d->is_arrow ||
        (c->params[0] != NT_NUM && c->params[0] != NT_VAL) || !d->body || d->body->kind != N_BLOCK || writes_to(d->body, 0))
        return 0;
    NodeList *stmts = &d->body->as.block.stmts;
    if (stmts->count != 2 || stmts->items[0]->kind != N_IF || stmts->items[1]->kind != N_RETURN) return 0;
    Node *ifs = stmts->items[0], *ret1 = stmts->items[1]->as.expr, *tb = ifs->as.if_s.then_branch;
    Node *base = (tb && tb->kind == N_BLOCK && tb->as.block.stmts.count == 1 &&
                  tb->as.block.stmts.items[0]->kind == N_RETURN) ? tb->as.block.stmts.items[0]->as.expr : NULL;
    if (ifs->as.if_s.else_branch || !base || has_call_or_loop_u32(g, base, 0) ||
        !ret1 || ret1->kind != N_BINARY || ret1->as.binary.op != T_PLUS)
        return 0;
    int64_t min_rec = 0;
    if (c->params[0] == NT_NUM) {
        Node *cond = ifs->as.if_s.cond;
        if (!c->depth_bounded || !(int_lit(base, 0, 1000000) > 0 || is_local_slot(base, 0))) return 0;
        Node *lit_n = (cond->as.binary.op == T_LT || cond->as.binary.op == T_LE) ? cond->as.binary.right : cond->as.binary.left;
        min_rec = (int64_t)lit_n->as.literal.as.number + (cond->as.binary.op == T_LE || cond->as.binary.op == T_GE);
    } else if (int_lit(base, 0, 1000000) <= 0) return 0;
    Node *lhs = ret1->as.binary.left, *rhs = ret1->as.binary.right;
    if (rhs->kind != N_CALL || !is_nonneg_rec_term(g, c, rhs, min_rec) || !is_nonneg_rec_term(g, c, lhs, min_rec)) return 0;
    Node *targ = rhs->as.call.args.items[0];
    Node *prefix = (lhs->kind == N_BINARY && lhs->as.binary.op == T_PLUS && lhs->as.binary.right->kind == N_CALL)
                       ? lhs->as.binary.left : NULL;
    Node *lcall = lhs->kind == N_CALL ? lhs : prefix ? lhs->as.binary.right : NULL;
    const char *pv = c->params[0] == NT_VAL ? "p0" : "i0";
    const char *pt = c->params[0] == NT_VAL ? "Value" : "int64_t";
    char ce[64], be[64], le[64], ae[64], se[64];
    sb_puts(g->out, "int64_t acc_tr = 0;\nfor (;;) {\n");
    (void)bool_expr(g, ifs->as.if_s.cond, ce);
    sb_printf(g->out, "if (%s) {\n", ce);
    (void)gen_expr(g, base, be);
    (void)gen_binop(g, T_PLUS, NT_INT, "acc_tr", NT_INT, be, se);
    sb_printf(g->out, c->jmp_bail ? "return %s;\n}\n" : "R = %s;\ngoto done;\n}\n", se);
    unsigned char prev_dneg = g->dneg[g->live[0]];
    if (c->params[0] == NT_NUM && min_rec >= 1) g->dneg[g->live[0]] = 0;
    if (lcall) {
        char sub_e[64], pe[64];
        if (prefix) {
            (void)gen_expr(g, prefix, pe);
            (void)gen_binop(g, T_PLUS, NT_INT, "acc_tr", NT_INT, pe, se);
            sb_printf(g->out, "acc_tr = %s;\n", se);
        }
        (void)gen_expr(g, lcall->as.call.args.items[0], sub_e);
        (void)gen_expr(g, targ, ae);
        int sv = new_tmp(g);
        sb_printf(g->out, "%s nxt_%d = %s;\n%s = %s;\n", pt, sv, ae, pv, sub_e);
        if (!g->omit_left) sb_printf(g->out, "if (LUBE_UNLIKELY(left <= 1)) %s\n", bail(g));
        (void)bool_expr(g, ifs->as.if_s.cond, ce);
        sb_printf(g->out, "if (%s) {\n", ce);
        (void)gen_expr(g, base, be);
        (void)gen_binop(g, T_PLUS, NT_INT, "acc_tr", NT_INT, be, se);
        sb_printf(g->out, "acc_tr = %s;\n} else {\n", se);
        if (!g->omit_left) sb_puts(g->out, "left--;\n");
        (void)gen_expr(g, ret1, le);
        if (!g->omit_left) sb_puts(g->out, "left++;\n");
        (void)gen_binop(g, T_PLUS, NT_INT, "acc_tr", NT_INT, le, se);
        sb_printf(g->out, "acc_tr = %s;\n}\n%s = nxt_%d;\n", se, pv, sv);
    } else {
        (void)gen_expr(g, lhs, le);
        (void)gen_expr(g, targ, ae);
        (void)gen_binop(g, T_PLUS, NT_INT, "acc_tr", NT_INT, le, se);
        sb_printf(g->out, "acc_tr = %s;\n%s = %s;\n", se, pv, ae);
    }
    g->dneg[g->live[0]] = prev_dneg;
    if (!g->omit_left) sb_printf(g->out, "if (LUBE_UNLIKELY(--left <= 0)) %s\n", bail(g));
    sb_puts(g->out, "}\n");
    return 1;
}

/* One pass over candidate c's body, in g->mode. */
static void gen_pass(Gen *g, Cand *c, StrBuf *out) {
    FuncDecl *d = c->d;
    int nslots = d->nslots > 0 ? d->nslots : 1, k = (int)(c - g->cands);
    g->out = out;
    g->tmp = 0;
    g->nvt = 0;
    g->widened = 0;
    g->u32_slot = -1;
    g->u32_for_slot = -1;
    g->u32_defer_ovf = g->u32_defer_div0 = 0;
    g->nhoist = 0;
    g->uses_nlist = g->uses_bs = g->uses_div0 = 0;
    g->has_alloc = c->ret == NT_VAL;
    g->line = d->line;  /* (where it stops, if before any of its code) */
    if (g->mode == 1 && c->ret == NT_VAL) fail(g);  /* (a value: no whole-number version) */
    for (int i = 0; i < nslots; i++) g->live[i] = -1, g->acc[i] = 0;
    const char *pfx = g->mode == 1 ? "ni" : g->mode == 2 ? "nm" : "nf";
    const char *inl = (!g->mode && c->ok_int && !c->has_caller) ? "LUBE_COLD LUBE_NOINLINE static"
                    : (((c->dag_depth > 0 && c->dag_depth <= 6) && c->has_caller) || (c->loop && !c->ok_int)) ? "LUBE_INLINE"
                    : c->has_caller ? "static inline" : "LUBE_NOINLINE static";
    if (c->jmp_bail) {
        const char *ret_t = c->ret == NT_NONE ? "void" : g->mode == 1 ? "int64_t" : "double";
        sb_printf(out, "%s %s %s_%d%s(", inl, ret_t, pfx, k, g->omit_left ? "_fast" : "");
        emit_sig(c, g->mode, 0, g->omit_left, out);
        sb_puts(out, " {\n");
    } else {
        sb_printf(out, "%s %s %s_%d(", inl, g->mode == 1 ? "int64_t" : "int", pfx, k);
        emit_sig(c, g->mode, 0, 0, out);
        sb_printf(out, " {\n%s R = %s;\n", g->mode == 1 ? "int64_t" : "int", g->mode == 1 ? "LUBE_FAIL" : "1");
    }
    StrBuf body;  /* (after it: the values and list locals this fn actually uses) */
    sb_init(&body);
    g->out = &body;
    /* Take ownership of any loop list buffers before checking left <= 0, so done: frees them on bail. */
    for (int i = 0; i < d->nparams; i++) {
        int t = c->params[i];
        if (t >= NT_LNUM && t <= NT_TLBOOL) {
            g->uses_nlist = 1;
            sb_printf(&body, "L%c%d = *pl%d;\n", LCHAR(t), i, i);
        }
    }
    if (!g->omit_left) sb_printf(&body, "if (LUBE_UNLIKELY(left <= %d)) %s\n", c->req_left, bail(g));
    for (int i = 0; i < d->nparams; i++) {
        char p[64];
        int t = c->params[i];
        declare(g, &d->params[i], i);
        g->dlen[g->live[i]] = -1;
        if (t == NT_VAL) {  /* a value: the caller's, borrowed */
            g->has_alloc = 1;
            g->dtypes[g->live[i]] = NT_VAL;
            continue;
        }
        if (t >= NT_LNUM && t <= NT_TLBOOL) {  /* a loop's list: already moved to L* above */
            g->has_alloc = 1;
            g->dtypes[g->live[i]] = t;
            continue;
        }
        if (t == UNTYPED || RECORD(t)) {  /* a record parameter: the wrapper's copy of its fields */
            g->dtypes[g->live[i]] = t;
            g->dshape[g->live[i]] = c->shape[i];
            if (t == NT_REC) sb_printf(&body, "Bp%d = r%d;\n", i, i);
            else sb_printf(&body, "if (LUBE_UNLIKELY(rn%d < 0)) %s\nR%d = r%d;\nRn%d = rn%d;\n", i, bail(g), i, i, i, i);
            continue;
        }
        if (c->loop) cfmt(p, sizeof p, t == NT_BOOL ? "(*p%d != 0)" : "(*p%d)", i);
        else cfmt(p, sizeof p, t == NT_BOOL ? "(p%d != 0)" : "p%d", i);
        store(g, i, t == NT_NUM && g->mode ? NT_INT : t, p);
        mark_neg(g, i);  /* (a parameter: any) */
    }
    if (d->is_arrow) {  /* fn f(x: Number): Number => x * x */
        Node ret;
        memset(&ret, 0, sizeof ret);
        ret.kind = N_RETURN;
        ret.as.expr = d->body;
        if (c->ret == NT_NONE && (c->loop || c->method)) fail(g);
        else gen_stmt(g, &ret);  /* (no result type: the value it returns) */
    } else if (!try_assoc_tail_rec(g, c)) {
        gen_block(g, &d->body->as.block.stmts);
    }
    for (int i = 0; g->mode == 1 && c->loop && i < d->nparams; i++)
        if (c->written[i] && !RECORD(c->params[i]) && c->params[i] < NT_LNUM && type_of(g, i) == NT_NUM) fail(g);
    /* (fell off the end: nothing to return, or the VM's error that the value is missing) */
    if (!c->jmp_bail && c->ret == NT_NONE) sb_puts(&body, "R = 0;\n");
    g->out = out;
    int nrec = 0;
    for (int i = 0; i < d->nparams; i++) nrec += RECORD(c->params[i]);
    const char *rt = g->mode == 1 ? "int64_t" : "double";
    if (!c->jmp_bail && g->uses_nlist)
        sb_puts(out, "LubeNNum Lnt = {0, 0, 0};\nLubeNInt Lit = {0, 0, 0}; (void)Lit;\nLubeNBool Lbt = {0, 0, 0};\n");
    for (int i = 0; i < nslots; i++) {
        const char *rr = (i >= d->nparams || nrec == 1 || lent_param(c, i)) ? " restrict" : "";
        sb_printf(out, "double d%d = 0; int64_t i%d = 0; int b%d = 0; %s *%s R%d = 0; int64_t Rn%d = 0; %s *%s Bp%d = 0; Value V%d = NIL_VAL;\n"
                       "(void)d%d; (void)i%d; (void)b%d; (void)R%d; (void)Rn%d; (void)Bp%d; (void)V%d;\n",
                  i, i, i, rt, rr, i, i, rt, rr, i, i, i, i, i, i, i, i, i);
        if (g->uses_nlist)
            sb_printf(out, "LubeNNum Ln%d = {0, 0, 0}; LubeNInt Li%d = {0, 0, 0}; LubeNBool Lb%d = {0, 0, 0}; (void)Ln%d; (void)Li%d; (void)Lb%d;\n",
                      i, i, i, i, i, i);
        if (g->uses_bs)
            sb_printf(out, "%s Bs%d[LUBE_REC_MAX]; (void)Bs%d;\n", rt, i, i);
    }
    for (int i = 0; i < g->nvt; i++) sb_printf(out, "Value vt%d = NIL_VAL;\n", i);
    sb_putn(out, body.data, body.len);
    sb_free(&body);
    if (c->jmp_bail) {
        if (c->ret != NT_NONE) sb_puts(out, "lube_nbail();\n#if !(defined(__GNUC__) || defined(__clang__))\nreturn 0;\n#endif\n");
        sb_puts(out, "}\n\n");
        return;
    }
    sb_puts(out, "done:\n");
    if (g->uses_nlist) sb_puts(out, "free(Lnt.a);\nfree(Lit.a);\nfree(Lbt.a);\n");
    for (int i = 0; i < g->nvt; i++) sb_printf(out, "if (IS_OBJ(vt%d)) release(vt%d);\n", i, i);
    for (int i = 0; c->loop && i < d->nparams; i++) {  /* a loop's Numbers, Bools and lists go back to its globals */
        int t = c->params[i];
        if (t >= NT_LNUM && t <= NT_TLBOOL)
            sb_printf(out, "if (R == 0) {\n*pl%d = L%c%d;\nL%c%d.a = 0;\n} else {\npl%d->a = 0;\n}\n",
                      i, LCHAR(t), i, LCHAR(t), i, i);
        else if (!RECORD(t) && t != UNTYPED && c->written[i])
            sb_printf(out, "if (R == 0) *p%d = %c%d;\n", i, letter(type_of(g, i)), i);
    }
    if (g->uses_nlist)
        for (int i = 0; i < nslots; i++) sb_printf(out, "free(Ln%d.a);\nfree(Li%d.a);\nfree(Lb%d.a);\n", i, i, i);
    sb_puts(out, "return R;\n}\n\n");
}

/* Translates candidate c (in mode) into out, translating again while the
 * slots' types widen; 0 if it cannot be native this way. */
static int gen_function(Gen *g, Cand *c, int mode, StrBuf *out) {
    int nslots = c->d->nslots > 0 ? c->d->nslots : 1;
    g->cur = c;
    g->mode = mode;
    g->failed = 0;
    g->live = xmalloc(sizeof(int) * (size_t)nslots);
    g->acc = xmalloc(sizeof(int) * (size_t)nslots);
    g->ndecls = 0;
    StrBuf pass;
    do {
        sb_init(&pass);
        gen_pass(g, c, &pass);
        if (!g->widened || g->failed) break;
        sb_free(&pass);
    } while (1);
    for (int i = 0; i < c->d->nparams; i++)
        if (c->params[i] == UNTYPED) fail(g);  /* (an untyped parameter that is not a record: not native) */
    if (!g->failed && !mode) c->no_alloc = !g->has_alloc;
    if (!g->failed && mode != 1) c->uses_div0 |= g->uses_div0;
    if (!g->failed) sb_putn(out, pass.data, pass.len);
    sb_free(&pass);
    free(g->live);
    free(g->acc);
    return !g->failed;
}

/* ---------- the program ---------- */

/* ======================================================================
 * Sized-integer & systems native codegen (int8..uint64, bitwise, Bytes)
 * ==================================================================== */

enum {
    ST_NONE = 0,
    ST_I8 = 1, ST_I16 = 2, ST_I32 = 3, ST_I64 = 4,
    ST_U8 = 5, ST_U16 = 6, ST_U32 = 7, ST_U64 = 8,
    ST_BOOL = 9, ST_NUM = 10, ST_WHOLE = 11, ST_BYTES = 12, ST_VOID = 13
};
#define ST_IS_INT(t) ((t) >= ST_I8 && (t) <= ST_U64)
#define ST_IS_SIGNED(t) ((t) >= ST_I8 && (t) <= ST_I64)
#define ST_IS_NUM(t) (ST_IS_INT(t) || (t) == ST_NUM || (t) == ST_WHOLE)
#define ST_IKIND(t) ((t) - ST_I8)

static const char *const SYS_CTYPE[] = {
    "void", "int8_t", "int16_t", "int32_t", "int64_t",
    "uint8_t", "uint16_t", "uint32_t", "uint64_t", "int", "double", "int64_t"
};
static const char *const SYS_UTYPE[] = {
    "", "uint8_t", "uint16_t", "uint32_t", "uint64_t",
    "uint8_t", "uint16_t", "uint32_t", "uint64_t"
};
static const unsigned SYS_WIDTH[] = {0, 8, 16, 32, 64, 8, 16, 32, 64};
static const int64_t SYS_SMIN[] = {0, INT8_MIN, INT16_MIN, INT32_MIN, INT64_MIN};
static const int64_t SYS_SMAX[] = {0, INT8_MAX, INT16_MAX, INT32_MAX, INT64_MAX};
static const uint64_t SYS_UMAX[] = {0, 0, 0, 0, 0, UINT8_MAX, UINT16_MAX, UINT32_MAX, UINT64_MAX};

static int sys_ann_type(const TypeAnn *t) {
    if (!t->set) return ST_NONE;
    switch (t->d.kind) {
    case TD_INT: return ST_I8 + t->d.a;
    case TD_BOOL: return ST_BOOL;
    case TD_NUM: return ST_NUM;
    case TD_BYTES: return ST_BYTES;
    default: return -1;
    }
}

static int sys_conv_name(const char *s) {
    if (!strcmp(s, "int8")) return ST_I8;
    if (!strcmp(s, "int16")) return ST_I16;
    if (!strcmp(s, "int32")) return ST_I32;
    if (!strcmp(s, "int64")) return ST_I64;
    if (!strcmp(s, "uint8")) return ST_U8;
    if (!strcmp(s, "uint16")) return ST_U16;
    if (!strcmp(s, "uint32")) return ST_U32;
    if (!strcmp(s, "uint64")) return ST_U64;
    return 0;
}

static int sys_parse_int_str(const char *s, size_t len, int st, int64_t *so, uint64_t *uo) {
    const char *p = s, *end = s + len;
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) p++;
    while (end > p && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\n' || end[-1] == '\r')) end--;
    int neg = 0;
    if (p < end && (*p == '-' || *p == '+')) neg = *p++ == '-';
    unsigned base = 10;
    if (end - p > 2 && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) { base = 16; p += 2; }
    uint64_t mag = 0;
    int digits = 0;
    for (; p < end; p++) {
        if (*p == '_' && digits > 0) continue;
        unsigned d;
        if (*p >= '0' && *p <= '9') d = (unsigned)(*p - '0');
        else if (base == 16 && *p >= 'a' && *p <= 'f') d = (unsigned)(*p - 'a' + 10);
        else if (base == 16 && *p >= 'A' && *p <= 'F') d = (unsigned)(*p - 'A' + 10);
        else return 0;
        if (mag > (UINT64_MAX - d) / base) return 0;
        mag = mag * base + d;
        digits++;
    }
    if (!digits) return 0;
    if (!neg) {
        if (ST_IS_SIGNED(st)) {
            if (mag > (uint64_t)SYS_SMAX[st]) return 0;
            *so = (int64_t)mag;
        } else {
            if (mag > SYS_UMAX[st]) return 0;
            *uo = mag;
        }
        return 1;
    }
    if (!ST_IS_SIGNED(st)) {
        if (mag != 0) return 0;
        *uo = 0;
        return 1;
    }
    if (mag == 0) { *so = 0; return 1; }
    if (mag > (uint64_t)INT64_MAX + 1) return 0;
    int64_t v = mag == (uint64_t)INT64_MAX + 1 ? INT64_MIN : -(int64_t)mag;
    if (v < SYS_SMIN[st] || v > SYS_SMAX[st]) return 0;
    *so = v;
    return 1;
}

typedef struct {
    Gen *g;
    SysCand *cur;
    StrBuf *out;
    int *slot_type;
    int nslots;
    int tmp;
    int failed;
    int line;
} SysGen;

static int sys_fail(SysGen *sg) { sg->failed = 1; return 0; }
static int sys_tmp(SysGen *sg) { return sg->tmp++; }
static int sys_expr(SysGen *sg, Node *n, char *res);
static void sys_stmt(SysGen *sg, Node *n);

static SysCand *sys_cand_for(Gen *g, ObjString *key) {
    for (int i = 0; i < g->nscands; i++)
        if (g->scands[i].key == key && g->scands[i].ok) return &g->scands[i];
    return NULL;
}

static void fmt_smin(char *out, int st) {
    if (st == ST_I64) strcpy(out, "INT64_MIN");
    else cfmt(out, 32, "%lldLL", (long long)SYS_SMIN[st]);
}

/* Emits conversion from expression (e, from) to target sized int (to) with range check. */
static int sys_cast_to(SysGen *sg, int from, const char *e, int to, int trunc, char *res) {
    if (from == to) { cfmt(res, 64, "%s", e); return to; }
    int k = sys_tmp(sg);
    if (to == ST_NUM) {
        if (trunc ? !ST_IS_NUM(from) : from != ST_WHOLE) return sys_fail(sg);
        sb_printf(sg->out, "double st%d = (double)(%s);\n", k, e);
        cfmt(res, 64, "st%d", k);
        return ST_NUM;
    }
    if (to == ST_BOOL) return sys_fail(sg);
    if (!ST_IS_INT(to)) return sys_fail(sg);  /* LCOV_EXCL_LINE */
    if (!trunc && from != ST_WHOLE && from != ST_NUM) return sys_fail(sg);
    const char *ct = SYS_CTYPE[to];
    if (from == ST_BOOL) {
        sb_printf(sg->out, "%s st%d = (%s)(%s != 0);\n", ct, k, ct, e);
        cfmt(res, 64, "st%d", k);
        return to;
    }
    if (from == ST_NUM) {
        sb_printf(sg->out, "double sd%d = (%s);\n", k, e);
        if (trunc) {
            sb_printf(sg->out, "if (sd%d != sd%d || sd%d == HUGE_VAL || sd%d == -HUGE_VAL) return 1;\n"
                               "sd%d = sd%d < 0 ? ceil(sd%d) : floor(sd%d);\n",
                      k, k, k, k, k, k, k, k);
        } else {
            sb_printf(sg->out, "if (sd%d != sd%d || sd%d != floor(sd%d)) return 1;\n", k, k, k, k);
        }
        if (ST_IS_SIGNED(to)) {
            double lo = (double)SYS_SMIN[to];
            double hi = to == ST_I64 ? 9223372036854775808.0 : (double)SYS_SMAX[to] + 1.0;
            sb_printf(sg->out, "if (sd%d < %.17g || sd%d >= %.17g) return 1;\n%s st%d = (%s)(int64_t)sd%d;\n",
                      k, lo, k, hi, ct, k, ct, k);
        } else {
            double hi = to == ST_U64 ? 18446744073709551616.0 : (double)SYS_UMAX[to] + 1.0;
            sb_printf(sg->out, "if (sd%d < 0.0 || sd%d >= %.17g) return 1;\n%s st%d = (%s)(uint64_t)sd%d;\n",
                      k, k, hi, ct, k, ct, k);
        }
        cfmt(res, 64, "st%d", k);
        return to;
    }
    if (from == ST_WHOLE || ST_IS_SIGNED(from)) {
        sb_printf(sg->out, "int64_t sw%d = (int64_t)(%s);\n", k, e);
        if (ST_IS_SIGNED(to)) {
            char mnb[32];
            fmt_smin(mnb, to);
            if (!sg->g->fast && (from == ST_WHOLE || SYS_WIDTH[from] > SYS_WIDTH[to]) && to != ST_I64)
                sb_printf(sg->out, "if (sw%d < %s || sw%d > %lldLL) return 1;\n",
                          k, mnb, k, (long long)SYS_SMAX[to]);
            sb_printf(sg->out, "%s st%d = (%s)sw%d;\n", ct, k, ct, k);
        } else {
            if (!sg->g->fast) {
                if (to == ST_U64) sb_printf(sg->out, "if (sw%d < 0) return 1;\n", k);
                else sb_printf(sg->out, "if (sw%d < 0 || (uint64_t)sw%d > %lluULL) return 1;\n",
                               k, k, (unsigned long long)SYS_UMAX[to]);
            }
            sb_printf(sg->out, "%s st%d = (%s)(uint64_t)sw%d;\n", ct, k, ct, k);
        }
        cfmt(res, 64, "st%d", k);
        return to;
    }
    if (ST_IS_INT(from)) { /* unsigned -> signed or unsigned */
        sb_printf(sg->out, "uint64_t su%d = (uint64_t)(%s);\n", k, e);
        if (ST_IS_SIGNED(to)) {
            if (!sg->g->fast && SYS_WIDTH[from] >= SYS_WIDTH[to])
                sb_printf(sg->out, "if (su%d > %lluULL) return 1;\n", k, (unsigned long long)SYS_SMAX[to]);
            sb_printf(sg->out, "%s st%d = (%s)(int64_t)su%d;\n", ct, k, ct, k);
        } else {
            if (!sg->g->fast && SYS_WIDTH[from] > SYS_WIDTH[to])
                sb_printf(sg->out, "if (su%d > %lluULL) return 1;\n", k, (unsigned long long)SYS_UMAX[to]);
            sb_printf(sg->out, "%s st%d = (%s)su%d;\n", ct, k, ct, k);
        }
        cfmt(res, 64, "st%d", k);
        return to;
    }
    return sys_fail(sg);
}

/* Unifies (a, ta) and (b, tb) to a common sized integer type k (or ST_WHOLE/ST_NUM). */
static int sys_unify_pair(SysGen *sg, int *ta, char *a, int *tb, char *b) {
    if (*ta == *tb && ST_IS_INT(*ta)) return *ta;
    if (ST_IS_INT(*ta) && (*tb == ST_WHOLE || *tb == ST_NUM)) {
        char nb[64];
        if (!sys_cast_to(sg, *tb, b, *ta, 0, nb)) return 0;
        cfmt(b, 64, "%s", nb);
        *tb = *ta;
        return *ta;
    }
    if (ST_IS_INT(*tb) && (*ta == ST_WHOLE || *ta == ST_NUM)) {
        char na[64];
        if (!sys_cast_to(sg, *ta, a, *tb, 0, na)) return 0;
        cfmt(a, 64, "%s", na);
        *ta = *tb;
        return *tb;
    }
    if ((*ta == ST_WHOLE || *ta == ST_NUM) && (*tb == ST_WHOLE || *tb == ST_NUM)) {
        if (*ta == ST_WHOLE && *tb == ST_WHOLE) return ST_WHOLE;
        if (*ta == ST_WHOLE) {
            int k = sys_tmp(sg);
            sb_printf(sg->out, "double st%d = (double)(%s);\n", k, a);
            cfmt(a, 64, "st%d", k);
            *ta = ST_NUM;
        }
        if (*tb == ST_WHOLE) {
            int k = sys_tmp(sg);
            sb_printf(sg->out, "double st%d = (double)(%s);\n", k, b);
            cfmt(b, 64, "st%d", k);
            *tb = ST_NUM;
        }
        return ST_NUM;
    }
    return sys_fail(sg);
}

static int sys_emit_shift_cnt(SysGen *sg, int tb, const char *b, unsigned width, int wrap, char *out) {
    int k = sys_tmp(sg);
    if (tb == ST_WHOLE || (ST_IS_INT(tb) && ST_IS_SIGNED(tb))) {
        sb_printf(sg->out, "int64_t sc%d = (int64_t)(%s);\n", k, b);
        if (wrap) {
            if (!sg->g->fast) sb_printf(sg->out, "if (sc%d < 0) return 1;\n", k);
        } else {
            sb_printf(sg->out, "if (sc%d < 0 || (uint64_t)sc%d >= %uULL) return 1;\n", k, k, width);
        }
        sb_printf(sg->out, "unsigned sh%d = (unsigned)(%s(uint64_t)sc%d%s);\n",
                  k, wrap ? "(" : "", k, wrap ? (width == 8 ? " & 7u)" : width == 16 ? " & 15u)" : width == 32 ? " & 31u)" : " & 63u)") : "");
    } else if (ST_IS_INT(tb)) {
        sb_printf(sg->out, "uint64_t sc%d = (uint64_t)(%s);\n", k, b);
        if (!wrap) sb_printf(sg->out, "if (sc%d >= %uULL) return 1;\n", k, width);
        sb_printf(sg->out, "unsigned sh%d = (unsigned)(sc%d%s);\n",
                  k, k, wrap ? (width == 8 ? " & 7u" : width == 16 ? " & 15u" : width == 32 ? " & 31u" : " & 63u") : "");
    } else {
        return sys_fail(sg);
    }
    cfmt(out, 64, "sh%d", k);
    return 1;
}

static int sys_binop(SysGen *sg, TokenType op, int ta, char *a, int tb, char *b, char *res) {
    static const char *const cmp[] = {"<", "<=", ">", ">=", "==", "!="};
    int ci = op == T_LT ? 0 : op == T_LE ? 1 : op == T_GT ? 2 : op == T_GE ? 3 : op == T_EQ ? 4 : op == T_NEQ ? 5 : -1;
    int k = sys_tmp(sg);
    if (ta == ST_BOOL || tb == ST_BOOL) {
        if (ta != ST_BOOL || tb != ST_BOOL || ci < 4) return sys_fail(sg);
        sb_printf(sg->out, "int st%d = (%s %s %s);\n", k, a, cmp[ci], b);
        cfmt(res, 64, "st%d", k);
        return ST_BOOL;
    }
    if (ci >= 0) {
        /* Comparisons work across any numeric types by exact value! */
        if (ta == tb && ST_IS_INT(ta)) {
            sb_printf(sg->out, "int st%d = (%s %s %s);\n", k, a, cmp[ci], b);
        } else if (((ST_IS_INT(ta) && ST_IS_SIGNED(ta)) || ta == ST_WHOLE) &&
                   ((ST_IS_INT(tb) && ST_IS_SIGNED(tb)) || tb == ST_WHOLE)) {
            sb_printf(sg->out, "int st%d = ((int64_t)(%s) %s (int64_t)(%s));\n", k, a, cmp[ci], b);
        } else if (ST_IS_INT(ta) && !ST_IS_SIGNED(ta) && ST_IS_INT(tb) && !ST_IS_SIGNED(tb)) {
            sb_printf(sg->out, "int st%d = ((uint64_t)(%s) %s (uint64_t)(%s));\n", k, a, cmp[ci], b);
        } else if (ST_IS_INT(ta) && !ST_IS_SIGNED(ta) && (tb == ST_WHOLE || (ST_IS_INT(tb) && ST_IS_SIGNED(tb)))) {
            sb_printf(sg->out, "uint64_t ca%d = (uint64_t)(%s); int64_t cb%d = (int64_t)(%s);\n", k, a, k, b);
            if (ci == 0) sb_printf(sg->out, "int st%d = (cb%d > 0 && ca%d < (uint64_t)cb%d);\n", k, k, k, k);
            else if (ci == 1) sb_printf(sg->out, "int st%d = (cb%d >= 0 && ca%d <= (uint64_t)cb%d);\n", k, k, k, k);
            else if (ci == 2) sb_printf(sg->out, "int st%d = (cb%d < 0 || ca%d > (uint64_t)cb%d);\n", k, k, k, k);
            else if (ci == 3) sb_printf(sg->out, "int st%d = (cb%d < 0 || ca%d >= (uint64_t)cb%d);\n", k, k, k, k);
            else if (ci == 4) sb_printf(sg->out, "int st%d = (cb%d >= 0 && ca%d == (uint64_t)cb%d);\n", k, k, k, k);
            else sb_printf(sg->out, "int st%d = (cb%d < 0 || ca%d != (uint64_t)cb%d);\n", k, k, k, k);
        } else if (ST_IS_INT(tb) && !ST_IS_SIGNED(tb) && (ta == ST_WHOLE || (ST_IS_INT(ta) && ST_IS_SIGNED(ta)))) {
            sb_printf(sg->out, "int64_t ca%d = (int64_t)(%s); uint64_t cb%d = (uint64_t)(%s);\n", k, a, k, b);
            if (ci == 0) sb_printf(sg->out, "int st%d = (ca%d < 0 || (uint64_t)ca%d < cb%d);\n", k, k, k, k);
            else if (ci == 1) sb_printf(sg->out, "int st%d = (ca%d < 0 || (uint64_t)ca%d <= cb%d);\n", k, k, k, k);
            else if (ci == 2) sb_printf(sg->out, "int st%d = (ca%d >= 0 && (uint64_t)ca%d > cb%d);\n", k, k, k, k);
            else if (ci == 3) sb_printf(sg->out, "int st%d = (ca%d >= 0 && (uint64_t)ca%d >= cb%d);\n", k, k, k, k);
            else if (ci == 4) sb_printf(sg->out, "int st%d = (ca%d >= 0 && (uint64_t)ca%d == cb%d);\n", k, k, k, k);
            else sb_printf(sg->out, "int st%d = (ca%d < 0 || (uint64_t)ca%d != cb%d);\n", k, k, k, k);
        } else if (ta == ST_NUM && tb == ST_NUM) {
            sb_printf(sg->out, "int st%d = ((double)(%s) %s (double)(%s));\n", k, a, cmp[ci], b);
        } else if (ta == ST_NUM) {
            if (ST_IS_INT(tb) && !ST_IS_SIGNED(tb))
                sb_printf(sg->out, "int st%d = lube_s_cmp_ud((uint64_t)(%s), (double)(%s), %d);\n",
                          k, b, a, ci == 0 ? 2 : ci == 1 ? 3 : ci == 2 ? 0 : ci == 3 ? 1 : ci);
            else
                sb_printf(sg->out, "int st%d = lube_s_cmp_id((int64_t)(%s), (double)(%s), %d);\n",
                          k, b, a, ci == 0 ? 2 : ci == 1 ? 3 : ci == 2 ? 0 : ci == 3 ? 1 : ci);
        } else {
            if (ST_IS_INT(ta) && !ST_IS_SIGNED(ta))
                sb_printf(sg->out, "int st%d = lube_s_cmp_ud((uint64_t)(%s), (double)(%s), %d);\n", k, a, b, ci);
            else
                sb_printf(sg->out, "int st%d = lube_s_cmp_id((int64_t)(%s), (double)(%s), %d);\n", k, a, b, ci);
        }
        cfmt(res, 64, "st%d", k);
        return ST_BOOL;
    }
    if (op == T_SHL || op == T_SHR) {
        if (!ST_IS_INT(ta) && ta != ST_WHOLE) return sys_fail(sg);
        unsigned w = ST_IS_INT(ta) ? SYS_WIDTH[ta] : 64u;
        char sh[64];
        if (!sys_emit_shift_cnt(sg, tb, b, w, 0, sh)) return 0;
        if (ST_IS_INT(ta)) {
            const char *ct = SYS_CTYPE[ta], *ut = SYS_UTYPE[ta];
            if (op == T_SHL) {
                sb_printf(sg->out, "%s st%d = (%s)((%s)((uint64_t)(%s)(%s) << %s));\n", ct, k, ct, ut, ut, a, sh);
            } else if (!ST_IS_SIGNED(ta)) {
                sb_printf(sg->out, "%s st%d = (%s)((uint64_t)(%s) >> %s);\n", ct, k, ct, a, sh);
            } else {
                sb_printf(sg->out, "uint64_t sa%d = (uint64_t)(%s)(%s);\n"
                                   "%s st%d = (%s)((%s)(%s < 0 && %s ? ((sa%d >> %s) | (~0ULL << (%uu - %s))) : (sa%d >> %s)));\n",
                          k, ut, a, ct, k, ct, ut, a, sh, k, sh, w, sh, k, sh);
            }
            cfmt(res, 64, "st%d", k);
            return ta;
        }
        if (op == T_SHL)
            sb_printf(sg->out, "int64_t st%d = (int64_t)((uint64_t)(%s) << %s);\n", k, a, sh);
        else
            sb_printf(sg->out, "uint64_t sa%d = (uint64_t)(%s);\n"
                               "int64_t st%d = (int64_t)((int64_t)(%s) < 0 && %s ? ((sa%d >> %s) | (~0ULL << (64u - %s))) : (sa%d >> %s));\n",
                      k, a, k, a, sh, k, sh, sh, k, sh);
        if (!sg->g->fast) sb_printf(sg->out, "if (LUBE_OUT(st%d)) return 1;\n", k);
        cfmt(res, 64, "st%d", k);
        return ST_WHOLE;
    }
    int u = sys_unify_pair(sg, &ta, a, &tb, b);
    if (!u) return 0;
    if (op == T_AMP || op == T_CARET) {
        if (u == ST_NUM) return sys_fail(sg);
        const char *ct = SYS_CTYPE[u], *ut = ST_IS_INT(u) ? SYS_UTYPE[u] : "uint64_t";
        sb_printf(sg->out, "%s st%d = (%s)((%s)(%s) %c (%s)(%s));\n", ct, k, ct, ut, a, op == T_AMP ? '&' : '^', ut, b);
        if (u == ST_WHOLE && !sg->g->fast) sb_printf(sg->out, "if (LUBE_OUT(st%d)) return 1;\n", k);
        cfmt(res, 64, "st%d", k);
        return u;
    }
    if (u == ST_NUM) {
        if (op == T_PLUS || op == T_MINUS || op == T_STAR)
            sb_printf(sg->out, "double st%d = (%s) %c (%s);\n", k, a, op == T_PLUS ? '+' : op == T_MINUS ? '-' : '*', b);
        else if (op == T_SLASH)
            sb_printf(sg->out, "if ((%s) == 0.0) return 1;\ndouble st%d = (%s) / (%s);\n", b, k, a, b);
        else if (op == T_PERCENT)
            sb_printf(sg->out, "if ((%s) == 0.0) return 1;\ndouble st%d = lube_nmod(%s, %s);\n", b, k, a, b);
        else return sys_fail(sg);
        cfmt(res, 64, "st%d", k);
        return ST_NUM;
    }
    if (u == ST_WHOLE) {
        if (op == T_PLUS || op == T_MINUS || op == T_STAR) {
            if (sg->g->fast) {
                sb_printf(sg->out, "int64_t st%d = (int64_t)((uint64_t)(%s) %c (uint64_t)(%s));\n",
                          k, a, op == T_PLUS ? '+' : op == T_MINUS ? '-' : '*', b);
            } else if (op == T_STAR) {
                sb_printf(sg->out, "int64_t st%d;\nif (lube_s_smul64(%s, %s, &st%d) || LUBE_OUT(st%d)) return 1;\n", k, a, b, k, k);
            } else {
                sb_printf(sg->out, "int64_t st%d = (int64_t)((uint64_t)(%s) %c (uint64_t)(%s));\nif (LUBE_OUT(st%d)) return 1;\n",
                          k, a, op == T_PLUS ? '+' : '-', b, k);
            }
            cfmt(res, 64, "st%d", k);
            return ST_WHOLE;
        }
        if (op == T_PERCENT) {
            sb_printf(sg->out, "int64_t st%d;\nif (lube_s_smod(%s, %s, &st%d)) return 1;\n", k, a, b, k);
            cfmt(res, 64, "st%d", k);
            return ST_WHOLE;
        }
        if (op == T_SLASH) {
            sb_printf(sg->out, "if ((%s) == 0) return 1;\ndouble st%d = (double)(%s) / (double)(%s);\n", b, k, a, b);
            cfmt(res, 64, "st%d", k);
            return ST_NUM;
        }
        return sys_fail(sg);
    }
    /* Sized integer arithmetic: ST_I8..ST_U64 */
    const char *ct = SYS_CTYPE[u], *ut = SYS_UTYPE[u];
    if (sg->g->fast && (op == T_PLUS || op == T_MINUS || op == T_STAR)) {
        sb_printf(sg->out, "%s st%d = (%s)((%s)((uint64_t)(%s)(%s) %c (uint64_t)(%s)(%s)));\n",
                  ct, k, ct, ut, ut, a, op == T_PLUS ? '+' : op == T_MINUS ? '-' : '*', ut, b);
        cfmt(res, 64, "st%d", k);
        return u;
    }
    if (ST_IS_SIGNED(u)) {
        if (op == T_PLUS) {
            sb_printf(sg->out, "int64_t sa%d = (int64_t)(%s), sb%d = (int64_t)(%s);\n"
                               "if ((sb%d > 0 && sa%d > INT64_MAX - sb%d) || (sb%d < 0 && sa%d < INT64_MIN - sb%d)) return 1;\n"
                               "int64_t sr%d = sa%d + sb%d;\n", k, a, k, b, k, k, k, k, k, k, k, k, k);
        } else if (op == T_MINUS) {
            sb_printf(sg->out, "int64_t sa%d = (int64_t)(%s), sb%d = (int64_t)(%s);\n"
                               "if ((sb%d < 0 && sa%d > INT64_MAX + sb%d) || (sb%d > 0 && sa%d < INT64_MIN + sb%d)) return 1;\n"
                               "int64_t sr%d = sa%d - sb%d;\n", k, a, k, b, k, k, k, k, k, k, k, k, k);
        } else if (op == T_STAR) {
            sb_printf(sg->out, "int64_t sr%d;\nif (lube_s_smul64((int64_t)(%s), (int64_t)(%s), &sr%d)) return 1;\n", k, a, b, k);
        } else if (op == T_SLASH) {
            sb_printf(sg->out, "int64_t sr%d;\nif (lube_s_sdiv((int64_t)(%s), (int64_t)(%s), &sr%d)) return 1;\n", k, a, b, k);
        } else if (op == T_PERCENT) {
            sb_printf(sg->out, "int64_t sr%d;\nif (lube_s_smod((int64_t)(%s), (int64_t)(%s), &sr%d)) return 1;\n", k, a, b, k);
        } else {
            return sys_fail(sg);
        }
        if (SYS_WIDTH[u] < 64)
            sb_printf(sg->out, "if (sr%d < %lldLL || sr%d > %lldLL) return 1;\n",
                      k, (long long)SYS_SMIN[u], k, (long long)SYS_SMAX[u]);
        sb_printf(sg->out, "%s st%d = (%s)sr%d;\n", ct, k, ct, k);
    } else {
        if (op == T_PLUS) {
            sb_printf(sg->out, "uint64_t ua%d = (uint64_t)(%s), ub%d = (uint64_t)(%s);\n"
                               "if (ua%d > %lluULL - ub%d) return 1;\n%s st%d = (%s)(ua%d + ub%d);\n",
                      k, a, k, b, k, (unsigned long long)SYS_UMAX[u], k, ct, k, ct, k, k);
        } else if (op == T_MINUS) {
            sb_printf(sg->out, "uint64_t ua%d = (uint64_t)(%s), ub%d = (uint64_t)(%s);\n"
                               "if (ua%d < ub%d) return 1;\n%s st%d = (%s)(ua%d - ub%d);\n",
                      k, a, k, b, k, k, ct, k, ct, k, k);
        } else if (op == T_STAR) {
            sb_printf(sg->out, "uint64_t ua%d = (uint64_t)(%s), ub%d = (uint64_t)(%s);\n"
                               "if (ub%d != 0 && ua%d > %lluULL / ub%d) return 1;\n%s st%d = (%s)(ua%d * ub%d);\n",
                      k, a, k, b, k, k, (unsigned long long)SYS_UMAX[u], k, ct, k, ct, k, k);
        } else if (op == T_SLASH) {
            sb_printf(sg->out, "uint64_t ub%d = (uint64_t)(%s);\nif (ub%d == 0) return 1;\n%s st%d = (%s)((uint64_t)(%s) / ub%d);\n",
                      k, b, k, ct, k, ct, a, k);
        } else if (op == T_PERCENT) {
            sb_printf(sg->out, "uint64_t ub%d = (uint64_t)(%s);\nif (ub%d == 0) return 1;\n%s st%d = (%s)((uint64_t)(%s) %% ub%d);\n",
                      k, b, k, ct, k, ct, a, k);
        } else {
            return sys_fail(sg);
        }
    }
    cfmt(res, 64, "st%d", k);
    return u;
}

static int sys_builtin_call(SysGen *sg, const char *name, Node **argv, int argc, char *res) {
    char a[64], b[64];
    int conv = sys_conv_name(name);
    if (conv) {
        if (argc == 0) { cfmt(res, 64, "((%s)0)", SYS_CTYPE[conv]); return conv; }
        if (argc != 1) return sys_fail(sg);
        if (argv[0]->kind == N_LITERAL && IS_STRING(argv[0]->as.literal)) {
            size_t slen;
            const char *sc = text_chars(&argv[0]->as.literal, &slen);
            int64_t sv = 0; uint64_t uv = 0;
            if (!sys_parse_int_str(sc, slen, conv, &sv, &uv)) return sys_fail(sg);
            if (ST_IS_SIGNED(conv)) {
                if (sv == INT64_MIN) cfmt(res, 64, "((%s)(-9223372036854775807LL - 1))", SYS_CTYPE[conv]);
                else cfmt(res, 64, "((%s)%lldLL)", SYS_CTYPE[conv], (long long)sv);
            } else {
                cfmt(res, 64, "((%s)%lluULL)", SYS_CTYPE[conv], (unsigned long long)uv);
            }
            return conv;
        }
        int ta = sys_expr(sg, argv[0], a);
        if (!ta) return 0;
        return sys_cast_to(sg, ta, a, conv, 1, res);
    }
    if (!strcmp(name, "num") && argc == 1) {
        int ta = sys_expr(sg, argv[0], a);
        if (!ta) return 0;
        return sys_cast_to(sg, ta, a, ST_NUM, 1, res);
    }
    if (!strcmp(name, "len") && argc == 1 && argv[0]->kind == N_VAR && argv[0]->as.var.kind == VAR_LOCAL &&
        sg->slot_type[argv[0]->as.var.index] == ST_BYTES) {
        if (!sg->g->fast)
            sb_printf(sg->out, "if ((uint64_t)bn%d > (uint64_t)LUBE_BIG) return 1;\n", argv[0]->as.var.index);
        cfmt(res, 64, "((int64_t)bn%d)", argv[0]->as.var.index);
        return ST_WHOLE;
    }
    if (!strcmp(name, "bor") && argc == 2) {
        int ta = sys_expr(sg, argv[0], a), tb = ta ? sys_expr(sg, argv[1], b) : 0;
        if (!tb) return 0;
        int u = sys_unify_pair(sg, &ta, a, &tb, b);
        if (!u || u == ST_NUM) return sys_fail(sg);
        int k = sys_tmp(sg);
        const char *ct = SYS_CTYPE[u], *ut = ST_IS_INT(u) ? SYS_UTYPE[u] : "uint64_t";
        sb_printf(sg->out, "%s st%d = (%s)((%s)(%s) | (%s)(%s));\n", ct, k, ct, ut, a, ut, b);
        if (u == ST_WHOLE && !sg->g->fast) sb_printf(sg->out, "if (LUBE_OUT(st%d)) return 1;\n", k);
        cfmt(res, 64, "st%d", k);
        return u;
    }
    if ((!strcmp(name, "band") || !strcmp(name, "bxor") || !strcmp(name, "shl") || !strcmp(name, "shr")) && argc == 2) {
        int ta = sys_expr(sg, argv[0], a), tb = ta ? sys_expr(sg, argv[1], b) : 0;
        if (!tb) return 0;
        TokenType op = !strcmp(name, "band") ? T_AMP : !strcmp(name, "bxor") ? T_CARET : !strcmp(name, "shl") ? T_SHL : T_SHR;
        return sys_binop(sg, op, ta, a, tb, b, res);
    }
    if (!strcmp(name, "bnot") && argc == 1) {
        int ta = sys_expr(sg, argv[0], a);
        if (!ta || (!ST_IS_INT(ta) && ta != ST_WHOLE)) return sys_fail(sg);
        int k = sys_tmp(sg);
        const char *ct = SYS_CTYPE[ta], *ut = ST_IS_INT(ta) ? SYS_UTYPE[ta] : "uint64_t";
        sb_printf(sg->out, "%s st%d = (%s)(~(%s)(%s));\n", ct, k, ct, ut, a);
        if (ta == ST_WHOLE && !sg->g->fast) sb_printf(sg->out, "if (LUBE_OUT(st%d)) return 1;\n", k);
        cfmt(res, 64, "st%d", k);
        return ta;
    }
    if ((!strcmp(name, "rotl") || !strcmp(name, "rotr")) && argc == 2) {
        int ta = sys_expr(sg, argv[0], a), tb = ta ? sys_expr(sg, argv[1], b) : 0;
        if (!tb || !ST_IS_INT(ta)) return sys_fail(sg);
        unsigned w = SYS_WIDTH[ta];
        char sh[64];
        if (!sys_emit_shift_cnt(sg, tb, b, w, 1, sh)) return 0;
        int k = sys_tmp(sg);
        const char *ct = SYS_CTYPE[ta], *ut = SYS_UTYPE[ta];
        if (!strcmp(name, "rotl"))
            sb_printf(sg->out, "uint64_t ru%d = (uint64_t)(%s)(%s);\n"
                               "%s st%d = (%s)(%s ? (%s)((ru%d << %s) | (ru%d >> (%uu - %s))) : (%s)ru%d);\n",
                      k, ut, a, ct, k, ct, sh, ut, k, sh, k, w, sh, ut, k);
        else
            sb_printf(sg->out, "uint64_t ru%d = (uint64_t)(%s)(%s);\n"
                               "%s st%d = (%s)(%s ? (%s)((ru%d >> %s) | (ru%d << (%uu - %s))) : (%s)ru%d);\n",
                      k, ut, a, ct, k, ct, sh, ut, k, sh, k, w, sh, ut, k);
        cfmt(res, 64, "st%d", k);
        return ta;
    }
    if ((!strcmp(name, "clz") || !strcmp(name, "ctz") || !strcmp(name, "popcount")) && argc == 1) {
        int ta = sys_expr(sg, argv[0], a);
        if (!ta || (!ST_IS_INT(ta) && ta != ST_WHOLE)) return sys_fail(sg);
        unsigned w = ST_IS_INT(ta) ? SYS_WIDTH[ta] : 64u;
        const char *ut = ST_IS_INT(ta) ? SYS_UTYPE[ta] : "uint64_t";
        int k = sys_tmp(sg);
        if (!strcmp(name, "popcount"))
            sb_printf(sg->out, "int64_t st%d = lube_s_pop((uint64_t)(%s)(%s));\n", k, ut, a);
        else
            sb_printf(sg->out, "int64_t st%d = lube_s_%s((uint64_t)(%s)(%s), %uu);\n", k, name, ut, a, w);
        cfmt(res, 64, "st%d", k);
        return ST_WHOLE;
    }
    if (!strcmp(name, "bswap") && argc == 1) {
        int ta = sys_expr(sg, argv[0], a);
        if (!ST_IS_INT(ta)) return sys_fail(sg);
        int k = sys_tmp(sg);
        sb_printf(sg->out, "%s st%d = (%s)(%s)lube_s_bswap((uint64_t)(%s)(%s), %uu);\n",
                  SYS_CTYPE[ta], k, SYS_CTYPE[ta], SYS_UTYPE[ta], SYS_UTYPE[ta], a, SYS_WIDTH[ta]);
        cfmt(res, 64, "st%d", k);
        return ta;
    }
    if ((!strcmp(name, "wrapping_add") || !strcmp(name, "wrapping_sub") || !strcmp(name, "wrapping_mul")) && argc == 2) {
        int ta = sys_expr(sg, argv[0], a), tb = ta ? sys_expr(sg, argv[1], b) : 0;
        if (!tb) return 0;
        int u = sys_unify_pair(sg, &ta, a, &tb, b);
        if (!ST_IS_INT(u)) return sys_fail(sg);
        int k = sys_tmp(sg);
        char opch = name[9] == 'a' ? '+' : name[9] == 's' ? '-' : '*';
        sb_printf(sg->out, "%s st%d = (%s)((%s)((uint64_t)(%s)(%s) %c (uint64_t)(%s)(%s)));\n",
                  SYS_CTYPE[u], k, SYS_CTYPE[u], SYS_UTYPE[u], SYS_UTYPE[u], a, opch, SYS_UTYPE[u], b);
        cfmt(res, 64, "st%d", k);
        return u;
    }
    if (!strcmp(name, "wrapping_neg") && argc == 1) {
        int ta = sys_expr(sg, argv[0], a);
        if (!ST_IS_INT(ta)) return sys_fail(sg);
        int k = sys_tmp(sg);
        sb_printf(sg->out, "%s st%d = (%s)(0ULL - (uint64_t)(%s)(%s));\n",
                  SYS_CTYPE[ta], k, SYS_CTYPE[ta], SYS_UTYPE[ta], a);
        cfmt(res, 64, "st%d", k);
        return ta;
    }
    if ((!strcmp(name, "saturating_add") || !strcmp(name, "saturating_sub") || !strcmp(name, "saturating_mul")) && argc == 2) {
        int ta = sys_expr(sg, argv[0], a), tb = ta ? sys_expr(sg, argv[1], b) : 0;
        if (!tb) return 0;
        int u = sys_unify_pair(sg, &ta, a, &tb, b);
        if (!ST_IS_INT(u)) return sys_fail(sg);
        int k = sys_tmp(sg);
        const char *ct = SYS_CTYPE[u];
        if (ST_IS_SIGNED(u)) {
            if (name[11] == 'a')
                sb_printf(sg->out, "int64_t sa%d = (int64_t)(%s), sb%d = (int64_t)(%s);\n"
                                   "int64_t sr%d = (sb%d > 0 && sa%d > INT64_MAX - sb%d) ? INT64_MAX : (sb%d < 0 && sa%d < INT64_MIN - sb%d) ? INT64_MIN : sa%d + sb%d;\n",
                          k, a, k, b, k, k, k, k, k, k, k, k, k);
            else if (name[11] == 's')
                sb_printf(sg->out, "int64_t sa%d = (int64_t)(%s), sb%d = (int64_t)(%s);\n"
                                   "int64_t sr%d = (sb%d < 0 && sa%d > INT64_MAX + sb%d) ? INT64_MAX : (sb%d > 0 && sa%d < INT64_MIN + sb%d) ? INT64_MIN : sa%d - sb%d;\n",
                          k, a, k, b, k, k, k, k, k, k, k, k, k);
            else
                sb_printf(sg->out, "int64_t sa%d = (int64_t)(%s), sb%d = (int64_t)(%s), sr%d;\n"
                                   "if (lube_s_smul64(sa%d, sb%d, &sr%d)) sr%d = ((sa%d < 0) == (sb%d < 0)) ? INT64_MAX : INT64_MIN;\n",
                          k, a, k, b, k, k, k, k, k, k, k);
            if (SYS_WIDTH[u] < 64)
                sb_printf(sg->out, "if (sr%d > %lldLL) sr%d = %lldLL;\nelse if (sr%d < %lldLL) sr%d = %lldLL;\n",
                          k, (long long)SYS_SMAX[u], k, (long long)SYS_SMAX[u], k, (long long)SYS_SMIN[u], k, (long long)SYS_SMIN[u]);
            sb_printf(sg->out, "%s st%d = (%s)sr%d;\n", ct, k, ct, k);
        } else {
            unsigned long long mx = (unsigned long long)SYS_UMAX[u];
            if (name[11] == 'a')
                sb_printf(sg->out, "uint64_t ua%d = (uint64_t)(%s), ub%d = (uint64_t)(%s);\n"
                                   "%s st%d = (%s)(ua%d > %lluULL - ub%d ? %lluULL : ua%d + ub%d);\n",
                          k, a, k, b, ct, k, ct, k, mx, k, mx, k, k);
            else if (name[11] == 's')
                sb_printf(sg->out, "uint64_t ua%d = (uint64_t)(%s), ub%d = (uint64_t)(%s);\n"
                                   "%s st%d = (%s)(ua%d < ub%d ? 0ULL : ua%d - ub%d);\n",
                          k, a, k, b, ct, k, ct, k, k, k, k);
            else
                sb_printf(sg->out, "uint64_t ua%d = (uint64_t)(%s), ub%d = (uint64_t)(%s);\n"
                                   "%s st%d = (%s)(ub%d != 0 && ua%d > %lluULL / ub%d ? %lluULL : ua%d * ub%d);\n",
                          k, a, k, b, ct, k, ct, k, k, mx, k, mx, k, k);
        }
        cfmt(res, 64, "st%d", k);
        return u;
    }
    if (!strcmp(name, "bit_cast_f32") && argc == 1) {
        int ta = sys_expr(sg, argv[0], a);
        char c32[64];
        if (!ta || !sys_cast_to(sg, ta, a, ST_U32, 1, c32)) return 0;
        int k = sys_tmp(sg);
        sb_printf(sg->out, "double st%d = lube_s_bcf32(%s);\n", k, c32);
        cfmt(res, 64, "st%d", k);
        return ST_NUM;
    }
    if (!strcmp(name, "bit_cast_u32") && argc == 1) {
        int ta = sys_expr(sg, argv[0], a);
        if (!ST_IS_NUM(ta)) return sys_fail(sg);
        int k = sys_tmp(sg);
        sb_printf(sg->out, "uint32_t st%d = lube_s_bcu32((double)(%s));\n", k, a);
        cfmt(res, 64, "st%d", k);
        return ST_U32;
    }
    if (!strcmp(name, "bit_cast_f64") && argc == 1) {
        int ta = sys_expr(sg, argv[0], a);
        char c64[64];
        if (!ta || !sys_cast_to(sg, ta, a, ST_U64, 1, c64)) return 0;
        int k = sys_tmp(sg);
        sb_printf(sg->out, "double st%d = lube_s_bcf64(%s);\n", k, c64);
        cfmt(res, 64, "st%d", k);
        return ST_NUM;
    }
    if (!strcmp(name, "bit_cast_u64") && argc == 1) {
        int ta = sys_expr(sg, argv[0], a);
        if (!ST_IS_NUM(ta)) return sys_fail(sg);
        int k = sys_tmp(sg);
        sb_printf(sg->out, "uint64_t st%d = lube_s_bcu64((double)(%s));\n", k, a);
        cfmt(res, 64, "st%d", k);
        return ST_U64;
    }
    return sys_fail(sg);
}

static int sys_expr(SysGen *sg, Node *n, char *res) {
    char a[64], b[64];
    if (!sg->failed) sg->line = n->line;
    switch (n->kind) {
    case N_LITERAL:
        if (IS_NUM(n->as.literal)) {
            double x = n->as.literal.as.number;
            if (x >= -9007199254740992.0 && x <= 9007199254740992.0 && x == (double)(int64_t)x && !(x == 0 && signbit(x))) {
                cfmt(res, 64, "(%lldLL)", (long long)x);
                return ST_WHOLE;
            }
            number_literal(res, x);
            return ST_NUM;
        }
        if (IS_BOOL(n->as.literal)) {
            strcpy(res, n->as.literal.as.boolean ? "1" : "0");
            return ST_BOOL;
        }
        return sys_fail(sg);
    case N_VAR: {
        if (n->as.var.kind != VAR_LOCAL) return sys_fail(sg);
        int s = n->as.var.index, st = s < sg->nslots ? sg->slot_type[s] : 0;
        if (st <= 0 || st == ST_BYTES) return sys_fail(sg);
        cfmt(res, 64, "sv%d", s);
        return st;
    }
    case N_UNARY: {
        int ta = sys_expr(sg, n->as.unary.operand, a);
        if (!ta) return 0;
        int k = sys_tmp(sg);
        if (n->as.unary.op == T_TILDE) {
            if (!ST_IS_INT(ta) && ta != ST_WHOLE) return sys_fail(sg);
            const char *ct = SYS_CTYPE[ta], *ut = ST_IS_INT(ta) ? SYS_UTYPE[ta] : "uint64_t";
            sb_printf(sg->out, "%s st%d = (%s)(~(%s)(%s));\n", ct, k, ct, ut, a);
            if (ta == ST_WHOLE && !sg->g->fast) sb_printf(sg->out, "if (LUBE_OUT(st%d)) return 1;\n", k);
            cfmt(res, 64, "st%d", k);
            return ta;
        }
        if (n->as.unary.op != T_MINUS) {
            if (ta != ST_BOOL) return sys_fail(sg);
            sb_printf(sg->out, "int st%d = !(%s);\n", k, a);
            cfmt(res, 64, "st%d", k);
            return ST_BOOL;
        }
        if (ta == ST_NUM) {
            sb_printf(sg->out, "double st%d = -(%s);\n", k, a);
            cfmt(res, 64, "st%d", k);
            return ST_NUM;
        }
        if (ta == ST_WHOLE) {
            sb_printf(sg->out, "if ((%s) == 0) return 1;\nint64_t st%d = (int64_t)(0ULL - (uint64_t)(%s));\n", a, k, a);
            if (!sg->g->fast) sb_printf(sg->out, "if (LUBE_OUT(st%d)) return 1;\n", k);
            cfmt(res, 64, "st%d", k);
            return ST_WHOLE;
        }
        if (ST_IS_INT(ta)) {
            if (ST_IS_SIGNED(ta)) {
                char mnb[32];
                fmt_smin(mnb, ta);
                if (!sg->g->fast) sb_printf(sg->out, "if ((int64_t)(%s) == %s) return 1;\n", a, mnb);
                sb_printf(sg->out, "%s st%d = (%s)(0ULL - (uint64_t)(%s)(%s));\n", SYS_CTYPE[ta], k, SYS_CTYPE[ta], SYS_UTYPE[ta], a);
            } else {
                sb_printf(sg->out, "if ((%s) != 0) return 1;\n%s st%d = 0;\n", a, SYS_CTYPE[ta], k);
            }
            cfmt(res, 64, "st%d", k);
            return ta;
        }
        return sys_fail(sg);
    }
    case N_BINARY: {
        int ta = sys_expr(sg, n->as.binary.left, a);
        int tb = ta ? sys_expr(sg, n->as.binary.right, b) : 0;
        if (!tb) return 0;
        return sys_binop(sg, n->as.binary.op, ta, a, tb, b, res);
    }
    case N_AND:
    case N_OR: {
        int ta = sys_expr(sg, n->as.binary.left, a);
        if (ta != ST_BOOL) return sys_fail(sg);
        int k = sys_tmp(sg);
        sb_printf(sg->out, "int st%d = (%s);\nif (%sst%d) {\n", k, a, n->kind == N_AND ? "" : "!", k);
        if (sys_expr(sg, n->as.binary.right, b) != ST_BOOL) return sys_fail(sg);
        sb_printf(sg->out, "st%d = (%s);\n}\n", k, b);
        cfmt(res, 64, "st%d", k);
        return ST_BOOL;
    }
    case N_INDEX: { /* Bytes[i] -> ST_WHOLE */
        Node *obj = n->as.index.object;
        if (obj->kind != N_VAR || obj->as.var.kind != VAR_LOCAL || sg->slot_type[obj->as.var.index] != ST_BYTES)
            return sys_fail(sg);
        int bs = obj->as.var.index;
        int ti = sys_expr(sg, n->as.index.index, a);
        if (!ti || (!ST_IS_INT(ti) && ti != ST_WHOLE)) return sys_fail(sg);
        int k = sys_tmp(sg);
        if (ST_IS_INT(ti) && !ST_IS_SIGNED(ti)) {
            sb_printf(sg->out, "uint64_t bi%d = (uint64_t)(%s);\nif (LUBE_UNLIKELY(bi%d >= (uint64_t)bn%d)) return 1;\n"
                               "int64_t st%d = (int64_t)bd%d[bi%d];\n", k, a, k, bs, k, bs, k);
        } else {
            sb_printf(sg->out, "int64_t bi%d = (int64_t)(%s);\nif (bi%d < 0) bi%d += (int64_t)bn%d;\n"
                               "if (LUBE_UNLIKELY((uint64_t)bi%d >= (uint64_t)bn%d)) return 1;\n"
                               "int64_t st%d = (int64_t)bd%d[bi%d];\n", k, a, k, k, bs, k, bs, k, bs, k);
        }
        cfmt(res, 64, "st%d", k);
        return ST_WHOLE;
    }
    case N_METHOD: { /* UFCS method-style call on integers: x.bor(y), x.wrapping_add(y), ... */
        Node *argv[NATIVE_MAX_PARAMS];
        if (n->as.method.args.count + 1 > NATIVE_MAX_PARAMS) return sys_fail(sg);
        if (n->as.method.fallback.kind != VAR_GLOBAL ||
            map_get(sg->g->declared, OBJ_VAL(n->as.method.fallback.name), NULL) ||
            strcmp(n->as.method.fallback.name->chars, n->as.method.name->chars) != 0)
            return sys_fail(sg);
        argv[0] = n->as.method.object;
        for (int i = 0; i < n->as.method.args.count; i++) argv[i + 1] = n->as.method.args.items[i];
        return sys_builtin_call(sg, n->as.method.name->chars, argv, n->as.method.args.count + 1, res);
    }
    case N_CALL: {
        Node *callee = n->as.call.callee;
        NodeList *args = &n->as.call.args;
        if (callee->kind != N_VAR || args->count > NATIVE_MAX_PARAMS) return sys_fail(sg);
        VarRef *v = &callee->as.var;
        SysCand *sc = v->kind == VAR_SELF ? sg->cur : v->kind == VAR_GLOBAL ? sys_cand_for(sg->g, v->name) : NULL;
        if (sc) {
            if (args->count != sc->d->nparams) return sys_fail(sg);
            char ca[NATIVE_MAX_PARAMS][64];
            for (int i = 0; i < args->count; i++) {
                if (sc->params[i] == ST_BYTES) {
                    Node *ar = args->items[i];
                    if (ar->kind != N_VAR || ar->as.var.kind != VAR_LOCAL || sg->slot_type[ar->as.var.index] != ST_BYTES)
                        return sys_fail(sg);
                    cfmt(ca[i], 64, "bd%d, bn%d", ar->as.var.index, ar->as.var.index);
                    continue;
                }
                int ta = sys_expr(sg, args->items[i], a);
                if (!ta || !sys_cast_to(sg, ta, a, sc->params[i], 0, ca[i])) return 0;
            }
            int k = sys_tmp(sg), ci = (int)(sc - sg->g->scands);
            if (sc->ret != ST_NONE) sb_printf(sg->out, "%s st%d;\n", SYS_CTYPE[sc->ret], k);
            sb_printf(sg->out, "if (ns_%d(", ci);
            for (int i = 0; i < args->count; i++) sb_printf(sg->out, "%s, ", ca[i]);
            if (sc->ret != ST_NONE) sb_printf(sg->out, "&st%d, left - 1)) return 1;\n", k);
            else sb_puts(sg->out, "left - 1)) return 1;\n");
            if (sc->ret == ST_NONE) { cfmt(res, 64, "0"); return ST_VOID; }
            cfmt(res, 64, "st%d", k);
            return sc->ret;
        }
        if (v->kind == VAR_GLOBAL && !map_get(sg->g->declared, OBJ_VAL(v->name), NULL))
            return sys_builtin_call(sg, v->name->chars, args->items, args->count, res);
        return sys_fail(sg);
    }
    case N_UNSAFE: {
        NodeList *stmts = &n->as.unsafe_b.body->as.block.stmts;
        if (stmts->count == 0 || stmts->items[stmts->count - 1]->kind != N_EXPR) return sys_fail(sg);
        for (int i = 0; i < stmts->count - 1 && !sg->failed; i++) sys_stmt(sg, stmts->items[i]);
        if (sg->failed) return 0;
        return sys_expr(sg, stmts->items[stmts->count - 1]->as.expr, res);
    }
    default:
        return sys_fail(sg);
    }
}

static void sys_assign(SysGen *sg, Node *n) {
    Node *target = n->as.assign.target;
    if (target->kind != N_VAR || target->as.var.kind != VAR_LOCAL) { sys_fail(sg); return; }
    int s = target->as.var.index, st = s < sg->nslots ? sg->slot_type[s] : 0;
    if (st <= 0 || st == ST_BYTES) { sys_fail(sg); return; }
    char v[64], r[64], cur[64];
    int tv = sys_expr(sg, n->as.assign.value, v);
    if (!tv) return;
    TokenType op = n->as.assign.op;
    if (op == T_ASSIGN) {
        if (!sys_cast_to(sg, tv, v, st, 0, r)) return;
        sb_printf(sg->out, "sv%d = %s;\n", s, r);
        return;
    }
    TokenType bin = op == T_PLUS_EQ ? T_PLUS : op == T_MINUS_EQ ? T_MINUS : op == T_STAR_EQ ? T_STAR
                  : op == T_SLASH_EQ ? T_SLASH : op == T_AMP_EQ ? T_AMP : op == T_CARET_EQ ? T_CARET
                  : op == T_SHL_EQ ? T_SHL : op == T_SHR_EQ ? T_SHR : T_PERCENT;
    cfmt(cur, sizeof cur, "sv%d", s);
    int rt = sys_binop(sg, bin, st, cur, tv, v, r);
    if (!rt) return;
    char fin[64];
    if (!sys_cast_to(sg, rt, r, st, 0, fin)) return;
    sb_printf(sg->out, "sv%d = %s;\n", s, fin);
}

static void sys_block(SysGen *sg, NodeList *stmts) {
    for (int i = 0; i < stmts->count && !sg->failed; i++) sys_stmt(sg, stmts->items[i]);
}

static void sys_stmt(SysGen *sg, Node *n) {
    char v[64], e[64];
    v[0] = '\0';
    if (!sg->failed) sg->line = n->line;
    switch (n->kind) {
    case N_EXPR:
        if (n->as.expr->kind == N_ASSIGN) sys_assign(sg, n->as.expr);
        else if (sys_expr(sg, n->as.expr, v) && v[0]) sb_printf(sg->out, "(void)%s;\n", v);
        break;
    case N_LET: {
        if (n->as.let.is_fn || n->as.let.var.kind != VAR_LOCAL) { sys_fail(sg); break; }
        int s = n->as.let.var.index;
        int t = sys_expr(sg, n->as.let.value, v);
        if (!t || t == ST_BYTES || t == ST_VOID) { sys_fail(sg); break; }
        if (sg->slot_type[s] == 0) {
            sg->slot_type[s] = t;
        } else if (sg->slot_type[s] != t) {
            /* Slot reused in a later scope with a different type: bail cleanly */
            sys_fail(sg);
            break;
        }
        sb_printf(sg->out, "sv%d = %s;\n", s, v);
        break;
    }
    case N_BLOCK:
        sb_puts(sg->out, "{\n");
        sys_block(sg, &n->as.block.stmts);
        sb_puts(sg->out, "}\n");
        break;
    case N_UNSAFE:
        sb_puts(sg->out, "{\n");
        sys_block(sg, &n->as.unsafe_b.body->as.block.stmts);
        sb_puts(sg->out, "}\n");
        break;
    case N_IF:
        if (sys_expr(sg, n->as.if_s.cond, v) != ST_BOOL) { sys_fail(sg); break; }
        sb_printf(sg->out, "if (%s) ", v);
        sys_stmt(sg, n->as.if_s.then_branch);
        if (n->as.if_s.else_branch) {
            sb_puts(sg->out, "else {\n");
            sys_stmt(sg, n->as.if_s.else_branch);
            sb_puts(sg->out, "}\n");
        }
        break;
    case N_WHILE:
        sb_puts(sg->out, "for (;;) {\n");
        if (sys_expr(sg, n->as.while_s.cond, v) != ST_BOOL) { sys_fail(sg); break; }
        sb_printf(sg->out, "if (!(%s)) break;\n", v);
        sys_stmt(sg, n->as.while_s.body);
        sb_puts(sg->out, "}\n");
        break;
    case N_FOR: {
        Node *it = n->as.for_s.iter;
        if (it->kind != N_RANGE || n->as.for_s.two) { sys_fail(sg); break; }
        int ts = sys_expr(sg, it->as.range.start, v);
        int te = ts ? sys_expr(sg, it->as.range.end, e) : 0;
        if (!te || (!ST_IS_INT(ts) && ts != ST_WHOLE) || (!ST_IS_INT(te) && te != ST_WHOLE)) { sys_fail(sg); break; }
        int s = n->as.for_s.first.index, k = sys_tmp(sg), inc = it->as.range.inclusive;
        if (sg->slot_type[s] == 0) sg->slot_type[s] = ST_WHOLE;
        else if (sg->slot_type[s] != ST_WHOLE) { sys_fail(sg); break; }
        sb_puts(sg->out, "{\n");
        if (ts == ST_U64) sb_printf(sg->out, "if ((uint64_t)(%s) > (uint64_t)LUBE_BIG) return 1;\n", v);
        if (te == ST_U64) sb_printf(sg->out, "if ((uint64_t)(%s) > (uint64_t)LUBE_BIG) return 1;\n", e);
        sb_printf(sg->out, "int64_t fs%d = (int64_t)(%s), fe%d = (int64_t)(%s);\n", k, v, k, e);
        if (!sg->g->fast)
            sb_printf(sg->out, "if (LUBE_OUT(fs%d) || LUBE_OUT(fe%d)) return 1;\n", k, k);
        sb_printf(sg->out, "uint64_t fn%d = (fe%d > fs%d || (%d && fe%d == fs%d)) ? ((uint64_t)fe%d - (uint64_t)fs%d + %dULL) : 0ULL;\n"
                           "for (uint64_t fk%d = 0; fk%d < fn%d; fk%d++) {\n"
                           "sv%d = (int64_t)((uint64_t)fs%d + fk%d);\n",
                  k, k, k, inc, k, k, k, k, inc, k, k, k, k, s, k, k);
        sys_block(sg, &n->as.for_s.body->as.block.stmts);
        sb_puts(sg->out, "}\n}\n");
        break;
    }
    case N_BREAK: sb_puts(sg->out, "break;\n"); break;
    case N_CONTINUE: sb_puts(sg->out, "continue;\n"); break;
    case N_RETURN: {
        int want = sg->cur->ret;
        if (want == ST_NONE) {
            if (n->as.expr) { sys_fail(sg); break; }
            sb_puts(sg->out, "return 0;\n");
            break;
        }
        int t = sys_expr(sg, n->as.expr, v);
        if (!t) break;
        char fin[64];
        if (!sys_cast_to(sg, t, v, want, 0, fin)) break;
        sb_printf(sg->out, "*out = %s;\nreturn 0;\n", fin);
        break;
    }
    default:
        sys_fail(sg);
        break;
    }
}

static void sys_emit_sig(SysCand *sc, int idx, int decl_only, StrBuf *out) {
    sb_printf(out, "static inline int ns_%d(", idx);
    for (int i = 0; i < sc->d->nparams; i++) {
        if (sc->params[i] == ST_BYTES) sb_printf(out, "const unsigned char *bd%d, size_t bn%d, ", i, i);
        else sb_printf(out, "%s sp%d, ", SYS_CTYPE[sc->params[i]], i);
    }
    if (sc->ret != ST_NONE) sb_printf(out, "%s *out, ", SYS_CTYPE[sc->ret]);
    sb_puts(out, decl_only ? "int left);\n" : "int left) {\n");
}

static int gen_sys_function(Gen *g, SysCand *sc, int idx, StrBuf *out) {
    FuncDecl *d = sc->d;
    int nslots = d->nslots > 0 ? d->nslots : 1;
    SysGen sg;
    memset(&sg, 0, sizeof sg);
    sg.g = g;
    sg.cur = sc;
    sg.nslots = nslots;
    sg.slot_type = xmalloc(sizeof(int) * (size_t)nslots);
    memset(sg.slot_type, 0, sizeof(int) * (size_t)nslots);
    for (int i = 0; i < d->nparams; i++) sg.slot_type[i] = sc->params[i];

    StrBuf body;
    sb_init(&body);
    sg.out = &body;
    sb_puts(&body, "if (left <= 0) return 1;\n");
    for (int i = 0; i < d->nparams; i++)
        if (sc->params[i] != ST_BYTES) sb_printf(&body, "sv%d = sp%d;\n", i, i);
    if (d->is_arrow) {
        Node ret;
        memset(&ret, 0, sizeof ret);
        ret.kind = N_RETURN;
        ret.line = d->body->line;
        ret.as.expr = d->body;
        sys_stmt(&sg, &ret);
    } else {
        sys_block(&sg, &d->body->as.block.stmts);
        if (!d->body || d->body->kind != N_BLOCK || d->body->as.block.stmts.count == 0 ||
            d->body->as.block.stmts.items[d->body->as.block.stmts.count - 1]->kind != N_RETURN)
            sb_puts(&body, sc->ret == ST_NONE ? "return 0;\n" : "return 1;\n");
    }
    if (!sg.failed && out) {
        sys_emit_sig(sc, idx, 0, out);
        for (int i = 0; i < nslots; i++)
            if (sg.slot_type[i] > 0 && sg.slot_type[i] != ST_BYTES)
                sb_printf(out, "%s sv%d = 0; (void)sv%d;\n", SYS_CTYPE[sg.slot_type[i]], i, i);
        sb_putn(out, body.data, body.len);
        sb_puts(out, "}\n\n");
    }
    if (sg.failed) sc->why = sg.line;
    sb_free(&body);
    free(sg.slot_type);
    return !sg.failed;
}

static void emit_sys_wrapper(SysCand *sc, int idx, StrBuf *c) {
    sb_printf(c, "static int ws_%d(Interp *I, Value *args, Value *out, int left) {\n    (void)I; (void)args; (void)out;\n", idx);
    for (int i = 0; i < sc->d->nparams; i++) {
        int t = sc->params[i];
        if (t == ST_BYTES) {
            sb_printf(c, "    if (!IS_BYTES(args[%d])) return 1;\n"
                         "    const unsigned char *bd%d = AS_BYTES(args[%d])->data;\n"
                         "    size_t bn%d = AS_BYTES(args[%d])->len;\n", i, i, i, i, i);
        } else if (t == ST_BOOL) {
            sb_printf(c, "    if (!IS_BOOL(args[%d])) return 1;\n    int a%d = args[%d].as.boolean;\n", i, i, i);
        } else if (t == ST_NUM) {
            sb_printf(c, "    if (!IS_NUM(args[%d])) return 1;\n    double a%d = args[%d].as.number;\n", i, i, i);
        } else {
            sb_printf(c, "    int64_t si%d = 0; uint64_t ui%d = 0;\n"
                         "    if (lube_s_unbox_i(args[%d], %d, &si%d, &ui%d)) return 1;\n"
                         "    %s a%d = (%s)%s%d;\n",
                      i, i, i, ST_IKIND(t), i, i, SYS_CTYPE[t], i, SYS_CTYPE[t], ST_IS_SIGNED(t) ? "si" : "ui", i);
        }
    }
    if (sc->ret != ST_NONE) sb_printf(c, "    %s res = 0;\n", SYS_CTYPE[sc->ret]);
    sb_printf(c, "    if (ns_%d(", idx);
    for (int i = 0; i < sc->d->nparams; i++) {
        if (sc->params[i] == ST_BYTES) sb_printf(c, "bd%d, bn%d, ", i, i);
        else sb_printf(c, "a%d, ", i);
    }
    if (sc->ret != ST_NONE) sb_puts(c, "&res, left)) return 1;\n");
    else sb_puts(c, "left)) return 1;\n");
    if (sc->ret == ST_NONE) sb_puts(c, "    *out = NIL_VAL;\n");
    else if (sc->ret == ST_BOOL) sb_puts(c, "    *out = BOOL_VAL(res != 0);\n");
    else if (sc->ret == ST_NUM) sb_puts(c, "    *out = NUM_VAL(res);\n");
    else if (ST_IS_SIGNED(sc->ret)) sb_printf(c, "    *out = SINT_VAL(%d, (int64_t)res);\n", ST_IKIND(sc->ret));
    else sb_printf(c, "    *out = UINT_VAL(%d, (uint64_t)res);\n", ST_IKIND(sc->ret));
    sb_puts(c, "    return 0;\n}\n\n");
}

static void consider_sys(Gen *g, Node *s, uint64_t hash) {
    if (s->kind != N_LET || !s->as.let.is_fn) return;
    FuncDecl *d = s->as.let.value->as.func;
    if (d->nparams > NATIVE_MAX_PARAMS || d->is_component) return;
    SysCand sc;
    memset(&sc, 0, sizeof sc);
    int has_sys = 0;
    for (int i = 0; i < d->nparams; i++) {
        if (!d->types || !d->types[i].set || d->defaults[i] || d->modes[i] == PARAM_REF) return;
        int st = sys_ann_type(&d->types[i]);
        if (st <= 0) return;
        sc.params[i] = st;
        if (ST_IS_INT(st) || st == ST_BYTES) has_sys = 1;
    }
    int rt = sys_ann_type(&d->ret);
    if (rt < 0 || rt == ST_BYTES) return;
    if (ST_IS_INT(rt)) has_sys = 1;
    if (!has_sys) return;  /* pure Number/Bool functions are handled by regular Cand */
    sc.ret = rt;
    sc.d = d;
    sc.key = s->as.let.var.name;
    sc.hash = hash;
    sc.ok = 1;
    g->scands = xrealloc(g->scands, sizeof(SysCand) * (size_t)(g->nscands + 1));
    g->scands[g->nscands++] = sc;
}

/* Has candidate k a parameter without a written type? */
static int untyped_params(Cand *k) {
    for (int p = 0; p < k->d->nparams; p++)
        if (!(k->d->types && k->d->types[p].set)) return 1;
    return 0;
}

/* A fn the program declares that can be a candidate: Number and Bool in and out. */
static void consider(Gen *g, Node *s, uint64_t hash) {
    if (s->kind != N_LET || !s->as.let.is_fn) return;
    FuncDecl *d = s->as.let.value->as.func;
    if (d->nparams > NATIVE_MAX_PARAMS) return;
    Cand c;
    memset(&c, 0, sizeof c);
    for (int i = 0; i < d->nparams; i++) {
        int typed = d->types && d->types[i].set;
        c.params[i] = typed ? ann_type(&d->types[i]) : UNTYPED;  /* (untyped: perhaps a record) */
        if (d->defaults[i] || (typed && (c.params[i] <= NT_NONE || d->modes[i] == PARAM_REF))) return;
        if (!typed) {
            g->shapes = xrealloc(g->shapes, sizeof(*g->shapes) * (size_t)(g->nshapes + 1));
            g->shapes[g->nshapes].n = 0;
            g->shapes[g->nshapes].parent = g->nshapes;
            c.shape[i] = g->nshapes++;
        }
    }
    c.ret = ann_type(&d->ret);
    if (c.ret < 0) return;
    c.d = d;
    c.key = s->as.let.var.name;
    c.hash = hash;
    c.ok = 1;
    c.ok_int = 1;
    g->cands = xrealloc(g->cands, sizeof(Cand) * (size_t)(g->ncands + 1));
    g->cands[g->ncands++] = c;
}

/* A method of class k (an N_FUNC), Numbers, Bools and records in and out:
 * a candidate, its `this` a record of exactly that class. */
static void consider_method(Gen *g, Interp *I, int k, Node *f, uint64_t hash) {
    FuncDecl *d = f->as.func;
    if (!d->is_method || d->is_ctor || d->nparams > NATIVE_MAX_PARAMS) return;
    Cand c;
    memset(&c, 0, sizeof c);
    for (int i = 0; i < d->nparams; i++) {
        int typed = i > 0 && d->types && d->types[i].set;
        c.params[i] = typed ? ann_type(&d->types[i]) : UNTYPED;
        if (d->defaults[i] || (typed && (c.params[i] <= NT_NONE || d->modes[i] == PARAM_REF))) return;
        if (!typed) {
            g->shapes = xrealloc(g->shapes, sizeof(*g->shapes) * (size_t)(g->nshapes + 1));
            g->shapes[g->nshapes].n = 0;
            g->shapes[g->nshapes].parent = g->nshapes;
            c.shape[i] = g->nshapes++;
        }
    }
    c.params[0] = NT_REC;
    c.cls[0] = k + 1;
    c.ret = ann_type(&d->ret);
    if (c.ret < 0) return;
    StrBuf key;
    sb_init(&key);
    sb_printf(&key, "%s.%s", g->classes[k].key->chars, d->name->chars);
    c.d = d;
    c.key = lube_intern(I, key.data, key.len);
    sb_free(&key);
    c.hash = hash;
    c.ok = 1;
    c.ok_int = 1;
    c.method = 1;
    g->cands = xrealloc(g->cands, sizeof(Cand) * (size_t)(g->ncands + 1));
    g->cands[g->ncands++] = c;
}

static void note_declared(Gen *g, Node *s) {
    ObjString *key = s->kind == N_LET ? s->as.let.var.name : s->kind == N_CLASS ? s->as.klass.var.name
                   : s->kind == N_IMPORT ? s->as.import.bind : NULL;
    if (!key) return;
    Value v;
    double n = map_get(g->declared, OBJ_VAL(key), &v) ? v.as.number : 0;
    map_set(g->declared, retain(OBJ_VAL(key)), NUM_VAL(n + 1));
    if (s->kind == N_LET && !s->as.let.is_fn) {  /* a variable: a Bool when it starts as one, or a list */
        Node *x = s->as.let.value, *l = x;
        if (l->kind == N_BINARY && l->as.binary.op == T_STAR)  /* ([x] * n) */
            l = l->as.binary.left->kind == N_LIST || l->as.binary.left->kind == N_TYPED_LIST ? l->as.binary.left : l->as.binary.right;
        Node *first = l->kind == N_LIST && l->as.items.count ? l->as.items.items[0] : NULL;
        int list = l->kind == N_TYPED_LIST ? (l->as.tlist.elem == TT_NUMBER ? NT_TLNUM : l->as.tlist.elem == TT_BOOL ? NT_TLBOOL : 0)
                 : first && first->kind == N_LITERAL ? (IS_NUM(first->as.literal) ? NT_LNUM : IS_BOOL(first->as.literal) ? NT_LBOOL : 0)
                 : 0;
        int b = x->kind == N_LITERAL ? IS_BOOL(x->as.literal)
              : x->kind == N_AND || x->kind == N_OR || (x->kind == N_UNARY && x->as.unary.op == T_NOT)
              || (x->kind == N_BINARY && (x->as.binary.op == T_LT || x->as.binary.op == T_LE || x->as.binary.op == T_GT
                                          || x->as.binary.op == T_GE || x->as.binary.op == T_EQ || x->as.binary.op == T_NEQ));
        int init_len = (!list && x->kind == N_LIST && x->as.items.count >= 1 && x->as.items.count <= 16)
                           ? x->as.items.count : 0;
        map_set(g->vars, retain(OBJ_VAL(key)),
                NUM_VAL((list ? list : b ? NT_BOOL : NT_NUM) + (s->as.let.is_var ? 0 : 16) + (init_len << 5)));
    }
    if (s->kind == N_CLASS) {
        g->classes = xrealloc(g->classes, sizeof(ClassInfo) * (size_t)(g->nclasses + 1));
        g->classes[g->nclasses].key = key;
        g->classes[g->nclasses++].node = s;
    }
}

/* ---------- top-level loops ---------- */

/* A top-level loop becomes a fn of the globals it uses: walked once to find
 * them (shift < 0), then again to make them its first slots (its
 * parameters) and move its own locals up past them. ok: only code that can
 * be native is in it. */
typedef struct {
    Gen *g;
    ObjString *names[NATIVE_MAX_PARAMS];
    int hint[NATIVE_MAX_PARAMS];
    int n, shift, ok;
} LoopVars;

static void loop_ref(LoopVars *lv, VarRef *v) {
    Value hint;
    if (v->kind == VAR_LOCAL) {
        if (lv->shift >= 0) v->index += lv->shift;
        return;
    }
    Value n;
    if (v->kind != VAR_GLOBAL || (lv->g->consts && map_get(lv->g->consts, OBJ_VAL(v->name), NULL)) ||
        !map_get(lv->g->vars, OBJ_VAL(v->name), &hint) ||
        !map_get(lv->g->declared, OBJ_VAL(v->name), &n) || n.as.number > 1)
        return;  /* a fn, a class, a constant, a built-in...: left as it is (translating it fails) */
    int i = 0;
    while (i < lv->n && lv->names[i] != v->name) i++;
    if (lv->shift < 0) {
        if (i < lv->n) return;
        if (lv->n == NATIVE_MAX_PARAMS) {
            lv->ok = 0;
            return;
        }
        lv->hint[lv->n] = (int)hint.as.number;  /* (+ 16: let) */
        lv->names[lv->n++] = v->name;
        return;
    }
    v->kind = VAR_LOCAL;
    v->index = i;
}

static void loop_walk(LoopVars *lv, Node *n);

static void loop_walk_list(LoopVars *lv, NodeList *l) {
    for (int i = 0; i < l->count; i++) loop_walk(lv, l->items[i]);
}

static void loop_walk(LoopVars *lv, Node *n) {
    if (!n || !lv->ok) return;
    switch (n->kind) {
    case N_LITERAL: case N_BREAK: case N_CONTINUE: break;
    case N_VAR: loop_ref(lv, &n->as.var); break;
    case N_ASSIGN:
        loop_walk(lv, n->as.assign.target);
        loop_walk(lv, n->as.assign.value);
        break;
    case N_UNARY: loop_walk(lv, n->as.unary.operand); break;
    case N_BINARY: case N_AND: case N_OR:
        loop_walk(lv, n->as.binary.left);
        loop_walk(lv, n->as.binary.right);
        break;
    case N_CALL:  /* (a fn called by name stays a global) */
        if (n->as.call.callee->kind != N_VAR || n->as.call.callee->as.var.kind != VAR_GLOBAL) lv->ok = 0;
        loop_walk_list(lv, &n->as.call.args);
        break;
    case N_METHOD:
        loop_walk(lv, n->as.method.object);
        loop_walk_list(lv, &n->as.method.args);
        break;
    case N_INDEX:
        loop_walk(lv, n->as.index.object);
        loop_walk(lv, n->as.index.index);
        break;
    case N_FIELD: loop_walk(lv, n->as.field.object); break;
    case N_RANGE:
        loop_walk(lv, n->as.range.start);
        loop_walk(lv, n->as.range.end);
        break;
    case N_REF: case N_EXPR: loop_walk(lv, n->as.expr); break;
    case N_LIST: loop_walk_list(lv, &n->as.items); break;
    case N_TYPED_LIST: loop_walk_list(lv, &n->as.tlist.items); break;
    case N_LET:
        if (n->as.let.is_fn || n->as.let.var.kind != VAR_LOCAL) lv->ok = 0;
        loop_ref(lv, &n->as.let.var);
        loop_walk(lv, n->as.let.value);
        break;
    case N_BLOCK: loop_walk_list(lv, &n->as.block.stmts); break;
    case N_IF:
        loop_walk(lv, n->as.if_s.cond);
        loop_walk(lv, n->as.if_s.then_branch);
        loop_walk(lv, n->as.if_s.else_branch);
        break;
    case N_WHILE:
        loop_walk(lv, n->as.while_s.cond);
        loop_walk(lv, n->as.while_s.body);
        break;
    case N_FOR:
        loop_ref(lv, &n->as.for_s.first);
        if (n->as.for_s.two) loop_ref(lv, &n->as.for_s.second);
        loop_walk(lv, n->as.for_s.iter);
        loop_walk(lv, n->as.for_s.body);
        break;
    default:  /* closures, try, text, maps...: not native */
        lv->ok = 0;
        break;
    }
}

/* Top-level statement `index` of a file (of `frame_slots` slots), when it is
 * a loop: a candidate, as a fn of the globals it uses. */
static void consider_loop(Gen *g, Interp *I, Node *s, int index, uint64_t hash, int frame_slots) {
    if (s->kind != N_FOR && s->kind != N_WHILE) return;
    LoopVars lv;
    memset(&lv, 0, sizeof lv);
    lv.g = g;
    lv.ok = 1;
    lv.shift = -1;
    loop_walk(&lv, s);
    if (!lv.ok) return;
    lv.shift = lv.n;
    loop_walk(&lv, s);
    FuncDecl *d = xmalloc(sizeof(FuncDecl));
    Node *body = xmalloc(sizeof(Node));
    memset(d, 0, sizeof *d);
    memset(body, 0, sizeof *body);
    body->kind = N_BLOCK;
    body->line = s->line;
    body->as.block.stmts.items = xmalloc(sizeof(Node *));
    body->as.block.stmts.items[0] = s;
    body->as.block.stmts.count = body->as.block.stmts.cap = 1;
    d->nparams = lv.n;
    d->params = xmalloc(sizeof(ObjString *) * (size_t)(lv.n + 1));
    d->modes = xmalloc((size_t)lv.n + 1);
    d->defaults = xmalloc(sizeof(Node *) * (size_t)(lv.n + 1));
    d->body = body;
    d->nslots = frame_slots + lv.n;
    d->line = s->line;
    Cand c;
    memset(&c, 0, sizeof c);
    int bad_fixed = 0;
    for (int i = 0; i < lv.n; i++) {
        d->params[i] = lv.names[i];
        d->modes[i] = PARAM_REF;
        d->defaults[i] = NULL;
        c.params[i] = UNTYPED;  /* (its uses say: a Number, a Bool or a record) */
        c.hint[i] = lv.hint[i] & 15;
        c.fixed[i] = (lv.hint[i] & 16) != 0;
        c.hint_len[i] = lv.hint[i] >> 5;
        c.written[i] = writes_to(s, i);
        if (c.fixed[i] && c.written[i]) bad_fixed = 1;
        g->shapes = xrealloc(g->shapes, sizeof(*g->shapes) * (size_t)(g->nshapes + 1));
        g->shapes[g->nshapes].n = 0;
        g->shapes[g->nshapes].parent = g->nshapes;
        c.shape[i] = g->nshapes++;
    }
    char key[32];
    cfmt(key, sizeof key, "@%d", index);
    c.d = d;
    c.key = lube_intern(I, key, strlen(key));
    c.hash = hash;
    c.ret = NT_NONE;
    c.ok = !bad_fixed;
    c.ok_int = !bad_fixed;
    c.loop = 1;
    g->cands = xrealloc(g->cands, sizeof(Cand) * (size_t)(g->ncands + 1));
    g->cands[g->ncands++] = c;
}

static void emit_nf_call(Cand *k, int i, int sp_p, StrBuf *c) {
    sb_printf(c, "nf_%d(", i);
    for (int p = 0; p < k->d->nparams; p++) {
        int t = k->params[p];
        if (t == NT_RLIST) {
            if (p == sp_p) sb_printf(c, "r%d, %d, ", p, k->hint_len[p]);
            else sb_printf(c, "r%d, rn%d, ", p, p);
        } else if (t == NT_REC) sb_printf(c, "rb%d, ", p);
        else if (t >= NT_LNUM && t <= NT_TLBOOL) sb_printf(c, "&l%d, ", p);
        else if (t == NT_VAL) sb_printf(c, "args[%d], ", p);
        else sb_printf(c, k->loop ? "&a%d, " : "a%d, ", p);
    }
    sb_puts(c, k->ret == NT_VAL ? "out, I->pool, left)" : "out, left)");
}

static int loop_has_nl(const Cand *k) {
    return k->loop && !k->ok_int && k->d->nparams == 1 && k->params[0] == NT_RLIST && k->hint_len[0] > 0;
}

/* For a fn with record parameters: the wrapper the VM calls with the
 * arguments as they are. It copies each record's fields into an array
 * (gives up, to the VM, when an object lacks one or it is not a Number),
 * calls the machine code, and writes back to & parameters the fields that
 * changed. Returns 0 when the fn has no record parameter. */
static int records_wrapper(Gen *g, Cand *k, int i, StrBuf *c) {
    int recs = k->loop || k->ret == NT_VAL;  /* (a loop's wrapper takes its globals; a value goes back as it is) */
    for (int p = 0; p < k->d->nparams; p++) recs |= RECORD(k->params[p]) || k->params[p] == NT_VAL;
    if (!recs) return 0;
    if (loop_has_nl(k))
        sb_printf(c, "LUBE_NOINLINE static int nl_%d(double * restrict r0, double * restrict out, int left) {\n"
                     "    return nf_%d(r0, %d, out, left);\n}\n", i, i, k->hint_len[0]);
    if (k->loop && k->d->nparams) {
        sb_printf(c, "static const char *const gn_%d[] = {", i);
        for (int p = 0; p < k->d->nparams; p++) sb_printf(c, "\"%s\", ", k->d->params[p]->chars);
        sb_puts(c, "0};\n");
    }
    for (int p = 0; p < k->d->nparams; p++) {
        if (!RECORD(k->params[p])) continue;
        int sh = k->shape[p];
        sb_printf(c, "static const char *const fs_%d_%d[] = {", i, p);
        for (int f = 0; f < SHAPE(g, sh)->n; f++) sb_printf(c, "\"%s\", ", SHAPE(g, sh)->fields[f]->chars);
        sb_printf(c, "0};\nstatic LUBE_THREAD_LOCAL LubeRecCache rc_%d_%d;\n", i, p);
    }
    sb_printf(c, "static int wv_%d(Interp *I, Value *args, %s *out, int left) {\n    int R = 1, called = 0;\n"
                 "    (void)I; (void)args; (void)out; (void)called;\n", i,
              k->ret == NT_VAL ? "Value" : "double");
    if (loop_has_nl(k)) sb_printf(c, "    (void)nl_%d;\n", i);
    if (k->loop && k->d->nparams) {  /* its globals, as the arguments (taken back at the end) */
        sb_printf(c, "    Value *gv[%d], ga[%d];\n    args = ga;\n", k->d->nparams, k->d->nparams);
        for (int p = 0; p < k->d->nparams; p++)
            sb_printf(c, "    if (!(gv[%d] = lube_native_global(I, gn_%d[%d], %d))) return 1;\n    ga[%d] = *gv[%d];\n", p, i,
                      p, k->written[p], p, p);
    }
    int has_rec = 0, has_nlist = 0;
    for (int p = 0; p < k->d->nparams; p++) {
        int t = k->params[p];
        has_rec |= RECORD(t);
        has_nlist |= (t >= NT_LNUM && t <= NT_TLBOOL);
        if (t == NT_RLIST)
            sb_printf(c, "    LUBE_ALIGN16 double rs%d[64], os%d[64];\n    double *r%d = rs%d, *o%d = os%d;\n    int64_t rn%d = 0; (void)o%d;\n",
                      p, p, p, p, p, p, p, p);
        else if (t == NT_REC) sb_printf(c, "    double rb%d[LUBE_REC_MAX], ob%d[LUBE_REC_MAX]; (void)ob%d;\n", p, p, p);
        else if (t >= NT_LNUM && t <= NT_TLBOOL) sb_printf(c, "    %s l%d = {0, 0, 0};\n", LTYPE(t), p);
        else if (t == NT_VAL) continue;  /* (a value: the argument itself) */
        else sb_printf(c, "    double a%d = 0;\n", p);
    }
    for (int p = 0; p < k->d->nparams; p++) {
        int t = k->params[p];
        if (!RECORD(t) && t != NT_VAL && !(t >= NT_LNUM && t <= NT_TLBOOL))
            sb_printf(c, "    if (!IS_%s(args[%d])) goto done;\n    a%d = args[%d].as.%s;\n",
                      t == NT_NUM ? "NUM" : "BOOL", p, p, p, t == NT_NUM ? "number" : "boolean");
    }
    int direct_i64 = k->ok_int && has_rec && !has_nlist && k->ret != NT_VAL;
    if (direct_i64) {
        sb_puts(c, "    if (LUBE_LIKELY(1");
        for (int p = 0; p < k->d->nparams; p++)
            if (k->params[p] == NT_NUM) sb_printf(c, " & lube_nwhole(a%d)", p);
        sb_puts(c, ")) {\n        int i64_st = 0;\n");
        for (int p = 0; p < k->d->nparams; p++) {
            int t = k->params[p];
            if (t == NT_RLIST) sb_printf(c, "        int64_t irs%d[256], *ir%d = irs%d;\n", p, p, p);
            else if (t == NT_REC) sb_printf(c, "        int64_t irb%d[LUBE_REC_MAX];\n", p);
            else if (t < NT_LNUM) sb_printf(c, "        int64_t ia%d = (int64_t)a%d;\n", p, p);
        }
        for (int p = 0; p < k->d->nparams; p++) {
            int t = k->params[p], nf = RECORD(t) ? SHAPE(g, k->shape[p])->n : 0;
            if (!RECORD(t)) continue;
            StrBuf cls;
            sb_init(&cls);
            if (k->cls[p]) sb_printf(&cls, "\"%s\"", g->classes[k->cls[p] - 1].key->chars);
            else sb_puts(&cls, "0");
            if (t == NT_RLIST)
                sb_printf(c, "        if (!i64_st) i64_st = lube_reclist_load_i64(I, &rc_%d_%d, args[%d], fs_%d_%d, %d, %s, &ir%d, &rn%d, irs%d, 256);\n",
                          i, p, p, i, p, nf, cls.data, p, p, p);
            else
                sb_printf(c, "        if (!i64_st) i64_st = lube_rec_load_i64(I, &rc_%d_%d, args[%d], fs_%d_%d, %d, %s, irb%d);\n",
                          i, p, p, i, p, nf, cls.data, p);
            sb_free(&cls);
        }
        sb_printf(c, "        if (LUBE_LIKELY(i64_st == 0)) {\n            int64_t ir = ni_%d(", i);
        for (int p = 0; p < k->d->nparams; p++) {
            int t = k->params[p];
            if (t == NT_RLIST) sb_printf(c, "ir%d, rn%d, ", p, p);
            else if (t == NT_REC) sb_printf(c, "irb%d, ", p);
            else if (t == NT_VAL) sb_printf(c, "args[%d], ", p);
            else sb_printf(c, k->loop ? "&ia%d, " : "ia%d, ", p);
        }
        sb_puts(c, "left);\n            if (LUBE_LIKELY(ir != LUBE_FAIL)) {\n");
        for (int p = 0; k->loop && p < k->d->nparams; p++) {
            int t = k->params[p];
            if (k->written[p] && !RECORD(t) && t < NT_LNUM)
                sb_printf(c, "                *gv[%d] = %s_VAL(%sia%d%s);\n", p,
                          t == NT_BOOL ? "BOOL" : "NUM", t == NT_BOOL ? "(" : "(double)", p, t == NT_BOOL ? " != 0)" : "");
        }
        for (int p = 0; p < k->d->nparams; p++) {
            int t = k->params[p], nf = RECORD(t) ? SHAPE(g, k->shape[p])->n : 0;
            if (!RECORD(t) || !lent_param(k, p)) continue;
            if (t == NT_RLIST)
                sb_printf(c, "                lube_reclist_store_i64(I, &rc_%d_%d, &args[%d], %d, ir%d);\n", i, p, p, nf, p);
            else
                sb_printf(c, "                lube_rec_store_i64(I, &rc_%d_%d, &args[%d], %d, irb%d);\n", i, p, p, nf, p);
            if (k->loop) sb_printf(c, "                *gv[%d] = ga[%d];\n", p, p);
        }
        if (k->ret != NT_NONE) sb_puts(c, "                *out = (double)ir;\n");
        for (int p = 0; p < k->d->nparams; p++)
            if (k->params[p] == NT_RLIST) sb_printf(c, "                if (ir%d != irs%d) free(ir%d);\n", p, p, p);
        sb_puts(c, "                return 0;\n            }\n        }\n");
        for (int p = 0; p < k->d->nparams; p++)
            if (k->params[p] == NT_RLIST) sb_printf(c, "        if (ir%d != irs%d) free(ir%d);\n", p, p, p);
        sb_puts(c, "        if (i64_st == 1) goto done;\n    }\n");
    }
    for (int p = 0; p < k->d->nparams; p++) {
        int t = k->params[p], nf = RECORD(t) ? SHAPE(g, k->shape[p])->n : 0;
        int ref = lent_param(k, p);  /* (& or this: keep what was loaded, to see what changed) */
        StrBuf cls;  /* (the class its records must be, when methods are called on them) */
        sb_init(&cls);
        if (k->cls[p]) sb_printf(&cls, "\"%s\"", g->classes[k->cls[p] - 1].key->chars);
        else sb_puts(&cls, "0");
        if (t == NT_RLIST) {
            sb_printf(c, "    if (lube_reclist_load(I, &rc_%d_%d, args[%d], fs_%d_%d, %d, %s, &r%d, &rn%d, rs%d, 64)) goto done;\n", i,
                      p, p, i, p, nf, cls.data, p, p, p);
            if (ref) sb_printf(c, "    if (r%d != rs%d) o%d = malloc(sizeof(double) * (size_t)(rn%d * %d + 1));\n"
                                  "    if (!o%d) goto done;\n    memcpy(o%d, r%d, sizeof(double) * (size_t)(rn%d * %d));\n",
                               p, p, p, p, nf, p, p, p, p, nf);
        } else if (t == NT_VAL) {
            sb_free(&cls);
            continue;
        } else if (t >= NT_LNUM && t <= NT_TLBOOL) {  /* (a loop's list: its items, copied) */
            sb_printf(c, "    if (lube_numlist_load(args[%d], %d, %d, (void **)&l%d.a, &l%d.n)) goto done;\n    l%d.cap = l%d.n;\n",
                      p, !LIST_NUM(t), t == NT_TLNUM || t == NT_TLBOOL, p, p, p, p);
        } else if (t == NT_REC) {
            sb_printf(c, "    if (lube_rec_load(I, &rc_%d_%d, args[%d], fs_%d_%d, %d, %s, rb%d)) goto done;\n", i, p, p, i, p, nf, cls.data, p);
            if (ref) sb_printf(c, "    memcpy(ob%d, rb%d, sizeof(double) * %d);\n", p, p, nf);
        }
        sb_free(&cls);
    }
    sb_printf(c, "    called = 1;\n");
    if (k->ok_int && !has_rec) {
        sb_puts(c, "    if (LUBE_LIKELY(1");
        for (int p = 0; p < k->d->nparams; p++)
            if (k->params[p] == NT_NUM) sb_printf(c, " & lube_nwhole(a%d)", p);
        sb_puts(c, ")) {\n");
        for (int p = 0; p < k->d->nparams; p++)
            if (k->params[p] < NT_LNUM) sb_printf(c, "        int64_t ia%d = (int64_t)a%d;\n", p, p);
        sb_printf(c, "        int64_t ir = ni_%d(", i);
        for (int p = 0; p < k->d->nparams; p++) {
            int t = k->params[p];
            if (t >= NT_LNUM && t <= NT_TLBOOL) sb_printf(c, "&l%d, ", p);
            else if (t == NT_VAL) sb_printf(c, "args[%d], ", p);
            else sb_printf(c, k->loop ? "&ia%d, " : "ia%d, ", p);
        }
        sb_puts(c, "left);\n        if (ir != LUBE_FAIL) {\n");
        for (int p = 0; k->loop && p < k->d->nparams; p++)
            if (k->params[p] < NT_LNUM && k->written[p])
                sb_printf(c, "            a%d = (double)ia%d;\n", p, p);
        if (k->ret != NT_NONE) sb_puts(c, "            *out = (double)ir;\n");
        sb_puts(c, "            R = 0;\n        }\n");
        if (has_nlist) sb_puts(c, "        if (R != 0) goto done;\n");  /* (ni_ freed l*.a on failure) */
        sb_puts(c, "    }\n");
    }
    int sp_p = -1;
    for (int p = 0; k->loop && !k->ok_int && p < k->d->nparams; p++)
        if (k->params[p] == NT_RLIST && k->hint_len[p] > 0) sp_p = sp_p < 0 ? p : -2;
    if (sp_p >= 0) {
        sb_printf(c, "    if (R != 0) {\n        if (%d && !lube_all_finite(r%d, rn%d * %d)) goto done;\n"
                     "        LUBE_DIV0_PRE(%d);\n        if (LUBE_LIKELY(rn%d == %d)) R = ",
                  k->uses_div0, sp_p, sp_p, SHAPE(g, k->shape[sp_p])->n, k->uses_div0, sp_p, k->hint_len[sp_p]);
        emit_nf_call(k, i, sp_p, c);
        sb_puts(c, ";\n        else R = ");
        emit_nf_call(k, i, -1, c);
        sb_printf(c, ";\n        LUBE_DIV0_POST(%d, R);\n    }\n    if (R == 0) {\n", k->uses_div0);
    } else {
        sb_puts(c, "    if (R != 0) {\n");
        for (int p = 0; p < k->d->nparams; p++) {
            int t = k->params[p], nf = RECORD(t) ? SHAPE(g, k->shape[p])->n : 0;
            if (t == NT_NUM) sb_printf(c, "        if (%d && !isfinite(a%d)) goto done;\n", k->uses_div0, p);
            else if (t == NT_REC) sb_printf(c, "        if (%d && !lube_all_finite(rb%d, %d)) goto done;\n", k->uses_div0, p, nf);
            else if (t == NT_RLIST) sb_printf(c, "        if (%d && !lube_all_finite(r%d, rn%d * %d)) goto done;\n", k->uses_div0, p, p, nf);
        }
        sb_printf(c, "        LUBE_DIV0_PRE(%d);\n        R = ", k->uses_div0);
        emit_nf_call(k, i, -1, c);
        sb_printf(c, ";\n        LUBE_DIV0_POST(%d, R);\n    }\n    if (R == 0) {\n", k->uses_div0);
    }
    for (int p = 0; k->loop && p < k->d->nparams; p++) {  /* (its Numbers, Bools and lists: as the machine code left them) */
        int t = k->params[p];
        if (t >= NT_LNUM && t <= NT_TLBOOL) {
            if (k->written[p]) sb_printf(c, "        lube_numlist_store(&ga[%d], %d, l%d.a, l%d.n);\n        l%d.a = 0;\n        *gv[%d] = ga[%d];\n",
                                         p, !LIST_NUM(t), p, p, p, p, p);
            else sb_printf(c, "        free(l%d.a);\n        l%d.a = 0;\n", p, p);
        } else if (k->written[p] && !RECORD(t)) {
            sb_printf(c, "        *gv[%d] = %s_VAL(a%d%s);\n", p, t == NT_BOOL ? "BOOL" : "NUM", p, t == NT_BOOL ? " != 0" : "");
        }
    }
    for (int p = 0; p < k->d->nparams; p++) {
        int t = k->params[p], nf = RECORD(t) ? SHAPE(g, k->shape[p])->n : 0;
        if (!RECORD(t) || !lent_param(k, p)) continue;  /* (& parameters and this only: the others were copies) */
        if (t == NT_RLIST)
            sb_printf(c, "        lube_reclist_store(I, &rc_%d_%d, &args[%d], %d, r%d, o%d);\n", i, p, p, nf, p, p);
        else
            sb_printf(c, "        lube_rec_store(I, &rc_%d_%d, &args[%d], %d, rb%d, ob%d);\n", i, p, p, nf, p, p);
        if (k->loop) sb_printf(c, "        *gv[%d] = ga[%d];\n", p, p);  /* (a copy, if the global's was shared) */
    }
    sb_puts(c, "    }\n    if (0) goto done;\ndone:\n");
    for (int p = 0; p < k->d->nparams; p++) {
        int t = k->params[p];
        if (t == NT_RLIST) sb_printf(c, "    if (r%d != rs%d) free(r%d);\n    if (o%d != os%d) free(o%d);\n", p, p, p, p, p, p);
        if (t >= NT_LNUM && t <= NT_TLBOOL) sb_printf(c, "    free(l%d.a);\n", p);
    }
    sb_puts(c, "    return R;\n}\n\n");
    return 1;
}

/* Where Lube's C sources are: LUBE_SRC, or src next to this lube (as it was
 * run: argv0). NULL if they are not there. */
static char *find_sources(const char *argv0) {
    StrBuf dir;
    sb_init(&dir);
    const char *env = getenv("LUBE_SRC");
    if (env && *env) {
        sb_puts(&dir, env);
        while (dir.len > 1 && (dir.data[dir.len - 1] == '/' || dir.data[dir.len - 1] == '\\'))
            dir.data[--dir.len] = '\0';
    } else {
        const char *slash = NULL;
        for (const char *p = argv0; *p; p++)
            if (*p == '/' || (*p == '\\' && LUBE_PATH_SEP == ';')) slash = p;  /* (\ too on Windows) */
        if (slash) sb_putn(&dir, argv0, (size_t)(slash - argv0 + 1));
        sb_puts(&dir, "src");
    }
    StrBuf probe;
    sb_init(&probe);
    sb_printf(&probe, "%s/lube.h", dir.data ? dir.data : "");
    FILE *f = fopen(probe.data, "rb");
    sb_free(&probe);
    if (f) {
        fclose(f);
        return dir.data;
    }
    sb_free(&dir);
    return NULL;
}

#ifndef LUBE_STATIC_PLUGINS
/* Prebuilt runtime archive (liblube_native.a, beside lube or srcdir/..): lets
 * `lube --build --native` compile only the generated C and link in milliseconds
 * instead of recompiling all of Lube's C files from scratch. */
static char *find_native_archive(const char *argv0, const char *srcdir) {
    if (getenv("LUBE_NATIVE_FROM_SOURCE")) return NULL;
    StrBuf p;
    sb_init(&p);
    const char *slash = NULL;
    for (const char *s = argv0; *s; s++)
        if (*s == '/' || (*s == '\\' && LUBE_PATH_SEP == ';')) slash = s;
    if (slash) sb_putn(&p, argv0, (size_t)(slash - argv0 + 1));
    sb_puts(&p, "liblube_native.a");
    FILE *f = fopen(p.data, "rb");
    if (f) {
        fclose(f);
        return p.data;
    }
    sb_free(&p);
    if (srcdir && *srcdir) {
        sb_init(&p);
        sb_printf(&p, "%s/../liblube_native.a", srcdir);
        f = fopen(p.data, "rb");
        if (f) {
            fclose(f);
            return p.data;
        }
        sb_free(&p);
    }
    return NULL;
}
#endif

static const char *const HEADER[] = {  /* (pieces: C99 promises string literals of 4095 bytes only) */
    "/* Generated by lube --build --native: the program's functions that compute only with Numbers\n"
    " * and Bools, in C. Each returns 0 with its result in *out, or 1 to let the VM run the call. */\n"
    "#if !defined(_WIN32) && !defined(__APPLE__) && !defined(_POSIX_C_SOURCE)\n"
    "#define _POSIX_C_SOURCE 200809L\n"
    "#endif\n"
    "#if defined(__clang__)\n#pragma clang diagnostic ignored \"-Wpass-failed\"\n#endif\n"
    "#include \"lube.h\"\n#include <fenv.h>\n#include <math.h>\n#include <setjmp.h>\n#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n"
    "#ifndef _WIN32\n#include <unistd.h>\n#endif\n\n"
    "typedef struct { size_t n; int flushed; uint64_t w[512]; } LubeOut;\n"
    "LUBE_UNUSED static inline void lube_out_flush(LubeOut *o) {\n"
    "    if (!o->n) return;\n"
    "    o->flushed = 1;\n"
    "#ifndef _WIN32\n"
    "    { ssize_t wr = write(1, (const char *)o->w, o->n); (void)wr; }\n"
    "#else\n"
    "    fwrite((const char *)o->w, 1, o->n, stdout);\n"
    "#endif\n"
    "    o->n = 0;\n"
    "}\n"
    "LUBE_UNUSED static inline void lube_out_put(LubeOut *o, const char *s, size_t len) {\n"
    "    if (len > sizeof(o->w) - o->n) lube_out_flush(o);\n"
    "    if (len >= sizeof(o->w)) {\n"
    "        o->flushed = 1;\n"
    "#ifndef _WIN32\n"
    "        ssize_t wr = write(1, s, len); (void)wr;\n"
    "#else\n"
    "        fwrite(s, 1, len, stdout);\n"
    "#endif\n"
    "        return;\n"
    "    }\n"
    "    memcpy((char *)o->w + o->n, s, len);\n"
    "    o->n += len;\n"
    "}\n"
    "#if defined(__GNUC__) || defined(__clang__)\n"
    "#define LUBE_ALIGN16 __attribute__((aligned(16)))\n"
    "#else\n"
    "#define LUBE_ALIGN16\n"
    "#endif\n"
    "#if defined(FE_DIVBYZERO) && defined(FE_INVALID) && defined(FE_OVERFLOW)\n"
    "#define LUBE_DIV0_PRE(on) do { if (on) feclearexcept(FE_DIVBYZERO | FE_INVALID | FE_OVERFLOW); } while (0)\n"
    "#define LUBE_DIV0_POST(on, r) do { if ((on) && LUBE_UNLIKELY(fetestexcept(FE_DIVBYZERO | FE_INVALID | FE_OVERFLOW))) (r) = 1; } while (0)\n"
    "#else\n"
    "#define LUBE_DIV0_PRE(on) ((void)(on))\n"
    "#define LUBE_DIV0_POST(on, r) ((void)(on), (void)(r))\n"
    "#endif\n"
    "LUBE_UNUSED static inline int lube_all_finite(const double *a, int64_t n) {\n"
    "    for (int64_t i = 0; i < n; i++) if (!isfinite(a[i])) return 0;\n"
    "    return 1;\n"
    "}\n"
    "#define LUBE_FAIL INT64_MIN  /* a whole-number version gave up (no Number it computes is this) */\n"
    "#define LUBE_BIG 9007199254740992LL  /* 2^53: whole Numbers up to this are exact, in a double and here */\n"
    "#define LUBE_BIGD 9007199254740992.0\n"
    "#define LUBE_OUT(t) ((uint64_t)(t) + (uint64_t)LUBE_BIG > 2 * (uint64_t)LUBE_BIG)  /* past 2^53, either way */\n"
    "static LUBE_THREAD_LOCAL jmp_buf lube_jb;\n"
    "static LUBE_COLD LUBE_NOINLINE\n"
    "#if defined(__GNUC__) || defined(__clang__)\n"
    "__attribute__((noreturn, unused))\n"
    "#endif\n"
    "void lube_nbail(void) { longjmp(lube_jb, 1); }\n"
    "LUBE_UNUSED static inline int lube_imul_ovf(int64_t a, int64_t b, int64_t *out) {\n"
    "#if defined(__GNUC__) || defined(__clang__)\n"
    "    return __builtin_mul_overflow(a, b, out) || LUBE_OUT(*out);\n"
    "#else\n"
    "    double m = (double)a * (double)b;\n"
    "    if (m > LUBE_BIGD || m < -LUBE_BIGD) return 1;\n"
    "    *out = (int64_t)m;\n"
    "    return 0;\n"
    "#endif\n"
    "}\n"
    "LUBE_UNUSED static inline int lube_nwhole(double x) {  /* a Number the whole-number versions can take (not -0) */\n"
    "    return (x >= -LUBE_BIGD) & (x <= LUBE_BIGD) & (x == floor(x)) & !(x == 0 && signbit(x));\n"
    "}\n"
    "LUBE_UNUSED static inline int lube_all_whole(const double *a, int64_t n) {\n"
    "    for (int64_t i = 0; i < n; i++) if (!lube_nwhole(a[i])) return 0;\n"
    "    return 1;\n"
    "}\n"
    "LUBE_UNUSED static inline double lube_nmod(double x, double y) {  /* x % y as Lube computes it (y is not 0) */\n"
    "    if (fabs(x) < 9e15 && fabs(y) < 9e15 && x == floor(x) && y == floor(y)) {\n"
    "        int64_t q = (int64_t)x % (int64_t)y;\n"
    "        if (q == 0) return copysign(0.0, x);\n"
    "        if ((q < 0) != (y < 0)) q += (int64_t)y;\n"
    "        return (double)q;\n"
    "    }\n"
    "    double r = fmod(x, y);\n"
    "    if (r != 0 && ((r < 0) != (y < 0))) r += y;\n"
    "    return r;\n"
    "}\n"
    "LUBE_UNUSED static inline double lube_nrange(double start, double end, int inclusive) {  /* see range_length */\n"
    "    double span = end - start;\n"
    "    if (span < 0) return 0;\n"
    "    double n = inclusive ? floor(span + 1e-9) + 1 : ceil(span - 1e-9);\n"
    "    return n > 0 ? n : 0;\n"
    "}\n"
    "LUBE_UNUSED static inline double lube_nround(double x) { return lube_round(x); }\n"
    ,
    "LUBE_UNUSED static inline int lube_nidx(int64_t n, double d, int64_t *k) {  /* a list position, as list_index finds it */\n"
    "    if (d != floor(d)) return 1;\n"
    "    if (d < 0) d += (double)n;\n"
    "    if (!(d >= 0 && d < (double)n)) return 1;\n"
    "    *k = (int64_t)d;\n"
    "    return 0;\n"
    "}\n"
    ,
    "/* the fn's own lists: push and repeat as the VM does (1: the VM says what is wrong) */\n"
    "#define LUBE_NLIST(T, E)                                                                  \\\n"
    "    typedef struct { E *a; int64_t n, cap; } T;                                           \\\n"
    "    LUBE_UNUSED static inline int T##_push(T *l, E v) {                                   \\\n"
    "        if ((size_t)l->n >= LUBE_MAX_ITEMS) return 1;                                     \\\n"
    "        if (l->n == l->cap) {                                                             \\\n"
    "            int64_t cap = l->cap ? l->cap * 2 : 64;                                       \\\n"
    "            E *a = realloc(l->a, sizeof(E) * (size_t)cap);                                \\\n"
    "            if (!a) return 1;                                                             \\\n"
    "            l->a = a;                                                                     \\\n"
    "            l->cap = cap;                                                                 \\\n"
    "        }                                                                                 \\\n"
    "        l->a[l->n++] = v;                                                                 \\\n"
    "        return 0;                                                                         \\\n"
    "    }                                                                                     \\\n"
    "    LUBE_UNUSED static inline int T##_repeat_i(T *out, const T *src, int64_t k) {         \\\n"
    "        if (k < 0) return 1;                                                              \\\n"
    "        if (src->n == 0) k = 0;                                                           \\\n"
    "        if ((uint64_t)k > LUBE_MAX_ITEMS / (size_t)(src->n ? src->n : 1)) return 1;       \\\n"
    "        int64_t total = k * src->n;                                                       \\\n"
    "        int zfill = src->n == 1 && src->a[0] == 0 && !(sizeof(E) == sizeof(double) && signbit((double)src->a[0])); \\\n"
    "        E *a = zfill ? calloc((size_t)(total ? total : 1), sizeof(E))                     \\\n"
    "                     : malloc(sizeof(E) * (size_t)(total ? total : 1));                   \\\n"
    "        if (!a) return 1;                                                                 \\\n"
    "        if (!zfill) {                                                                     \\\n"
    "            if (sizeof(E) == 1 && src->n == 1) memset(a, (int)src->a[0], (size_t)total);  \\\n"
    "            else for (int64_t i = 0; i < k; i++) memcpy(a + i * src->n, src->a, sizeof(E) * (size_t)src->n); \\\n"
    "        }                                                                                 \\\n"
    "        free(out->a);                                                                     \\\n"
    "        out->a = a;                                                                       \\\n"
    "        out->n = out->cap = total;                                                        \\\n"
    "        return 0;                                                                         \\\n"
    "    }                                                                                     \\\n"
    "    LUBE_UNUSED static inline int T##_repeat(T *out, const T *src, double times) {        \\\n"
    "        if (!(times >= 0) || times != floor(times)) return 1;                             \\\n"
    "        if (src->n == 0) times = 0;                                                       \\\n"
    "        if (times > (double)(LUBE_MAX_ITEMS / (size_t)(src->n ? src->n : 1))) return 1;   \\\n"
    "        return T##_repeat_i(out, src, (int64_t)times);                                    \\\n"
    "    }\n"
    ,
    "LUBE_NLIST(LubeNNum, double)\n"
    "LUBE_NLIST(LubeNInt, int64_t)\n"
    "LUBE_NLIST(LubeNBool, unsigned char)\n"
    "LUBE_UNUSED static inline double lube_nlog2(double x, double base) { return lube_m_log(x) / lube_m_log(base); }\n"
    "LUBE_UNUSED static inline int lube_nv_len(Value v, int64_t *n) {  /* values (NT_VAL): a list's length... */\n"
    "    if (!IS_LIST(v)) return 1;\n"
    "    *n = (int64_t)AS_LIST(v)->count;\n"
    "    return 0;\n"
    "}\n"
    "LUBE_UNUSED static inline int lube_nv_index_nn(Value v, int64_t k, Value *out) {\n"
    "    if (!IS_LIST(v)) return 1;\n"
    "    ObjList *l = AS_LIST(v);\n"
    "    if ((uint64_t)k >= (uint64_t)l->count) return 1;\n"
    "    *out = l->items[k];\n"
    "    return 0;\n"
    "}\n"
    "LUBE_UNUSED static inline int lube_nv_index_i(Value v, int64_t k, Value *out) {\n"
    "    if (!IS_LIST(v)) return 1;\n"
    "    ObjList *l = AS_LIST(v);\n"
    "    int64_t n = (int64_t)l->count;\n"
    "    if (LUBE_UNLIKELY((uint64_t)k >= (uint64_t)n)) {\n"
    "        k = (int64_t)((uint64_t)k + (uint64_t)n);\n"
    "        if ((uint64_t)k >= (uint64_t)n) return 1;\n"
    "    }\n"
    "    *out = l->items[k];\n"
    "    return 0;\n"
    "}\n"
    "LUBE_UNUSED static inline int lube_nv_index(Value v, double d, Value *out) {  /* ...an item (borrowed), as the VM finds it... */\n"
    "    int64_t k;\n"
    "    if (!IS_LIST(v) || lube_nidx((int64_t)AS_LIST(v)->count, d, &k)) return 1;\n"
    "    *out = AS_LIST(v)->items[k];\n"
    "    return 0;\n"
    "}\n"
    "LUBE_UNUSED static inline int lube_nv_num(Value v, double *d) {  /* ...a Number, a Bool (else: the VM runs the call) */\n"
    "    if (!IS_NUM(v)) return 1;\n"
    "    *d = v.as.number;\n"
    "    return 0;\n"
    "}\n"
    ,
    "/* Sized-integer native helpers (used by ns_* functions) */\n"
    "LUBE_UNUSED static inline uint64_t lube_s_bswap(uint64_t u, unsigned w) {\n"
    "    if (w == 16) return ((u & 0xffULL) << 8) | ((u >> 8) & 0xffULL);\n"
    "    if (w == 32) return ((u & 0xffULL) << 24) | ((u & 0xff00ULL) << 8) | ((u >> 8) & 0xff00ULL) | ((u >> 24) & 0xffULL);\n"
    "    if (w == 64) return ((u & 0xffULL) << 56) | ((u & 0xff00ULL) << 40) | ((u & 0xff0000ULL) << 24) |\n"
    "                        ((u & 0xff000000ULL) << 8) | ((u >> 8) & 0xff000000ULL) | ((u >> 24) & 0xff0000ULL) |\n"
    "                        ((u >> 40) & 0xff00ULL) | ((u >> 56) & 0xffULL);\n"
    "    return u;\n"
    "}\n"
    "LUBE_UNUSED static inline int64_t lube_s_clz(uint64_t u, unsigned w) {\n"
    "    int64_t n = 0;\n"
    "    for (unsigned i = w; i > 0; i--) {\n"
    "        if (u & (1ULL << (i - 1))) break;\n"
    "        n++;\n"
    "    }\n"
    "    return n;\n"
    "}\n"
    "LUBE_UNUSED static inline int64_t lube_s_ctz(uint64_t u, unsigned w) {\n"
    "    int64_t n = 0;\n"
    "    for (unsigned i = 0; i < w; i++) {\n"
    "        if (u & (1ULL << i)) break;\n"
    "        n++;\n"
    "    }\n"
    "    return n;\n"
    "}\n"
    "LUBE_UNUSED static inline int64_t lube_s_pop(uint64_t u) {\n"
    "    int64_t n = 0;\n"
    "    for (; u; u &= u - 1) n++;\n"
    "    return n;\n"
    "}\n"
    "LUBE_UNUSED static inline int lube_s_sdiv(int64_t a, int64_t b, int64_t *r) {\n"
    "    if (b == 0 || (a == INT64_MIN && b == -1)) return 1;\n"
    "    int64_t q = a / b;\n"
    "    if (a % b != 0 && ((a < 0) != (b < 0))) q--;\n"
    "    *r = q; return 0;\n"
    "}\n"
    "LUBE_UNUSED static inline int lube_s_smod(int64_t a, int64_t b, int64_t *r) {\n"
    "    if (b == 0) return 1;\n"
    "    int64_t q = b == -1 ? 0 : a % b;\n"
    "    if (q != 0 && ((q < 0) != (b < 0))) q += b;\n"
    "    *r = q; return 0;\n"
    "}\n"
    "LUBE_UNUSED static inline int lube_s_smul64(int64_t a, int64_t b, int64_t *r) {\n"
    "    if (a == 0 || b == 0) { *r = 0; return 0; }\n"
    "    if (a > 0 ? (b > 0 ? a > INT64_MAX / b : b < INT64_MIN / a)\n"
    "              : (b > 0 ? a < INT64_MIN / b : a < INT64_MAX / b)) return 1;\n"
    "    *r = a * b; return 0;\n"
    "}\n"
    "LUBE_UNUSED static inline double lube_s_bcf32(uint32_t u) { float f; memcpy(&f, &u, 4); return (double)f; }\n"
    "LUBE_UNUSED static inline uint32_t lube_s_bcu32(double d) { float f = (float)d; uint32_t u; memcpy(&u, &f, 4); return u; }\n"
    "LUBE_UNUSED static inline double lube_s_bcf64(uint64_t u) { double d; memcpy(&d, &u, 8); return d; }\n"
    "LUBE_UNUSED static inline uint64_t lube_s_bcu64(double d) { uint64_t u; memcpy(&u, &d, 8); return u; }\n"
    "LUBE_UNUSED static inline int lube_s_unbox_i(Value v, int k, int64_t *so, uint64_t *uo) {\n"
    "    if (IS_INT(v) && v.ikind == k) { if (IK_SIGNED(k)) *so = v.as.i; else *uo = v.as.u; return 0; }\n"
    "    if (IS_NUM(v)) {\n"
    "        Value c;\n"
    "        if (!int_try_whole(v.as.number, k, &c)) return 1;\n"
    "        if (IK_SIGNED(k)) *so = c.as.i; else *uo = c.as.u;\n"
    "        return 0;\n"
    "    }\n"
    "    return 1;\n"
    "}\n"
    "LUBE_UNUSED static inline int lube_s_cmp_res(int rel, int op) {\n"
    "    return op == 0 ? rel < 0 : op == 1 ? rel <= 0 : op == 2 ? rel > 0 : op == 3 ? rel >= 0 : op == 4 ? rel == 0 : rel != 0;\n"
    "}\n"
    "LUBE_UNUSED static inline int lube_s_cmp_id(int64_t i, double d, int op) {\n"
    "    if (d != d) return op == 5;\n"
    "    if (d < -9223372036854775808.0) return lube_s_cmp_res(1, op);\n"
    "    if (d >= 9223372036854775808.0) return lube_s_cmp_res(-1, op);\n"
    "    double f = floor(d);\n"
    "    int64_t di = (int64_t)f;\n"
    "    if (i < di) return lube_s_cmp_res(-1, op);\n"
    "    if (i > di) return lube_s_cmp_res(1, op);\n"
    "    return lube_s_cmp_res(d > f ? -1 : 0, op);\n"
    "}\n"
    "LUBE_UNUSED static inline int lube_s_cmp_ud(uint64_t u, double d, int op) {\n"
    "    if (d != d) return op == 5;\n"
    "    if (d < 0.0) return lube_s_cmp_res(1, op);\n"
    "    if (d >= 18446744073709551616.0) return lube_s_cmp_res(-1, op);\n"
    "    double f = floor(d);\n"
    "    uint64_t du = (uint64_t)f;\n"
    "    if (u < du) return lube_s_cmp_res(-1, op);\n"
    "    if (u > du) return lube_s_cmp_res(1, op);\n"
    "    return lube_s_cmp_res(d > f ? -1 : 0, op);\n"
    "}\n"
    ,
    "LUBE_UNUSED static inline int lube_nv_bool(Value v, int *b) {\n"
    "    if (!IS_BOOL(v)) return 1;\n"
    "    *b = v.as.boolean;\n"
    "    return 0;\n"
    "}\n\n",
    NULL};

/* ---------- --small: what of Lube the program uses ---------- */

/* The program's code that can run: its files' top-level statements, and
 * the top-level fns and classes they reach by name (a class with all its
 * methods: they are called by name), walked from a worklist. `used`: the
 * other globals it names (the built-ins it needs) and its method names
 * (x.f() is f(x) when x has no method f). */
typedef struct {
    ObjString **names;  /* the top-level fns and classes */
    Node **nodes;
    unsigned char *reached;
    int n, *work, nwork;
    ObjMap *used;
} Shake;

static void shake_walk(Shake *k, Node *n);

static void shake_name(Shake *k, ObjString *name) {
    int found = 0;
    for (int i = 0; i < k->n; i++)
        if (k->names[i] == name) {
            found = 1;
            if (!k->reached[i]) {
                k->reached[i] = 1;
                k->work[k->nwork++] = i;
            }
        }
    if (!found) map_set(k->used, retain(OBJ_VAL(name)), BOOL_VAL(1));
}

/* x.name or x.name(...): a package's member too (pkg::name), when x is a package. */
static void shake_member(Shake *k, ObjString *name) {
    for (int i = 0; i < k->n; i++) {
        ObjString *d = k->names[i];
        if (d->length > name->length + 2 && !memcmp(d->chars + d->length - name->length - 2, "::", 2) &&
            !memcmp(d->chars + d->length - name->length, name->chars, name->length) && !k->reached[i]) {
            k->reached[i] = 1;
            k->work[k->nwork++] = i;
        }
    }
}

static void shake_list(Shake *k, NodeList *l) {
    for (int i = 0; i < l->count; i++) shake_walk(k, l->items[i]);
}

static void shake_func(Shake *k, FuncDecl *d) {
    for (int i = 0; i < d->nparams; i++) {
        shake_walk(k, d->defaults[i]);
        if (d->types && d->types[i].set && d->types[i].d.kind == TD_CLASS && d->types[i].cls)
            shake_name(k, d->types[i].cls);
    }
    if (d->ret.set && d->ret.d.kind == TD_CLASS && d->ret.cls) shake_name(k, d->ret.cls);
    shake_walk(k, d->body);
}

static void shake_walk(Shake *k, Node *n) {
    if (!n) return;
    switch (n->kind) {
    case N_VAR: if (n->as.var.kind == VAR_GLOBAL) shake_name(k, n->as.var.name); break;
    case N_INTERP: case N_LIST: shake_list(k, &n->as.items); break;
    case N_TYPED_LIST: shake_list(k, &n->as.tlist.items); break;
    case N_MAP:
        shake_list(k, &n->as.map.keys);
        shake_list(k, &n->as.map.values);
        break;
    case N_ASSIGN:
        shake_walk(k, n->as.assign.target);
        shake_walk(k, n->as.assign.value);
        break;
    case N_UNARY: shake_walk(k, n->as.unary.operand); break;
    case N_BINARY: case N_AND: case N_OR:
        shake_walk(k, n->as.binary.left);
        shake_walk(k, n->as.binary.right);
        break;
    case N_CALL:
        shake_walk(k, n->as.call.callee);
        shake_list(k, &n->as.call.args);
        break;
    case N_METHOD:  /* (its name: a method, or the global fn of that name) */
        shake_walk(k, n->as.method.object);
        shake_list(k, &n->as.method.args);
        shake_name(k, n->as.method.name);
        shake_member(k, n->as.method.name);
        map_set(k->used, retain(OBJ_VAL(n->as.method.name)), BOOL_VAL(1));  /* (also a method of Bytes or File) */
        if (n->as.method.fallback.name) shake_name(k, n->as.method.fallback.name);
        break;
    case N_INDEX:
        shake_walk(k, n->as.index.object);
        shake_walk(k, n->as.index.index);
        break;
    case N_FIELD:
        shake_walk(k, n->as.field.object);
        shake_member(k, n->as.field.name);
        break;
    case N_FUNC: shake_func(k, n->as.func); break;
    case N_RANGE:
        shake_walk(k, n->as.range.start);
        shake_walk(k, n->as.range.end);
        break;
    case N_REF: case N_EXPR: case N_RETURN: case N_THROW: shake_walk(k, n->as.expr); break;
    case N_SUPER: shake_list(k, &n->as.super_call.args); break;
    case N_IS:
        shake_walk(k, n->as.is.value);
        shake_walk(k, n->as.is.cls);
        break;
    case N_LET: shake_walk(k, n->as.let.value); break;
    case N_BLOCK: shake_list(k, &n->as.block.stmts); break;
    case N_UNSAFE: shake_walk(k, n->as.unsafe_b.body); break;
    case N_IF:
        shake_walk(k, n->as.if_s.cond);
        shake_walk(k, n->as.if_s.then_branch);
        shake_walk(k, n->as.if_s.else_branch);
        break;
    case N_WHILE:
        shake_walk(k, n->as.while_s.cond);
        shake_walk(k, n->as.while_s.body);
        break;
    case N_FOR:
        shake_walk(k, n->as.for_s.iter);
        shake_walk(k, n->as.for_s.body);
        break;
    case N_TRY:
        shake_walk(k, n->as.try_s.body);
        shake_walk(k, n->as.try_s.handler);
        break;
    case N_CLASS:
        shake_walk(k, n->as.klass.parent);
        shake_list(k, &n->as.klass.fields);
        shake_list(k, &n->as.klass.methods);
        shake_walk(k, n->as.klass.ctor);
        break;
    case N_ON:
        for (int i = 0; i < n->as.on.count; i++)
            if (n->as.on.items[i].root.kind == VAR_GLOBAL) shake_name(k, n->as.on.items[i].root.name);
        shake_func(k, n->as.on.func);
        break;
    default: break;  /* (literals, break, continue, import, Map types: nothing named) */
    }
}

static void shake_run(Shake *k) {
    while (k->nwork) shake_walk(k, k->nodes[k->work[--k->nwork]]);
}

/* The names of the globals the program's code that can run uses (into
 * used). Returns 1 when it reaches for any global by name (globals()): then
 * it may use every built-in. */
static int shake_uses(Interp *I, ObjMap *used, const char *name) {
    return map_get(used, OBJ_VAL(lube_intern(I, name, strlen(name))), NULL);
}

static const char *const STD_REFLECT[] = {
    "class_of", "parent_of", "fields", "methods", "signature", "get_field",
    "set_field", "call_method", "has_method", "classes", "find_class", "globals", NULL};
static const char *const STD_ISOLATES[] = {
    "channel", "Channel", "send", "receive", "try_receive", "close", "take", "spawn", "cores", "parallel_map", NULL};
static const char *const STD_IO[] = {"Bytes", "sleep", "now", NULL};
static const char *const STD_MONEY[] = {"m", "Money", "currency", "add_currency", NULL};

static int shake_any(Interp *I, ObjMap *used, const char *const *names) {
    for (size_t i = 0; names[i]; i++)
        if (shake_uses(I, used, names[i])) return 1;
    return 0;
}

static int in_name_list(const char *s, const char *const *names) {
    for (size_t i = 0; names[i]; i++)
        if (!strcmp(s, names[i])) return 1;
    return 0;
}

static int eval_const_expr(const Gen *g, Node *e, const double *pvals, int npvals, double *out) {
    Value cv;
    double l, r;
    if (!e) return 0;  /* LCOV_EXCL_LINE */
    if (e->kind == N_LITERAL && IS_NUM(e->as.literal)) {
        *out = e->as.literal.as.number;
        return isfinite(*out);
    }
    if (e->kind == N_VAR && e->as.var.kind == VAR_LOCAL && pvals && e->as.var.index >= 1 && e->as.var.index <= npvals) {
        *out = pvals[e->as.var.index - 1];
        return isfinite(*out);
    }
    if (e->kind == N_VAR && e->as.var.kind == VAR_GLOBAL && g->consts && map_get(g->consts, OBJ_VAL(e->as.var.name), &cv)) {
        *out = cv.as.number;
        return isfinite(*out);
    }
    if (e->kind == N_UNARY && e->as.unary.op == T_MINUS && eval_const_expr(g, e->as.unary.operand, pvals, npvals, &l)) {
        *out = -l;
        return isfinite(*out);
    }
    if (e->kind == N_BINARY && (e->as.binary.op == T_PLUS || e->as.binary.op == T_MINUS || e->as.binary.op == T_STAR ||
                                e->as.binary.op == T_SLASH) &&
        eval_const_expr(g, e->as.binary.left, pvals, npvals, &l) &&
        eval_const_expr(g, e->as.binary.right, pvals, npvals, &r) && (e->as.binary.op != T_SLASH || r != 0)) {
        *out = e->as.binary.op == T_PLUS ? l + r : e->as.binary.op == T_MINUS ? l - r : e->as.binary.op == T_STAR ? l * r : l / r;
        return isfinite(*out);
    }
    return 0;
}

typedef struct {
    ObjString *key;
    int cls_idx;
    int nfields;
    ObjString *fnames[LUBE_REC_MAX];
    double fdefs[LUBE_REC_MAX];
    FuncDecl *ctor;
} AotClass;

typedef struct {
    ObjString *name;
    int id;
    int cls_idx;
    int ac_idx;
    int is_list;
    int is_var;
    int count;
} AotVar;

typedef struct {
    Gen *g;
    AotClass classes[16];
    int nclasses;
    AotVar vars[16];
    int nvars;
} AotCtx;

static int aot_add_class(AotCtx *ax, Node *s) {
    Gen *g = ax->g;
    Value cnt;
    int nf = s->as.klass.fields.count;
    if (s->as.klass.parent || ax->nclasses >= 16 || nf < 1 || nf > LUBE_REC_MAX ||
        !map_get(g->declared, OBJ_VAL(s->as.klass.var.name), &cnt) || cnt.as.number != 1) return 0;
    AotClass ac;
    memset(&ac, 0, sizeof ac);
    ac.key = s->as.klass.var.name;
    while (ac.cls_idx < g->nclasses && g->classes[ac.cls_idx].node != s) ac.cls_idx++;
    ac.nfields = nf;
    for (int i = 0; i < nf; i++) {
        Node *f = s->as.klass.fields.items[i];
        ac.fnames[i] = f->as.let.var.name;
        if (!eval_const_expr(g, f->as.let.value, NULL, 0, &ac.fdefs[i])) return 0;
    }
    if (s->as.klass.ctor) {
        FuncDecl *cd = s->as.klass.ctor->as.func;
        if (cd->is_arrow || !cd->body || cd->body->kind != N_BLOCK || cd->nparams - 1 > NATIVE_MAX_PARAMS) return 0;
        for (int p = 1; p < cd->nparams; p++) if (cd->defaults[p]) return 0;
        ac.ctor = cd;
    }
    ax->classes[ax->nclasses++] = ac;
    return 1;
}

static int aot_eval_instance(const AotCtx *ax, Node *call, int *want_ac, double *out) {
    if (call->kind != N_CALL || call->as.call.callee->kind != N_VAR || call->as.call.callee->as.var.kind != VAR_GLOBAL) return 0;
    int k = 0;
    while (k < ax->nclasses && ax->classes[k].key != call->as.call.callee->as.var.name) k++;
    if (k == ax->nclasses || (*want_ac >= 0 && k != *want_ac)) return 0;
    *want_ac = k;
    const AotClass *ac = &ax->classes[k];
    memcpy(out, ac->fdefs, sizeof(double) * (size_t)ac->nfields);
    int np = ac->ctor ? ac->ctor->nparams - 1 : 0;
    if (call->as.call.args.count != np) return 0;
    double pvals[NATIVE_MAX_PARAMS];
    for (int p = 0; p < np; p++)
        if (!eval_const_expr(ax->g, call->as.call.args.items[p], NULL, 0, &pvals[p])) return 0;
    NodeList *cs = ac->ctor ? &ac->ctor->body->as.block.stmts : NULL;
    for (int si = 0; cs && si < cs->count; si++) {
        Node *st = cs->items[si], *as = st->kind == N_EXPR ? st->as.expr : NULL;
        Node *tg = as && as->kind == N_ASSIGN && as->as.assign.op == T_ASSIGN ? as->as.assign.target : NULL;
        if (!tg || tg->kind != N_FIELD || tg->as.field.object->kind != N_VAR ||
            tg->as.field.object->as.var.kind != VAR_LOCAL || tg->as.field.object->as.var.index != 0) return 0;
        int fi = 0;
        while (fi < ac->nfields && ac->fnames[fi] != tg->as.field.name) fi++;
        if (fi == ac->nfields || !eval_const_expr(ax->g, as->as.assign.value, pvals, np, &out[fi])) return 0;
    }
    return 1;
}

static int aot_add_var(AotCtx *ax, Node *s, StrBuf *b) {
    Value cnt;
    Node *init = s->as.let.value;
    int is_list = init->kind == N_LIST;
    Node **items = is_list ? init->as.items.items : &init;
    int count = is_list ? init->as.items.count : 1, ac_idx = -1;
    if (ax->nvars >= 16 || count < 1 || count > 16 || (!is_list && init->kind != N_CALL) ||
        !map_get(ax->g->declared, OBJ_VAL(s->as.let.var.name), &cnt) || cnt.as.number != 1) return 0;
    double vals[16 * LUBE_REC_MAX];
    for (int r = 0; r < count; r++) {
        double row[LUBE_REC_MAX];
        if (!aot_eval_instance(ax, items[r], &ac_idx, row)) return 0;
        memcpy(vals + r * ax->classes[ac_idx].nfields, row, sizeof(double) * (size_t)ax->classes[ac_idx].nfields);
    }
    int id = ax->nvars, nf = ax->classes[ac_idx].nfields;
    sb_printf(b, "    LUBE_ALIGN16 double avr_%d[%d] = {", id, count * nf);
    for (int k = 0; k < count * nf; k++) {
        char lit[64];
        number_literal(lit, vals[k]);
        sb_printf(b, "%s%s", k ? ", " : "", lit);
    }
    sb_puts(b, "};\n");
    AotVar av = {s->as.let.var.name, id, ax->classes[ac_idx].cls_idx, ac_idx, is_list, s->as.let.is_var, count};
    ax->vars[ax->nvars++] = av;
    return 1;
}

static int host_nwhole(double x) {
    return x >= -9007199254740992.0 && x <= 9007199254740992.0 && x == floor(x) && !(x == 0 && signbit(x));
}

static int emit_aot_cand_call(const AotCtx *ax, Cand *ck, Node **argv, int argc, int want_num, StrBuf *b) {
    Gen *g = ax->g;
    if (!ck || !ck->ok || ck->ret != (want_num ? NT_NUM : NT_NONE) || ck->d->nparams != argc) return 0;
    int ci = (int)(ck - g->cands), has_rec = ck->loop || ck->method;
    double dvals[NATIVE_MAX_PARAMS];
    const AotVar *avs[NATIVE_MAX_PARAMS];
    int nfs[NATIVE_MAX_PARAMS], fmap[NATIVE_MAX_PARAMS][LUBE_REC_MAX];
    for (int p = 0; p < argc; p++) {
        int t = ck->params[p];
        avs[p] = NULL;
        nfs[p] = 0;
        if (!RECORD(t) && (t != NT_NUM || ck->loop)) return 0;
        if (t == NT_NUM) {
            if (ck->d->modes[p] == PARAM_REF || !eval_const_expr(g, argv[p], NULL, 0, &dvals[p])) return 0;
        } else {
            has_rec = 1;
            Node *vn = argv[p];
            if (!ck->loop && !(ck->method && p == 0)) {
                if ((ck->d->modes[p] == PARAM_REF) != (vn->kind == N_REF)) return 0;
                if (vn->kind == N_REF) vn = vn->as.expr;
            }
            if (vn->kind != N_VAR || vn->as.var.kind != VAR_GLOBAL) return 0;
            int vi = 0;
            while (vi < ax->nvars && ax->vars[vi].name != vn->as.var.name) vi++;
            if (vi == ax->nvars || ax->vars[vi].is_list != (t == NT_RLIST)) return 0;
            const AotVar *av = &ax->vars[vi];
            if (lent_param(ck, p) && !av->is_var) return 0;
            for (int q = 0; q < p; q++)
                if (avs[q] == av && (lent_param(ck, p) || lent_param(ck, q))) return 0;
            if (ck->cls[p] && ck->cls[p] - 1 != av->cls_idx) return 0;
            int sh = shape_root(g, ck->shape[p]), nf = g->shapes[sh].n;
            if (nf < 1) return 0;
            const AotClass *ac = &ax->classes[av->ac_idx];
            for (int f = 0; f < nf; f++) {
                int cf = 0;
                while (cf < ac->nfields && ac->fnames[cf] != g->shapes[sh].fields[f]) cf++;
                if (cf == ac->nfields) return 0;
                fmap[p][f] = cf;
            }
            avs[p] = av;
            nfs[p] = nf;
        }
    }
    if (!has_rec) {
        sb_printf(b, "    { double ca[%d] = {", argc + 1);
        for (int p = 0; p < argc; p++) {
            char lit[64];
            number_literal(lit, dvals[p]);
            sb_printf(b, "%s, ", lit);
        }
        sb_printf(b, "0.0}%s; if (w_%d(ca, %s, 20000)) return lube_aot_fallback(&mb, argc, argv); }\n",
                  want_num ? "" : ", cd = 0", ci, want_num ? "&cr" : "&cd");
        return 1;
    }
    sb_puts(b, "    {\n        int cr_ok = 0; double cdummy = 0; (void)cdummy;\n");
    for (int p = 0; p < argc; p++) {
        if (!avs[p]) continue;
        const AotVar *av = avs[p];
        int nf = nfs[p], cnf = ax->classes[av->ac_idx].nfields;
        sb_printf(b, "        LUBE_ALIGN16 double ab%d[%d];\n        const unsigned char mp%d[%d] = {",
                  p, av->count * nf, p, nf);
        for (int f = 0; f < nf; f++) sb_printf(b, "%d%s", fmap[p][f], f + 1 < nf ? ", " : "};\n");
        sb_printf(b, "        for (int r = 0; r < %d; r++) for (int f = 0; f < %d; f++) ab%d[r * %d + f] = avr_%d[r * %d + mp%d[f]];\n",
                  av->count, nf, p, nf, av->id, cnf, p);
    }
    int consts_whole = 1;
    for (int p = 0; p < argc; p++)
        if (!avs[p] && !host_nwhole(dvals[p])) consts_whole = 0;
    if (ck->ok_int && consts_whole) {
        sb_puts(b, "        if (LUBE_LIKELY(1");
        for (int p = 0; p < argc; p++) {
            if (avs[p]) sb_printf(b, " & lube_all_whole(ab%d, %d)", p, avs[p]->count * nfs[p]);
        }
        sb_puts(b, ")) {\n");
        for (int p = 0; p < argc; p++)
            if (avs[p]) sb_printf(b, "            int64_t ib%d[%d]; for (int j = 0; j < %d; j++) ib%d[j] = (int64_t)ab%d[j];\n",
                                  p, avs[p]->count * nfs[p], avs[p]->count * nfs[p], p, p);
        sb_printf(b, "            int64_t ir = ni_%d(", ci);
        for (int p = 0; p < argc; p++) {
            if (avs[p]) sb_printf(b, ck->params[p] == NT_RLIST ? "ib%d, %d, " : "ib%d, ", p, avs[p]->count);
            else sb_printf(b, "(%lldLL), ", (long long)(int64_t)dvals[p]);
        }
        sb_puts(b, "20000);\n            if (ir != LUBE_FAIL) {\n");
        for (int p = 0; p < argc; p++)
            if (avs[p] && lent_param(ck, p))
                sb_printf(b, "                for (int j = 0; j < %d; j++) ab%d[j] = (double)ib%d[j];\n",
                          avs[p]->count * nfs[p], p, p);
        if (want_num) sb_puts(b, "                cr = (double)ir;\n");
        sb_puts(b, "                cr_ok = 1;\n            }\n        }\n");
    }
    if (loop_has_nl(ck)) {
        sb_printf(b, "        if (!cr_ok) {\n            double * volatile vp0 = ab0;\n"
                     "            LUBE_DIV0_PRE(%d);\n            int rf = nl_%d(vp0, &cdummy, 20000);\n"
                     "            LUBE_DIV0_POST(%d, rf);\n            if (rf) return lube_aot_fallback(&mb, argc, argv);\n        }\n",
                  ck->uses_div0, ci, ck->uses_div0);
    } else {
        sb_printf(b, "        if (!cr_ok) {\n            LUBE_DIV0_PRE(%d);\n            int rf = nf_%d(", ck->uses_div0, ci);
        for (int p = 0; p < argc; p++) {
            char lit[64];
            if (avs[p]) sb_printf(b, ck->params[p] == NT_RLIST ? "ab%d, %d, " : "ab%d, ", p, avs[p]->count);
            else { number_literal(lit, dvals[p]); sb_printf(b, "%s, ", lit); }
        }
        sb_printf(b, "%s, 20000);\n            LUBE_DIV0_POST(%d, rf);\n"
                     "            if (rf) return lube_aot_fallback(&mb, argc, argv);\n        }\n",
                  want_num ? "&cr" : "&cdummy", ck->uses_div0);
    }
    for (int p = 0; p < argc; p++) {
        if (!avs[p] || !lent_param(ck, p)) continue;
        const AotVar *av = avs[p];
        int nf = nfs[p], cnf = ax->classes[av->ac_idx].nfields;
        sb_printf(b, "        for (int r = 0; r < %d; r++) for (int f = 0; f < %d; f++) avr_%d[r * %d + mp%d[f]] = ab%d[r * %d + f];\n",
                  av->count, nf, av->id, cnf, p, p, nf);
    }
    sb_puts(b, "    }\n");
    return 1;
}

static int emit_aot_num_expr(const AotCtx *ax, Node *a, StrBuf *b) {
    Gen *g = ax->g;
    double dv;
    if (eval_const_expr(g, a, NULL, 0, &dv)) {
        char lit[64];
        number_literal(lit, dv);
        sb_printf(b, "    cr = %s;\n", lit);
        return 1;
    }
    if (a->kind == N_CALL && a->as.call.callee->kind == N_VAR && a->as.call.callee->as.var.kind == VAR_GLOBAL) {
        Cand *ck = cand_for(g, a->as.call.callee->as.var.name);
        if (ck && !ck->loop && !ck->method)
            return emit_aot_cand_call(ax, ck, a->as.call.args.items, a->as.call.args.count, 1, b);
    }
    if (a->kind == N_METHOD && a->as.method.object->kind == N_VAR && a->as.method.object->as.var.kind == VAR_GLOBAL &&
        a->as.method.args.count + 1 <= NATIVE_MAX_PARAMS) {
        int vi = 0;
        while (vi < ax->nvars && ax->vars[vi].name != a->as.method.object->as.var.name) vi++;
        FuncDecl *md = (vi < ax->nvars && !ax->vars[vi].is_list) ? own_method(g, ax->vars[vi].cls_idx, a->as.method.name) : NULL;
        Cand *mc = NULL;
        for (int i = 0; md && i < g->ncands; i++) if (g->cands[i].d == md && g->cands[i].ok) mc = &g->cands[i];
        Node *margv[NATIVE_MAX_PARAMS];
        margv[0] = a->as.method.object;
        for (int i = 0; i < a->as.method.args.count; i++) margv[i + 1] = a->as.method.args.items[i];
        return mc ? emit_aot_cand_call(ax, mc, margv, a->as.method.args.count + 1, 1, b) : 0;
    }
    return 0;
}

static int emit_main_print_arg(const AotCtx *ax, Node *a, StrBuf *b) {
    Gen *g = ax->g;
    if (a->kind == N_LITERAL && IS_TEXT(a->as.literal)) {
        size_t len;
        const char *s = text_chars(&a->as.literal, &len);
        if (len == 0) return 1;
        for (size_t off = 0; off < len; off += 512) {
            size_t chunk = len - off < 512 ? len - off : 512;
            sb_puts(b, "    lube_out_put(&mb, \"");
            for (size_t k = 0; k < chunk; k++) sb_printf(b, "\\%03o", (unsigned)(unsigned char)s[off + k]);
            sb_printf(b, "\", %lu);\n", (unsigned long)chunk);
        }
        return 1;
    }
    ObjString *fn = (a->kind == N_CALL && a->as.call.callee->kind == N_VAR &&
                     a->as.call.callee->as.var.kind == VAR_GLOBAL) ? a->as.call.callee->as.var.name : NULL;
    if (fn && !strcmp(fn->chars, "fixed") && !map_get(g->declared, OBJ_VAL(fn), NULL) &&
        (a->as.call.args.count == 1 || a->as.call.args.count == 2)) {
        double dg = 2;
        StrBuf sub;
        sb_init(&sub);
        int ok_fx = (a->as.call.args.count == 1 ||
                     (eval_const_expr(g, a->as.call.args.items[1], NULL, 0, &dg) && dg >= 0 && dg <= 20 && dg == floor(dg))) &&
                    emit_aot_num_expr(ax, a->as.call.args.items[0], &sub);
        if (ok_fx)
            sb_printf(b, "    { double cr = 0; char nb[512];\n%s    int nl = snprintf(nb, sizeof nb, \"%%.*f\", %d, cr);"
                         " if (nl > 0) lube_out_put(&mb, nb, (size_t)nl); }\n", sub.data, (int)dg);
        sb_free(&sub);
        return ok_fx;
    }
    StrBuf sub;
    sb_init(&sub);
    if (emit_aot_num_expr(ax, a, &sub)) {
        sb_printf(b, "    { double cr = 0; char nb[64];\n%s    format_number(nb, sizeof nb, cr);"
                     " lube_out_put(&mb, nb, strlen(nb)); }\n", sub.data);
        sb_free(&sub);
        return 1;
    }
    sb_free(&sub);
    SysCand *sk = fn ? sys_cand_for(g, fn) : NULL;
    double vals[NATIVE_MAX_PARAMS];
    if (!sk || !sk->ok || !ST_IS_INT(sk->ret) || sk->d->nparams != a->as.call.args.count) return 0;
    for (int i = 0; i < a->as.call.args.count; i++) {
        int pt = sk->params[i];
        double hi = ST_IS_SIGNED(pt) ? (pt == ST_I64 ? 9223372036854775808.0 : (double)SYS_SMAX[pt] + 1.0)
                                     : (pt == ST_U64 ? 18446744073709551616.0 : (double)SYS_UMAX[pt] + 1.0);
        double lo = ST_IS_SIGNED(pt) ? (double)SYS_SMIN[pt] : 0.0;
        if (!ST_IS_INT(pt) || !eval_const_expr(g, a->as.call.args.items[i], NULL, 0, &vals[i]) ||
            vals[i] != floor(vals[i]) || vals[i] < lo || vals[i] >= hi) return 0;
    }
    sb_printf(b, "    { %s sr = 0; char nb[64]; if (ns_%d(", SYS_CTYPE[sk->ret], (int)(sk - g->scands));
    for (int i = 0; i < a->as.call.args.count; i++) {
        int pt = sk->params[i];
        if (ST_IS_SIGNED(pt)) {
            if (vals[i] == -9223372036854775808.0) sb_printf(b, "(%s)INT64_MIN, ", SYS_CTYPE[pt]);
            else sb_printf(b, "(%s)%lldLL, ", SYS_CTYPE[pt], (long long)(int64_t)vals[i]);
        } else {
            sb_printf(b, "(%s)%lluULL, ", SYS_CTYPE[pt], (unsigned long long)(uint64_t)vals[i]);
        }
    }
    sb_printf(b, "&sr, 20000)) return lube_aot_fallback(&mb, argc, argv); int nl = snprintf(nb, sizeof nb, \"%s\", (%s)sr);"
                 " if (nl > 0) lube_out_put(&mb, nb, (size_t)nl); }\n",
              ST_IS_SIGNED(sk->ret) ? "%lld" : "%llu", ST_IS_SIGNED(sk->ret) ? "long long" : "unsigned long long");
    return 1;
}

static int emit_native_main(Gen *g, Interp *I, int natives, int fast, int small, int nfiles, Node **trees, StrBuf *c) {
    ObjString *pr = lube_intern(I, "print", 5);
    int ok = natives && fast && !small && nfiles >= 1 && !map_get(g->declared, OBJ_VAL(pr), NULL), has_print = 0;
    AotCtx ax;
    memset(&ax, 0, sizeof ax);
    ax.g = g;
    StrBuf b;
    sb_init(&b);
    for (int fi = 1; ok && fi < nfiles; fi++) {
        NodeList *pstmts = &trees[fi]->as.block.stmts;
        for (int i = 0; ok && i < pstmts->count; i++) {
            Node *s = pstmts->items[i];
            if (s->kind == N_IMPORT) continue;
            if (s->kind == N_LET && (s->as.let.is_fn || (!s->as.let.is_var && map_get(g->consts, OBJ_VAL(s->as.let.var.name), NULL))))
                continue;
            if (s->kind == N_CLASS) { ok = aot_add_class(&ax, s); continue; }
            ok = 0;
        }
    }
    NodeList *stmts = ok ? &trees[0]->as.block.stmts : NULL;
    for (int i = 0; ok && i < stmts->count; i++) {
        Node *s = stmts->items[i];
        if (s->kind == N_IMPORT) continue;
        if (s->kind == N_LET && (s->as.let.is_fn || (!s->as.let.is_var && map_get(g->consts, OBJ_VAL(s->as.let.var.name), NULL))))
            continue;
        if (s->kind == N_CLASS) { ok = aot_add_class(&ax, s); continue; }
        if (s->kind == N_LET) { ok = aot_add_var(&ax, s, &b); continue; }
        if (s->kind == N_FOR || s->kind == N_WHILE) {
            char key[32];
            cfmt(key, sizeof key, "@%d", i);
            Cand *lc = cand_for(g, lube_intern(I, key, strlen(key)));
            Node vnodes[NATIVE_MAX_PARAMS], *largv[NATIVE_MAX_PARAMS];
            int np = lc ? lc->d->nparams : 0;
            for (int p = 0; p < np; p++) {
                memset(&vnodes[p], 0, sizeof vnodes[p]);
                vnodes[p].kind = N_VAR;
                vnodes[p].as.var.kind = VAR_GLOBAL;
                vnodes[p].as.var.name = lc->d->params[p];
                largv[p] = &vnodes[p];
            }
            ok = emit_aot_cand_call(&ax, lc, largv, np, 0, &b);
            continue;
        }
        if (s->kind == N_EXPR && s->as.expr->kind == N_CALL && s->as.expr->as.call.callee->kind == N_VAR &&
            s->as.expr->as.call.callee->as.var.kind == VAR_GLOBAL) {
            ObjString *fn = s->as.expr->as.call.callee->as.var.name;
            NodeList *args = &s->as.expr->as.call.args;
            if (fn == pr) {
                for (int a = 0; ok && a < args->count; a++) {
                    if (a > 0) sb_puts(&b, "    lube_out_put(&mb, \" \", 1);\n");
                    if (!emit_main_print_arg(&ax, args->items[a], &b)) ok = 0;
                }
                sb_puts(&b, "    lube_out_put(&mb, \"\\n\", 1);\n");
                has_print = 1;
                continue;
            }
            Cand *ck = cand_for(g, fn);
            if (ck && !ck->loop && !ck->method) {
                ok = emit_aot_cand_call(&ax, ck, args->items, args->count, 0, &b);
                continue;
            }
        }
        ok = 0;
    }
    if (ok && has_print) {
        if (b.data && strstr(b.data, "lube_aot_fallback"))
            sb_puts(c, "static LUBE_COLD LUBE_NOINLINE int lube_aot_fallback(LubeOut *o, int argc, char **argv) {\n"
                       "    if (o->flushed) lube_out_flush(o);\n"
                       "    char stk;\n    lube_argv0 = argv[0];\n"
                       "    Interp *I = lube_new(&stk);\n"
                       "    int st = lube_run_bundle(I, argv[0], argc, argv);\n"
                       "    lube_wait_isolates();\n    (void)lube_free(I);\n"
                       "    return st >= 0 ? st : 70;\n}\n");
        sb_printf(c, "int main(int argc, char **argv) {\n    (void)argc; (void)argv;\n"
                     "    LubeOut mb; mb.n = 0; mb.flushed = 0;\n%s"
                     "    lube_out_flush(&mb);\n    return 0;\n}\n", b.data);
    }
    sb_free(&b);
    return ok && has_print;
}

static int shake_program(Interp *I, Node **trees, int nfiles, ObjMap *used, unsigned char **keep) {
    Shake k;
    memset(&k, 0, sizeof k);
    k.used = used;
    for (int i = 0; i < nfiles; i++) k.n += trees[i]->as.block.stmts.count;
    k.names = xmalloc(sizeof(ObjString *) * (size_t)(k.n + 1));
    k.nodes = xmalloc(sizeof(Node *) * (size_t)(k.n + 1));
    k.reached = xmalloc((size_t)k.n + 1);
    k.work = xmalloc(sizeof(int) * (size_t)(k.n + 1));
    k.n = 0;
    for (int i = 0; i < nfiles; i++) {  /* the declarations, waiting to be reached */
        NodeList *stmts = &trees[i]->as.block.stmts;
        for (int j = 0; j < stmts->count; j++) {
            Node *st = stmts->items[j];
            ObjString *name = st->kind == N_LET && st->as.let.is_fn ? st->as.let.var.name
                            : st->kind == N_CLASS ? st->as.klass.var.name : NULL;
            if (!name) continue;
            k.names[k.n] = name;
            k.nodes[k.n] = st;
            k.reached[k.n++] = 0;
        }
    }
    for (int i = 0; i < nfiles; i++) {  /* the rest runs: from there */
        NodeList *stmts = &trees[i]->as.block.stmts;
        for (int j = 0; j < stmts->count; j++) {
            Node *st = stmts->items[j];
            if (!((st->kind == N_LET && st->as.let.is_fn) || st->kind == N_CLASS)) shake_walk(&k, st);
            shake_run(&k);
        }
    }
    int by_name = shake_uses(I, used, "globals");  /* (any global by name: every fn and class can run) */
    if (by_name || shake_uses(I, used, "find_class") || shake_uses(I, used, "classes")) {
        for (int i = 0; i < k.n; i++)  /* (classes by name: all of them can run) */
            if (!k.reached[i] && (by_name || k.nodes[i]->kind == N_CLASS)) {
                k.reached[i] = 1;
                k.work[k.nwork++] = i;
            }
        shake_run(&k);
    }
    for (int i = 0, d = 0; i < nfiles; i++) {  /* keep[file][statement]: it can run */
        NodeList *stmts = &trees[i]->as.block.stmts;
        keep[i] = xmalloc((size_t)stmts->count + 1);
        for (int j = 0; j < stmts->count; j++) {
            Node *st = stmts->items[j];
            keep[i][j] = !((st->kind == N_LET && st->as.let.is_fn) || st->kind == N_CLASS) || k.reached[d];
            d += (st->kind == N_LET && st->as.let.is_fn) || st->kind == N_CLASS;
        }
    }
    free(k.names);
    free(k.nodes);
    free(k.reached);
    free(k.work);
    return by_name;
}

/* The text of file `text` (len) with the lines of the top-level statements
 * that cannot run (keep[j] 0) emptied, newlines kept: what of the program
 * goes in the executable (its line numbers as they were). A statement that
 * shares a line with another stays. Returns the new length. */
static size_t shake_text(char *text, size_t len, NodeList *stmts, const unsigned char *keep, int *left_out) {
    int nlines = 1;
    for (size_t i = 0; i < len; i++) nlines += text[i] == '\n';
    unsigned char *blank = xmalloc((size_t)nlines + 2);
    memset(blank, 0, (size_t)nlines + 2);
    for (int j = 0; j < stmts->count; j++) {  /* (its own lines only: none another statement is on) */
        int from = stmts->items[j]->line, to = stmts->items[j]->end_line;
        if (keep[j] || (j > 0 && stmts->items[j - 1]->end_line >= from) ||
            (j + 1 < stmts->count && stmts->items[j + 1]->line <= to))
            continue;
        for (int l = from; l <= to && l <= nlines; l++) blank[l] = 1;
        (*left_out)++;
    }
    size_t o = 0;
    int line = 1;
    for (size_t i = 0; i < len; i++) {
        if (text[i] == '\n') {
            text[o++] = '\n';
            line++;
        } else if (!blank[line]) {
            text[o++] = text[i];
        }
    }
    free(blank);
    return o;
}

/* Does stmt n return on every path (so subsequent statements only run when n was not taken)? */
static int stmt_returns(Node *n) {
    if (!n) return 0;
    if (n->kind == N_RETURN) return 1;
    if (n->kind == N_BLOCK) return n->as.block.stmts.count > 0 && stmt_returns(n->as.block.stmts.items[n->as.block.stmts.count - 1]);
    if (n->kind == N_IF) return n->as.if_s.else_branch && stmt_returns(n->as.if_s.then_branch) && stmt_returns(n->as.if_s.else_branch);
    return 0;
}

/* Does cond test `p0 <= B` or `p0 < C` for a non-negative integer bound B >= 0 (C >= 1)? */
static int is_p0_le_bound(Node *cond) {
    if (!cond || cond->kind != N_BINARY) return 0;
    TokenType op = cond->as.binary.op;
    Node *l = cond->as.binary.left, *r = cond->as.binary.right;
    if (op == T_LT) return is_local_slot(l, 0) && int_lit(r, 1, 10000) > 0;
    if (op == T_LE) return is_local_slot(l, 0) && int_lit(r, 0, 10000) > 0;
    if (op == T_GT) return is_local_slot(r, 0) && int_lit(l, 1, 10000) > 0;
    if (op == T_GE) return is_local_slot(r, 0) && int_lit(l, 0, 10000) > 0;
    return 0;
}

/* Are all calls inside n either math built-ins or self-calls to k whose args[0] is `p0 - K` (1 <= K <= 1000)? */
static int has_only_p0_dec_calls(Gen *g, Cand *k, Node *n) {
    if (!n) return 1;
    switch (n->kind) {
    case N_LITERAL: case N_VAR: case N_BREAK: case N_CONTINUE: return 1;
    case N_METHOD: case N_WHILE: case N_FOR: return 0;
    case N_CALL: {
        Node *callee = n->as.call.callee;
        NodeList *args = &n->as.call.args;
        if (callee->kind != N_VAR) return 0;
        VarRef *v = &callee->as.var;
        Cand *c = v->kind == VAR_SELF ? k : v->kind == VAR_GLOBAL ? cand_for(g, v->name) : NULL;
        if (c == k) {
            if (args->count < 1 || args->items[0]->kind != N_BINARY || args->items[0]->as.binary.op != T_MINUS ||
                !is_local_slot(args->items[0]->as.binary.left, 0) ||
                int_lit(args->items[0]->as.binary.right, 1, 1000) <= 0)
                return 0;
        } else if (c || v->kind != VAR_GLOBAL || map_get(g->declared, OBJ_VAL(v->name), NULL) || !builtin(v->name, args->count)) {
            return 0;
        }
        for (int i = 0; i < args->count; i++)
            if (!has_only_p0_dec_calls(g, k, args->items[i])) return 0;
        return 1;
    }
    case N_UNARY: return has_only_p0_dec_calls(g, k, n->as.unary.operand);
    case N_REF: case N_EXPR: case N_RETURN: return has_only_p0_dec_calls(g, k, n->as.expr);
    case N_BINARY: case N_AND: case N_OR:
        return has_only_p0_dec_calls(g, k, n->as.binary.left) && has_only_p0_dec_calls(g, k, n->as.binary.right);
    case N_ASSIGN:
        return has_only_p0_dec_calls(g, k, n->as.assign.target) && has_only_p0_dec_calls(g, k, n->as.assign.value);
    case N_LET: return !n->as.let.is_fn && has_only_p0_dec_calls(g, k, n->as.let.value);
    case N_BLOCK:
        for (int i = 0; i < n->as.block.stmts.count; i++)
            if (!has_only_p0_dec_calls(g, k, n->as.block.stmts.items[i])) return 0;
        return 1;
    case N_IF:
        return has_only_p0_dec_calls(g, k, n->as.if_s.cond) && has_only_p0_dec_calls(g, k, n->as.if_s.then_branch) &&
               has_only_p0_dec_calls(g, k, n->as.if_s.else_branch);
    default: return 0;
    }
}

/* True if k's call depth is bounded by max(1, p0 + 1), so entry check p0 < left suffices without `left` on stack. */
static int depth_bounded_by_p0(Gen *g, Cand *k) {
    if (!k->jmp_bail || !k->ok_int || k->d->nparams < 1 || k->params[0] != NT_NUM || k->d->is_arrow ||
        !k->d->body || k->d->body->kind != N_BLOCK || writes_to(k->d->body, 0))
        return 0;
    NodeList *stmts = &k->d->body->as.block.stmts;
    if (stmts->count < 1 || stmts->items[0]->kind != N_IF) return 0;
    Node *first = stmts->items[0];
    if (!is_p0_le_bound(first->as.if_s.cond) || !stmt_returns(first->as.if_s.then_branch) ||
        has_call_or_loop_u32(g, first->as.if_s.then_branch, 0))
        return 0;
    if (first->as.if_s.else_branch && !has_only_p0_dec_calls(g, k, first->as.if_s.else_branch)) return 0;
    for (int i = 1; i < stmts->count; i++)
        if (!has_only_p0_dec_calls(g, k, stmts->items[i])) return 0;
    return 1;
}

/* Compiles the program (its files: keys and texts, read from dir) into the
 * executable exe_out: Lube itself, with the functions that can be native
 * compiled to machine code. Returns 0, or an exit status after a message. */
int lube_native_build(Interp *I, int nfiles, char **keys, char **texts, size_t *lens, const char *argv0,
                      const char *exe_out, int flags, StrBuf *image, char **plugins, int nplugins, int *inside) {
    int fast = flags & LUBE_BUILD_FAST, small = flags & LUBE_BUILD_SMALL, natives = flags & LUBE_BUILD_NATIVE;
    Gen g;
    memset(&g, 0, sizeof g);
    g.fast = fast;
    g.declared = new_map();
    g.vars = new_map();
    g.consts = new_map();
    Arena **arenas = xmalloc(sizeof(Arena *) * (size_t)nfiles);
    Node **trees = xmalloc(sizeof(Node *) * (size_t)nfiles);
    for (int i = 0; i < nfiles; i++) {  /* (each was checked when it was packed) */
        Source *src = lube_add_source(I, keys[i], xstrndup(texts[i], lens[i]), lens[i]);
        trees[i] = parse_program(I, src, &arenas[i]);
        resolve_program(I, trees[i], src, arenas[i]);
        NodeList *stmts = &trees[i]->as.block.stmts;
        for (int j = 0; j < stmts->count; j++) note_declared(&g, stmts->items[j]);
    }
    if (natives) {
        for (int pass = 0; pass < 2 && nfiles > 1; pass++) {
            for (int fi = 1; fi < nfiles; fi++) {
                NodeList *pstmts = &trees[fi]->as.block.stmts;
                int pure_pkg = 1;
                for (int j = 0; pure_pkg && j < pstmts->count; j++) {
                    Node *s = pstmts->items[j];
                    if (s->kind == N_IMPORT || (s->kind == N_LET && s->as.let.is_fn)) continue;
                    if (s->kind == N_CLASS && !s->as.klass.parent) continue;
                    if (s->kind == N_LET && !s->as.let.is_var) continue;
                    pure_pkg = 0;
                }
                for (int j = 0; pure_pkg && j < pstmts->count; j++) {
                    Node *s = pstmts->items[j];
                    Value cnt;
                    double cv;
                    if (s->kind == N_LET && !s->as.let.is_fn && !s->as.let.is_var &&
                        map_get(g.declared, OBJ_VAL(s->as.let.var.name), &cnt) && cnt.as.number == 1 &&
                        eval_const_expr(&g, s->as.let.value, NULL, 0, &cv))
                        map_set(g.consts, retain(OBJ_VAL(s->as.let.var.name)), NUM_VAL(cv));
                }
            }
        }
        NodeList *stmts = &trees[0]->as.block.stmts;
        for (int j = 0; j < stmts->count; j++) {
            Node *s = stmts->items[j];
            if (s->kind == N_IMPORT || (s->kind == N_LET && s->as.let.is_fn)) continue;
            if (s->kind == N_CLASS) {
                int cf_ok = !s->as.klass.parent;
                double dummy;
                for (int fi = 0; cf_ok && fi < s->as.klass.fields.count; fi++)
                    cf_ok = eval_const_expr(&g, s->as.klass.fields.items[fi]->as.let.value, NULL, 0, &dummy);
                if (cf_ok) continue;
                break;
            }
            Value cnt;
            double cv;
            if (s->kind == N_LET && !s->as.let.is_var && map_get(g.declared, OBJ_VAL(s->as.let.var.name), &cnt) &&
                cnt.as.number == 1 && eval_const_expr(&g, s->as.let.value, NULL, 0, &cv)) {
                map_set(g.consts, retain(OBJ_VAL(s->as.let.var.name)), NUM_VAL(cv));
                continue;
            }
            break;
        }
    }
    ObjMap *used = new_map();  /* the globals the program uses (before loops' are made locals) */
    unsigned char **canrun = xmalloc(sizeof(unsigned char *) * (size_t)nfiles);
    int every_builtin = shake_program(I, trees, nfiles, used, canrun);
    int fns = 0, left_out = 0;
    for (int i = 0; small && i < nfiles; i++) {  /* what cannot run stays behind: its lines emptied */
        NodeList *stmts = &trees[i]->as.block.stmts;
        for (int j = 0; j < stmts->count; j++)
            fns += (stmts->items[j]->kind == N_LET && stmts->items[j]->as.let.is_fn) || stmts->items[j]->kind == N_CLASS;
        lens[i] = shake_text(texts[i], lens[i], stmts, canrun[i], &left_out);
    }
    if (small && natives && left_out > 0) {
        release(OBJ_VAL(g.declared));
        release(OBJ_VAL(g.vars));
        free(g.classes);
        g.declared = new_map();
        g.vars = new_map();
        g.classes = NULL;
        g.nclasses = 0;
        for (int i = 0; i < nfiles; i++) {
            arena_free(arenas[i]);
            Source *src = lube_add_source(I, keys[i], xstrndup(texts[i], lens[i]), lens[i]);
            trees[i] = parse_program(I, src, &arenas[i]);
            resolve_program(I, trees[i], src, arenas[i]);
            NodeList *stmts = &trees[i]->as.block.stmts;
            for (int j = 0; j < stmts->count; j++) note_declared(&g, stmts->items[j]);
        }
    }
    int unbuilt = 0;
    for (int i = 0; natives && i < nfiles; i++) {
        NodeList *stmts = &trees[i]->as.block.stmts;
        uint64_t hash = lube_hash_text(texts[i], lens[i]);
        for (int j = 0; j < stmts->count; j++)
            if (!small || left_out > 0 || canrun[i][j]) {
                consider(&g, stmts->items[j], hash);
                consider_sys(&g, stmts->items[j], hash);
            }
    }
    for (int i = 0; natives && i < nfiles; i++) {  /* the methods of classes declared once */
        NodeList *stmts = &trees[i]->as.block.stmts;
        uint64_t hash = lube_hash_text(texts[i], lens[i]);
        for (int j = 0; j < stmts->count; j++) {
            Node *s = stmts->items[j];
            Value n;
            if (s->kind != N_CLASS || !map_get(g.declared, OBJ_VAL(s->as.klass.var.name), &n) || n.as.number > 1 ||
                (small && left_out == 0 && !canrun[i][j]))
                continue;
            int k = 0;
            while (g.classes[k].node != s) k++;
            for (int m = 0; m < s->as.klass.methods.count; m++) consider_method(&g, I, k, s->as.klass.methods.items[m], hash);
        }
    }
    for (int i = 0; natives && i < nfiles; i++) {  /* (after the fns: a loop calls them) */
        NodeList *stmts = &trees[i]->as.block.stmts;
        uint64_t hash = lube_hash_text(texts[i], lens[i]);
        for (int j = 0; j < stmts->count; j++) consider_loop(&g, I, stmts->items[j], j, hash, trees[i]->as.block.frame_slots);
    }
    for (int i = 0; i < g.ncands; i++) {  /* a global declared twice may not be this fn when it is called */
        Value n;
        if (map_get(g.declared, OBJ_VAL(g.cands[i].key), &n) && n.as.number > 1) g.cands[i].ok = 0;
    }
    for (int i = 0; i < g.nscands; i++) {
        Value n;
        if (map_get(g.declared, OBJ_VAL(g.scands[i].key), &n) && n.as.number > 1) g.scands[i].ok = 0;
    }
    for (int s_changed = 1; s_changed;) {  /* fixpoint for sized-integer native functions */
        s_changed = 0;
        for (int i = 0; i < g.nscands; i++) {
            if (!g.scands[i].ok) continue;
            if (!gen_sys_function(&g, &g.scands[i], i, NULL)) {
                g.scands[i].ok = 0;
                s_changed = 1;
            }
        }
    }
    StrBuf body;
    int changed = 1;
    for (int round = 0; changed; round++) {  /* drop the versions that cannot be, until the rest only call each other */
        int shapes = g.shape_changes;
        changed = 0;
        for (int i = 0; i < g.ncands; i++) {
            Cand *k = &g.cands[i];
            for (int mode = 0; mode < 2; mode++) {
                if (!(mode ? k->ok_int : k->ok)) continue;
                sb_init(&body);
                if (!gen_function(&g, k, mode, &body) && round == 0) {
                    changed = 1;  /* (the first round learns what kinds of records fns pass each other) */
                } else if (g.failed && !mode && !k->vals && !k->loop && !k->method && untyped_params(k)) {
                    k->vals = 1;  /* (its untyped parameters cannot be records: values, then) */
                    for (int p = 0; p < k->d->nparams; p++)
                        if (!(k->d->types && k->d->types[p].set)) k->params[p] = NT_VAL, k->cls[p] = 0;
                    k->ok_int = k->ret != NT_VAL;
                    changed = 1;
                } else if (g.failed) {
                    if (!mode) {
                        k->ok = 0;
                        k->why = g.line;
                    }
                    k->ok_int = 0;
                    changed = 1;
                }
                sb_free(&body);
            }
        }
        if (g.shape_changes != shapes) changed = 1;  /* (records grew: callers lay them out again) */
    }

    StrBuf c, names;
    sb_init(&c);
    sb_init(&names);
    for (int i = 0; HEADER[i]; i++) sb_puts(&c, HEADER[i]);
    for (int i = 0; i < g.ncands; i++) {
        Cand *k = &g.cands[i];
        int recs = 0;
        for (int p = 0; p < k->d->nparams; p++) recs |= RECORD(k->params[p]) || k->params[p] == NT_VAL;
        k->jmp_bail = k->ok && k->no_alloc && !k->loop && !recs && k->ret != NT_VAL;
        k->dag_depth = 0;
        k->req_left = 0;
        if (k->ok && !k->ok_int && !k->loop && !k->vals && !recs && k->ret != NT_VAL) {
            int has_num = 0;
            for (int p = 0; p < k->d->nparams; p++) has_num |= k->params[p] == NT_NUM;
            if (has_num) {
                sb_init(&body);
                if (gen_function(&g, k, 2, &body)) k->ok_mixed = 1;
                sb_free(&body);
            }
        }
    }
    size_t st_cap = 256;
    Node **stack = xmalloc(sizeof(Node *) * st_cap);
#define ST_PUSH(node) do { \
        if (sp == st_cap) { st_cap *= 2; stack = xrealloc(stack, sizeof(Node *) * st_cap); } \
        stack[sp++] = (node); \
    } while (0)
    for (int pass = 1; pass;) {  /* a jmp_bail component cannot cross a non-jmp_bail caller or callee */
        pass = 0;
        for (int i = 0; i < g.ncands; i++) {
            Cand *k = &g.cands[i];
            if (!k->ok) continue;
            /* walk AST for N_CALL / N_METHOD */
            size_t sp = 0;
            ST_PUSH(k->d->body);
            while (sp > 0) {
                Node *n = stack[--sp];
                if (!n) continue;
                switch (n->kind) {
                case N_CALL:
                    if (n->as.call.callee->kind == N_VAR) {
                        VarRef *v = &n->as.call.callee->as.var;
                        Cand *callee = v->kind == VAR_SELF ? k : v->kind == VAR_GLOBAL ? cand_for(&g, v->name) : NULL;
                        if (callee && (!callee->jmp_bail || !k->jmp_bail) && (callee->jmp_bail || k->jmp_bail)) {
                            callee->jmp_bail = k->jmp_bail = 0;
                            pass = 1;
                        }
                        if (callee && callee->uses_div0 && !k->uses_div0) {
                            k->uses_div0 = 1;
                            pass = 1;
                        }
                    }
                    ST_PUSH(n->as.call.callee);
                    for (int a = 0; a < n->as.call.args.count; a++) ST_PUSH(n->as.call.args.items[a]);
                    break;
                case N_UNARY:
                    ST_PUSH(n->as.unary.operand);
                    break;
                case N_REF: case N_EXPR: case N_RETURN:
                    ST_PUSH(n->as.expr);
                    break;
                case N_LIST:
                    for (int s = 0; s < n->as.items.count; s++) ST_PUSH(n->as.items.items[s]);
                    break;
                case N_TYPED_LIST:
                    for (int s = 0; s < n->as.tlist.items.count; s++) ST_PUSH(n->as.tlist.items.items[s]);
                    break;
                case N_BINARY: case N_AND: case N_OR:
                    ST_PUSH(n->as.binary.left);
                    ST_PUSH(n->as.binary.right);
                    break;
                case N_ASSIGN:
                    ST_PUSH(n->as.assign.target);
                    ST_PUSH(n->as.assign.value);
                    break;
                case N_BLOCK:
                    for (int s = 0; s < n->as.block.stmts.count; s++) ST_PUSH(n->as.block.stmts.items[s]);
                    break;
                case N_UNSAFE:
                    ST_PUSH(n->as.unsafe_b.body);
                    break;
                case N_IF:
                    ST_PUSH(n->as.if_s.cond);
                    ST_PUSH(n->as.if_s.then_branch);
                    ST_PUSH(n->as.if_s.else_branch);
                    break;
                case N_WHILE:
                    ST_PUSH(n->as.while_s.cond);
                    ST_PUSH(n->as.while_s.body);
                    break;
                case N_FOR:
                    ST_PUSH(n->as.for_s.iter);
                    ST_PUSH(n->as.for_s.body);
                    break;
                case N_LET:
                    if (!n->as.let.is_fn) ST_PUSH(n->as.let.value);
                    break;
                case N_RANGE:
                    ST_PUSH(n->as.range.start);
                    ST_PUSH(n->as.range.end);
                    break;
                case N_INDEX:
                    ST_PUSH(n->as.index.object);
                    ST_PUSH(n->as.index.index);
                    break;
                case N_FIELD:
                    ST_PUSH(n->as.field.object);
                    break;
                case N_METHOD: {
                    Node *obj = n->as.method.object;
                    Node *v = obj->kind == N_INDEX ? obj->as.index.object : obj;
                    g.cur = k;
                    Cand *m = v->kind == N_VAR && v->as.var.kind == VAR_LOCAL
                                  ? receiver_method(&g, v->as.var.index, n->as.method.name) : NULL;
                    if (m && m->uses_div0 && !k->uses_div0) {
                        k->uses_div0 = 1;
                        pass = 1;
                    }
                    ST_PUSH(obj);
                    for (int a = 0; a < n->as.method.args.count; a++) ST_PUSH(n->as.method.args.items[a]);
                } break;
                default: break;
                }
            }
        }
    }
    /* Compute bounded acyclic call-DAG depths (1 = true leaf, up to 16 levels) */
    for (int round = 0; round < 16; round++) {
        int any = 0;
        for (int i = 0; i < g.ncands; i++) {
            Cand *k = &g.cands[i];
            if (!k->ok || k->loop || k->dag_depth > 0) continue;
            int ok_dag = 1, max_sub = 0;
            size_t sp = 0;
            ST_PUSH(k->d->body);
            while (sp > 0 && ok_dag) {
                Node *n = stack[--sp];
                if (!n) continue;
                switch (n->kind) {
                case N_CALL: {
                    VarRef *v = &n->as.call.callee->as.var;
                    Cand *callee = v->kind == VAR_SELF ? k : v->kind == VAR_GLOBAL ? cand_for(&g, v->name) : NULL;
                    int is_bi = !callee && v->kind == VAR_GLOBAL && !map_get(g.declared, OBJ_VAL(v->name), NULL) &&
                                (builtin(v->name, n->as.call.args.count) || !strcmp(v->name->chars, "len") ||
                                 !strcmp(v->name->chars, "push"));
                    if (!is_bi) {
                        if (!callee || callee == k || !callee->ok || callee->dag_depth <= 0 || callee->dag_depth >= 16)
                            ok_dag = 0;
                        else if (callee->dag_depth > max_sub)
                            max_sub = callee->dag_depth;
                    }
                    ST_PUSH(n->as.call.callee);
                    for (int a = 0; a < n->as.call.args.count; a++) ST_PUSH(n->as.call.args.items[a]);
                } break;
                case N_METHOD: {
                    Node *obj = n->as.method.object;
                    Node *v = obj->kind == N_INDEX ? obj->as.index.object : obj;
                    g.cur = k;
                    Cand *m = v->kind == N_VAR && v->as.var.kind == VAR_LOCAL
                                  ? receiver_method(&g, v->as.var.index, n->as.method.name) : NULL;
                    if (!m || m == k || !m->ok || m->dag_depth <= 0 || m->dag_depth >= 16) ok_dag = 0;
                    else if (m->dag_depth > max_sub) max_sub = m->dag_depth;
                    ST_PUSH(obj);
                    for (int a = 0; a < n->as.method.args.count; a++) ST_PUSH(n->as.method.args.items[a]);
                } break;
                case N_UNARY: ST_PUSH(n->as.unary.operand); break;
                case N_REF: case N_EXPR: case N_RETURN: ST_PUSH(n->as.expr); break;
                case N_LIST: for (int s = 0; s < n->as.items.count; s++) ST_PUSH(n->as.items.items[s]); break;
                case N_TYPED_LIST: for (int s = 0; s < n->as.tlist.items.count; s++) ST_PUSH(n->as.tlist.items.items[s]); break;
                case N_BINARY: case N_AND: case N_OR: ST_PUSH(n->as.binary.left); ST_PUSH(n->as.binary.right); break;
                case N_ASSIGN: ST_PUSH(n->as.assign.target); ST_PUSH(n->as.assign.value); break;
                case N_BLOCK: for (int s = 0; s < n->as.block.stmts.count; s++) ST_PUSH(n->as.block.stmts.items[s]); break;
                case N_UNSAFE: ST_PUSH(n->as.unsafe_b.body); break;
                case N_IF: ST_PUSH(n->as.if_s.cond); ST_PUSH(n->as.if_s.then_branch); ST_PUSH(n->as.if_s.else_branch); break;
                case N_WHILE: ST_PUSH(n->as.while_s.cond); ST_PUSH(n->as.while_s.body); break;
                case N_FOR: ST_PUSH(n->as.for_s.iter); ST_PUSH(n->as.for_s.body); break;
                case N_LET: if (!n->as.let.is_fn) ST_PUSH(n->as.let.value); break;
                case N_RANGE: ST_PUSH(n->as.range.start); ST_PUSH(n->as.range.end); break;
                case N_INDEX: ST_PUSH(n->as.index.object); ST_PUSH(n->as.index.index); break;
                case N_FIELD: ST_PUSH(n->as.field.object); break;
                default: break;
                }
            }
            if (ok_dag) {
                k->dag_depth = max_sub + 1;
                k->req_left = max_sub;
                any = 1;
            }
        }
        if (!any) break;
    }
    for (int i = 0; i < g.ncands; i++) {
        Cand *k = &g.cands[i];
        if (!k->ok) continue;
        size_t sp = 0;
        ST_PUSH(k->d->body);
        while (sp > 0) {
            Node *n = stack[--sp];
            if (!n) continue;
            switch (n->kind) {
            case N_CALL:
                if (n->as.call.callee->kind == N_VAR) {
                    VarRef *v = &n->as.call.callee->as.var;
                    Cand *callee = v->kind == VAR_SELF ? k : v->kind == VAR_GLOBAL ? cand_for(&g, v->name) : NULL;
                    if (callee && callee != k) callee->has_caller = 1;
                    if (callee && callee->dag_depth > k->req_left) k->req_left = callee->dag_depth;
                }
                for (int a = 0; a < n->as.call.args.count; a++) ST_PUSH(n->as.call.args.items[a]);
                break;
            case N_METHOD: {
                Node *obj = n->as.method.object;
                Node *v = obj->kind == N_INDEX ? obj->as.index.object : obj;
                g.cur = k;
                Cand *m = v->kind == N_VAR && v->as.var.kind == VAR_LOCAL ? receiver_method(&g, v->as.var.index, n->as.method.name) : NULL;
                if (m && m != k) m->has_caller = 1;
                if (m && m->dag_depth > k->req_left) k->req_left = m->dag_depth;
                ST_PUSH(obj);
                for (int a = 0; a < n->as.method.args.count; a++) ST_PUSH(n->as.method.args.items[a]);
            } break;
            case N_UNARY: ST_PUSH(n->as.unary.operand); break;
            case N_REF: case N_EXPR: case N_RETURN: ST_PUSH(n->as.expr); break;
            case N_LIST: for (int s = 0; s < n->as.items.count; s++) ST_PUSH(n->as.items.items[s]); break;
            case N_TYPED_LIST: for (int s = 0; s < n->as.tlist.items.count; s++) ST_PUSH(n->as.tlist.items.items[s]); break;
            case N_BINARY: case N_AND: case N_OR: ST_PUSH(n->as.binary.left); ST_PUSH(n->as.binary.right); break;
            case N_ASSIGN: ST_PUSH(n->as.assign.target); ST_PUSH(n->as.assign.value); break;
            case N_BLOCK: for (int s = 0; s < n->as.block.stmts.count; s++) ST_PUSH(n->as.block.stmts.items[s]); break;
            case N_UNSAFE: ST_PUSH(n->as.unsafe_b.body); break;
            case N_IF: ST_PUSH(n->as.if_s.cond); ST_PUSH(n->as.if_s.then_branch); ST_PUSH(n->as.if_s.else_branch); break;
            case N_WHILE: ST_PUSH(n->as.while_s.cond); ST_PUSH(n->as.while_s.body); break;
            case N_FOR: ST_PUSH(n->as.for_s.iter); ST_PUSH(n->as.for_s.body); break;
            case N_LET: if (!n->as.let.is_fn) ST_PUSH(n->as.let.value); break;
            case N_RANGE: ST_PUSH(n->as.range.start); ST_PUSH(n->as.range.end); break;
            case N_INDEX: ST_PUSH(n->as.index.object); ST_PUSH(n->as.index.index); break;
            case N_FIELD: ST_PUSH(n->as.field.object); break;
            default: break;
            }
        }
    }
#undef ST_PUSH
    free(stack);
    for (int i = 0; i < g.ncands; i++)
        if (g.cands[i].ok) g.cands[i].depth_bounded = depth_bounded_by_p0(&g, &g.cands[i]);
    int count = 0;
    for (int i = 0; i < g.ncands; i++) {
        Cand *k = &g.cands[i];
        if (!k->ok) continue;
        const char *inl = (((k->dag_depth > 0 && k->dag_depth <= 6) && k->has_caller) || (k->loop && !k->ok_int)) ? "LUBE_INLINE"
                        : k->has_caller ? "static inline" : "LUBE_NOINLINE static";
        const char *finl = (k->ok_int && !k->has_caller) ? "LUBE_COLD LUBE_NOINLINE static" : inl;
        if (k->jmp_bail) {
            sb_printf(&c, "%s %s nf_%d(", finl, k->ret == NT_NONE ? "void" : "double", i);
            emit_sig(k, 0, 1, 0, &c);
            sb_puts(&c, ";\n");
            if (k->ok_mixed) {
                sb_printf(&c, "%s %s nm_%d(", inl, k->ret == NT_NONE ? "void" : "double", i);
                emit_sig(k, 2, 1, 0, &c);
                sb_puts(&c, ";\n");
            }
            if (!k->ok_int) continue;
            sb_printf(&c, "%s %s ni_%d(", inl, k->ret == NT_NONE ? "void" : "int64_t", i);
            emit_sig(k, 1, 1, 0, &c);
            sb_puts(&c, ";\n");
            if (k->depth_bounded) {
                sb_printf(&c, "%s %s ni_%d_fast(", k->has_caller ? "static inline" : "LUBE_NOINLINE static",
                          k->ret == NT_NONE ? "void" : "int64_t", i);
                emit_sig(k, 1, 1, 1, &c);
                sb_puts(&c, ";\n");
            }
            continue;
        }
        sb_printf(&c, "%s int nf_%d(", finl, i);
        emit_sig(k, 0, 1, 0, &c);
        sb_puts(&c, ";\n");
        if (k->ok_mixed) {
            sb_printf(&c, "%s int nm_%d(", inl, i);
            emit_sig(k, 2, 1, 0, &c);
            sb_puts(&c, ";\n");
        }
        if (!k->ok_int) continue;
        sb_printf(&c, "%s int64_t ni_%d(", inl, i);
        emit_sig(k, 1, 1, 0, &c);
        sb_puts(&c, ";\n");
    }
    for (int i = 0; i < g.nscands; i++)
        if (g.scands[i].ok) sys_emit_sig(&g.scands[i], i, 1, &c);
    sb_puts(&c, "\n");
    for (int i = 0; i < g.ncands; i++) {
        Cand *k = &g.cands[i];
        if (!k->ok) continue;
        gen_function(&g, k, 0, &c);
        if (k->ok_mixed) gen_function(&g, k, 2, &c);
        if (k->ok_int) gen_function(&g, k, 1, &c);
        if (k->depth_bounded) {
            g.omit_left = 1;
            gen_function(&g, k, 1, &c);
            g.omit_left = 0;
        }
        if (k->loop) sb_printf(&names, "%sthe loop on line %d", count++ ? ", " : "", k->d->line);
        else sb_printf(&names, "%s%s", count++ ? ", " : "", lube_shown(k->key));
        if (records_wrapper(&g, k, i, &c)) continue;
        /* the VM calls this: the whole-number version when it can, else (or when that gives up) the other */
        sb_printf(&c, "static int w_%d(const double *a, double *out, int left) {\n    (void)a; (void)out;\n", i);
        if (k->jmp_bail) {
            if (k->ok_int) {
                sb_puts(&c, "    volatile int tried_nf = 0;\n    if (setjmp(lube_jb)) { if (tried_nf) return 1; }\n    else if (LUBE_LIKELY(1");
                for (int p = 0; p < k->d->nparams; p++)
                    if (k->params[p] == NT_NUM) sb_printf(&c, " & lube_nwhole(a[%d])", p);
                if (k->depth_bounded) {
                    sb_puts(&c, ")) {\n        if (left > 0 && a[0] < (double)left) {\n            ");
                    sb_printf(&c, "%sni_%d_fast(", k->ret == NT_NONE ? "" : "*out = (double)", i);
                    for (int p = 0; p < k->d->nparams; p++)
                        sb_printf(&c, "(int64_t)a[%d]%s", p, p + 1 < k->d->nparams ? ", " : "");
                    sb_puts(&c, ");\n        } else {\n            ");
                    sb_printf(&c, "%sni_%d(", k->ret == NT_NONE ? "" : "*out = (double)", i);
                    for (int p = 0; p < k->d->nparams; p++) sb_printf(&c, "(int64_t)a[%d], ", p);
                    sb_puts(&c, "left);\n        }\n        return 0;\n    }\n    tried_nf = 1;\n");
                } else {
                    sb_printf(&c, ")) {\n        %sni_%d(", k->ret == NT_NONE ? "" : "*out = (double)", i);
                    for (int p = 0; p < k->d->nparams; p++) sb_printf(&c, "(int64_t)a[%d], ", p);
                    sb_puts(&c, "left);\n        return 0;\n    }\n    tried_nf = 1;\n");
                }
            } else if (k->ok_mixed) {
                sb_puts(&c, "    volatile int tried_nf = 0;\n    if (setjmp(lube_jb)) { if (tried_nf) return 1; }\n    else if (LUBE_LIKELY(1");
                for (int p = 0; p < k->d->nparams; p++)
                    if (k->params[p] == NT_NUM) sb_printf(&c, " & lube_nwhole(a[%d])", p);
                sb_printf(&c, ")) {\n        %snm_%d(", k->ret == NT_NONE ? "" : "*out = ", i);
                for (int p = 0; p < k->d->nparams; p++) sb_printf(&c, "(int64_t)a[%d], ", p);
                sb_puts(&c, "left);\n        return 0;\n    }\n    tried_nf = 1;\n");
            } else {
                sb_puts(&c, "    if (setjmp(lube_jb)) return 1;\n");
            }
            sb_printf(&c, "    %snf_%d(", k->ret == NT_NONE ? "" : "*out = ", i);
            for (int p = 0; p < k->d->nparams; p++) sb_printf(&c, "a[%d], ", p);
            sb_puts(&c, "left);\n    return 0;\n}\n\n");
            continue;
        }
        if (k->ok_int) {
            sb_puts(&c, "    if (LUBE_LIKELY(1");
            for (int p = 0; p < k->d->nparams; p++)
                if (k->params[p] == NT_NUM) sb_printf(&c, " & lube_nwhole(a[%d])", p);
            sb_printf(&c, ")) {\n        int64_t r = ni_%d(", i);
            for (int p = 0; p < k->d->nparams; p++) sb_printf(&c, "(int64_t)a[%d], ", p);
            sb_puts(&c, "left);\n        if (r != LUBE_FAIL) {\n            *out = (double)r;\n            return 0;\n        }\n    }\n");
        } else if (k->ok_mixed) {
            sb_puts(&c, "    if (LUBE_LIKELY(1");
            for (int p = 0; p < k->d->nparams; p++)
                if (k->params[p] == NT_NUM) sb_printf(&c, " & lube_nwhole(a[%d])", p);
            sb_printf(&c, ")) {\n        LUBE_DIV0_PRE(%d);\n        int rm = nm_%d(", k->uses_div0, i);
            for (int p = 0; p < k->d->nparams; p++) sb_printf(&c, "(int64_t)a[%d], ", p);
            sb_printf(&c, "out, left);\n        LUBE_DIV0_POST(%d, rm);\n        if (rm == 0) return 0;\n    }\n",
                      k->uses_div0);
        }
        for (int p = 0; p < k->d->nparams; p++)
            if (k->params[p] == NT_NUM) sb_printf(&c, "    if (%d && !isfinite(a[%d])) return 1;\n", k->uses_div0, p);
        sb_printf(&c, "    LUBE_DIV0_PRE(%d);\n    int rf = nf_%d(", k->uses_div0, i);
        for (int p = 0; p < k->d->nparams; p++) sb_printf(&c, "a[%d], ", p);
        sb_printf(&c, "out, left);\n    LUBE_DIV0_POST(%d, rf);\n    return rf;\n}\n\n", k->uses_div0);
    }
    for (int i = 0; i < g.nscands; i++) {
        SysCand *sc = &g.scands[i];
        if (!sc->ok) continue;
        gen_sys_function(&g, sc, i, &c);
        emit_sys_wrapper(sc, i, &c);
        sb_printf(&names, "%s%s", count++ ? ", " : "", lube_shown(sc->key));
    }
    sb_puts(&c, "const LubeNative lube_natives[] = {\n");
    for (int i = 0; i < g.ncands; i++) {
        Cand *k = &g.cands[i];
        if (!k->ok) continue;
        int recs = 0;
        sb_printf(&c, "    {\"%s\", \"", k->key->chars);  /* (names are plain identifiers, :: in a package) */
        for (int p = 0; p < k->d->nparams; p++) {
            int t = k->params[p];
            sb_putc(&c, t == NT_NUM ? 'N' : t == NT_BOOL ? 'B' : t == NT_RLIST ? 'L' : t == NT_VAL ? 'V' : 'O');
            recs |= RECORD(t) || t == NT_VAL;
        }
        sb_printf(&c, ":%s\", 0x%llxull, ", k->ret == NT_NUM ? "N" : k->ret == NT_BOOL ? "B" : k->ret == NT_VAL ? "V" : "",
                  (unsigned long long)k->hash);
        if (k->ret == NT_VAL) sb_printf(&c, "0, 0, wv_%d},\n", i);
        else if (recs || k->loop) sb_printf(&c, "0, wv_%d, 0},\n", i);
        else sb_printf(&c, "w_%d, 0, 0},\n", i);
    }
    for (int i = 0; i < g.nscands; i++) {
        SysCand *sc = &g.scands[i];
        if (!sc->ok) continue;
        sb_printf(&c, "    {\"%s\", \"", sc->key->chars);
        for (int p = 0; p < sc->d->nparams; p++) sb_putc(&c, 'S');
        sb_printf(&c, ":V\", 0x%llxull, 0, 0, ws_%d},\n", (unsigned long long)sc->hash, i);
    }
    sb_printf(&c, "    {0, 0, 0, 0, 0, 0}\n};\nconst int lube_nnatives = %d;\n", count);

    if (small || natives) {  /* precompile bytecode image (with OP_NATIVE_LOOP indices) for instant startup */
        LubeNative *btab = xmalloc(sizeof(LubeNative) * (size_t)(count + 1));
        int bi = 0;
        for (int i = 0; i < g.ncands; i++)
            if (g.cands[i].ok) {
                memset(&btab[bi], 0, sizeof btab[bi]);
                btab[bi].key = g.cands[i].key->chars;
                btab[bi++].src_hash = g.cands[i].hash;
            }
        for (int i = 0; i < g.nscands; i++)
            if (g.scands[i].ok) {
                memset(&btab[bi], 0, sizeof btab[bi]);
                btab[bi].key = g.scands[i].key->chars;
                btab[bi++].src_hash = g.scands[i].hash;
            }
        build_natives = btab;
        build_nnatives = bi;
        int isolates = small ? (every_builtin || map_get(used, OBJ_VAL(lube_intern(I, "spawn", 5)), NULL) ||
                                map_get(used, OBJ_VAL(lube_intern(I, "parallel_map", 12)), NULL))
                             : 0;
        for (int i = 0; !small && !isolates && i < nfiles; i++)
            if (str_find(texts[i], lens[i], "spawn", 5, 0) >= 0 ||
                str_find(texts[i], lens[i], "parallel_map", 12, 0) >= 0)
                isolates = 1;
        for (int mode = RUN_FILE; mode <= (isolates ? RUN_ISOLATE : RUN_FILE); mode += RUN_ISOLATE - RUN_FILE)
            for (int i = 0; i < nfiles; i++) {
                Source *src = lube_add_source(I, keys[i], xstrndup(texts[i], lens[i]), lens[i]);
                FuncDecl *d = lube_compile_source(I, src, i ? "<module>" : "<script>", mode);
                if (d) lube_image_add(image, keys[i], mode, d);  /* (each was checked when it was packed) */
                else unbuilt = 1;  /* LCOV_EXCL_LINE: leaving out what cannot run broke it (a bug) */
            }
        build_natives = NULL;
        build_nnatives = 0;
        free(btab);
    }

    int status = unbuilt ? 70 : 0;
    char *srcdir = !status ? find_sources(argv0) : NULL;
    if (!status && !srcdir) {
        fprintf(stderr, "lube: --%s needs Lube's C sources: set LUBE_SRC to the folder that has lube.h\n",
                natives ? "native" : "small");
        status = 69;
    }
    /* the plugins it imports that come with Lube go inside it (srcdir/plugins/NAME.c); others stay files */
    StrBuf plugin_src;
    sb_init(&plugin_src);
    sb_puts(&c, "\nstruct LubePlugin;\nstruct LubeAPI;\n");
    for (int i = 0; i < nplugins; i++) {
        StrBuf path;
        sb_init(&path);
        sb_printf(&path, "%s/plugins/%s.c", srcdir ? srcdir : ".", plugins[i]);
        FILE *pf = srcdir ? fopen(path.data, "rb") : NULL;
        inside[i] = pf != NULL;
        if (pf) {
            fclose(pf);
            sb_printf(&plugin_src, " \"%s\"", path.data);
            sb_printf(&c, "int lube_plugin_init_%s(struct LubePlugin *, const struct LubeAPI *);\n", plugins[i]);
        }
        sb_free(&path);
    }
    sb_puts(&c, "const LubeStaticPlugin lube_static_plugins[] = {\n");
    for (int i = 0; i < nplugins; i++)
        if (inside[i]) sb_printf(&c, "    {\"%s\", lube_plugin_init_%s},\n", plugins[i], plugins[i]);
    sb_puts(&c, "    {0, 0}\n};\n");
    StrBuf gen, cmd, keep;
    sb_init(&gen);
    sb_init(&cmd);
    sb_init(&keep);
    size_t base = strlen(exe_out);
    if (base > 4 && !strcmp(exe_out + base - 4, ".exe")) base -= 4;  /* (Windows) */
    sb_printf(&gen, "%.*s.c", (int)base, exe_out);
    int kept = 0, builtins = 0;
    if (small && !status) {  /* the built-ins it keeps: LUBE_KEEP_<name> (see LUBE_BUILTIN) */
        StrBuf h;
        sb_init(&h);
        sb_puts(&h, "/* lube --build --small: the built-ins this program uses (the rest are left out) */\n");
        for (size_t e = 0; e < I->globals->used; e++) {
            MapEntry *m = &I->globals->entries[e];
            if (!MAP_LIVE(*m) || !IS_NATIVE(m->value)) continue;
            int on = every_builtin || map_get(used, m->key, NULL);
            sb_printf(&h, "#define LUBE_KEEP_%s(...)%s\n", AS_STRING(m->key)->chars, on ? " __VA_ARGS__" : "");
            kept += on;
            builtins++;
        }
        for (int t = 0; t < LUBE_TM_TYPES; t++) {  /* and the methods of Bytes and File: LUBE_KEEPM_<name> */
            ObjMap *tm = lube_tmethods(I, t);
            for (size_t e = 0; tm && e < tm->used; e++) {
                MapEntry *m = &tm->entries[e];
                if (!MAP_LIVE(*m)) continue;
                int on = every_builtin || map_get(used, m->key, NULL);
                sb_printf(&h, "#define LUBE_KEEPM_%s(...)%s\n", AS_STRING(m->key)->chars, on ? " __VA_ARGS__" : "");
                kept += on;
                builtins++;
            }
        }
        sb_printf(&keep, "%.*s.keep.h", (int)base, exe_out);
        FILE *hf = fopen(keep.data, "wb");
        int h_ok = hf && fwrite(h.data, 1, h.len, hf) == h.len;
        if (hf && fclose(hf) != 0) h_ok = 0;  /* LCOV_EXCL_LINE */
        if (!h_ok) {
            fprintf(stderr, "lube: cannot write '%s'\n", keep.data);
            status = 73;
        }
        sb_free(&h);
    }
    if (!status) {
        if (small || every_builtin) {
            sb_puts(&c, "const char *const *const lube_used_builtins = 0;\n"
                        "void lube_register_stdlib(Interp *I) {\n    register_builtins(I);\n"
                        "    register_reflection(I);\n    register_isolates(I);\n"
                        "    register_io(I);\n    register_money(I);\n}\n");
        } else {
            size_t npicked = 0;
            sb_puts(&c, "static const char *const lube_used_list[] = {");
            for (size_t e = 0; e < I->globals->used; e++) {
                MapEntry *m = &I->globals->entries[e];
                if (MAP_LIVE(*m) && map_get(used, m->key, NULL))
                    sb_printf(&c, "\"%s\", ", AS_STRING(m->key)->chars);
            }
            if (map_get(used, OBJ_VAL(lube_intern(I, "args", 4)), NULL))
                sb_puts(&c, "\"args\", ");
            sb_puts(&c, "0};\nconst char *const *const lube_used_builtins = lube_used_list;\n");
            for (size_t e = 0; e < I->globals->used; e++) {
                MapEntry *m = &I->globals->entries[e];
                const char *nm = MAP_LIVE(*m) && IS_NATIVE(m->value) && map_get(used, m->key, NULL) ? AS_STRING(m->key)->chars : NULL;
                if (nm && !in_name_list(nm, STD_REFLECT) && !in_name_list(nm, STD_ISOLATES) &&
                    !in_name_list(nm, STD_IO) && !in_name_list(nm, STD_MONEY)) {
                    sb_printf(&c, "extern const LubeNativeDef lube_bdef_%s;\n", nm);
                    npicked++;
                }
            }
            sb_puts(&c, "static const LubeNativeDef *const lube_picked[] = {");
            for (size_t e = 0; e < I->globals->used; e++) {
                MapEntry *m = &I->globals->entries[e];
                const char *nm = MAP_LIVE(*m) && IS_NATIVE(m->value) && map_get(used, m->key, NULL) ? AS_STRING(m->key)->chars : NULL;
                if (nm && !in_name_list(nm, STD_REFLECT) && !in_name_list(nm, STD_ISOLATES) &&
                    !in_name_list(nm, STD_IO) && !in_name_list(nm, STD_MONEY))
                    sb_printf(&c, "&lube_bdef_%s, ", nm);
            }
            sb_printf(&c, "0};\nvoid lube_register_stdlib(Interp *I) {\n"
                          "    static ObjNative pslots[%lu];\n    static LubeStaticKey pkeys[%lu];\n"
                          "    for (size_t i = 0; lube_picked[i]; i++) {\n"
                          "        const LubeNativeDef *d = lube_picked[i];\n"
                          "        if (!I->is_main) {\n"
                          "            ObjNative *n = new_native(d->name, d->fn, d->min, d->max, d->changes_first);\n"
                          "            n->fast_op = (unsigned char)LUBE_BUILTIN_FAST_OP(d->name);\n"
                          "            lube_define(I, d->name, OBJ_VAL(n));\n"
                          "        } else {\n"
                          "            ObjNative *n = &pslots[i];\n"
                          "            if (!n->obj.rc) {\n"
                          "                unsigned char fop = (unsigned char)LUBE_BUILTIN_FAST_OP(d->name);\n"
                          "                lube_static_native(n, d->name, d->fn, d->min, d->max, d->changes_first, fop);\n"
                          "            }\n"
                          "            lube_builtin_put(I, &pkeys[i], d->name, OBJ_VAL(n));\n"
                          "        }\n    }\n"
                          "    if (!I->is_main) {\n"
                          "        lube_define(I, \"PI\", NUM_VAL(3.14159265358979323846));\n"
                          "        lube_define(I, \"INF\", NUM_VAL(HUGE_VAL));\n"
                          "    } else {\n"
                          "        lube_builtin_put(I, &pkeys[%lu], \"PI\", NUM_VAL(3.14159265358979323846));\n"
                          "        lube_builtin_put(I, &pkeys[%lu], \"INF\", NUM_VAL(HUGE_VAL));\n"
                          "    }\n",
                      (unsigned long)(npicked ? npicked : 1), (unsigned long)(npicked + 2),
                      (unsigned long)npicked, (unsigned long)(npicked + 1));
            if (shake_any(I, used, STD_REFLECT)) sb_puts(&c, "    register_reflection(I);\n");
            if (shake_any(I, used, STD_ISOLATES)) sb_puts(&c, "    register_isolates(I);\n");
            if (shake_any(I, used, STD_IO)) sb_puts(&c, "    register_io(I);\n");
            if (shake_any(I, used, STD_MONEY)) sb_puts(&c, "    register_money(I);\n");
            sb_puts(&c, "}\n");
        }
    }
    release(OBJ_VAL(used));
    for (int i = 0; i < nfiles; i++) free(canrun[i]);
    free(canrun);
    int aot_main = 0;
    if (!status) {
        StrBuf emb;
        sb_init(&emb);
        for (int b = 0; b < 4; b++) sb_putc(&emb, (char)(((size_t)nfiles >> (8 * b)) & 0xff));
        for (int i = 0; i < nfiles; i++) {
            size_t kl = strlen(keys[i]), tl = lens[i];
            for (int b = 0; b < 4; b++) sb_putc(&emb, (char)((kl >> (8 * b)) & 0xff));
            sb_putn(&emb, keys[i], kl);
            for (int b = 0; b < 4; b++) sb_putc(&emb, (char)((tl >> (8 * b)) & 0xff));
            sb_putn(&emb, texts[i], tl);
        }
        if (image->len) {
            for (int b = 0; b < 4; b++) sb_putc(&emb, (char)((image->len >> (8 * b)) & 0xff));
            sb_putn(&emb, image->data, image->len);
        }
        sb_puts(&c, "static const unsigned char lube_bundle_data[] = {");
        for (size_t bi = 0; bi < emb.len; bi++) {
            if ((bi & 31) == 0) sb_puts(&c, "\n    ");
            sb_printf(&c, "%u,", (unsigned)(unsigned char)emb.data[bi]);
        }
        sb_printf(&c, "0\n};\nconst unsigned char *const lube_embedded_payload = lube_bundle_data;\n"
                      "const size_t lube_embedded_size = %luUL;\n", (unsigned long)emb.len);
        sb_free(&emb);
        aot_main = emit_native_main(&g, I, natives, fast, small, nfiles, trees, &c);
    }
    FILE *f = status ? NULL : fopen(gen.data, "wb");
    int f_ok = f && fwrite(c.data, 1, c.len, f) == c.len;
    if (f && fclose(f) != 0) f_ok = 0;  /* LCOV_EXCL_LINE */
    if (!status && !f_ok) {
        fprintf(stderr, "lube: cannot write '%s'\n", gen.data);
        status = 73;
    }
    if (!status) {
        const char *cc = getenv("CC");
        const char *extra = getenv("LUBE_NATIVE_CFLAGS");
#ifdef _WIN32
        const char *dflt = "gcc";
        sb_putc(&cmd, '"');  /* (cmd.exe drops the outer quotes of a command that starts with one) */
#else
        const char *dflt = "cc";
#endif
        const char *cc_use = cc && *cc ? cc : dflt;
        int cc_has_space = strchr(cc_use, ' ') != NULL;
        /* Fast path: link prebuilt liblube_native.a when not --small and no custom runtime flags. */
        char *archive = NULL;
#ifndef LUBE_STATIC_PLUGINS
        if (!small && !extra) archive = find_native_archive(argv0, srcdir);
#endif
        StrBuf shake;  /* --small: Lube's runtime only (not the tools that build), with the built-ins the program uses */
        sb_init(&shake);
        if (small) sb_printf(&shake, " -DLUBE_RUNTIME -DLUBE_SHAKE -include \"%s\" -ffunction-sections -fdata-sections", keep.data);
#if defined(__aarch64__)
        const char *mcpu = (!small && !extra) ? " -mcpu=native" : "";
#elif defined(__x86_64__)
        const char *mcpu = (!small && !extra) ? " -march=native" : "";
#else
        const char *mcpu = "";
#endif
#if defined(__APPLE__) && defined(__clang__)
        const char *slp = (fast && !small && !extra && (!cc || !*cc)) ? " -mllvm -slp-threshold=-4" : "";
#else
        const char *slp = "";
#endif
        int one_step_archive = archive && (!fast || !plugin_src.len);
        sb_printf(&cmd, "%s%s%s %s%s%s -std=c99 -Wall -Wextra -Wno-unused-parameter -ffp-contract=off -DLUBE_STACK_SIZE=0x%lx%s",
                  cc_has_space ? "" : "\"", cc_use, cc_has_space ? "" : "\"",
                  small ? "-Os" : "-O3", mcpu, one_step_archive ? slp : "",
                  (unsigned long)(8u * 1024u * 1024u), shake.data ? shake.data : "");
        /* (no a * b + c in one rounding: the VM's two) */
#if defined(_WIN32)
        sb_printf(&cmd, " -Wl,--stack,0x%lx", (unsigned long)(8u * 1024u * 1024u));
#endif
        StrBuf obj;  /* --fast, --small: the machine code compiled apart, with its own flags (quick; Lube's stay exact) */
        sb_init(&obj);
        int separate_obj = (!one_step_archive) && (fast || small);
        if (separate_obj) {
            StrBuf c1;
            sb_init(&c1);
            sb_printf(&obj, "%.*s.o", (int)base, exe_out);
#ifdef _WIN32
            sb_putc(&c1, '"');
#endif
            sb_printf(&c1, "%s%s%s -O3%s%s -std=c99 -Wall -Wextra -Wno-unused-parameter -ffp-contract=off%s -I\"%s\" -c \"%s\" -o \"%s\"%s%s",
                      cc_has_space ? "" : "\"", cc_use, cc_has_space ? "" : "\"",
                      mcpu, slp, shake.data ? shake.data : "", srcdir, gen.data, obj.data, extra ? " " : "", extra ? extra : "");
#ifdef _WIN32
            sb_putc(&c1, '"');
#endif
            fflush(stdout);
            if (run_compiler(c1.data) != 0) status = 70;
            sb_free(&c1);
        }
#ifndef LUBE_STATIC_PLUGINS
        if (archive) {
            if (plugin_src.len) sb_puts(&cmd, plugin_src.data);
            sb_printf(&cmd, " \"%s\" \"%s\" -I\"%s\" -o \"%s\" -lm", separate_obj ? obj.data : gen.data, archive, srcdir, exe_out);
            free(archive);
        } else
#endif
        {
            int n;
            char **files = os_files(srcdir, ".c", &n);
            for (int i = 0; i < n; i++) {  /* (--small: no compiler, its files go compiled) */
                int front = !strcmp(files[i], "lexer.c") || !strcmp(files[i], "parser.c") || !strcmp(files[i], "resolver.c") ||
                            !strcmp(files[i], "compile.c");
                if (strcmp(files[i], "nativetab.c") && !(aot_main && !strcmp(files[i], "main.c")) && !(small && front))
                    sb_printf(&cmd, " \"%s/%s\"", srcdir, files[i]);
                free(files[i]);
            }
            free(files);
            if (plugin_src.len) sb_puts(&cmd, plugin_src.data);
            sb_printf(&cmd, " \"%s\" -I\"%s\" -o \"%s\" -lm", separate_obj ? obj.data : gen.data, srcdir, exe_out);
        }
#if defined(__APPLE__)
        if (small || !extra) sb_puts(&cmd, " -Wl,-dead_strip -Wl,-no_fixup_chains -Wl,-x -Wl,-S");  /* (what nothing calls goes, and symbols) */
#else
        if (small) sb_puts(&cmd, " -Wl,--gc-sections -s");
#endif
#ifdef _WIN32
        sb_puts(&cmd, " -lws2_32 -lgdi32 -luser32");  /* (sockets and windows: plugins/net.c and gfx.c, when inside) */
#else
        sb_puts(&cmd, " -lpthread");
#endif
#ifdef __linux__
        sb_puts(&cmd, " -ldl");  /* (plugins from files; and plugins/audio.c opens ALSA at run time) */
#endif
        if (extra) sb_printf(&cmd, " %s", extra);
#ifdef _WIN32
        sb_putc(&cmd, '"');
#endif
        fflush(stdout);
        if (status || run_compiler(cmd.data) != 0) {
            fprintf(stderr, "lube: the C compiler (%s) failed\n", cc && *cc ? cc : dflt);
            status = 70;
        }
        if (!getenv("LUBE_NATIVE_KEEP")) remove(gen.data);  /* (LUBE_NATIVE_KEEP: to read it) */
        if (separate_obj) remove(obj.data);
        if (small && !getenv("LUBE_NATIVE_KEEP")) remove(keep.data);
        sb_free(&obj);
        sb_free(&shake);
    }
    if (status <= 0 && natives)
        printf("native: %s\n", count ? names.data : small ? "none of its functions can be" : "none of its functions can be (a plain build)");
    if (!status && small) printf("small: %d of %d built-ins, %d of %d fns and classes\n", kept, builtins, fns - left_out, fns);
    StrBuf not;  /* the typed fns that are not, and where translating them stopped */
    sb_init(&not);
    for (int i = 0; i < g.ncands && status <= 0; i++) {
        Cand *k = &g.cands[i];
        int typed = k->ret != NT_NONE;  /* (a fn with no types at all is not expected to be native) */
        for (int p = 0; p < k->d->nparams; p++) typed |= k->d->types && k->d->types[p].set;
        if (!k->ok && typed) sb_printf(&not, "%s%s (line %d)", not.len ? ", " : "", lube_shown(k->key), k->why);
    }
    for (int i = 0; i < g.nscands && status <= 0; i++) {
        SysCand *sc = &g.scands[i];
        if (!sc->ok && sc->why) sb_printf(&not, "%s%s (line %d)", not.len ? ", " : "", lube_shown(sc->key), sc->why);
    }
    if (not.len) printf("not native: %s\n", not.data);
    sb_free(&not);
    free(srcdir);
    sb_free(&gen);
    sb_free(&keep);
    sb_free(&cmd);
    sb_free(&plugin_src);
    sb_free(&c);
    sb_free(&names);
    for (int i = 0; i < nfiles; i++) arena_free(arenas[i]);
    free(arenas);
    free(trees);
    for (int i = 0; i < g.ncands; i++) {  /* (a loop's made-up fn) */
        if (!g.cands[i].loop) continue;
        FuncDecl *d = g.cands[i].d;
        free(d->body->as.block.stmts.items);
        free(d->body);
        free(d->params);
        free(d->modes);
        free(d->defaults);
        free(d);
    }
    free(g.cands);
    free(g.scands);
    release(OBJ_VAL(g.declared));
    release(OBJ_VAL(g.vars));
    release(OBJ_VAL(g.consts));
    free(g.dkeys);
    free(g.dtypes);
    free(g.dshape);
    free(g.dneg);
    free(g.dlen);
    free(g.tnn);
    free(g.shapes);
    free(g.classes);
    return status;
}

#endif

/* ---------- records: copying an object's Number fields in and out ---------- */

/* Where field `name` (interned) is in m's entries, trying `hint` first; -1 if not there. */
static int rec_find(ObjMap *m, ObjString *name, int hint) {
    if (m->shared_index) {
        ObjString **pk = MAP_PKEYS(m);
        if (hint >= 0 && (size_t)hint < m->used && pk[hint] == name) return hint;
        for (size_t e = 0; e < m->used; e++)
            if (pk[e] == name) return (int)e;
        return -1;
    }
    if (hint >= 0 && (size_t)hint < m->used && MAP_LIVE(m->entries[hint]) && IS_OBJ(m->entries[hint].key) &&
        m->entries[hint].key.as.obj == (Obj *)name)
        return hint;
    for (size_t e = 0; e < m->used; e++)
        if (MAP_LIVE(m->entries[e]) && IS_OBJ(m->entries[e].key) && m->entries[e].key.as.obj == (Obj *)name) return (int)e;
    return -1;
}

/* The fields of object v into out (an instance's places cached by class). 1 if one is missing or not a Number. */
int lube_rec_load(Interp *I, LubeRecCache *c, Value v, const char *const *fields, int nf, const char *cls, double *out) {
    if (c->interp_id != I->id) {  /* (each Interp has interned names of its own, unique across address reuse) */
        for (int f = 0; f < nf; f++) c->names[f] = lube_intern(I, fields[f], strlen(fields[f]));
        c->interp_id = I->id;
        c->klass = c->exact = NULL;
    }
    if (!IS_MAP(v)) return 1;
    ObjMap *m = AS_MAP(v);
    if (cls && (!m->klass || m->klass != c->exact)) {  /* (exactly that class: its methods are called on it) */
        if (!m->klass || strcmp(m->klass->key->chars, cls)) return 1;
        c->exact = m->klass;
    }
    int same = m->klass && m->klass == c->klass;
    for (int f = 0; f < nf; f++) {
        int e = rec_find(m, c->names[f], same ? c->pos[f] : -1);
        if (e < 0) return 1;
        Value fv = map_entry_val(m, (size_t)e);
        if (!IS_NUM(fv)) return 1;
        out[f] = fv.as.number;
        c->pos[f] = e;
    }
    c->klass = m->klass;
    return 0;
}

/* The records of list v into *out (*n of them, nf numbers each): buf, when
 * they fit in its bufsize numbers, else a new array. 1 if one is not a record. */
int lube_reclist_load(Interp *I, LubeRecCache *c, Value v, const char *const *fields, int nf, const char *cls, double **out,
                      int64_t *n, double *buf, size_t bufsize) {
    *out = buf;
    if (!IS_LIST(v)) return 1;
    ObjList *l = AS_LIST(v);
    size_t want = l->count * (size_t)nf;
    if (want > bufsize) *out = xmalloc(sizeof(double) * want);
    *n = (int64_t)l->count;
    for (size_t i = 0; i < l->count; i++) {
        Value iv = l->items[i];
        if (i > 0 && iv.type == VAL_OBJ && iv.as.obj == l->items[i - 1].as.obj) {
            memcpy(*out + i * (size_t)nf, *out + (i - 1) * (size_t)nf, sizeof(double) * (size_t)nf);
            continue;
        }
        if (c->klass && IS_MAP(iv)) {
            ObjMap *m = AS_MAP(iv);
            if (LUBE_LIKELY(m->klass == c->klass && (!cls || m->klass == c->exact) &&
                            m->used == (uint32_t)c->klass->nfields && m->count == m->used && m->shared_index != 0)) {
                double *row = *out + i * (size_t)nf;
                const Value *vals = MAP_CVALS(m);
                for (int f = 0; f < nf; f++) {
                    Value fv = vals[c->pos[f]];
                    if (LUBE_UNLIKELY(!IS_NUM(fv))) return 1;
                    row[f] = fv.as.number;
                }
                continue;
            }
        }
        if (lube_rec_load(I, c, iv, fields, nf, cls, *out + i * (size_t)nf)) return 1;
    }
    return 0;
}

static inline int rec_i64_whole(double x, int64_t *out) {
    if (LUBE_LIKELY(x >= -9007199254740992.0 && x <= 9007199254740992.0)) {
        int64_t k = (int64_t)x;
        if (LUBE_LIKELY((double)k == x)) {
            if (LUBE_UNLIKELY(k == 0)) {
                uint64_t bits;
                memcpy(&bits, &x, sizeof bits);
                if (bits != 0) return 0;
            }
            *out = k;
            return 1;
        }
    }
    return 0;
}

int lube_rec_load_i64(Interp *I, LubeRecCache *c, Value v, const char *const *fields, int nf, const char *cls, int64_t *out) {
    double tmp[LUBE_REC_MAX];
    if (lube_rec_load(I, c, v, fields, nf, cls, tmp)) return 1;
    for (int f = 0; f < nf; f++)
        if (!rec_i64_whole(tmp[f], &out[f])) return 2;
    return 0;
}

int lube_reclist_load_i64(Interp *I, LubeRecCache *c, Value v, const char *const *fields, int nf, const char *cls,
                          int64_t **out, int64_t *n, int64_t *buf, size_t bufsize) {
    *out = buf;
    if (!IS_LIST(v)) return 1;
    ObjList *l = AS_LIST(v);
    size_t cnt = l->count, want = cnt * (size_t)nf;
    if (want > bufsize) *out = xmalloc(sizeof(int64_t) * want);
    *n = (int64_t)cnt;
    int64_t *dst = *out;
    for (size_t i = 0; i < cnt; i++) {
        Value iv = l->items[i];
        if (i > 0 && iv.type == VAL_OBJ && iv.as.obj == l->items[i - 1].as.obj) {
            memcpy(dst + i * (size_t)nf, dst + (i - 1) * (size_t)nf, sizeof(int64_t) * (size_t)nf);
            continue;
        }
        if (c->klass && IS_MAP(iv)) {
            ObjMap *m = AS_MAP(iv);
            if (LUBE_LIKELY(m->klass == c->klass && (!cls || m->klass == c->exact) &&
                            m->used == (uint32_t)c->klass->nfields && m->count == m->used && m->shared_index != 0)) {
                int64_t *row = dst + i * (size_t)nf;
                const Value *vals = MAP_CVALS(m);
                for (int f = 0; f < nf; f++) {
                    Value fv = vals[c->pos[f]];
                    if (LUBE_UNLIKELY(!IS_NUM(fv))) return 1;
                    if (LUBE_UNLIKELY(!rec_i64_whole(fv.as.number, &row[f]))) return 2;
                }
                continue;
            }
        }
        int st = lube_rec_load_i64(I, c, iv, fields, nf, cls, dst + i * (size_t)nf);
        if (st != 0) return st;
    }
    return 0;
}

/* The object in *slot, whose fields were loaded as orig, takes the ones
 * that differ in vals (it is copied first if shared). (Nothing ran in
 * between: its fields are still orig, where they were.) */
void lube_rec_store(Interp *I, LubeRecCache *c, Value *slot, int nf, const double *vals, const double *orig) {
    (void)I;
    if (!memcmp(orig, vals, sizeof(double) * (size_t)nf)) return;
    make_unique(slot);
    ObjMap *m = AS_MAP(*slot);
    for (int f = 0; f < nf; f++)
        if (memcmp(&orig[f], &vals[f], sizeof(double)))
            *map_entry_valp(m, (size_t)rec_find(m, c->names[f], c->pos[f])) = NUM_VAL(vals[f]);
}

void lube_rec_store_i64(Interp *I, LubeRecCache *c, Value *slot, int nf, const int64_t *vals) {
    (void)I;
    ObjMap *m = AS_MAP(*slot);
    int same = c->klass && m->klass == c->klass && m->used == (uint32_t)c->klass->nfields && m->count == m->used;
    int changed = 0;
    for (int f = 0; f < nf; f++) {
        int e = same ? c->pos[f] : rec_find(m, c->names[f], c->pos[f]);
        if ((double)vals[f] != map_entry_val(m, (size_t)e).as.number) { changed = 1; break; }
    }
    if (!changed) return;
    if (LUBE_UNLIKELY(slot->as.obj->rc != 1)) {
        make_unique(slot);
        m = AS_MAP(*slot);
    }
    for (int f = 0; f < nf; f++) {
        int e = same ? c->pos[f] : rec_find(m, c->names[f], c->pos[f]);
        *map_entry_valp(m, (size_t)e) = NUM_VAL((double)vals[f]);
    }
}

/* The records of the list in *list (loaded as orig) that changed in vals, written back (the list copied first if shared). */
void lube_reclist_store(Interp *I, LubeRecCache *c, Value *list, int nf, const double *vals, const double *orig) {
    ObjList *l = AS_LIST(*list);
    int unique = 0;
    for (size_t i = 0; i < l->count; i++) {
        const double *v = vals + i * (size_t)nf, *o = orig + i * (size_t)nf;
        if (!memcmp(v, o, sizeof(double) * (size_t)nf)) continue;
        if (!unique) {  /* (the list first, if it is shared) */
            make_unique(list);
            l = AS_LIST(*list);
            unique = 1;
        }
        lube_rec_store(I, c, &l->items[i], nf, v, o);
    }
}

void lube_reclist_store_i64(Interp *I, LubeRecCache *c, Value *list, int nf, const int64_t *vals) {
    ObjList *l = AS_LIST(*list);
    int unique = l->obj.rc == 1;
    size_t cnt = l->count;
    ObjClass *ck = c->klass;
    uint32_t cknf = ck ? (uint32_t)ck->nfields : 0;
    for (size_t i = 0; i < cnt; i++) {
        const int64_t *row = vals + i * (size_t)nf;
        ObjMap *m = AS_MAP(l->items[i]);
        if (LUBE_LIKELY(ck && m->klass == ck && m->used == cknf && m->count == cknf && m->shared_index != 0)) {
            Value *mv = MAP_CVALS(m);
            int changed = 0;
            for (int f = 0; f < nf; f++) {
                if ((double)row[f] != mv[c->pos[f]].as.number) { changed = 1; break; }
            }
            if (!changed) continue;
            if (!unique) {
                make_unique(list);
                l = AS_LIST(*list);
                unique = 1;
            }
            if (LUBE_UNLIKELY(l->items[i].as.obj->rc != 1)) make_unique(&l->items[i]);
            mv = MAP_CVALS(AS_MAP(l->items[i]));
            for (int f = 0; f < nf; f++) mv[c->pos[f]] = NUM_VAL((double)row[f]);
            continue;
        }
        int changed = 0;
        for (int f = 0; f < nf; f++) {
            int e = rec_find(m, c->names[f], c->pos[f]);
            if ((double)row[f] != map_entry_val(m, (size_t)e).as.number) { changed = 1; break; }
        }
        if (!changed) continue;
        if (!unique) {
            make_unique(list);
            l = AS_LIST(*list);
            unique = 1;
        }
        lube_rec_store_i64(I, c, &l->items[i], nf, row);
    }
}

/* A global a loop's machine code uses (written: it may change it): NULL
 * when it is not there yet, is lent, or (written) an `on` block watches it. */
Value *lube_native_global(Interp *I, const char *name, int written) {
    ObjString *s = lube_intern(I, name, strlen(name));
    Value *v = map_find(I->globals, OBJ_VAL(s));
    if (!v || v->type == VAL_LENT || (written && (map_find(I->constants, OBJ_VAL(s)) || lube_global_watched(I, s))))
        return NULL;
    return v;
}

/* The math built-ins machine code calls: here, apart from it, so that its C
 * compiler cannot work them out itself (for a constant) or rewrite them
 * (pow(8, y) as exp2(3 * y)), which would not always give the VM's bits. */
double lube_m_sin(double x) { return sin(x); }
double lube_m_cos(double x) { return cos(x); }
double lube_m_tan(double x) { return tan(x); }
double lube_m_exp(double x) { return exp(x); }
double lube_m_log(double x) { return log(x); }
double lube_m_pow(double x, double y) { return pow(x, y); }
double lube_m_atan2(double y, double x) { return atan2(y, x); }

/* A new list of the n values in items (it takes them over). */
Value lube_nv_list(int n, const Value *items) {
    ObjList *l = new_list();
    list_reserve(l, (size_t)n);
    for (int i = 0; i < n; i++) l->items[i] = items[i];
    l->count = (size_t)n;
    return OBJ_VAL(l);
}

/* A loop's global list (of Numbers, or bools: of Bools; typed: Number[] or
 * Bool[], else untyped) into a new array *a, of *n: 1 if it is not one. */
int lube_numlist_load(Value v, int bools, int typed, void **a, int64_t *n) {
    if (!IS_LIST(v) || AS_LIST(v)->elem != (typed ? (bools ? TT_BOOL : TT_NUMBER) : TT_ANY)) return 1;
    ObjList *l = AS_LIST(v);
    double *d = bools ? NULL : xmalloc(sizeof(double) * (l->count ? l->count : 1));
    unsigned char *b = bools ? xmalloc(l->count ? l->count : 1) : NULL;
    for (size_t i = 0; i < l->count; i++) {
        if (bools ? !IS_BOOL(l->items[i]) : !IS_NUM(l->items[i])) {
            free(d);
            free(b);
            return 1;
        }
        if (bools) b[i] = (unsigned char)l->items[i].as.boolean;
        else d[i] = l->items[i].as.number;
    }
    *a = bools ? (void *)b : (void *)d;
    *n = (int64_t)l->count;
    return 0;
}

/* The list in *slot (copied first if shared) takes the n items of array a, which it frees. */
void lube_numlist_store(Value *slot, int bools, void *a, int64_t n) {
    make_unique(slot);
    ObjList *l = AS_LIST(*slot);
    if (!bools && (size_t)n * sizeof(Value) > 20 * 16) {
        if (l->items != l->inline_items) {
            lube_block_free(l->items, l->capacity * sizeof(Value));
            l->items = l->inline_items;
            l->capacity = 2;
        }
        Value *items = xrealloc(a, (size_t)n * sizeof(Value));
        for (int64_t i = n; i-- > 0;) {
            double d;
            memcpy(&d, (const char *)items + (size_t)i * sizeof(double), sizeof d);
            items[i] = NUM_VAL(d);
        }
        l->items = items;
        l->count = l->capacity = (size_t)n;
        return;
    }
    list_reserve(l, (size_t)n);
    for (int64_t i = 0; i < n; i++)
        l->items[i] = bools ? BOOL_VAL(((unsigned char *)a)[i]) : NUM_VAL(((double *)a)[i]);
    l->count = (size_t)n;
    free(a);
}

/* Top-level statement `index` of src: the machine code this executable has
 * for it (a loop, compiled from this very text), or -1. */
int lube_native_loop(Source *src, int index) {
    const LubeNative *tab = build_natives ? build_natives : lube_natives;
    int ntab = build_natives ? build_nnatives : lube_nnatives;
    char key[32];
    snprintf(key, sizeof key, "@%d", index);
    uint64_t h = lube_hash_text(src->text, src->length);
    for (int k = 0; k < ntab; k++)
        if (tab[k].src_hash == h && !strcmp(tab[k].key, key))
            return k;
    return -1;
}

/* After a source is compiled: its top-level fns that this executable has
 * machine code for (compiled from this very text) use it. */
void lube_native_attach(Interp *I, FuncDecl *program, Source *src) {
    (void)I;
    if (!lube_nnatives) return;
    uint64_t hash = lube_hash_text(src->text, src->length);
    for (int i = 0; i < program->code.nprotos; i++) {
        FuncDecl *d = program->code.protos[i];
        for (int k = 0; d->key && k < lube_nnatives; k++)
            if (lube_natives[k].src_hash == hash && !strcmp(lube_natives[k].key, d->key->chars) &&
                (int)strcspn(lube_natives[k].sig, ":") == d->nparams)
                d->native = &lube_natives[k];
    }
    for (int i = 0; i < program->code.nclasses; i++) {  /* methods: Class.name */
        ClassDesc *cd = &program->code.classes[i];
        size_t n = strlen(cd->key->chars);
        for (int m = 0; m < cd->nmethods; m++) {
            FuncDecl *d = cd->methods[m];
            for (int k = 0; k < lube_nnatives; k++) {
                const char *key = lube_natives[k].key;
                if (lube_natives[k].src_hash == hash && !strncmp(key, cd->key->chars, n) && key[n] == '.' &&
                    !strcmp(key + n + 1, d->name->chars) && (int)strcspn(lube_natives[k].sig, ":") == d->nparams)
                    d->native = &lube_natives[k];
            }
        }
    }
}
