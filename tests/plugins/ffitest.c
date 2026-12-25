/*
 * ffitest.c - tiny C shared library for exercising every ABI trampoline,
 * argument marshaling path, and return type in src/plugins/ffi.c.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef _WIN32
#define EXPORT __declspec(dllexport)
#else
#define EXPORT
#endif

static uintptr_t sink_u = 0;
static double sink_d = 0.0;
static float sink_f = 0.0f;

EXPORT int ffitest_var = 4242;

/* Pure GP (0..8 args) */
EXPORT uintptr_t gp0(void) { return 100 + sink_u; }
EXPORT uintptr_t gp1(uintptr_t a) { return a + 1; }
EXPORT uintptr_t gp2(uintptr_t a, uintptr_t b) { return a + b; }
EXPORT uintptr_t gp3(uintptr_t a, uintptr_t b, uintptr_t c) { return a + b + c; }
EXPORT uintptr_t gp4(uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d) { return a + b + c + d; }
EXPORT uintptr_t gp5(uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d, uintptr_t e) { return a + b + c + d + e; }
EXPORT uintptr_t gp6(uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d, uintptr_t e, uintptr_t f) { return a + b + c + d + e + f; }
EXPORT uintptr_t gp7(uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d, uintptr_t e, uintptr_t f, uintptr_t g) { return a + b + c + d + e + f + g; }
EXPORT uintptr_t gp8(uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d, uintptr_t e, uintptr_t f, uintptr_t g, uintptr_t h) { return a + b + c + d + e + f + g + h; }

EXPORT void gpv0(void) { sink_u = 10; }
EXPORT void gpv1(uintptr_t a) { sink_u = a; }
EXPORT void gpv2(uintptr_t a, uintptr_t b) { sink_u = a + b; }
EXPORT void gpv3(uintptr_t a, uintptr_t b, uintptr_t c) { sink_u = a + b + c; }
EXPORT void gpv4(uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d) { sink_u = a + b + c + d; }
EXPORT void gpv5(uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d, uintptr_t e) { sink_u = a + b + c + d + e; }
EXPORT void gpv6(uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d, uintptr_t e, uintptr_t f) { sink_u = a + b + c + d + e + f; }
EXPORT void gpv7(uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d, uintptr_t e, uintptr_t f, uintptr_t g) { sink_u = a + b + c + d + e + f + g; }
EXPORT void gpv8(uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d, uintptr_t e, uintptr_t f, uintptr_t g, uintptr_t h) { sink_u = a + b + c + d + e + f + g + h; }

EXPORT double gpd0(void) { return 2.5; }
EXPORT float gpf0(void) { return 1.25f; }

/* Typed returns & pointer/cstr helpers */
EXPORT uintptr_t ret_bool(uintptr_t v) { return v ? 1 : 0; }
EXPORT uintptr_t ret_i8(void) { return (uintptr_t)(int8_t)-12; }
EXPORT uintptr_t ret_u8(void) { return 250; }
EXPORT uintptr_t ret_i16(void) { return (uintptr_t)(int16_t)-1234; }
EXPORT uintptr_t ret_u16(void) { return 60000; }
EXPORT uintptr_t ret_u32(void) { return 0xdeadbeefU; }
EXPORT uintptr_t ret_i64(void) { return (uintptr_t)(int64_t)-9999999LL; }
EXPORT const void *ret_ptr(const void *p) { return p; }
EXPORT const char *ret_cstr(int which) { return which ? "hello-ffi" : NULL; }
EXPORT uintptr_t read_first_byte(const unsigned char *p) { return p ? p[0] : 999; }
EXPORT uintptr_t cstr_len_or_zero(const char *s) { return s ? strlen(s) : 0; }

