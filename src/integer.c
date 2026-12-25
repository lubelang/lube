/*
 * integer.c - sized integers: int8, int16, int32, int64 and their unsigned
 * uint8 ... uint64 counterparts.
 *
 * Rules, chosen so integers can never silently go wrong:
 *   - Converting a value that does not fit is an error: int8(300).
 *   - Arithmetic is checked: int32(2147483647) + 1 is an "overflow" error,
 *     not a wraparound. Every check happens *before* the C operation, so the
 *     interpreter never performs a signed overflow (undefined behaviour in C).
 *   - Two different integer types do not mix: int32 + int64 is an error;
 *     convert one explicitly. A plain whole number such as `x + 1` is taken
 *     as the integer's own type.
 *   - `/` on integers divides and rounds down; `%` takes the divisor's sign
 *     (the same rule as for plain numbers), so a == (a / b) * b + a % b.
 *   - Comparisons and == work across all number types by exact value.
 */
#include "lube.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static const char *NAMES[] = {"int8", "int16", "int32", "int64", "uint8", "uint16", "uint32", "uint64"};
static const int64_t SMIN[] = {INT8_MIN, INT16_MIN, INT32_MIN, INT64_MIN};
static const int64_t SMAX[] = {INT8_MAX, INT16_MAX, INT32_MAX, INT64_MAX};
static const uint64_t UMAX[] = {UINT8_MAX, UINT16_MAX, UINT32_MAX, UINT64_MAX};
/* bounds as doubles: [LO, HI) -- all exactly representable */
static const double LO[] = {-128.0, -32768.0, -2147483648.0, -9223372036854775808.0, 0, 0, 0, 0};
static const double HI[] = {128.0, 32768.0, 2147483648.0, 9223372036854775808.0,
                            256.0, 65536.0, 4294967296.0, 18446744073709551616.0};

const char *int_type_name(int kind) { return NAMES[kind]; }

void int_format(char *buf, size_t size, Value v) {
    if (IK_SIGNED(v.ikind)) snprintf(buf, size, "%lld", (long long)v.as.i);
    else snprintf(buf, size, "%llu", (unsigned long long)v.as.u);
}

static void range_text(char *buf, size_t size, int k) {
    if (IK_SIGNED(k)) snprintf(buf, size, "%lld to %lld", (long long)SMIN[k], (long long)SMAX[k]);
    else snprintf(buf, size, "0 to %llu", (unsigned long long)UMAX[k - IK_U8]);
}

/* A plain number for any numeric value (large int64/uint64 may round). */
double numeric_value(Value v) {
    if (IS_NUM(v)) return v.as.number;
    return IK_SIGNED(v.ikind) ? (double)v.as.i : (double)v.as.u;
}

/* Does the integer have an exactly equal double? (Used so that equal
 * numbers hash alike: 5 and int32(5) are the same map key.) */
int int_exact_double(Value v, double *out) {
    if (IK_SIGNED(v.ikind)) {
        double d = (double)v.as.i;
        if (d >= 9223372036854775808.0 || (int64_t)d != v.as.i) return 0;
        *out = d;
    } else {
        double d = (double)v.as.u;
        if (d >= 18446744073709551616.0 || (uint64_t)d != v.as.u) return 0;
        *out = d;
    }
    return 1;
}

/* Exact comparison of an integer with a double: -1, 0, 1, or 2 for NaN. */
static int compare_int_double(Value iv, double d) {
    if (d != d) return 2;
    double f = floor(d);
    if (IK_SIGNED(iv.ikind)) {
        if (d >= 9223372036854775808.0) return -1;
        if (d < -9223372036854775808.0) return 1;
        int64_t fi = (int64_t)f;  /* in range: checked above */
        if (iv.as.i != fi) return iv.as.i < fi ? -1 : 1;
    } else {
        if (d < 0) return 1;
        if (d >= 18446744073709551616.0) return -1;
        uint64_t fu = (uint64_t)f;
        if (iv.as.u != fu) return iv.as.u < fu ? -1 : 1;
    }
    return d > f ? -1 : 0;  /* equal whole parts: a fraction makes d larger */
}

