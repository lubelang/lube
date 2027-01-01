/*
 * json.c - JSON, as the package `json`: parse(text) gives Lube's own values, stringify(value) gives the text.
 *
 * Objects, Lists, text, Numbers and Bools are what they are in both. JSON's null has no match in Lube, where every value
 * is a real one: it is a value of a type of its own, which json.null() gives and == finds, so what was null is still
 * there to see and is written back as it was. What JSON has no way to say (a function, a Socket, NaN) is an error, with
 * the place it is at.
 *
 * Text is read and written eight bytes at a time while nothing in it is special. Numbers of up to 19 digits that two
 * exact doubles make are made that way; the rest go through strtod.
 */
#include "../lube_plugin.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FN(name) static LubeValue name(LubeVM *vm, int argc, const LubeValue *argv)
#define MAX_DEPTH 500  /* Lists and objects inside each other (the C stack is as deep) */

static const LubeAPI *lube;
static LubeType *NullType;

/* ---- text being put together ---- */

typedef struct {
    char *p;
    size_t n, cap;
} Buf;

static void buf_grow(Buf *b, size_t more) {
    size_t cap = b->cap ? b->cap * 2 : 256;
    while (cap - b->n < more) cap *= 2;
    b->p = (char *)realloc(b->p, cap);
    if (!b->p) abort();  /* LCOV_EXCL_LINE: out of memory */
    b->cap = cap;
}

static inline char *buf_room(Buf *b, size_t more) {
    if (b->cap - b->n < more) buf_grow(b, more);
    return b->p + b->n;
}

static void buf_add(Buf *b, const char *s, size_t n) {
    memcpy(buf_room(b, n + 1), s, n);
    b->n += n;
}

static void buf_char(Buf *b, char c) {
    *buf_room(b, 1) = c;
    b->n++;
}

static void buf_utf8(Buf *b, unsigned c) {
    unsigned char *p = (unsigned char *)buf_room(b, 4);
    if (c < 0x80) {
        p[0] = (unsigned char)c;
        b->n += 1;
    } else if (c < 0x800) {
        p[0] = (unsigned char)(0xC0 | c >> 6);
        p[1] = (unsigned char)(0x80 | (c & 63));
        b->n += 2;
    } else if (c < 0x10000) {
        p[0] = (unsigned char)(0xE0 | c >> 12);
        p[1] = (unsigned char)(0x80 | (c >> 6 & 63));
        p[2] = (unsigned char)(0x80 | (c & 63));
        b->n += 3;
    } else {
        p[0] = (unsigned char)(0xF0 | c >> 18);
        p[1] = (unsigned char)(0x80 | (c >> 12 & 63));
        p[2] = (unsigned char)(0x80 | (c >> 6 & 63));
        p[3] = (unsigned char)(0x80 | (c & 63));
        b->n += 4;
    }
}

/* Of eight bytes of text, whether one may be a control character, " or \ (never wrong when it says no). */
#define EACH(b) (UINT64_C(0x0101010101010101) * (b))
static inline uint64_t special(uint64_t w) {
    uint64_t q = w ^ EACH('"'), s = w ^ EACH('\\');
    return (((w - EACH(0x20)) & ~w) | ((q - EACH(1)) & ~q) | ((s - EACH(1)) & ~s)) & EACH(0x80);
}

static inline uint64_t load8(const char *p) {
    uint64_t w;
    memcpy(&w, p, 8);
    return w;
}

/* ---- null ---- */

static int null_describe(const void *data, char *buf, size_t size) {
    (void)data;
    return snprintf(buf, size, "null");
}

static LubeValue new_null(LubeVM *vm) {
    void *data;
    return lube->new_foreign(vm, NullType, &data);
}

FN(f_null) {
    (void)argc;
    (void)argv;
    return new_null(vm);
}

FN(op_null_eq) {
    (void)vm;
    (void)argc;
    return lube->boolean(lube->foreign(argv[0], NullType) && lube->foreign(argv[1], NullType));
}

/* (null holds nothing, so between isolates there is nothing to count: any address stands for it) */
static void *null_share(const void *data) {
    (void)data;
    return &NullType;
}
static void *null_retain(void *handle) { return handle; }
static void null_unshare(void *handle) { (void)handle; }
static void null_attach(void *data, void *handle) {
    (void)data;
    (void)handle;
}

/* ---- reading ---- */

enum { KEYS = 64, KEY_MAX = 32 };