/* Pure f64 (1..6 args) */
EXPORT double d1(double a) { return a * 2.0 + sink_d * 0.0; }
EXPORT double d2(double a, double b) { return a + b; }
EXPORT double d3(double a, double b, double c) { return a + b + c; }
EXPORT double d4(double a, double b, double c, double d) { return a + b + c + d; }
EXPORT double d5(double a, double b, double c, double d, double e) { return a + b + c + d + e; }
EXPORT double d6(double a, double b, double c, double d, double e, double f) { return a + b + c + d + e + f; }
EXPORT void dv1(double a) { sink_d = a; }
EXPORT void dv2(double a, double b) { sink_d = a + b; }
EXPORT void dv3(double a, double b, double c) { sink_d = a + b + c; }
EXPORT void dv4(double a, double b, double c, double d) { sink_d = a + b + c + d; }
EXPORT uintptr_t dgp1(double a) { return (uintptr_t)(int)a; }
EXPORT float df1(double a) { return (float)a; }

/* Pure f32 (1..4 args) */
EXPORT float f1(float a) { return a * 2.0f + sink_f * 0.0f; }
EXPORT float f2(float a, float b) { return a + b; }
EXPORT float f3(float a, float b, float c) { return a + b + c; }
EXPORT float f4(float a, float b, float c, float d) { return a + b + c + d; }
EXPORT void fv1(float a) { sink_f = a; }
EXPORT void fv2(float a, float b) { sink_f = a + b; }
EXPORT double fd1(float a) { return (double)a; }
EXPORT uintptr_t fgp1(float a) { return (uintptr_t)(int)a; }

/* Mixed GP/f64 (n=2 masks 1..2, n=3 masks 1..6) */
EXPORT double m2_1d(double a, uintptr_t b) { return a + (double)b; }
EXPORT double m2_2d(uintptr_t a, double b) { return (double)a + b; }
EXPORT uintptr_t m2_1g(double a, uintptr_t b) { return (uintptr_t)a + b; }
EXPORT uintptr_t m2_2g(uintptr_t a, double b) { return a + (uintptr_t)b; }
EXPORT void m2_1v(double a, uintptr_t b) { sink_d = a + (double)b; }
EXPORT void m2_2v(uintptr_t a, double b) { sink_d = (double)a + b; }

EXPORT double m3_1d(double a, uintptr_t b, uintptr_t c) { return a + (double)(b + c); }
EXPORT double m3_2d(uintptr_t a, double b, uintptr_t c) { return (double)(a + c) + b; }
EXPORT double m3_3d(double a, double b, uintptr_t c) { return a + b + (double)c; }
EXPORT double m3_4d(uintptr_t a, uintptr_t b, double c) { return (double)(a + b) + c; }
EXPORT double m3_5d(double a, uintptr_t b, double c) { return a + (double)b + c; }
EXPORT double m3_6d(uintptr_t a, double b, double c) { return (double)a + b + c; }

EXPORT uintptr_t m3_1g(double a, uintptr_t b, uintptr_t c) { return (uintptr_t)a + b + c; }
EXPORT uintptr_t m3_2g(uintptr_t a, double b, uintptr_t c) { return a + (uintptr_t)b + c; }
EXPORT uintptr_t m3_3g(double a, double b, uintptr_t c) { return (uintptr_t)(a + b) + c; }
EXPORT uintptr_t m3_4g(uintptr_t a, uintptr_t b, double c) { return a + b + (uintptr_t)c; }
EXPORT uintptr_t m3_5g(double a, uintptr_t b, double c) { return (uintptr_t)(a + c) + b; }
EXPORT uintptr_t m3_6g(uintptr_t a, double b, double c) { return a + (uintptr_t)(b + c); }

EXPORT void m3_1v(double a, uintptr_t b, uintptr_t c) { sink_d = a + (double)(b + c); }
EXPORT void m3_2v(uintptr_t a, double b, uintptr_t c) { sink_d = (double)(a + c) + b; }
EXPORT void m3_3v(double a, double b, uintptr_t c) { sink_d = a + b + (double)c; }
EXPORT void m3_4v(uintptr_t a, uintptr_t b, double c) { sink_d = (double)(a + b) + c; }
EXPORT void m3_5v(double a, uintptr_t b, double c) { sink_d = a + (double)b + c; }
EXPORT void m3_6v(uintptr_t a, double b, double c) { sink_d = (double)a + b + c; }