/* Compares two numeric values exactly: -1, 0, 1, or 2 when unordered (NaN). */
int numeric_compare(Value a, Value b) {
    if (IS_NUM(a) && IS_NUM(b)) {
        double x = a.as.number, y = b.as.number;
        if (x != x || y != y) return 2;
        return x < y ? -1 : x > y;
    }
    if (IS_INT(a) && IS_NUM(b)) return compare_int_double(a, b.as.number);
    if (IS_NUM(a) && IS_INT(b)) {
        int c = compare_int_double(b, a.as.number);
        return c == 2 ? 2 : -c;
    }
    int sa = IK_SIGNED(a.ikind), sb = IK_SIGNED(b.ikind);
    if (sa && sb) return a.as.i < b.as.i ? -1 : a.as.i > b.as.i;
    if (!sa && !sb) return a.as.u < b.as.u ? -1 : a.as.u > b.as.u;
    if (sa) {
        if (a.as.i < 0) return -1;
        uint64_t x = (uint64_t)a.as.i;
        return x < b.as.u ? -1 : x > b.as.u;
    }
    if (b.as.i < 0) return 1;
    uint64_t y = (uint64_t)b.as.i;
    return a.as.u < y ? -1 : a.as.u > y;
}

static Value doesnt_fit(Interp *I, const char *what, int k) {
    char range[96];
    range_text(range, sizeof range, k);
    return lube_error(I, "%s does not fit in %s (%s)", what, NAMES[k], range);
}

/* A double to integer kind k. With truncate, the fraction is dropped;
 * without, a fraction is an error. Never converts an out-of-range double. */
static Value from_double(Interp *I, double d, int k, int truncate) {
    char text[64];
    if (d != d || d == HUGE_VAL || d == -HUGE_VAL) {
        format_number(text, sizeof text, d);
        return lube_error(I, "%s cannot be converted to %s", text, NAMES[k]);
    }
    if (truncate) {
        d = d < 0 ? ceil(d) : floor(d);
    } else if (d != floor(d)) {
        format_number(text, sizeof text, d);
        return lube_error(I, "%s is not a whole number, so it cannot be used as an %s (use num(x) for decimal math)",
                          text, NAMES[k]);
    }
    if (d < LO[k] || d >= HI[k]) {
        format_number(text, sizeof text, d);
        if (fabs(d) >= 9007199254740992.0) {  /* 2^53: plain numbers stop being exact */
            char range[96];
            range_text(range, sizeof range, k);
            return lube_error(I, "%s does not fit in %s (%s); note that plain numbers are exact only up to "
                                 "2^53, so write big values as a string, e.g. %s(\"9223372036854775807\")",
                              text, NAMES[k], range, NAMES[k]);
        }
        return doesnt_fit(I, text, k);
    }
    if (IK_SIGNED(k)) return SINT_VAL(k, (int64_t)d);
    return UINT_VAL(k, (uint64_t)d);
}

/* Like int_from_whole, but only reports success (1) or failure (0). */
int int_try_whole(double d, int kind, Value *out) {
    if (d != d || d != floor(d) || d < LO[kind] || d >= HI[kind]) return 0;
    *out = IK_SIGNED(kind) ? SINT_VAL(kind, (int64_t)d) : UINT_VAL(kind, (uint64_t)d);
    return 1;
}

/* A whole plain number as integer kind k (a fraction or out of range is an
 * error): how 5 becomes an int32 in int32 lists and arithmetic. */
Value int_from_whole(Interp *I, double d, int kind) { return from_double(I, d, kind, 0); }