typedef struct {
    LubeVM *vm;
    const char *start, *at, *end;
    int comments, depth;
    const char *why;       /* what is wrong, at `at` */
    Buf text;              /* a text with escapes, as it is read */
    LubeValue null;        /* the one null of this text, if has_null */
    int has_null;
    LubeValue keys[KEYS];  /* keys met before, by their hash: the objects of a List mostly have the same ones */
    unsigned char has_key[KEYS];
} Reader;

static int bad(Reader *r, const char *why) {
    r->why = why;
    return 0;
}

static int skip_comment(Reader *r) {
    const char *p = r->at + 1;
    if (p < r->end && *p == '/') {
        while (p < r->end && *p != '\n') p++;
    } else if (p < r->end && *p == '*') {
        for (p++; p + 1 < r->end && !(p[0] == '*' && p[1] == '/'); p++) {}
        if (p + 1 >= r->end) return bad(r, "a comment that doesn't end");
        p += 2;
    } else {
        return bad(r, "a / that starts no comment");
    }
    r->at = p;
    return 1;
}

/* Goes to the next thing that is not space (or a comment, if those are allowed); 0: a comment is wrong. */
static inline int space(Reader *r) {
    for (;;) {
        while (r->at < r->end && (*r->at == ' ' || *r->at == '\n' || *r->at == '\r' || *r->at == '\t')) r->at++;
        if (!r->comments || r->at == r->end || *r->at != '/') return 1;
        if (!skip_comment(r)) return 0;
    }
}

static int hex4(Reader *r, unsigned *out) {
    unsigned c = 0;
    if (r->end - r->at < 4) return 0;
    for (int i = 0; i < 4; i++) {
        char h = r->at[i];
        int d = h >= '0' && h <= '9' ? h - '0' : h >= 'a' && h <= 'f' ? h - 'a' + 10 : h >= 'A' && h <= 'F' ? h - 'A' + 10 : -1;
        if (d < 0) return 0;
        c = c << 4 | (unsigned)d;
    }
    r->at += 4;
    *out = c;
    return 1;
}

/* An escape, at its \: added to r->text. Half of a pair of surrogates stands for no character: it becomes U+FFFD. */
static int escape(Reader *r) {
    static const char from[] = "\"\\/bfnrt", to[] = "\"\\/\b\f\n\r\t";
    char c = r->end - r->at > 1 ? r->at[1] : 0;
    const char *known = c ? strchr(from, c) : NULL;
    if (known) {
        buf_char(&r->text, to[known - from]);
        r->at += 2;
        return 1;
    }
    unsigned u = 0, low = 0;
    if (c != 'u') return bad(r, "an escape JSON doesn't have (it has \\\" \\\\ \\/ \\b \\f \\n \\r \\t \\u)");
    r->at += 2;
    if (!hex4(r, &u)) {
        r->at -= 2;
        return bad(r, "\\u needs four hexadecimal digits");
    }
    if (u >= 0xD800 && u < 0xDC00 && r->end - r->at >= 6 && r->at[0] == '\\' && r->at[1] == 'u') {
        const char *second = r->at;
        r->at += 2;
        if (hex4(r, &low) && low >= 0xDC00 && low < 0xE000) u = 0x10000 + ((u - 0xD800) << 10) + (low - 0xDC00);
        else r->at = second;
    }
    buf_utf8(&r->text, u >= 0xD800 && u < 0xE000 ? 0xFFFD : u);
    return 1;
}

/* A text, at its opening quote: where its characters are (in the source itself if it has no escapes) and how many. */
static int text(Reader *r, const char **s, size_t *n) {
    const char *start = ++r->at;
    int copied = 0;
    for (;;) {
        const char *p = r->at;
        while (r->end - p >= 8 && !special(load8(p))) p += 8;
        while (p < r->end && (unsigned char)*p >= 0x20 && *p != '"' && *p != '\\') p++;
        r->at = p;
        if (p == r->end) {
            r->at = start - 1;
            return bad(r, "a text that doesn't end");
        }
        if (*p != '"' && *p != '\\') return bad(r, "a control character in a text (a new line is \\n)");
        if (*p == '"' && !copied) {
            *s = start;
            *n = (size_t)(p - start);
            r->at++;
            return 1;
        }
        if (!copied) r->text.n = 0;
        buf_add(&r->text, start, (size_t)(p - start));
        copied = 1;
        if (*p == '"') {
            *s = r->text.p;
            *n = r->text.n;
            r->at++;
            return 1;
        }
        if (!escape(r)) return 0;
        start = r->at;
    }
}