/* Converts an integer to kind k, checking the range. */
static Value from_int(Interp *I, Value v, int k) {
    char text[64];
    int ok;
    if (IK_SIGNED(v.ikind)) {
        int64_t x = v.as.i;
        ok = IK_SIGNED(k) ? x >= SMIN[k] && x <= SMAX[k] : x >= 0 && (uint64_t)x <= UMAX[k - IK_U8];
        if (ok) return IK_SIGNED(k) ? SINT_VAL(k, x) : UINT_VAL(k, (uint64_t)x);
    } else {
        uint64_t x = v.as.u;
        ok = IK_SIGNED(k) ? x <= (uint64_t)SMAX[k] : x <= UMAX[k - IK_U8];
        if (ok) return IK_SIGNED(k) ? SINT_VAL(k, (int64_t)x) : UINT_VAL(k, x);
    }
    int_format(text, sizeof text, v);
    return doesnt_fit(I, text, k);
}

/* Parses "42", "-7", "0xff", "1_000" (surrounding spaces allowed). */
static Value from_string(Interp *I, ObjString *s, int k) {
    const char *p = s->chars, *end = s->chars + s->length;
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) p++;
    while (end > p && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\n' || end[-1] == '\r')) end--;
    int negative = 0;
    if (p < end && (*p == '-' || *p == '+')) negative = *p++ == '-';
    unsigned base = 10;
    if (end - p > 2 && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        base = 16;
        p += 2;
    }
    uint64_t mag = 0;
    int digits = 0, too_big = 0;
    for (; p < end; p++) {
        if (*p == '_' && digits > 0) continue;
        unsigned d;
        if (*p >= '0' && *p <= '9') d = (unsigned)(*p - '0');
        else if (base == 16 && *p >= 'a' && *p <= 'f') d = (unsigned)(*p - 'a' + 10);
        else if (base == 16 && *p >= 'A' && *p <= 'F') d = (unsigned)(*p - 'A' + 10);
        else return lube_error(I, "'%s' is not a whole number", s->chars);
        if (mag > (UINT64_MAX - d) / base) too_big = 1;
        else mag = mag * base + d;
        digits++;
    }
    if (digits == 0) return lube_error(I, "'%s' is not a whole number", s->chars);
    if (too_big) return doesnt_fit(I, s->chars, k);
    if (!negative) return from_int(I, UINT_VAL(IK_U64, mag), k);
    if (mag == 0) return from_int(I, SINT_VAL(IK_I64, 0), k);
    if (mag > (uint64_t)INT64_MAX + 1) return doesnt_fit(I, s->chars, k);
    int64_t x = mag == (uint64_t)INT64_MAX + 1 ? INT64_MIN : -(int64_t)mag;
    return from_int(I, SINT_VAL(IK_I64, x), k);
}

/* What int32(v) and friends do. */
Value int_convert(Interp *I, Value v, int k) {
    if (IS_INT(v)) return from_int(I, v, k);
    if (IS_NUM(v)) return from_double(I, v.as.number, k, 1);
    if (IS_BOOL(v)) return IK_SIGNED(k) ? SINT_VAL(k, v.as.boolean) : UINT_VAL(k, (uint64_t)v.as.boolean);
    if (IS_TEXT(v)) return from_string(I, text_of(v), k);
    return lube_error(I, "cannot convert %s to %s", a_type(v), NAMES[k]);
}

/* The operators that can overflow (% never does). */
static const char *op_text(int op) {
    switch (op) {
    case T_PLUS: return "+";
    case T_MINUS: return "-";
    case T_STAR: return "*";
    case T_SLASH: return "/";
    default: return "**";  /* T_POW */
    }
}

static Value overflow(Interp *I, int k, Value a, int op, Value b) {
    char x[64], y[64], range[96];
    int_format(x, sizeof x, a);
    int_format(y, sizeof y, b);
    range_text(range, sizeof range, k);
    return lube_error(I, "%s overflow: %s %s %s is outside %s", NAMES[k], x, op_text(op), y, range);
}

/* --- signed, computed in int64 with every overflow checked first --- */

static int smul(int64_t a, int64_t b, int64_t *r) {  /* 0 = overflow */
    if (a == 0 || b == 0) { *r = 0; return 1; }
    if (a > 0) {
        if (b > 0 ? a > INT64_MAX / b : b < INT64_MIN / a) return 0;
    } else {
        if (b > 0 ? a < INT64_MIN / b : a < INT64_MAX / b) return 0;
    }
    *r = a * b;
    return 1;
}

static Value signed_op(Interp *I, int k, int op, Value va, Value vb) {
    int64_t a = va.as.i, b = vb.as.i, r = 0;
    int ok = 1;
    switch (op) {
    case T_PLUS:
        ok = !((b > 0 && a > INT64_MAX - b) || (b < 0 && a < INT64_MIN - b));
        if (ok) r = a + b;
        break;
    case T_MINUS:
        ok = !((b < 0 && a > INT64_MAX + b) || (b > 0 && a < INT64_MIN + b));
        if (ok) r = a - b;
        break;
    case T_STAR:
        ok = smul(a, b, &r);
        break;
    case T_SLASH:
        if (b == 0) return lube_error(I, "division by zero");
        if (a == INT64_MIN && b == -1) { ok = 0; break; }
        r = a / b;
        if (a % b != 0 && ((a < 0) != (b < 0))) r--;  /* round down */
        break;
    case T_PERCENT:
        if (b == 0) return lube_error(I, "modulo by zero");
        r = b == -1 ? 0 : a % b;  /* INT64_MIN % -1 is undefined in C */
        if (r != 0 && ((r < 0) != (b < 0))) r += b;
        break;
    default: {  /* T_POW: int_arith is only given arithmetic operators */
        if (b < 0) return lube_error(I, "an integer power needs a non-negative exponent (use num(x) for fractions)");
        /* square-and-multiply; if squaring the base no longer fits while
         * exponent bits remain, the final result cannot fit either */
        int64_t base = a, e = b;
        r = 1;
        while (e > 0 && ok) {
            if (e & 1) ok = smul(r, base, &r) && r >= SMIN[k] && r <= SMAX[k];
            e >>= 1;
            if (e > 0 && ok) ok = smul(base, base, &base) && base >= SMIN[k] && base <= SMAX[k];
        }
        break;
    }
    }
    if (!ok || r < SMIN[k] || r > SMAX[k]) return overflow(I, k, va, op, vb);
    return SINT_VAL(k, r);
}

/* --- unsigned, computed in uint64 with every overflow checked first --- */

static Value unsigned_op(Interp *I, int k, int op, Value va, Value vb) {
    uint64_t a = va.as.u, b = vb.as.u, r = 0, max = UMAX[k - IK_U8];
    int ok = 1;
    switch (op) {
    case T_PLUS:
        ok = a <= UINT64_MAX - b;
        if (ok) r = a + b;
        break;
    case T_MINUS:
        ok = a >= b;  /* below zero */
        if (ok) r = a - b;
        break;
    case T_STAR:
        ok = b == 0 || a <= UINT64_MAX / b;
        if (ok) r = a * b;
        break;
    case T_SLASH:
        if (b == 0) return lube_error(I, "division by zero");
        r = a / b;
        break;
    case T_PERCENT:
        if (b == 0) return lube_error(I, "modulo by zero");
        r = a % b;
        break;
    default: {  /* T_POW: int_arith is only given arithmetic operators */
        uint64_t base = a, e = b;
        r = 1;
        while (e > 0 && ok) {
            if (e & 1) {
                ok = base == 0 || r <= max / base;
                if (ok) r *= base;
            }
            e >>= 1;
            if (e > 0 && ok) {
                ok = base == 0 || base <= max / base;
                if (ok) base *= base;
            }
        }
        break;
    }
    }
    if (!ok || r > max) return overflow(I, k, va, op, vb);
    return UINT_VAL(k, r);
}