/* The key s[0..n), borrowed from r->keys: made once for all the objects that have it. */
static LubeValue key_of(Reader *r, const char *s, size_t n, LubeValue *own) {
    unsigned h = (unsigned)n;
    *own = lube->nothing();
    if (n > KEY_MAX) return *own = lube->new_str(r->vm, s, n);
    for (size_t i = 0; i < n; i++) h = h * 31 + (unsigned char)s[i];
    h = (h ^ h >> 8) % KEYS;
    if (r->has_key[h]) {
        size_t len;
        const char *k = lube->str_at(&r->keys[h], &len);
        if (len == n && !memcmp(k, s, n)) return r->keys[h];
        lube->release(r->keys[h]);
    }
    r->has_key[h] = 1;
    return r->keys[h] = lube->new_str(r->vm, s, n);
}

static int digit(const Reader *r, const char *p) { return p < r->end && *p >= '0' && *p <= '9'; }

static int number(Reader *r, LubeValue *out) {
    static const double tens[] = {1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,  1e8,  1e9,  1e10, 1e11,
                                  1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22};
    const char *start = r->at, *p = start;
    int minus = *p == '-', many = 0, power = 0;
    uint64_t m = 0;
    if (minus) p++;
    if (!digit(r, p)) return bad(r, "a - with no number after it");
    const char *first = p;
    for (; digit(r, p); p++) {
        if (m < UINT64_C(1000000000000000000)) m = m * 10 + (uint64_t)(*p - '0');
        else many = 1;
    }
    if (*first == '0' && p - first > 1) return bad(r, "a number that starts with 0");
    if (p < r->end && *p == '.') {
        if (!digit(r, ++p)) return bad(r, "a number with no digit after its point");
        for (; digit(r, p); p++) {
            if (m < UINT64_C(1000000000000000000)) m = m * 10 + (uint64_t)(*p - '0'), power--;
            else many = 1;
        }
    }
    if (p < r->end && (*p == 'e' || *p == 'E')) {
        p++;
        int down = p < r->end && *p == '-', e = 0;
        if (p < r->end && (*p == '-' || *p == '+')) p++;
        if (!digit(r, p)) return bad(r, "a number with no digit in its exponent");
        for (; digit(r, p); p++)
            if (e < 100000) e = e * 10 + (*p - '0');
        power += down ? -e : e;
    }
    double d;
    if (!many && m <= UINT64_C(1) << 53 && power >= -22 && power <= 22) {  /* (both are exact: so one rounding) */
        d = power < 0 ? (double)m / tens[-power] : (double)m * tens[power];
        if (minus) d = -d;
    } else {
        r->text.n = 0;
        buf_add(&r->text, start, (size_t)(p - start));
        buf_char(&r->text, 0);
        d = strtod(r->text.p, NULL);
        if (isinf(d)) return bad(r, "a number too big for a Number");
    }
    r->at = p;
    *out = lube->number_value(d);
    return 1;
}

static int word(Reader *r, const char *w, size_t n) {
    if ((size_t)(r->end - r->at) < n || memcmp(r->at, w, n)) return bad(r, "a value was expected");
    r->at += n;
    return 1;
}

static int value(Reader *r, LubeValue *out);

static int list(Reader *r, LubeValue *out) {
    LubeValue l = lube->new_list(r->vm), item = lube->nothing();
    *out = l;
    r->at++;
    for (int first = 1;; first = 0) {
        if (!space(r)) return 0;
        if (r->at < r->end && *r->at == ']' && (first || r->comments)) break;
        if (!value(r, &item)) return 0;
        lube->list_push(l, item);
        if (!space(r)) return 0;
        if (r->at < r->end && *r->at == ',') r->at++;
        else if (r->at < r->end && *r->at == ']') break;
        else return bad(r, "',' or ']' was expected");
    }
    r->at++;
    return 1;
}

static int object(Reader *r, LubeValue *out) {
    LubeValue o = lube->new_object(r->vm), v = lube->nothing(), own;
    *out = o;
    r->at++;
    for (int first = 1;; first = 0) {
        const char *s;
        size_t n;
        if (!space(r)) return 0;
        if (r->at < r->end && *r->at == '}' && (first || r->comments)) break;
        if (r->at == r->end || *r->at != '"') return bad(r, first ? "a key in \"quotes\" or '}' was expected" : "a key in \"quotes\" was expected");
        if (!text(r, &s, &n)) return 0;
        LubeValue key = lube->retain(key_of(r, s, n, &own));  /* (the objects in its value may take its place) */
        lube->release(own);
        int ok = space(r);
        if (ok && (r->at == r->end || *r->at != ':')) ok = bad(r, "':' was expected");
        if (ok) {
            r->at++;
            ok = space(r) && value(r, &v);
        }
        if (ok) lube->object_put(o, key, v);
        lube->release(key);
        if (!ok || !space(r)) return 0;
        if (r->at < r->end && *r->at == ',') r->at++;
        else if (r->at < r->end && *r->at == '}') break;
        else return bad(r, "',' or '}' was expected");
    }
    r->at++;
    return 1;
}

/* The value at r->at, in *out, which is the caller's; 0 if it is wrong (and nothing is the caller's). */
static int value(Reader *r, LubeValue *out) {
    if (r->at == r->end) return bad(r, "a value was expected");
    switch (*r->at) {
    case '{':
    case '[': {
        if (r->depth == MAX_DEPTH) return bad(r, "Lists and objects more than 500 deep");
        r->depth++;
        int ok = *r->at == '{' ? object(r, out) : list(r, out);
        r->depth--;
        if (!ok) lube->release(*out);
        return ok;
    }
    case '"': {
        const char *s;
        size_t n;
        if (!text(r, &s, &n)) return 0;
        *out = lube->new_str(r->vm, s, n);
        return 1;
    }
    case 't': *out = lube->boolean(1); return word(r, "true", 4);
    case 'f': *out = lube->boolean(0); return word(r, "false", 5);
    case 'n':
        if (!word(r, "null", 4)) return 0;
        if (!r->has_null) r->null = new_null(r->vm), r->has_null = 1;
        *out = lube->retain(r->null);
        return 1;
    default:
        if (*r->at == '-' || digit(r, r->at)) return number(r, out);
        return bad(r, "a value was expected");
    }
}

/* parse(text or Bytes, {comments: true}?) */
FN(f_parse) {
    Reader r;
    size_t n;
    LubeValue v = lube->nothing(), key, option;
    memset(&r, 0, sizeof r);
    r.vm = vm;
    r.start = lube->str_at(&argv[0], &n);
    if (!r.start) r.start = (const char *)lube->bytes(argv[0], &n);
    if (!r.start) return lube->error(vm, "json.parse() takes text or Bytes, not %s", lube->a_type(argv[0]));
    if (argc > 1) {
        if (lube->kind(argv[1]) != LUBE_OBJECT)
            return lube->error(vm, "json.parse()'s options are an object, as {comments: true}, not %s", lube->a_type(argv[1]));
        for (size_t at = 0; lube->object_next(argv[1], &at, &key, &option);) {
            const char *name = lube->str_at(&key, NULL);
            if (!name || strcmp(name, "comments"))
                return lube->error(vm, "json.parse() has no option '%s' (it has comments)", name ? name : "?");
            r.comments = lube->truthy(option);
        }
    }
    r.at = r.start;
    r.end = r.start + n;
    if (n >= 3 && !memcmp(r.at, "\xEF\xBB\xBF", 3)) r.at += 3;  /* (a byte order mark, as some editors write) */
    int ok = space(&r) && value(&r, &v);
    if (ok && (!space(&r) || (r.at < r.end && !bad(&r, "more text after the value")))) {
        lube->release(v);
        ok = 0;
    }
    free(r.text.p);
    for (int i = 0; i < KEYS; i++)
        if (r.has_key[i]) lube->release(r.keys[i]);
    if (r.has_null) lube->release(r.null);
    if (ok) return v;
    int line = 1, column = 1;
    for (const char *p = r.start; p < r.at; p++) {
        if (*p == '\n') line++, column = 1;
        else if ((*p & 0xC0) != 0x80) column++;  /* (in characters) */
    }
    return lube->error(vm, "json.parse(): line %d, column %d: %s%s", line, column, r.why, r.at == r.end ? " (the text ends here)" : "");
}

/* ---- writing ---- */

/* The Lists and objects being written, innermost first: for saying where a value is that can't be. */
typedef struct Place {
    const struct Place *in;
    const LubeValue *key;  /* or NULL: in a List, at `i` */
    size_t i;
} Place;