/* Arithmetic where at least one side is an integer. */
Value int_arith(Interp *I, int op, Value a, Value b) {
    int k;
    if (IS_INT(a) && IS_INT(b)) {
        if (a.ikind != b.ikind)
            return lube_error(I, "cannot mix %s and %s in arithmetic (convert one first, e.g. %s(x))", NAMES[a.ikind],
                              NAMES[b.ikind], NAMES[a.ikind]);
        k = a.ikind;
    } else {
        k = IS_INT(a) ? a.ikind : b.ikind;
        Value *plain = IS_INT(a) ? &b : &a;
        Value conv = from_double(I, plain->as.number, k, 0);
        if (IS_ERR(conv)) return conv;
        *plain = conv;
    }
    return IK_SIGNED(k) ? signed_op(I, k, op, a, b) : unsigned_op(I, k, op, a, b);
}

Value int_negate(Interp *I, Value v) {
    char text[64];
    int k = v.ikind;
    if (IK_SIGNED(k)) {
        if (v.as.i == SMIN[k]) {
            int_format(text, sizeof text, v);
            return lube_error(I, "%s overflow: -(%s) does not fit", NAMES[k], text);
        }
        return SINT_VAL(k, -v.as.i);
    }
    if (v.as.u == 0) return v;
    int_format(text, sizeof text, v);
    return lube_error(I, "cannot negate %s: a %s cannot be below zero", text, NAMES[k]);
}

Value int_abs(Interp *I, Value v) {
    if (IK_SIGNED(v.ikind) && v.as.i < 0) return int_negate(I, v);
    return v;
}

/* ======================================================================
 * Bitwise, wrapping and saturating operations (systems-level integer math)
 * ==================================================================== */

static const unsigned WIDTHS[] = {8, 16, 32, 64, 8, 16, 32, 64};
static const uint64_t UMASKS[] = {0xffULL, 0xffffULL, 0xffffffffULL, 0xffffffffffffffffULL,
                                  0xffULL, 0xffffULL, 0xffffffffULL, 0xffffffffffffffffULL};

static int64_t sign_extend(uint64_t u, int k) {
    u &= UMASKS[k];
    unsigned w = WIDTHS[k];
    if (w < 64 && (u & (1ULL << (w - 1)))) u |= ~UMASKS[k];
    int64_t s;
    memcpy(&s, &u, sizeof s);
    return s;
}

static Value from_bits(int k, uint64_t u) {
    u &= UMASKS[k];
    return IK_SIGNED(k) ? SINT_VAL(k, sign_extend(u, k)) : UINT_VAL(k, u);
}

static uint64_t to_bits(Value v) {
    uint64_t u;
    if (IK_SIGNED(v.ikind)) {
        memcpy(&u, &v.as.i, sizeof u);
        return u & UMASKS[v.ikind];
    }
    return v.as.u & UMASKS[v.ikind];
}

/* Extracts an exact whole int64 from a plain Number (within +/- 2^53). */
static int num_to_i64(Interp *I, Value v, const char *opname, int64_t *out) {
    double d = v.as.number;
    if (d != d || d == HUGE_VAL || d == -HUGE_VAL || d != floor(d) || fabs(d) > 9007199254740992.0) {
        lube_error(I, "%s requires whole integers (within +/- 2^53 for plain Numbers; use int64/uint64 for full 64-bit)", opname);
        return 0;
    }
    *out = (int64_t)d;
    return 1;
}