typedef struct {
    LubeVM *vm;
    Buf out;
    int indent, depth;
    LubeValue error;
} Writer;

static void write_place(Buf *b, const Place *p) {
    if (!p) return;
    write_place(b, p->in);
    size_t n = 0;
    const char *s = p->key ? lube->str_at(p->key, &n) : NULL;
    if (s) {
        if (b->n) buf_char(b, '.');
        buf_add(b, s, n);
        return;
    }
    char num[64];  /* a place in a List, or a Map's Number (or Bool) */
    lube->format_number(p->key ? lube->number(*p->key) : (double)p->i, num, sizeof num);
    buf_char(b, '[');
    buf_add(b, num, strlen(num));
    buf_char(b, ']');
}

static int refuse(Writer *w, const Place *at, const char *what, const char *why) {
    Buf b = {0};
    write_place(&b, at);
    buf_char(&b, 0);
    w->error = lube->error(w->vm, "json.stringify(): %s%s%s%s", what, why, at ? ", at " : "", b.p);
    free(b.p);
    return 0;
}

/* How many bytes the UTF-8 character at s is (s[0] >= 0x80), or 0 if it is none. */
static int utf8_at(const unsigned char *s, size_t n) {
    int len = s[0] >= 0xC2 && s[0] < 0xE0 ? 2 : (s[0] & 0xF0) == 0xE0 ? 3 : s[0] >= 0xF0 && s[0] < 0xF5 ? 4 : 0;
    if (!len || n < (size_t)len) return 0;
    for (int i = 1; i < len; i++)
        if ((s[i] & 0xC0) != 0x80) return 0;
    if ((s[0] == 0xE0 && s[1] < 0xA0) || (s[0] == 0xED && s[1] > 0x9F) || (s[0] == 0xF0 && s[1] < 0x90) || (s[0] == 0xF4 && s[1] > 0x8F)) return 0;
    return len;
}

static void write_text(Buf *b, const char *s, size_t n) {
    const char *end = s + n, *from = s;
    buf_char(b, '"');
    while (s < end) {
        while (end - s >= 8) {
            uint64_t w = load8(s);
            if (special(w) | (w & EACH(0x80))) break;
            s += 8;
        }
        if (s == end) break;
        unsigned char c = (unsigned char)*s;
        if (c >= 0x20 && c < 0x80 && c != '"' && c != '\\') {
            s++;
            continue;
        }
        int len = c >= 0x80 ? utf8_at((const unsigned char *)s, (size_t)(end - s)) : 0;
        if (len) {
            s += len;
            continue;
        }
        buf_add(b, from, (size_t)(s - from));
        from = ++s;
        char esc[8] = {'\\', (char)c, 0};
        size_t k = 2;
        switch (c) {
        case '"':
        case '\\': break;
        case '\b': esc[1] = 'b'; break;
        case '\f': esc[1] = 'f'; break;
        case '\n': esc[1] = 'n'; break;
        case '\r': esc[1] = 'r'; break;
        case '\t': esc[1] = 't'; break;
        default:  /* another control character; or a byte that is no character, which JSON can't hold */
            k = (size_t)(c < 0x20 ? snprintf(esc, sizeof esc, "\\u%04x", c) : snprintf(esc, sizeof esc, "\xEF\xBF\xBD"));
        }
        buf_add(b, esc, k);
    }
    buf_add(b, from, (size_t)(end - from));
    buf_char(b, '"');
}

static void write_digits(Buf *b, uint64_t x, int minus) {
    char d[24], *p = d + sizeof d;
    do *--p = (char)('0' + x % 10);
    while (x /= 10);
    if (minus) *--p = '-';
    buf_add(b, p, (size_t)(d + sizeof d - p));
}

static int write_number(Writer *w, LubeValue v, const Place *at) {
    int kind = lube->int_kind(v);
    int64_t s;
    uint64_t u;
    if (kind >= 4 && lube->uint64(v, &u)) {
        write_digits(&w->out, u, 0);
        return 1;
    }
    if (kind >= 0 && lube->int64(v, &s)) {
        write_digits(&w->out, s < 0 ? 0 - (uint64_t)s : (uint64_t)s, s < 0);
        return 1;
    }
    double d = lube->number(v);
    if (d > -1e15 && d < 1e15 && d == (double)(int64_t)d) {
        s = (int64_t)d;
        write_digits(&w->out, s < 0 ? 0 - (uint64_t)s : (uint64_t)s, s < 0);
        return 1;
    }
    if (isnan(d) || isinf(d)) return refuse(w, at, isnan(d) ? "NaN" : "INF", " is no number in JSON");
    char num[64];
    lube->format_number(d, num, sizeof num);
    buf_add(&w->out, num, strlen(num));
    return 1;
}