/* Extracts a shift/rotate count from any numeric value. */
static int shift_count(Interp *I, Value v, unsigned width, int allow_wrap, const char *opname, unsigned *out) {
    int64_t n = 0;
    if (IS_INT(v)) {
        if (IK_SIGNED(v.ikind)) {
            if (v.as.i < 0) {
                lube_error(I, "%s count cannot be negative", opname);
                return 0;
            }
            n = v.as.i;
        } else {
            if (!allow_wrap && v.as.u >= width) {
                lube_error(I, "%s count %llu is out of range for %u-bit integer (0..%u)", opname,
                           (unsigned long long)v.as.u, width, width - 1);
                return 0;
            }
            *out = (unsigned)(allow_wrap ? v.as.u % width : v.as.u);
            return 1;
        }
    } else if (IS_NUM(v)) {
        if (!num_to_i64(I, v, opname, &n)) return 0;
        if (n < 0) {
            lube_error(I, "%s count cannot be negative", opname);
            return 0;
        }
    } else {
        lube_error(I, "%s count must be a whole number, not %s", opname, a_type(v));
        return 0;
    }
    if (!allow_wrap && (uint64_t)n >= width) {
        lube_error(I, "%s count %lld is out of range for %u-bit integer (0..%u)", opname, (long long)n, width, width - 1);
        return 0;
    }
    *out = (unsigned)(allow_wrap ? (uint64_t)n % width : (uint64_t)n);
    return 1;
}

/* Unifies two numeric values into a common sized integer kind (k >= 0), or plain Numbers (k == -1). */
static int unify_bit_pair(Interp *I, Value *a, Value *b, const char *opname, int *out_k) {
    if (!IS_NUMERIC(*a) || !IS_NUMERIC(*b)) {
        lube_error(I, "%s expects integers, not %s and %s", opname, type_name(*a), type_name(*b));
        return 0;
    }
    if (IS_NUM(*a) && IS_NUM(*b)) {
        *out_k = -1;
        return 1;
    }
    int k;
    if (IS_INT(*a) && IS_INT(*b)) {
        if (a->ikind != b->ikind) {
            lube_error(I, "cannot mix %s and %s in %s (convert one first, e.g. %s(x))", NAMES[a->ikind], NAMES[b->ikind],
                       opname, NAMES[a->ikind]);
            return 0;
        }
        k = a->ikind;
    } else {
        k = IS_INT(*a) ? a->ikind : b->ikind;
        Value *plain = IS_INT(*a) ? b : a;
        Value conv = from_double(I, plain->as.number, k, 0);
        if (IS_ERR(conv)) return 0;
        *plain = conv;
    }
    *out_k = k;
    return 1;
}

Value int_bnot(Interp *I, Value v) {
    if (IS_INT(v)) return from_bits(v.ikind, ~to_bits(v));
    if (IS_NUM(v)) {
        int64_t x;
        if (!num_to_i64(I, v, "'~'", &x)) return ERR_VAL;
        uint64_t u;
        memcpy(&u, &x, sizeof u);
        u = ~u;
        memcpy(&x, &u, sizeof x);
        return NUM_VAL((double)x);
    }
    return lube_error(I, "cannot bitwise-invert %s", a_type(v));
}