/* A new line, as deep as we are, when the text is laid out for people. */
static void new_line(Writer *w) {
    if (!w->indent) return;
    size_t n = (size_t)w->indent * (size_t)w->depth;
    char *p = buf_room(&w->out, n + 1);
    *p = '\n';
    memset(p + 1, ' ', n);
    w->out.n += n + 1;
}

static int write_value(Writer *w, const LubeValue *v, const Place *in) {
    size_t n;
    const char *s;
    switch (lube->kind(*v)) {
    case LUBE_STR:
        s = lube->str_at(v, &n);
        write_text(&w->out, s, n);
        return 1;
    case LUBE_NUMBER: return write_number(w, *v, in);
    case LUBE_BOOL:
        if (lube->truthy(*v)) buf_add(&w->out, "true", 4);
        else buf_add(&w->out, "false", 5);
        return 1;
    case LUBE_LIST: {
        const LubeValue *items = lube->list_items(*v, &n);
        Place at = {in, NULL, 0};
        if (w->depth == MAX_DEPTH) return refuse(w, NULL, "Lists and objects more than 500 deep", "");
        buf_char(&w->out, '[');
        w->depth++;
        for (; at.i < n; at.i++) {
            if (at.i) buf_char(&w->out, ',');
            new_line(w);
            if (!write_value(w, &items[at.i], &at)) return 0;
        }
        w->depth--;
        if (n) new_line(w);
        buf_char(&w->out, ']');
        return 1;
    }
    case LUBE_OBJECT: {
        LubeValue key, x;
        Place at = {in, &key, 0};
        if (w->depth == MAX_DEPTH) return refuse(w, NULL, "Lists and objects more than 500 deep", "");
        buf_char(&w->out, '{');
        w->depth++;
        for (size_t next = 0; lube->object_next(*v, &next, &key, &x); at.i++) {
            if (at.i) buf_char(&w->out, ',');
            new_line(w);
            int kind = lube->kind(key);
            if (kind == LUBE_STR) {
                s = lube->str_at(&key, &n);
                write_text(&w->out, s, n);
            } else if (kind == LUBE_NUMBER || kind == LUBE_BOOL) {  /* (JSON's keys are text) */
                buf_char(&w->out, '"');
                if (!write_value(w, &key, in)) return 0;
                buf_char(&w->out, '"');
            } else {
                return refuse(w, in, lube->a_type(key), " can't be a key in JSON");
            }
            buf_char(&w->out, ':');
            if (w->indent) buf_char(&w->out, ' ');
            if (!write_value(w, &x, &at)) return 0;
        }
        w->depth--;
        if (at.i) new_line(w);
        buf_char(&w->out, '}');
        return 1;
    }
    default:
        if (lube->foreign(*v, NullType)) {
            buf_add(&w->out, "null", 4);
            return 1;
        }
        return refuse(w, in, lube->a_type(*v), " can't be written as JSON");
    }
}

/* stringify(value, indent?): indent is how many spaces a level is set in by, each thing on a line of its own */
FN(f_stringify) {
    Writer w;
    memset(&w, 0, sizeof w);
    w.vm = vm;
    if (argc > 1) {
        double d = lube->kind(argv[1]) == LUBE_NUMBER ? lube->number(argv[1]) : -1;
        if (!(d >= 0 && d <= 16 && d == floor(d))) return lube->error(vm, "json.stringify()'s indent is a whole number of spaces, 0 to 16");
        w.indent = (int)d;
    }
    LubeValue v = write_value(&w, &argv[0], NULL) ? lube->new_str(vm, w.out.p, w.out.n) : w.error;
    free(w.out.p);
    return v;
}

LUBE_PLUGIN(json) {
    lube = api;
    NullType = lube->type(plugin, "Null", 0, NULL, null_describe);
    lube->op(NullType, "==", op_null_eq);
    lube->shareable(NullType, null_share, null_retain, null_unshare, null_attach);
    lube->function(plugin, "null", f_null, 0, 0);
    lube->function(plugin, "parse", f_parse, 1, 2);
    lube->function(plugin, "stringify", f_stringify, 1, 2);
    return LUBE_PLUGIN_API;
}