Value int_bitwise(Interp *I, int op, Value a, Value b) {
    const char *opname = op == T_AMP ? "'&'" : op == T_CARET ? "'^'" : op == T_SHL ? "'<<'" : "'>>'";
    if (op == T_SHL || op == T_SHR) {
        if (!IS_NUMERIC(a) || !IS_NUMERIC(b))
            return lube_error(I, "unsupported operand types for %s: %s and %s", opname, type_name(a), type_name(b));
        if (IS_INT(a)) {
            int k = a.ikind;
            unsigned sh = 0, w = WIDTHS[k];
            if (!shift_count(I, b, w, 0, opname, &sh)) return ERR_VAL;
            uint64_t ua = to_bits(a);
            if (op == T_SHL) return from_bits(k, ua << sh);
            if (IK_SIGNED(k) && a.as.i < 0) {
                uint64_t fill = sh == 0 ? 0ULL : (~0ULL << (w - sh));
                return from_bits(k, (ua >> sh) | fill);
            }
            return from_bits(k, ua >> sh);
        }
        int64_t x;
        unsigned sh = 0;
        if (!num_to_i64(I, a, opname, &x) || !shift_count(I, b, 64, 0, opname, &sh)) return ERR_VAL;
        uint64_t ux;
        memcpy(&ux, &x, sizeof ux);
        uint64_t ur;
        if (op == T_SHL) {
            ur = ux << sh;
        } else if (x < 0) {
            uint64_t fill = sh == 0 ? 0ULL : (~0ULL << (64 - sh));
            ur = (ux >> sh) | fill;
        } else {
            ur = ux >> sh;
        }
        int64_t r;
        memcpy(&r, &ur, sizeof r);
        return NUM_VAL((double)r);
    }
    int k = -1;
    if (!unify_bit_pair(I, &a, &b, opname, &k)) return ERR_VAL;
    if (k < 0) {
        int64_t x, y, r;
        if (!num_to_i64(I, a, opname, &x) || !num_to_i64(I, b, opname, &y)) return ERR_VAL;
        uint64_t ux, uy, ur;
        memcpy(&ux, &x, sizeof ux);
        memcpy(&uy, &y, sizeof uy);
        ur = op == T_AMP ? (ux & uy) : (ux ^ uy);
        memcpy(&r, &ur, sizeof r);
        return NUM_VAL((double)r);
    }
    uint64_t ua = to_bits(a), ub = to_bits(b);
    return from_bits(k, op == T_AMP ? (ua & ub) : (ua ^ ub));
}

Value int_bor(Interp *I, Value a, Value b) {
    int k = -1;
    if (!unify_bit_pair(I, &a, &b, "bor()", &k)) return ERR_VAL;
    if (k < 0) {
        int64_t x, y, r;
        if (!num_to_i64(I, a, "bor()", &x) || !num_to_i64(I, b, "bor()", &y)) return ERR_VAL;
        uint64_t ux, uy, ur;
        memcpy(&ux, &x, sizeof ux);
        memcpy(&uy, &y, sizeof uy);
        ur = ux | uy;
        memcpy(&r, &ur, sizeof r);
        return NUM_VAL((double)r);
    }
    return from_bits(k, to_bits(a) | to_bits(b));
}

Value int_rotate(Interp *I, int left, Value a, Value b) {
    const char *name = left ? "rotl()" : "rotr()";
    if (!IS_INT(a)) return lube_error(I, "%s requires a sized integer (int8..uint64), got %s", name, a_type(a));
    int k = a.ikind;
    unsigned w = WIDTHS[k], sh = 0;
    if (!shift_count(I, b, w, 1, name, &sh)) return ERR_VAL;
    if (sh == 0) return a;
    uint64_t ua = to_bits(a);
    uint64_t r = left ? ((ua << sh) | (ua >> (w - sh))) : ((ua >> sh) | (ua << (w - sh)));
    return from_bits(k, r);
}

Value int_bitcount(Interp *I, int which, Value v) {
    static const char *const FNAMES[] = {"clz()", "ctz()", "popcount()", "bswap()"};
    unsigned w = 64;
    uint64_t u = 0;
    if (IS_INT(v)) {
        w = WIDTHS[v.ikind];
        u = to_bits(v);
    } else if (IS_NUM(v)) {
        if (which == 3) return lube_error(I, "bswap() requires a sized integer (int8..uint64), got Number");
        int64_t x;
        if (!num_to_i64(I, v, FNAMES[which], &x)) return ERR_VAL;
        memcpy(&u, &x, sizeof u);
    } else {
        return lube_error(I, "%s expects an integer, not %s", FNAMES[which], a_type(v));
    }
    if (which == 0) { /* clz */
        unsigned n = 0;
        for (unsigned i = w; i > 0; i--) {
            if (u & (1ULL << (i - 1))) break;
            n++;
        }
        return NUM_VAL((double)n);
    }
    if (which == 1) { /* ctz */
        unsigned n = 0;
        for (unsigned i = 0; i < w; i++) {
            if (u & (1ULL << i)) break;
            n++;
        }
        return NUM_VAL((double)n);
    }
    if (which == 2) { /* popcount */
        unsigned n = 0;
        for (uint64_t t = u; t; t &= t - 1) n++;
        return NUM_VAL((double)n);
    }
    /* bswap */
    uint64_t r = u;
    if (w == 16) {
        r = ((u & 0xffULL) << 8) | ((u >> 8) & 0xffULL);
    } else if (w == 32) {
        r = ((u & 0x000000ffULL) << 24) | ((u & 0x0000ff00ULL) << 8) |
            ((u & 0x00ff0000ULL) >> 8) | ((u & 0xff000000ULL) >> 24);
    } else if (w == 64) {
        r = ((u & 0x00000000000000ffULL) << 56) | ((u & 0x000000000000ff00ULL) << 40) |
            ((u & 0x0000000000ff0000ULL) << 24) | ((u & 0x00000000ff000000ULL) << 8) |
            ((u & 0x000000ff00000000ULL) >> 8)  | ((u & 0x0000ff0000000000ULL) >> 24) |
            ((u & 0x00ff000000000000ULL) >> 40) | ((u & 0xff00000000000000ULL) >> 56);
    }
    return from_bits(v.ikind, r);
}

Value int_wrap_op(Interp *I, int op, Value a, Value b) {
    const char *name = op == T_PLUS ? "wrapping_add()" : op == T_MINUS ? "wrapping_sub()" : "wrapping_mul()";
    int k = -1;
    if (!unify_bit_pair(I, &a, &b, name, &k)) return ERR_VAL;
    if (k < 0) return lube_error(I, "%s requires a sized integer (int8..uint64)", name);
    uint64_t ua = to_bits(a), ub = to_bits(b);
    uint64_t ur = op == T_PLUS ? (ua + ub) : op == T_MINUS ? (ua - ub) : (ua * ub);
    return from_bits(k, ur);
}

Value int_wrap_neg(Interp *I, Value v) {
    if (!IS_INT(v)) return lube_error(I, "wrapping_neg() requires a sized integer (int8..uint64), got %s", a_type(v));
    return from_bits(v.ikind, 0ULL - to_bits(v));
}

Value int_sat_op(Interp *I, int op, Value a, Value b) {
    const char *name = op == T_PLUS ? "saturating_add()" : op == T_MINUS ? "saturating_sub()" : "saturating_mul()";
    int k = -1;
    if (!unify_bit_pair(I, &a, &b, name, &k)) return ERR_VAL;
    if (k < 0) return lube_error(I, "%s requires a sized integer (int8..uint64)", name);
    if (IK_SIGNED(k)) {
        int64_t x = a.as.i, y = b.as.i, r = 0;
        if (op == T_PLUS) {
            if (y > 0 && x > INT64_MAX - y) r = SMAX[k];
            else if (y < 0 && x < INT64_MIN - y) r = SMIN[k];
            else r = x + y;
        } else if (op == T_MINUS) {
            if (y < 0 && x > INT64_MAX + y) r = SMAX[k];
            else if (y > 0 && x < INT64_MIN + y) r = SMIN[k];
            else r = x - y;
        } else {
            if (!smul(x, y, &r)) r = ((x < 0) == (y < 0)) ? SMAX[k] : SMIN[k];
        }
        if (r > SMAX[k]) r = SMAX[k];
        if (r < SMIN[k]) r = SMIN[k];
        return SINT_VAL(k, r);
    }
    uint64_t x = a.as.u, y = b.as.u, max = UMAX[k - IK_U8], r = 0;
    if (op == T_PLUS) r = x > max - y ? max : x + y;
    else if (op == T_MINUS) r = x < y ? 0 : x - y;
    else r = (y != 0 && x > max / y) ? max : x * y;
    return UINT_VAL(k, r);
}
