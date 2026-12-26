/*
 * gfx3d.c - the plugin gfx3d: 3D math, cameras, meshes, OBJ loading, and Z-buffered software 3D rendering.
 *
 *   - Vec3:     3D vector math (+, -, *, /, ==, !=, x/y/z, [0..2], dot, cross, length, normalize, lerp, reflect)
 *   - Mat4:     4x4 transforms (identity, translate, scale, rotate_x/y/z/axis, trs, look_at, perspective, ortho,
 *               *, [row, col], at, transpose, inverse, transform_point, transform_dir)
 *   - Camera:   perspective & orthographic cameras, look_at, orbit, FPS helpers, project & unproject
 *   - Mesh:     cube, plane, sphere, cylinder, custom Mesh(vertices, indices), Wavefront OBJ parse_obj & load_obj,
 *               bounds, compute_normals, transform, merge
 *   - Renderer: Z-buffered software 3D pipeline rendering directly onto gfx.Window and gfx.Image with 6-plane
 *               homogeneous frustum clipping, perspective-correct UV texturing (nearest & bilinear, repeat & clamp),
 *               directional & point lighting (Gouraud, flat, unlit, wireframe), backface culling, fog, alpha
 *               blending, and 3D frustum-clipped depth-tested line drawing.
 */
#if !defined(_WIN32) && !defined(__APPLE__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "gfx_api.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define FN(name) static LubeValue name(LubeVM *vm, int argc, const LubeValue *argv)

static const LubeAPI *lube;
static const LubeGfxAPI *gfx_api;
static LubeType *Vec3Type;
static LubeType *Mat4Type;
static LubeType *CameraType;
static LubeType *MeshType;
static LubeType *RendererType;

/* ======================================================================
 * Core 3D Math (V3, M4)
 * ==================================================================== */

typedef struct {
    double x, y, z;
} V3;

/* Column-major 4x4 matrix: element at (row, col) is m[col * 4 + row]. */
typedef struct {
    double m[16];
} M4;

static V3 v3(double x, double y, double z) {
    V3 r;
    r.x = x;
    r.y = y;
    r.z = z;
    return r;
}

static V3 v3_add(V3 a, V3 b) { return v3(a.x + b.x, a.y + b.y, a.z + b.z); }
static V3 v3_sub(V3 a, V3 b) { return v3(a.x - b.x, a.y - b.y, a.z - b.z); }
static V3 v3_scale(V3 a, double s) { return v3(a.x * s, a.y * s, a.z * s); }
static double v3_dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

static V3 v3_cross(V3 a, V3 b) {
    return v3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
}

static double v3_len(V3 a) { return sqrt(v3_dot(a, a)); }

static V3 v3_norm(V3 a) {
    double d = v3_len(a);
    return d > 1e-18 ? v3_scale(a, 1.0 / d) : v3(0.0, 0.0, 0.0);
}

static M4 m4_identity(void) {
    M4 r;
    memset(&r, 0, sizeof r);
    r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1.0;
    return r;
}

static M4 m4_mul(M4 a, M4 b) {
    M4 r;
    for (int col = 0; col < 4; col++) {
        for (int row = 0; row < 4; row++) {
            r.m[col * 4 + row] = a.m[0 * 4 + row] * b.m[col * 4 + 0] +
                                 a.m[1 * 4 + row] * b.m[col * 4 + 1] +
                                 a.m[2 * 4 + row] * b.m[col * 4 + 2] +
                                 a.m[3 * 4 + row] * b.m[col * 4 + 3];
        }
    }
    return r;
}

static void m4_mul_vec4(const M4 *m, double x, double y, double z, double w,
                        double *ox, double *oy, double *oz, double *ow) {
    *ox = m->m[0] * x + m->m[4] * y + m->m[8] * z + m->m[12] * w;
    *oy = m->m[1] * x + m->m[5] * y + m->m[9] * z + m->m[13] * w;
    *oz = m->m[2] * x + m->m[6] * y + m->m[10] * z + m->m[14] * w;
    *ow = m->m[3] * x + m->m[7] * y + m->m[11] * z + m->m[15] * w;
}

static V3 m4_transform_point(const M4 *m, V3 p) {
    double x, y, z, w;
    m4_mul_vec4(m, p.x, p.y, p.z, 1.0, &x, &y, &z, &w);
    if (fabs(w) > 1e-18 && w != 1.0) {
        double iw = 1.0 / w;
        return v3(x * iw, y * iw, z * iw);
    }
    return v3(x, y, z);
}

static V3 m4_transform_dir(const M4 *m, V3 d) {
    return v3(m->m[0] * d.x + m->m[4] * d.y + m->m[8] * d.z,
              m->m[1] * d.x + m->m[5] * d.y + m->m[9] * d.z,
              m->m[2] * d.x + m->m[6] * d.y + m->m[10] * d.z);
}

static M4 m4_translate(double x, double y, double z) {
    M4 r = m4_identity();
    r.m[12] = x;
    r.m[13] = y;
    r.m[14] = z;
    return r;
}

static M4 m4_scale(double x, double y, double z) {
    M4 r = m4_identity();
    r.m[0] = x;
    r.m[5] = y;
    r.m[10] = z;
    return r;
}

static M4 m4_rot_x(double a) {
    M4 r = m4_identity();
    double c = cos(a), s = sin(a);
    r.m[5] = c;
    r.m[6] = s;
    r.m[9] = -s;
    r.m[10] = c;
    return r;
}

static M4 m4_rot_y(double a) {
    M4 r = m4_identity();
    double c = cos(a), s = sin(a);
    r.m[0] = c;
    r.m[2] = -s;
    r.m[8] = s;
    r.m[10] = c;
    return r;
}

static M4 m4_rot_z(double a) {
    M4 r = m4_identity();
    double c = cos(a), s = sin(a);
    r.m[0] = c;
    r.m[1] = s;
    r.m[4] = -s;
    r.m[5] = c;
    return r;
}

static M4 m4_rot_axis(V3 axis, double a) {
    M4 r = m4_identity();
    double c = cos(a), s = sin(a), t = 1.0 - c;
    double x = axis.x, y = axis.y, z = axis.z;
    r.m[0] = t * x * x + c;
    r.m[1] = t * x * y + s * z;
    r.m[2] = t * x * z - s * y;
    r.m[4] = t * x * y - s * z;
    r.m[5] = t * y * y + c;
    r.m[6] = t * y * z + s * x;
    r.m[8] = t * x * z + s * y;
    r.m[9] = t * y * z - s * x;
    r.m[10] = t * z * z + c;
    return r;
}

static M4 m4_look_at(V3 eye, V3 target, V3 up) {
    V3 f = v3_norm(v3_sub(target, eye));
    if (v3_dot(f, f) < 0.5) f = v3(0.0, 0.0, -1.0);
    V3 s = v3_cross(f, up);
    if (v3_dot(s, s) < 1e-18) {
        V3 alt = fabs(f.y) < 0.9 ? v3(0.0, 1.0, 0.0) : v3(1.0, 0.0, 0.0);
        s = v3_cross(f, alt);
    }
    s = v3_norm(s);
    V3 u = v3_cross(s, f);
    M4 r = m4_identity();
    r.m[0] = s.x;
    r.m[4] = s.y;
    r.m[8] = s.z;
    r.m[12] = -v3_dot(s, eye);
    r.m[1] = u.x;
    r.m[5] = u.y;
    r.m[9] = u.z;
    r.m[13] = -v3_dot(u, eye);
    r.m[2] = -f.x;
    r.m[6] = -f.y;
    r.m[10] = -f.z;
    r.m[14] = v3_dot(f, eye);
    return r;
}

static M4 m4_perspective(double fov_y, double aspect, double near_z, double far_z) {
    M4 r;
    memset(&r, 0, sizeof r);
    double f = 1.0 / tan(fov_y * 0.5);
    double nf = 1.0 / (near_z - far_z);
    r.m[0] = f / aspect;
    r.m[5] = f;
    r.m[10] = (far_z + near_z) * nf;
    r.m[11] = -1.0;
    r.m[14] = (2.0 * far_z * near_z) * nf;
    return r;
}

static M4 m4_ortho(double left, double right, double bottom, double top, double near_z, double far_z) {
    M4 r = m4_identity();
    double rl = 1.0 / (right - left);
    double tb = 1.0 / (top - bottom);
    double fn = 1.0 / (far_z - near_z);
    r.m[0] = 2.0 * rl;
    r.m[5] = 2.0 * tb;
    r.m[10] = -2.0 * fn;
    r.m[12] = -(right + left) * rl;
    r.m[13] = -(top + bottom) * tb;
    r.m[14] = -(far_z + near_z) * fn;
    return r;
}

static M4 m4_transpose(const M4 *a) {
    M4 r;
    for (int col = 0; col < 4; col++)
        for (int row = 0; row < 4; row++)
            r.m[col * 4 + row] = a->m[row * 4 + col];
    return r;
}

static int m4_invert(const M4 *in, M4 *out) {
    const double *m = in->m;
    double inv[16];
    inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] +
             m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] -
             m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] +
             m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] -
              m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] -
             m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] +
             m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] -
             m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] +
              m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] +
             m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] -
             m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] +
              m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] -
              m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] -
             m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] +
             m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] -
              m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] +
              m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    double det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    if (!(fabs(det) > 1e-15)) return 0;
    double idet = 1.0 / det;
    for (int i = 0; i < 16; i++) out->m[i] = inv[i] * idet;
    return 1;
}

/* ======================================================================
 * Value Extraction & Construction Helpers
 * ==================================================================== */

static LubeValue make_vec3(LubeVM *vm, V3 v) {
    void *data;
    LubeValue out = lube->new_foreign(vm, Vec3Type, &data);
    *(V3 *)data = v;
    return out;
}

static LubeValue make_mat4(LubeVM *vm, M4 m) {
    void *data;
    LubeValue out = lube->new_foreign(vm, Mat4Type, &data);
    *(M4 *)data = m;
    return out;
}

static int get_num(LubeVM *vm, LubeValue v, const char *what, double *out, LubeValue *err) {
    if (lube->kind(v) != LUBE_NUMBER) {
        *err = lube->error(vm, "%s expects a Number, got %s", what, lube->type_name(v));
        return 0;
    }
    *out = lube->number(v);
    return 1;
}

static int get_vec3(LubeVM *vm, LubeValue v, const char *what, V3 *out, LubeValue *err) {
    const V3 *p = (const V3 *)lube->foreign(v, Vec3Type);
    if (p) {
        *out = *p;
        return 1;
    }
    if (lube->kind(v) == LUBE_LIST && lube->list_len(v) == 3) {
        double x, y, z;
        if (!get_num(vm, lube->list_get(v, 0), what, &x, err) ||
            !get_num(vm, lube->list_get(v, 1), what, &y, err) ||
            !get_num(vm, lube->list_get(v, 2), what, &z, err))
            return 0;
        *out = v3(x, y, z);
        return 1;
    }
    *err = lube->error(vm, "%s expects a Vec3 or [x, y, z] list, got %s", what, lube->type_name(v));
    return 0;
}

static int get_color(LubeVM *vm, LubeValue v, const char *what, uint32_t *out, LubeValue *err) {
    double d = lube->kind(v) == LUBE_NUMBER ? lube->number(v) : -1.0;
    if (d >= 0.0 && d <= 4294967295.0 && d == floor(d)) {
        *out = (uint32_t)d;
        return 1;
    }
    *err = lube->error(vm, "%s expects a color Number from gfx.rgb/rgba/color, got %s", what, lube->type_name(v));
    return 0;
}

/* ======================================================================
 * Vec3 Type
 * ==================================================================== */

static int vec3_describe(const void *data, char *buf, size_t size) {
    const V3 *v = (const V3 *)data;
    return snprintf(buf, size, "Vec3(%.6g, %.6g, %.6g)", v->x, v->y, v->z);
}

FN(f_vec3) {
    LubeValue err;
    if (argc == 0) return make_vec3(vm, v3(0.0, 0.0, 0.0));
    if (argc == 1) {
        if (lube->kind(argv[0]) == LUBE_NUMBER) {
            double s = lube->number(argv[0]);
            return make_vec3(vm, v3(s, s, s));
        }
        V3 v;
        if (!get_vec3(vm, argv[0], "Vec3()", &v, &err)) return err;
        return make_vec3(vm, v);
    }
    if (argc == 3) {
        double x, y, z;
        if (!get_num(vm, argv[0], "Vec3()", &x, &err) ||
            !get_num(vm, argv[1], "Vec3()", &y, &err) ||
            !get_num(vm, argv[2], "Vec3()", &z, &err))
            return err;
        return make_vec3(vm, v3(x, y, z));
    }
    return lube->error(vm, "Vec3() expects 0, 1, or 3 arguments, got %d", argc);
}

FN(p_vec3_x) { (void)argc; return lube->number_value(((const V3 *)lube->foreign(argv[0], Vec3Type))->x); }
FN(p_vec3_y) { (void)argc; return lube->number_value(((const V3 *)lube->foreign(argv[0], Vec3Type))->y); }
FN(p_vec3_z) { (void)argc; return lube->number_value(((const V3 *)lube->foreign(argv[0], Vec3Type))->z); }

FN(op_vec3_len) {
    (void)vm;
    (void)argc;
    (void)argv;
    return lube->number_value(3.0);
}

FN(op_vec3_idx) {
    if (argc != 2 || lube->kind(argv[1]) != LUBE_NUMBER)
        return lube->error(vm, "Vec3 index must be 0, 1, or 2");
    double d = lube->number(argv[1]);
    if (d != floor(d) || d < 0.0 || d > 2.0)
        return lube->error(vm, "Vec3 index out of range (expected 0..2)");
    const V3 *v = (const V3 *)lube->foreign(argv[0], Vec3Type);
    int i = (int)d;
    return lube->number_value(i == 0 ? v->x : i == 1 ? v->y : v->z);
}

FN(op_vec3_add) {
    (void)argc;
    V3 a, b;
    LubeValue err;
    if (!get_vec3(vm, argv[0], "Vec3 +", &a, &err) || !get_vec3(vm, argv[1], "Vec3 +", &b, &err)) return err;
    return make_vec3(vm, v3_add(a, b));
}

FN(op_vec3_sub) {
    (void)argc;
    V3 a, b;
    LubeValue err;
    if (!get_vec3(vm, argv[0], "Vec3 -", &a, &err) || !get_vec3(vm, argv[1], "Vec3 -", &b, &err)) return err;
    return make_vec3(vm, v3_sub(a, b));
}

FN(op_vec3_neg) {
    (void)argc;
    const V3 *a = (const V3 *)lube->foreign(argv[0], Vec3Type);
    return make_vec3(vm, v3(-a->x, -a->y, -a->z));
}

FN(op_vec3_mul) {
    (void)argc;
    const V3 *a = (const V3 *)lube->foreign(argv[0], Vec3Type);
    const V3 *b = (const V3 *)lube->foreign(argv[1], Vec3Type);
    if (a && b) return make_vec3(vm, v3(a->x * b->x, a->y * b->y, a->z * b->z));
    if (a && lube->kind(argv[1]) == LUBE_NUMBER) return make_vec3(vm, v3_scale(*a, lube->number(argv[1])));
    if (b && lube->kind(argv[0]) == LUBE_NUMBER) return make_vec3(vm, v3_scale(*b, lube->number(argv[0])));
    return lube->error(vm, "Vec3 * expects a Number or Vec3");
}

FN(op_vec3_div) {
    (void)argc;
    const V3 *a = (const V3 *)lube->foreign(argv[0], Vec3Type);
    if (!a || lube->kind(argv[1]) != LUBE_NUMBER)
        return lube->error(vm, "Vec3 / expects Vec3 / Number");
    double s = lube->number(argv[1]);
    if (s == 0.0) return lube->error(vm, "Vec3 /: division by zero");
    return make_vec3(vm, v3_scale(*a, 1.0 / s));
}

FN(op_vec3_eq) {
    (void)vm;
    (void)argc;
    const V3 *a = (const V3 *)lube->foreign(argv[0], Vec3Type);
    const V3 *b = (const V3 *)lube->foreign(argv[1], Vec3Type);
    return lube->boolean(a && b && a->x == b->x && a->y == b->y && a->z == b->z);
}

FN(op_vec3_ne) {
    (void)vm;
    (void)argc;
    const V3 *a = (const V3 *)lube->foreign(argv[0], Vec3Type);
    const V3 *b = (const V3 *)lube->foreign(argv[1], Vec3Type);
    return lube->boolean(!(a && b && a->x == b->x && a->y == b->y && a->z == b->z));
}

FN(m_vec3_dot) {
    (void)argc;
    const V3 *a = (const V3 *)lube->foreign(argv[0], Vec3Type);
    V3 b;
    LubeValue err;
    if (!get_vec3(vm, argv[1], "Vec3.dot()", &b, &err)) return err;
    return lube->number_value(v3_dot(*a, b));
}

FN(m_vec3_cross) {
    (void)argc;
    const V3 *a = (const V3 *)lube->foreign(argv[0], Vec3Type);
    V3 b;
    LubeValue err;
    if (!get_vec3(vm, argv[1], "Vec3.cross()", &b, &err)) return err;
    return make_vec3(vm, v3_cross(*a, b));
}

FN(m_vec3_len_sq) {
    (void)vm;
    (void)argc;
    const V3 *a = (const V3 *)lube->foreign(argv[0], Vec3Type);
    return lube->number_value(v3_dot(*a, *a));
}

FN(m_vec3_len) {
    (void)vm;
    (void)argc;
    const V3 *a = (const V3 *)lube->foreign(argv[0], Vec3Type);
    return lube->number_value(v3_len(*a));
}

FN(m_vec3_norm) {
    (void)argc;
    const V3 *a = (const V3 *)lube->foreign(argv[0], Vec3Type);
    return make_vec3(vm, v3_norm(*a));
}

FN(m_vec3_dist) {
    (void)argc;
    const V3 *a = (const V3 *)lube->foreign(argv[0], Vec3Type);
    V3 b;
    LubeValue err;
    if (!get_vec3(vm, argv[1], "Vec3.distance()", &b, &err)) return err;
    return lube->number_value(v3_len(v3_sub(*a, b)));
}

FN(m_vec3_lerp) {
    (void)argc;
    const V3 *a = (const V3 *)lube->foreign(argv[0], Vec3Type);
    V3 b;
    double t;
    LubeValue err;
    if (!get_vec3(vm, argv[1], "Vec3.lerp()", &b, &err) ||
        !get_num(vm, argv[2], "Vec3.lerp()", &t, &err))
        return err;
    return make_vec3(vm, v3(a->x + (b.x - a->x) * t, a->y + (b.y - a->y) * t, a->z + (b.z - a->z) * t));
}

FN(m_vec3_reflect) {
    (void)argc;
    const V3 *a = (const V3 *)lube->foreign(argv[0], Vec3Type);
    V3 n;
    LubeValue err;
    if (!get_vec3(vm, argv[1], "Vec3.reflect()", &n, &err)) return err;
    n = v3_norm(n);
    return make_vec3(vm, v3_sub(*a, v3_scale(n, 2.0 * v3_dot(*a, n))));
}

FN(m_vec3_to_list) {
    (void)argc;
    const V3 *a = (const V3 *)lube->foreign(argv[0], Vec3Type);
    LubeValue l = lube->new_list(vm);
    lube->list_push(l, lube->number_value(a->x));
    lube->list_push(l, lube->number_value(a->y));
    lube->list_push(l, lube->number_value(a->z));
    return l;
}

/* ======================================================================
 * Mat4 Type & Transform Builders
 * ==================================================================== */

static int mat4_describe(const void *data, char *buf, size_t size) {
    const M4 *m = (const M4 *)data;
    return snprintf(buf, size, "Mat4([%.4g, %.4g, %.4g, %.4g; ...])", m->m[0], m->m[4], m->m[8], m->m[12]);
}

FN(f_mat4) {
    if (argc == 0) return make_mat4(vm, m4_identity());
    const M4 *existing = (const M4 *)lube->foreign(argv[0], Mat4Type);
    if (existing) return make_mat4(vm, *existing);
    if (lube->kind(argv[0]) != LUBE_LIST || lube->list_len(argv[0]) != 16)
        return lube->error(vm, "Mat4() expects no arguments, a Mat4, or a row-major list of 16 Numbers");
    M4 r;
    LubeValue err;
    for (int row = 0; row < 4; row++) {
        for (int col = 0; col < 4; col++) {
            double v;
            if (!get_num(vm, lube->list_get(argv[0], (size_t)(row * 4 + col)), "Mat4()", &v, &err))
                return err;
            r.m[col * 4 + row] = v;
        }
    }
    return make_mat4(vm, r);
}

FN(f_identity) {
    (void)argc;
    (void)argv;
    return make_mat4(vm, m4_identity());
}

FN(f_translate) {
    LubeValue err;
    if (argc == 1) {
        V3 t;
        if (!get_vec3(vm, argv[0], "translate()", &t, &err)) return err;
        return make_mat4(vm, m4_translate(t.x, t.y, t.z));
    }
    if (argc == 3) {
        double x, y, z;
        if (!get_num(vm, argv[0], "translate()", &x, &err) ||
            !get_num(vm, argv[1], "translate()", &y, &err) ||
            !get_num(vm, argv[2], "translate()", &z, &err))
            return err;
        return make_mat4(vm, m4_translate(x, y, z));
    }
    return lube->error(vm, "translate() expects 1 (Vec3) or 3 (x, y, z) arguments, got %d", argc);
}

FN(f_scale) {
    LubeValue err;
    if (argc == 1) {
        if (lube->kind(argv[0]) == LUBE_NUMBER) {
            double s = lube->number(argv[0]);
            return make_mat4(vm, m4_scale(s, s, s));
        }
        V3 s;
        if (!get_vec3(vm, argv[0], "scale()", &s, &err)) return err;
        return make_mat4(vm, m4_scale(s.x, s.y, s.z));
    }
    if (argc == 3) {
        double x, y, z;
        if (!get_num(vm, argv[0], "scale()", &x, &err) ||
            !get_num(vm, argv[1], "scale()", &y, &err) ||
            !get_num(vm, argv[2], "scale()", &z, &err))
            return err;
        return make_mat4(vm, m4_scale(x, y, z));
    }
    return lube->error(vm, "scale() expects 1 (Number or Vec3) or 3 (x, y, z) arguments, got %d", argc);
}

FN(f_rotate_x) {
    (void)argc;
    double a;
    LubeValue err;
    if (!get_num(vm, argv[0], "rotate_x()", &a, &err)) return err;
    return make_mat4(vm, m4_rot_x(a));
}

FN(f_rotate_y) {
    (void)argc;
    double a;
    LubeValue err;
    if (!get_num(vm, argv[0], "rotate_y()", &a, &err)) return err;
    return make_mat4(vm, m4_rot_y(a));
}

FN(f_rotate_z) {
    (void)argc;
    double a;
    LubeValue err;
    if (!get_num(vm, argv[0], "rotate_z()", &a, &err)) return err;
    return make_mat4(vm, m4_rot_z(a));
}

FN(f_rotate_axis) {
    (void)argc;
    V3 axis;
    double a;
    LubeValue err;
    if (!get_vec3(vm, argv[0], "rotate_axis()", &axis, &err) ||
        !get_num(vm, argv[1], "rotate_axis()", &a, &err))
        return err;
    double len = v3_len(axis);
    if (!(len > 1e-18)) return lube->error(vm, "rotate_axis(): axis must be non-zero");
    return make_mat4(vm, m4_rot_axis(v3_scale(axis, 1.0 / len), a));
}

FN(f_trs) {
    (void)argc;
    V3 pos, rot, scl;
    LubeValue err;
    if (!get_vec3(vm, argv[0], "trs() pos", &pos, &err) ||
        !get_vec3(vm, argv[1], "trs() rot", &rot, &err))
        return err;
    if (lube->kind(argv[2]) == LUBE_NUMBER) {
        double s = lube->number(argv[2]);
        scl = v3(s, s, s);
    } else if (!get_vec3(vm, argv[2], "trs() scale", &scl, &err)) {
        return err;
    }
    M4 m = m4_translate(pos.x, pos.y, pos.z);
    m = m4_mul(m, m4_rot_z(rot.z));
    m = m4_mul(m, m4_rot_y(rot.y));
    m = m4_mul(m, m4_rot_x(rot.x));
    m = m4_mul(m, m4_scale(scl.x, scl.y, scl.z));
    return make_mat4(vm, m);
}

FN(f_look_at) {
    V3 eye, target, up = v3(0.0, 1.0, 0.0);
    LubeValue err;
    if (!get_vec3(vm, argv[0], "look_at() eye", &eye, &err) ||
        !get_vec3(vm, argv[1], "look_at() target", &target, &err))
        return err;
    if (argc == 3 && !get_vec3(vm, argv[2], "look_at() up", &up, &err)) return err;
    return make_mat4(vm, m4_look_at(eye, target, up));
}

FN(f_perspective) {
    (void)argc;
    double fov, aspect, near_z, far_z;
    LubeValue err;
    if (!get_num(vm, argv[0], "perspective() fov", &fov, &err) ||
        !get_num(vm, argv[1], "perspective() aspect", &aspect, &err) ||
        !get_num(vm, argv[2], "perspective() near", &near_z, &err) ||
        !get_num(vm, argv[3], "perspective() far", &far_z, &err))
        return err;
    if (!(fov > 0.0 && fov < M_PI)) return lube->error(vm, "perspective(): fov must be in (0, pi)");
    if (!(aspect > 0.0)) return lube->error(vm, "perspective(): aspect must be > 0");
    if (!(near_z > 0.0 && far_z > near_z)) return lube->error(vm, "perspective(): expected 0 < near < far");
    return make_mat4(vm, m4_perspective(fov, aspect, near_z, far_z));
}

FN(f_ortho) {
    (void)argc;
    double l, r, b, t, n, f;
    LubeValue err;
    if (!get_num(vm, argv[0], "ortho()", &l, &err) ||
        !get_num(vm, argv[1], "ortho()", &r, &err) ||
        !get_num(vm, argv[2], "ortho()", &b, &err) ||
        !get_num(vm, argv[3], "ortho()", &t, &err) ||
        !get_num(vm, argv[4], "ortho()", &n, &err) ||
        !get_num(vm, argv[5], "ortho()", &f, &err))
        return err;
    if (l == r || b == t || n == f) return lube->error(vm, "ortho(): left!=right, bottom!=top, and near!=far required");
    return make_mat4(vm, m4_ortho(l, r, b, t, n, f));
}

FN(op_mat4_mul) {
    (void)argc;
    const M4 *a = (const M4 *)lube->foreign(argv[0], Mat4Type);
    const M4 *b = (const M4 *)lube->foreign(argv[1], Mat4Type);
    if (a && b) return make_mat4(vm, m4_mul(*a, *b));
    if (a) {
        const V3 *v = (const V3 *)lube->foreign(argv[1], Vec3Type);
        if (v) return make_vec3(vm, m4_transform_point(a, *v));
    }
    return lube->error(vm, "Mat4 * expects Mat4 * Mat4 or Mat4 * Vec3");
}

FN(op_mat4_eq) {
    (void)vm;
    (void)argc;
    const M4 *a = (const M4 *)lube->foreign(argv[0], Mat4Type);
    const M4 *b = (const M4 *)lube->foreign(argv[1], Mat4Type);
    if (!a || !b) return lube->boolean(0);
    for (int i = 0; i < 16; i++)
        if (a->m[i] != b->m[i]) return lube->boolean(0);
    return lube->boolean(1);
}

FN(op_mat4_ne) {
    (void)vm;
    (void)argc;
    const M4 *a = (const M4 *)lube->foreign(argv[0], Mat4Type);
    const M4 *b = (const M4 *)lube->foreign(argv[1], Mat4Type);
    if (!a || !b) return lube->boolean(1);
    for (int i = 0; i < 16; i++)
        if (a->m[i] != b->m[i]) return lube->boolean(1);
    return lube->boolean(0);
}

FN(m_mat4_at) {
    if (argc != 3) return lube->error(vm, "Mat4 indexing expects [row, col]");
    double r, c;
    LubeValue err;
    if (!get_num(vm, argv[1], "Mat4.at() row", &r, &err) ||
        !get_num(vm, argv[2], "Mat4.at() col", &c, &err))
        return err;
    if (r != floor(r) || c != floor(c) || r < 0.0 || r > 3.0 || c < 0.0 || c > 3.0)
        return lube->error(vm, "Mat4.at(): row and col must be in 0..3");
    const M4 *m = (const M4 *)lube->foreign(argv[0], Mat4Type);
    return lube->number_value(m->m[(int)c * 4 + (int)r]);
}

FN(m_mat4_to_list) {
    (void)argc;
    const M4 *m = (const M4 *)lube->foreign(argv[0], Mat4Type);
    LubeValue l = lube->new_list(vm);
    for (int row = 0; row < 4; row++)
        for (int col = 0; col < 4; col++)
            lube->list_push(l, lube->number_value(m->m[col * 4 + row]));
    return l;
}

FN(m_mat4_transpose) {
    (void)argc;
    const M4 *m = (const M4 *)lube->foreign(argv[0], Mat4Type);
    return make_mat4(vm, m4_transpose(m));
}

FN(m_mat4_inverse) {
    (void)argc;
    const M4 *m = (const M4 *)lube->foreign(argv[0], Mat4Type);
    M4 inv;
    if (!m4_invert(m, &inv)) return lube->error(vm, "Mat4.inverse(): singular matrix");
    return make_mat4(vm, inv);
}

FN(m_mat4_transform_point) {
    (void)argc;
    const M4 *m = (const M4 *)lube->foreign(argv[0], Mat4Type);
    V3 p;
    LubeValue err;
    if (!get_vec3(vm, argv[1], "Mat4.transform_point()", &p, &err)) return err;
    return make_vec3(vm, m4_transform_point(m, p));
}

FN(m_mat4_transform_dir) {
    (void)argc;
    const M4 *m = (const M4 *)lube->foreign(argv[0], Mat4Type);
    V3 d;
    LubeValue err;
    if (!get_vec3(vm, argv[1], "Mat4.transform_dir()", &d, &err)) return err;
    return make_vec3(vm, m4_transform_dir(m, d));
}

/* ======================================================================
 * Camera Type
 * ==================================================================== */

typedef struct {
    V3 pos, target, up;
    double fov, near_z, far_z, ortho_size;
    int ortho;
} CamObj;

static int camera_describe(const void *data, char *buf, size_t size) {
    const CamObj *c = (const CamObj *)data;
    return snprintf(buf, size, "Camera(%s, pos=(%.3g, %.3g, %.3g))",
                    c->ortho ? "ortho" : "perspective", c->pos.x, c->pos.y, c->pos.z);
}

static M4 cam_proj(const CamObj *c, double aspect) {
    if (c->ortho) {
        double h = c->ortho_size;
        double w = h * aspect;
        return m4_ortho(-w, w, -h, h, c->near_z, c->far_z);
    }
    return m4_perspective(c->fov, aspect, c->near_z, c->far_z);
}

FN(f_camera) {
    CamObj cfg;
    cfg.pos = v3(0.0, 0.0, 3.0);
    cfg.target = v3(0.0, 0.0, 0.0);
    cfg.up = v3(0.0, 1.0, 0.0);
    cfg.fov = M_PI / 3.0;
    cfg.near_z = 0.1;
    cfg.far_z = 100.0;
    cfg.ortho_size = 2.0;
    cfg.ortho = 0;

    if (argc == 1) {
        if (lube->kind(argv[0]) != LUBE_OBJECT)
            return lube->error(vm, "Camera() options must be an Object, got %s", lube->type_name(argv[0]));
        LubeValue val, err;
        if (lube->object_get(vm, argv[0], "pos", &val) && !get_vec3(vm, val, "Camera pos", &cfg.pos, &err))
            return err;
        if (lube->object_get(vm, argv[0], "target", &val) && !get_vec3(vm, val, "Camera target", &cfg.target, &err))
            return err;
        if (lube->object_get(vm, argv[0], "up", &val) && !get_vec3(vm, val, "Camera up", &cfg.up, &err))
            return err;
        if (lube->object_get(vm, argv[0], "ortho", &val)) {
            if (lube->kind(val) != LUBE_BOOL) return lube->error(vm, "Camera ortho must be a Bool");
            cfg.ortho = lube->truthy(val);
            if (cfg.ortho) cfg.near_z = -100.0;
        }
        if (lube->object_get(vm, argv[0], "fov", &val)) {
            if (!get_num(vm, val, "Camera fov", &cfg.fov, &err)) return err;
            if (!(cfg.fov > 0.0 && cfg.fov < M_PI)) return lube->error(vm, "Camera(): fov must be in (0, pi)");
        }
        if (lube->object_get(vm, argv[0], "near", &val) && !get_num(vm, val, "Camera near", &cfg.near_z, &err))
            return err;
        if (lube->object_get(vm, argv[0], "far", &val) && !get_num(vm, val, "Camera far", &cfg.far_z, &err))
            return err;
        if (lube->object_get(vm, argv[0], "size", &val)) {
            if (!get_num(vm, val, "Camera size", &cfg.ortho_size, &err)) return err;
            if (!(cfg.ortho_size > 0.0)) return lube->error(vm, "Camera(): size must be > 0");
        }
        if (!cfg.ortho && !(cfg.near_z > 0.0))
            return lube->error(vm, "Camera(): perspective near must be > 0");
        if (!(cfg.far_z > cfg.near_z))
            return lube->error(vm, "Camera(): far must be > near");
    }

    void *data;
    LubeValue out = lube->new_foreign(vm, CameraType, &data);
    *(CamObj *)data = cfg;
    return out;
}

FN(p_cam_pos) { (void)argc; return make_vec3(vm, ((const CamObj *)lube->foreign(argv[0], CameraType))->pos); }
FN(p_cam_target) { (void)argc; return make_vec3(vm, ((const CamObj *)lube->foreign(argv[0], CameraType))->target); }
FN(p_cam_up) { (void)argc; return make_vec3(vm, ((const CamObj *)lube->foreign(argv[0], CameraType))->up); }
FN(p_cam_fov) { (void)vm; (void)argc; return lube->number_value(((const CamObj *)lube->foreign(argv[0], CameraType))->fov); }
FN(p_cam_near) { (void)vm; (void)argc; return lube->number_value(((const CamObj *)lube->foreign(argv[0], CameraType))->near_z); }
FN(p_cam_far) { (void)vm; (void)argc; return lube->number_value(((const CamObj *)lube->foreign(argv[0], CameraType))->far_z); }
FN(p_cam_ortho) { (void)vm; (void)argc; return lube->boolean(((const CamObj *)lube->foreign(argv[0], CameraType))->ortho); }
FN(p_cam_size) { (void)vm; (void)argc; return lube->number_value(((const CamObj *)lube->foreign(argv[0], CameraType))->ortho_size); }

FN(m_cam_look_at) {
    CamObj *c = (CamObj *)lube->foreign(argv[0], CameraType);
    V3 pos, target, up = c->up;
    LubeValue err;
    if (!get_vec3(vm, argv[1], "Camera.look_at() pos", &pos, &err) ||
        !get_vec3(vm, argv[2], "Camera.look_at() target", &target, &err))
        return err;
    if (argc == 4 && !get_vec3(vm, argv[3], "Camera.look_at() up", &up, &err)) return err;
    c->pos = pos;
    c->target = target;
    c->up = up;
    return lube->retain(argv[0]);
}

FN(m_cam_set_pos) {
    (void)argc;
    CamObj *c = (CamObj *)lube->foreign(argv[0], CameraType);
    LubeValue err;
    if (!get_vec3(vm, argv[1], "Camera.set_pos()", &c->pos, &err)) return err;
    return lube->retain(argv[0]);
}

FN(m_cam_set_target) {
    (void)argc;
    CamObj *c = (CamObj *)lube->foreign(argv[0], CameraType);
    LubeValue err;
    if (!get_vec3(vm, argv[1], "Camera.set_target()", &c->target, &err)) return err;
    return lube->retain(argv[0]);
}

FN(m_cam_set_persp) {
    CamObj *c = (CamObj *)lube->foreign(argv[0], CameraType);
    double fov, near_z = 0.1, far_z = 100.0;
    LubeValue err;
    if (!get_num(vm, argv[1], "Camera.set_perspective() fov", &fov, &err)) return err;
    if (argc >= 3 && !get_num(vm, argv[2], "Camera.set_perspective() near", &near_z, &err)) return err;
    if (argc == 4 && !get_num(vm, argv[3], "Camera.set_perspective() far", &far_z, &err)) return err;
    if (!(fov > 0.0 && fov < M_PI)) return lube->error(vm, "Camera.set_perspective(): fov must be in (0, pi)");
    if (!(near_z > 0.0 && far_z > near_z))
        return lube->error(vm, "Camera.set_perspective(): expected 0 < near < far");
    c->ortho = 0;
    c->fov = fov;
    c->near_z = near_z;
    c->far_z = far_z;
    return lube->retain(argv[0]);
}

FN(m_cam_set_ortho) {
    CamObj *c = (CamObj *)lube->foreign(argv[0], CameraType);
    double sz, near_z = -100.0, far_z = 100.0;
    LubeValue err;
    if (!get_num(vm, argv[1], "Camera.set_ortho() size", &sz, &err)) return err;
    if (argc >= 3 && !get_num(vm, argv[2], "Camera.set_ortho() near", &near_z, &err)) return err;
    if (argc == 4 && !get_num(vm, argv[3], "Camera.set_ortho() far", &far_z, &err)) return err;
    if (!(sz > 0.0 && far_z > near_z))
        return lube->error(vm, "Camera.set_ortho(): expected size > 0 and far > near");
    c->ortho = 1;
    c->ortho_size = sz;
    c->near_z = near_z;
    c->far_z = far_z;
    return lube->retain(argv[0]);
}

FN(m_cam_orbit) {
    CamObj *c = (CamObj *)lube->foreign(argv[0], CameraType);
    double yaw, pitch, dist;
    LubeValue err;
    if (!get_num(vm, argv[1], "Camera.orbit() yaw", &yaw, &err) ||
        !get_num(vm, argv[2], "Camera.orbit() pitch", &pitch, &err) ||
        !get_num(vm, argv[3], "Camera.orbit() distance", &dist, &err))
        return err;
    if (!(dist > 0.0)) return lube->error(vm, "Camera.orbit(): distance must be > 0");
    if (argc == 5 && !get_vec3(vm, argv[4], "Camera.orbit() target", &c->target, &err)) return err;
    double lim = M_PI * 0.5 - 1e-4;
    if (pitch > lim) pitch = lim;
    if (pitch < -lim) pitch = -lim;
    double cp = cos(pitch);
    c->pos = v3_add(c->target, v3(cp * sin(yaw) * dist, sin(pitch) * dist, cp * cos(yaw) * dist));
    return lube->retain(argv[0]);
}

static V3 cam_fwd_vec(const CamObj *c) {
    V3 f = v3_norm(v3_sub(c->target, c->pos));
    return v3_dot(f, f) < 0.5 ? v3(0.0, 0.0, -1.0) : f;
}

static V3 cam_right_vec(const CamObj *c) {
    V3 f = cam_fwd_vec(c);
    V3 r = v3_cross(f, c->up);
    if (v3_dot(r, r) < 1e-18) r = v3_cross(f, fabs(f.y) < 0.9 ? v3(0.0, 1.0, 0.0) : v3(1.0, 0.0, 0.0));
    return v3_norm(r);
}

FN(m_cam_forward) {
    (void)argc;
    return make_vec3(vm, cam_fwd_vec((const CamObj *)lube->foreign(argv[0], CameraType)));
}

FN(m_cam_right) {
    (void)argc;
    return make_vec3(vm, cam_right_vec((const CamObj *)lube->foreign(argv[0], CameraType)));
}

FN(m_cam_move_fps) {
    CamObj *c = (CamObj *)lube->foreign(argv[0], CameraType);
    double df, dr, du = 0.0;
    LubeValue err;
    if (!get_num(vm, argv[1], "Camera.move_fps() forward", &df, &err) ||
        !get_num(vm, argv[2], "Camera.move_fps() right", &dr, &err))
        return err;
    if (argc == 4 && !get_num(vm, argv[3], "Camera.move_fps() up", &du, &err)) return err;
    V3 f = cam_fwd_vec(c);
    V3 r = cam_right_vec(c);
    V3 delta = v3_add(v3_add(v3_scale(f, df), v3_scale(r, dr)), v3_scale(v3_norm(c->up), du));
    c->pos = v3_add(c->pos, delta);
    c->target = v3_add(c->target, delta);
    return lube->retain(argv[0]);
}

FN(m_cam_rotate_fps) {
    (void)argc;
    CamObj *c = (CamObj *)lube->foreign(argv[0], CameraType);
    double dyaw, dpitch;
    LubeValue err;
    if (!get_num(vm, argv[1], "Camera.rotate_fps() dyaw", &dyaw, &err) ||
        !get_num(vm, argv[2], "Camera.rotate_fps() dpitch", &dpitch, &err))
        return err;
    V3 diff = v3_sub(c->target, c->pos);
    double raw_d = v3_len(diff);
    double dist = raw_d < 1e-9 ? 1.0 : raw_d;
    V3 f = raw_d < 1e-9 ? v3(0.0, 0.0, -1.0) : v3_scale(diff, 1.0 / raw_d);
    double yaw = atan2(f.x, -f.z) + dyaw;
    double pitch = asin(f.y < -1.0 ? -1.0 : f.y > 1.0 ? 1.0 : f.y) + dpitch;
    double lim = M_PI * 0.5 - 1e-4;
    if (pitch > lim) pitch = lim;
    if (pitch < -lim) pitch = -lim;
    double cp = cos(pitch);
    V3 nf = v3(cp * sin(yaw), sin(pitch), -cp * cos(yaw));
    c->target = v3_add(c->pos, v3_scale(nf, dist));
    return lube->retain(argv[0]);
}

FN(m_cam_view) {
    (void)argc;
    const CamObj *c = (const CamObj *)lube->foreign(argv[0], CameraType);
    return make_mat4(vm, m4_look_at(c->pos, c->target, c->up));
}

FN(m_cam_proj) {
    (void)argc;
    const CamObj *c = (const CamObj *)lube->foreign(argv[0], CameraType);
    double aspect;
    LubeValue err;
    if (!get_num(vm, argv[1], "Camera.proj_matrix() aspect", &aspect, &err)) return err;
    if (!(aspect > 0.0)) return lube->error(vm, "Camera.proj_matrix(): aspect must be > 0");
    return make_mat4(vm, cam_proj(c, aspect));
}

FN(m_cam_project) {
    (void)argc;
    const CamObj *c = (const CamObj *)lube->foreign(argv[0], CameraType);
    V3 pt;
    double w, h;
    LubeValue err;
    if (!get_vec3(vm, argv[1], "Camera.project() point", &pt, &err) ||
        !get_num(vm, argv[2], "Camera.project() width", &w, &err) ||
        !get_num(vm, argv[3], "Camera.project() height", &h, &err))
        return err;
    if (!(w > 0.0 && h > 0.0)) return lube->error(vm, "Camera.project(): width and height must be > 0");
    M4 vp = m4_mul(cam_proj(c, w / h), m4_look_at(c->pos, c->target, c->up));
    double cx, cy, cz, cw;
    m4_mul_vec4(&vp, pt.x, pt.y, pt.z, 1.0, &cx, &cy, &cz, &cw);
    double sx = 0.0, sy = 0.0, depth = 0.0;
    int vis = 0;
    if (cw > 1e-9) {
        double iw = 1.0 / cw;
        double nx = cx * iw, ny = cy * iw, nz = cz * iw;
        sx = (nx + 1.0) * 0.5 * w;
        sy = (1.0 - ny) * 0.5 * h;
        depth = (nz + 1.0) * 0.5;
        vis = nx >= -1.0 && nx <= 1.0 && ny >= -1.0 && ny <= 1.0 && nz >= -1.0 && nz <= 1.0;
    }
    LubeValue o = lube->new_object(vm);
    lube->object_set(vm, o, "x", lube->number_value(sx));
    lube->object_set(vm, o, "y", lube->number_value(sy));
    lube->object_set(vm, o, "depth", lube->number_value(depth));
    lube->object_set(vm, o, "visible", lube->boolean(vis));
    return o;
}

FN(m_cam_unproject) {
    (void)argc;
    const CamObj *c = (const CamObj *)lube->foreign(argv[0], CameraType);
    double sx, sy, depth, w, h;
    LubeValue err;
    if (!get_num(vm, argv[1], "Camera.unproject() x", &sx, &err) ||
        !get_num(vm, argv[2], "Camera.unproject() y", &sy, &err) ||
        !get_num(vm, argv[3], "Camera.unproject() depth", &depth, &err) ||
        !get_num(vm, argv[4], "Camera.unproject() width", &w, &err) ||
        !get_num(vm, argv[5], "Camera.unproject() height", &h, &err))
        return err;
    if (!(w > 0.0 && h > 0.0)) return lube->error(vm, "Camera.unproject(): width and height must be > 0");
    M4 vp = m4_mul(cam_proj(c, w / h), m4_look_at(c->pos, c->target, c->up));
    M4 inv_vp;
    m4_invert(&vp, &inv_vp);
    double nx = (sx / w) * 2.0 - 1.0;
    double ny = 1.0 - (sy / h) * 2.0;
    double nz = depth * 2.0 - 1.0;
    return make_vec3(vm, m4_transform_point(&inv_vp, v3(nx, ny, nz)));
}

/* ======================================================================
 * Mesh Type, Primitive Builders, and Wavefront OBJ Loader
 * ==================================================================== */

typedef struct {
    float px, py, pz;
    float nx, ny, nz;
    float u, v;
    float r, g, b, a;
} Vert3D;

typedef struct {
    Vert3D *verts;
    uint32_t *idx;
    size_t nverts;
    size_t ntris;
} MeshObj;

static void mesh_release(void *data) {
    MeshObj *m = (MeshObj *)data;
    free(m->verts);
    free(m->idx);
}

static int mesh_describe(const void *data, char *buf, size_t size) {
    const MeshObj *m = (const MeshObj *)data;
    return snprintf(buf, size, "Mesh(%lu vertices, %lu triangles)",
                    (unsigned long)m->nverts, (unsigned long)m->ntris);
}

static LubeValue alloc_mesh(LubeVM *vm, size_t nverts, size_t ntris, MeshObj **out) {
    void *data;
    LubeValue v = lube->new_foreign(vm, MeshType, &data);
    MeshObj *m = (MeshObj *)data;
    m->nverts = nverts;
    m->ntris = ntris;
    m->verts = (Vert3D *)calloc(nverts ? nverts : 1, sizeof(Vert3D));
    m->idx = (uint32_t *)calloc(ntris ? ntris * 3 : 1, sizeof(uint32_t));
    if (!m->verts || !m->idx) abort();  /* LCOV_EXCL_LINE: out of memory */
    *out = m;
    return v;
}

static Vert3D make_v(double px, double py, double pz, double nx, double ny, double nz, double u, double v) {
    Vert3D r;
    r.px = (float)px;
    r.py = (float)py;
    r.pz = (float)pz;
    r.nx = (float)nx;
    r.ny = (float)ny;
    r.nz = (float)nz;
    r.u = (float)u;
    r.v = (float)v;
    r.r = r.g = r.b = r.a = 1.0f;
    return r;
}

static void unpack_argb(uint32_t c, float *r, float *g, float *b, float *a) {
    *a = (float)((c >> 24) & 0xFFu) * (1.0f / 255.0f);
    *r = (float)((c >> 16) & 0xFFu) * (1.0f / 255.0f);
    *g = (float)((c >> 8) & 0xFFu) * (1.0f / 255.0f);
    *b = (float)(c & 0xFFu) * (1.0f / 255.0f);
}

static void mesh_recompute_normals(MeshObj *m) {
    for (size_t i = 0; i < m->nverts; i++) {
        m->verts[i].nx = m->verts[i].ny = m->verts[i].nz = 0.0f;
    }
    for (size_t t = 0; t < m->ntris; t++) {
        uint32_t i0 = m->idx[t * 3 + 0], i1 = m->idx[t * 3 + 1], i2 = m->idx[t * 3 + 2];
        Vert3D *v0 = &m->verts[i0], *v1 = &m->verts[i1], *v2 = &m->verts[i2];
        V3 e1 = v3(v1->px - v0->px, v1->py - v0->py, v1->pz - v0->pz);
        V3 e2 = v3(v2->px - v0->px, v2->py - v0->py, v2->pz - v0->pz);
        V3 fn = v3_cross(e1, e2);
        v0->nx += (float)fn.x; v0->ny += (float)fn.y; v0->nz += (float)fn.z;
        v1->nx += (float)fn.x; v1->ny += (float)fn.y; v1->nz += (float)fn.z;
        v2->nx += (float)fn.x; v2->ny += (float)fn.y; v2->nz += (float)fn.z;
    }
    for (size_t i = 0; i < m->nverts; i++) {
        V3 n = v3_norm(v3(m->verts[i].nx, m->verts[i].ny, m->verts[i].nz));
        m->verts[i].nx = (float)n.x;
        m->verts[i].ny = (float)n.y;
        m->verts[i].nz = (float)n.z;
    }
}

static int parse_vertex_item(LubeVM *vm, LubeValue item, Vert3D *out, int *has_normal, LubeValue *err) {
    *out = make_v(0, 0, 0, 0, 0, 0, 0, 0);
    if (lube->kind(item) == LUBE_LIST) {
        size_t n = lube->list_len(item);
        if (n != 3 && n != 5 && n != 6 && n != 8 && n != 9) {
            *err = lube->error(vm, "Mesh(): vertex list must have 3 (pos), 5 (pos+uv), 6 (pos+normal), 8 (pos+normal+uv), or 9 (+color) Numbers");
            return 0;
        }
        double vals[8];
        size_t num_cnt = n == 9 ? 8 : n;
        for (size_t j = 0; j < num_cnt; j++) {
            if (!get_num(vm, lube->list_get(item, j), "Mesh() vertex", &vals[j], err)) return 0;
        }
        out->px = (float)vals[0];
        out->py = (float)vals[1];
        out->pz = (float)vals[2];
        if (n == 5) {
            out->u = (float)vals[3];
            out->v = (float)vals[4];
        } else if (n >= 6) {
            out->nx = (float)vals[3];
            out->ny = (float)vals[4];
            out->nz = (float)vals[5];
            if (vals[3] != 0.0 || vals[4] != 0.0 || vals[5] != 0.0) *has_normal = 1;
            if (n >= 8) {
                out->u = (float)vals[6];
                out->v = (float)vals[7];
            }
            if (n == 9) {
                uint32_t col;
                if (!get_color(vm, lube->list_get(item, 8), "Mesh() vertex color", &col, err)) return 0;
                unpack_argb(col, &out->r, &out->g, &out->b, &out->a);
            }
        }
        return 1;
    }
    if (lube->kind(item) == LUBE_OBJECT) {
        LubeValue val;
        V3 p;
        if (!lube->object_get(vm, item, "pos", &val) || !get_vec3(vm, val, "Mesh() vertex.pos", &p, err)) {
            if (!lube->object_get(vm, item, "pos", &val))
                *err = lube->error(vm, "Mesh(): vertex Object requires a 'pos' field");
            return 0;
        }
        out->px = (float)p.x;
        out->py = (float)p.y;
        out->pz = (float)p.z;
        if (lube->object_get(vm, item, "normal", &val)) {
            V3 nrm;
            if (!get_vec3(vm, val, "Mesh() vertex.normal", &nrm, err)) return 0;
            out->nx = (float)nrm.x;
            out->ny = (float)nrm.y;
            out->nz = (float)nrm.z;
            if (nrm.x != 0.0 || nrm.y != 0.0 || nrm.z != 0.0) *has_normal = 1;
        }
        if (lube->object_get(vm, item, "uv", &val)) {
            if (lube->kind(val) != LUBE_LIST || lube->list_len(val) != 2) {
                *err = lube->error(vm, "Mesh() vertex.uv expects [u, v]");
                return 0;
            }
            double u, vv;
            if (!get_num(vm, lube->list_get(val, 0), "Mesh() uv", &u, err) ||
                !get_num(vm, lube->list_get(val, 1), "Mesh() uv", &vv, err))
                return 0;
            out->u = (float)u;
            out->v = (float)vv;
        }
        if (lube->object_get(vm, item, "color", &val)) {
            uint32_t col;
            if (!get_color(vm, val, "Mesh() vertex.color", &col, err)) return 0;
            unpack_argb(col, &out->r, &out->g, &out->b, &out->a);
        }
        return 1;
    }
    *err = lube->error(vm, "Mesh(): each vertex must be a List or Object, got %s", lube->type_name(item));
    return 0;
}

static int parse_index_num(LubeVM *vm, LubeValue v, size_t nverts, uint32_t *out, LubeValue *err) {
    double d;
    if (!get_num(vm, v, "Mesh() index", &d, err)) return 0;
    if (d != floor(d) || d < 0.0 || d >= (double)nverts) {
        *err = lube->error(vm, "Mesh(): triangle index out of range (0..%lu)",
                           (unsigned long)(nverts ? nverts - 1 : 0));
        return 0;
    }
    *out = (uint32_t)d;
    return 1;
}

FN(f_mesh) {
    if (lube->kind(argv[0]) != LUBE_LIST)
        return lube->error(vm, "Mesh() expects a List of vertices, got %s", lube->type_name(argv[0]));
    size_t nverts = lube->list_len(argv[0]);
    if (nverts < 3) return lube->error(vm, "Mesh(): expected at least 3 vertices");

    Vert3D *tmp_v = (Vert3D *)calloc(nverts, sizeof(Vert3D));
    if (!tmp_v) abort();  /* LCOV_EXCL_LINE */
    int has_normal = 0;
    LubeValue err;
    for (size_t i = 0; i < nverts; i++) {
        if (!parse_vertex_item(vm, lube->list_get(argv[0], i), &tmp_v[i], &has_normal, &err)) {
            free(tmp_v);
            return err;
        }
    }

    size_t ntris = 0;
    uint32_t *tmp_i = NULL;
    if (argc == 1) {
        if (nverts % 3 != 0) {
            free(tmp_v);
            return lube->error(vm, "Mesh(): vertex count must be a multiple of 3 when indices are omitted");
        }
        ntris = nverts / 3;
        tmp_i = (uint32_t *)malloc(ntris * 3 * sizeof(uint32_t));
        if (!tmp_i) abort();  /* LCOV_EXCL_LINE */
        for (size_t i = 0; i < nverts; i++) tmp_i[i] = (uint32_t)i;
    } else {
        if (lube->kind(argv[1]) != LUBE_LIST || lube->list_len(argv[1]) == 0) {
            free(tmp_v);
            return lube->error(vm, "Mesh(): indices must be a non-empty List");
        }
        size_t ilen = lube->list_len(argv[1]);
        LubeValue first = lube->list_get(argv[1], 0);
        if (lube->kind(first) == LUBE_LIST) {
            ntris = ilen;
            tmp_i = (uint32_t *)malloc(ntris * 3 * sizeof(uint32_t));
            if (!tmp_i) abort();  /* LCOV_EXCL_LINE */
            for (size_t t = 0; t < ntris; t++) {
                LubeValue tri = lube->list_get(argv[1], t);
                if (lube->kind(tri) != LUBE_LIST || lube->list_len(tri) != 3) {
                    free(tmp_v);
                    free(tmp_i);
                    return lube->error(vm, "Mesh(): each triangle in indices must be a 3-element List");
                }
                for (size_t k = 0; k < 3; k++) {
                    if (!parse_index_num(vm, lube->list_get(tri, k), nverts, &tmp_i[t * 3 + k], &err)) {
                        free(tmp_v);
                        free(tmp_i);
                        return err;
                    }
                }
            }
        } else {
            if (ilen % 3 != 0) {
                free(tmp_v);
                return lube->error(vm, "Mesh(): flat indices List length must be a multiple of 3");
            }
            ntris = ilen / 3;
            tmp_i = (uint32_t *)malloc(ilen * sizeof(uint32_t));
            if (!tmp_i) abort();  /* LCOV_EXCL_LINE */
            for (size_t i = 0; i < ilen; i++) {
                if (!parse_index_num(vm, lube->list_get(argv[1], i), nverts, &tmp_i[i], &err)) {
                    free(tmp_v);
                    free(tmp_i);
                    return err;
                }
            }
        }
    }

    void *data;
    LubeValue out = lube->new_foreign(vm, MeshType, &data);
    MeshObj *m = (MeshObj *)data;
    m->verts = tmp_v;
    m->idx = tmp_i;
    m->nverts = nverts;
    m->ntris = ntris;
    if (!has_normal) mesh_recompute_normals(m);
    return out;
}

FN(f_cube) {
    double size = 1.0;
    LubeValue err;
    if (argc == 1 && !get_num(vm, argv[0], "cube() size", &size, &err)) return err;
    if (!(size > 0.0)) return lube->error(vm, "cube(): size must be > 0");
    double h = size * 0.5;

    MeshObj *m;
    LubeValue out = alloc_mesh(vm, 24, 12, &m);
    /* 6 faces, each 4 vertices in CCW order from outside, with UVs (0,0) top-left to (1,1) bottom-right. */
    static const double FACES[6][4][5] = {
        /* +Z front */
        {{-1, -1,  1, 0, 1}, { 1, -1,  1, 1, 1}, { 1,  1,  1, 1, 0}, {-1,  1,  1, 0, 0}},
        /* -Z back */
        {{ 1, -1, -1, 0, 1}, {-1, -1, -1, 1, 1}, {-1,  1, -1, 1, 0}, { 1,  1, -1, 0, 0}},
        /* +X right */
        {{ 1, -1,  1, 0, 1}, { 1, -1, -1, 1, 1}, { 1,  1, -1, 1, 0}, { 1,  1,  1, 0, 0}},
        /* -X left */
        {{-1, -1, -1, 0, 1}, {-1, -1,  1, 1, 1}, {-1,  1,  1, 1, 0}, {-1,  1, -1, 0, 0}},
        /* +Y top */
        {{-1,  1,  1, 0, 1}, { 1,  1,  1, 1, 1}, { 1,  1, -1, 1, 0}, {-1,  1, -1, 0, 0}},
        /* -Y bottom */
        {{-1, -1, -1, 0, 1}, { 1, -1, -1, 1, 1}, { 1, -1,  1, 1, 0}, {-1, -1,  1, 0, 0}}
    };
    static const double NORMS[6][3] = {
        {0, 0, 1}, {0, 0, -1}, {1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}
    };
    for (int f = 0; f < 6; f++) {
        for (int k = 0; k < 4; k++) {
            m->verts[f * 4 + k] = make_v(FACES[f][k][0] * h, FACES[f][k][1] * h, FACES[f][k][2] * h,
                                         NORMS[f][0], NORMS[f][1], NORMS[f][2],
                                         FACES[f][k][3], FACES[f][k][4]);
        }
        uint32_t b = (uint32_t)(f * 4);
        m->idx[f * 6 + 0] = b + 0;
        m->idx[f * 6 + 1] = b + 1;
        m->idx[f * 6 + 2] = b + 2;
        m->idx[f * 6 + 3] = b + 0;
        m->idx[f * 6 + 4] = b + 2;
        m->idx[f * 6 + 5] = b + 3;
    }
    return out;
}

FN(f_plane) {
    double w = 1.0, d = 1.0, sx = 1.0, sz = 1.0;
    LubeValue err;
    if (argc >= 1 && !get_num(vm, argv[0], "plane() width", &w, &err)) return err;
    if (argc >= 2 && !get_num(vm, argv[1], "plane() depth", &d, &err)) return err;
    if (argc >= 3 && !get_num(vm, argv[2], "plane() subdiv_x", &sx, &err)) return err;
    if (argc == 4 && !get_num(vm, argv[3], "plane() subdiv_z", &sz, &err)) return err;
    if (!(w > 0.0 && d > 0.0 && sx >= 1.0 && sx <= 1024.0 && sx == floor(sx) &&
          sz >= 1.0 && sz <= 1024.0 && sz == floor(sz)))
        return lube->error(vm, "plane(): width/depth must be > 0 and subdivisions integers in 1..1024");
    size_t nx = (size_t)sx, nz = (size_t)sz;
    MeshObj *m;
    LubeValue out = alloc_mesh(vm, (nx + 1) * (nz + 1), nx * nz * 2, &m);
    for (size_t iz = 0; iz <= nz; iz++) {
        double fz = (double)iz / (double)nz;
        double z = (fz - 0.5) * d;
        for (size_t ix = 0; ix <= nx; ix++) {
            double fx = (double)ix / (double)nx;
            double x = (fx - 0.5) * w;
            m->verts[iz * (nx + 1) + ix] = make_v(x, 0.0, z, 0.0, 1.0, 0.0, fx, fz);
        }
    }
    size_t ti = 0;
    for (size_t iz = 0; iz < nz; iz++) {
        for (size_t ix = 0; ix < nx; ix++) {
            uint32_t r0 = (uint32_t)(iz * (nx + 1) + ix);
            uint32_t r1 = (uint32_t)((iz + 1) * (nx + 1) + ix);
            /* CCW when viewed from +Y above: (r0) -> (r1) -> (r1+1), (r0) -> (r1+1) -> (r0+1) */
            m->idx[ti++] = r0;
            m->idx[ti++] = r1;
            m->idx[ti++] = r1 + 1;
            m->idx[ti++] = r0;
            m->idx[ti++] = r1 + 1;
            m->idx[ti++] = r0 + 1;
        }
    }
    return out;
}

FN(f_sphere) {
    double rad = 0.5, dseg = 24.0, drings = 16.0;
    LubeValue err;
    if (argc >= 1 && !get_num(vm, argv[0], "sphere() radius", &rad, &err)) return err;
    if (argc >= 2 && !get_num(vm, argv[1], "sphere() segments", &dseg, &err)) return err;
    if (argc == 3 && !get_num(vm, argv[2], "sphere() rings", &drings, &err)) return err;
    if (!(rad > 0.0 && dseg >= 3.0 && dseg <= 1024.0 && dseg == floor(dseg) &&
          drings >= 2.0 && drings <= 1024.0 && drings == floor(drings)))
        return lube->error(vm, "sphere(): radius > 0, segments in 3..1024, rings in 2..1024 required");
    size_t seg = (size_t)dseg, rings = (size_t)drings;
    MeshObj *m;
    LubeValue out = alloc_mesh(vm, (rings + 1) * (seg + 1), rings * seg * 2, &m);
    for (size_t r = 0; r <= rings; r++) {
        double v = (double)r / (double)rings;
        double phi = v * M_PI;
        double sp = sin(phi), cp = cos(phi);
        for (size_t s = 0; s <= seg; s++) {
            double u = (double)s / (double)seg;
            double theta = u * 2.0 * M_PI;
            double nx = sp * sin(theta), ny = cp, nz = sp * cos(theta);
            m->verts[r * (seg + 1) + s] = make_v(nx * rad, ny * rad, nz * rad, nx, ny, nz, u, v);
        }
    }
    size_t ti = 0;
    for (size_t r = 0; r < rings; r++) {
        for (size_t s = 0; s < seg; s++) {
            uint32_t a = (uint32_t)(r * (seg + 1) + s);
            uint32_t b = (uint32_t)((r + 1) * (seg + 1) + s);
            m->idx[ti++] = a;
            m->idx[ti++] = b;
            m->idx[ti++] = b + 1;
            m->idx[ti++] = a;
            m->idx[ti++] = b + 1;
            m->idx[ti++] = a + 1;
        }
    }
    return out;
}

FN(f_cylinder) {
    double rad = 0.5, height = 1.0, dseg = 24.0;
    int capped = 1;
    LubeValue err;
    if (argc >= 1 && !get_num(vm, argv[0], "cylinder() radius", &rad, &err)) return err;
    if (argc >= 2 && !get_num(vm, argv[1], "cylinder() height", &height, &err)) return err;
    if (argc >= 3 && !get_num(vm, argv[2], "cylinder() segments", &dseg, &err)) return err;
    if (argc == 4) {
        if (lube->kind(argv[3]) != LUBE_BOOL) return lube->error(vm, "cylinder(): capped must be a Bool");
        capped = lube->truthy(argv[3]);
    }
    if (!(rad > 0.0 && height > 0.0 && dseg >= 3.0 && dseg <= 1024.0 && dseg == floor(dseg)))
        return lube->error(vm, "cylinder(): radius > 0, height > 0, segments in 3..1024 required");
    size_t seg = (size_t)dseg;
    size_t nverts = 2 * (seg + 1) + (capped ? 2 * (seg + 2) : 0);
    size_t ntris = seg * 2 + (capped ? seg * 2 : 0);
    MeshObj *m;
    LubeValue out = alloc_mesh(vm, nverts, ntris, &m);
    double hy = height * 0.5;
    for (size_t s = 0; s <= seg; s++) {
        double u = (double)s / (double)seg;
        double th = u * 2.0 * M_PI;
        double nx = sin(th), nz = cos(th);
        m->verts[s] = make_v(nx * rad, hy, nz * rad, nx, 0.0, nz, u, 0.0);
        m->verts[(seg + 1) + s] = make_v(nx * rad, -hy, nz * rad, nx, 0.0, nz, u, 1.0);
    }
    size_t ti = 0;
    for (size_t s = 0; s < seg; s++) {
        uint32_t t0 = (uint32_t)s;
        uint32_t b0 = (uint32_t)(seg + 1 + s);
        m->idx[ti++] = t0;
        m->idx[ti++] = b0;
        m->idx[ti++] = b0 + 1;
        m->idx[ti++] = t0;
        m->idx[ti++] = b0 + 1;
        m->idx[ti++] = t0 + 1;
    }
    if (capped) {
        uint32_t top_c = (uint32_t)(2 * (seg + 1));
        m->verts[top_c] = make_v(0.0, hy, 0.0, 0.0, 1.0, 0.0, 0.5, 0.5);
        for (size_t s = 0; s <= seg; s++) {
            double th = ((double)s / (double)seg) * 2.0 * M_PI;
            double sx = sin(th), cz = cos(th);
            m->verts[top_c + 1 + s] = make_v(sx * rad, hy, cz * rad, 0.0, 1.0, 0.0, 0.5 + 0.5 * sx, 0.5 + 0.5 * cz);
        }
        for (size_t s = 0; s < seg; s++) {
            m->idx[ti++] = top_c;
            m->idx[ti++] = top_c + 1 + (uint32_t)s;
            m->idx[ti++] = top_c + 2 + (uint32_t)s;
        }
        uint32_t bot_c = top_c + (uint32_t)(seg + 2);
        m->verts[bot_c] = make_v(0.0, -hy, 0.0, 0.0, -1.0, 0.0, 0.5, 0.5);
        for (size_t s = 0; s <= seg; s++) {
            double th = ((double)s / (double)seg) * 2.0 * M_PI;
            double sx = sin(th), cz = cos(th);
            m->verts[bot_c + 1 + s] = make_v(sx * rad, -hy, cz * rad, 0.0, -1.0, 0.0, 0.5 + 0.5 * sx, 0.5 - 0.5 * cz);
        }
        for (size_t s = 0; s < seg; s++) {
            m->idx[ti++] = bot_c;
            m->idx[ti++] = bot_c + 2 + (uint32_t)s;
            m->idx[ti++] = bot_c + 1 + (uint32_t)s;
        }
    }
    return out;
}

/* Wavefront OBJ parser supporting v, vt, vn, f (triangles & convex polygons, positive & negative indices). */
typedef struct {
    float *data;
    size_t len, cap;
} FloatVec;

static void fv_push(FloatVec *fv, float x) {
    if (fv->len == fv->cap) {
        fv->cap = fv->cap ? fv->cap * 2 : 64;
        fv->data = (float *)realloc(fv->data, fv->cap * sizeof(float));
        if (!fv->data) abort();  /* LCOV_EXCL_LINE */
    }
    fv->data[fv->len++] = x;
}

static int resolve_obj_idx(long raw, size_t count, size_t *out) {
    if (raw > 0 && (size_t)raw <= count) {
        *out = (size_t)(raw - 1);
        return 1;
    }
    if (raw < 0 && (size_t)(-raw) <= count) {
        *out = count - (size_t)(-raw);
        return 1;
    }
    return 0;
}

static LubeValue parse_obj_str(LubeVM *vm, const char *src, int flip_v, const char *origin) {
    FloatVec pos = {0}, uv = {0}, nrm = {0};
    Vert3D *verts = NULL;
    size_t v_len = 0, v_cap = 0;
    uint32_t *idx = NULL;
    size_t i_len = 0, i_cap = 0;

    const char *p = src;
    int line_no = 1;
    LubeValue err = lube->nothing();
    int failed = 0;

    while (*p && !failed) {
        const char *eol = p;
        while (*eol && *eol != '\n') eol++;
        const char *s = p;
        while (s < eol && (*s == ' ' || *s == '\t' || *s == '\r')) s++;
        if (s < eol && *s != '#') {
            if (s[0] == 'v' && (s[1] == ' ' || s[1] == '\t')) {
                char *end1, *end2, *end3;
                double x = strtod(s + 2, &end1);
                double y = strtod(end1, &end2);
                double z = strtod(end2, &end3);
                if (end1 == s + 2 || end2 == end1 || end3 == end2) {
                    err = lube->error(vm, "%s:%d: invalid OBJ vertex 'v'", origin, line_no);
                    failed = 1;
                } else {
                    fv_push(&pos, (float)x);
                    fv_push(&pos, (float)y);
                    fv_push(&pos, (float)z);
                }
            } else if (s[0] == 'v' && s[1] == 't' && (s[2] == ' ' || s[2] == '\t')) {
                char *end1, *end2;
                double u = strtod(s + 3, &end1);
                double v = strtod(end1, &end2);
                if (end1 == s + 3 || end2 == end1) {
                    err = lube->error(vm, "%s:%d: invalid OBJ texcoord 'vt'", origin, line_no);
                    failed = 1;
                } else {
                    fv_push(&uv, (float)u);
                    fv_push(&uv, (float)(flip_v ? 1.0 - v : v));
                }
            } else if (s[0] == 'v' && s[1] == 'n' && (s[2] == ' ' || s[2] == '\t')) {
                char *end1, *end2, *end3;
                double x = strtod(s + 3, &end1);
                double y = strtod(end1, &end2);
                double z = strtod(end2, &end3);
                if (end1 == s + 3 || end2 == end1 || end3 == end2) {
                    err = lube->error(vm, "%s:%d: invalid OBJ normal 'vn'", origin, line_no);
                    failed = 1;
                } else {
                    fv_push(&nrm, (float)x);
                    fv_push(&nrm, (float)y);
                    fv_push(&nrm, (float)z);
                }
            } else if (s[0] == 'f' && (s[1] == ' ' || s[1] == '\t')) {
                const char * cur = s + 2;
                size_t face_start = v_len;
                size_t face_cnt = 0;
                int face_missing_n = 0;
                while (cur < eol && !failed) {
                    while (cur < eol && (*cur == ' ' || *cur == '\t' || *cur == '\r')) cur++;
                    if (cur >= eol || *cur == '#') break;
                    char *endp;
                    long vi = strtol(cur, &endp, 10);
                    size_t pi = 0, ti = 0, ni = 0;
                    int has_t = 0, has_n = 0;
                    if (endp == cur || !resolve_obj_idx(vi, pos.len / 3, &pi)) {
                        err = lube->error(vm, "%s:%d: OBJ face vertex index out of range", origin, line_no);
                        failed = 1;
                        break;
                    }
                    cur = endp;
                    if (cur < eol && *cur == '/') {
                        cur++;
                        if (cur < eol && *cur != '/' && *cur != ' ' && *cur != '\t' && *cur != '\r') {
                            long vti = strtol(cur, &endp, 10);
                            if (endp == cur || !resolve_obj_idx(vti, uv.len / 2, &ti)) {
                                err = lube->error(vm, "%s:%d: OBJ face texcoord index out of range", origin, line_no);
                                failed = 1;
                                break;
                            }
                            has_t = 1;
                            cur = endp;
                        }
                        if (cur < eol && *cur == '/') {
                            cur++;
                            long vni = strtol(cur, &endp, 10);
                            if (endp == cur || !resolve_obj_idx(vni, nrm.len / 3, &ni)) {
                                err = lube->error(vm, "%s:%d: OBJ face normal index out of range", origin, line_no);
                                failed = 1;
                                break;
                            }
                            has_n = 1;
                            cur = endp;
                        }
                    }
                    if (cur < eol && *cur != ' ' && *cur != '\t' && *cur != '\r' && *cur != '#') {
                        err = lube->error(vm, "%s:%d: malformed OBJ face token", origin, line_no);
                        failed = 1;
                        break;
                    }
                    Vert3D vt = make_v(pos.data[pi * 3], pos.data[pi * 3 + 1], pos.data[pi * 3 + 2],
                                       has_n ? nrm.data[ni * 3] : 0.0,
                                       has_n ? nrm.data[ni * 3 + 1] : 0.0,
                                       has_n ? nrm.data[ni * 3 + 2] : 0.0,
                                       has_t ? uv.data[ti * 2] : 0.0,
                                       has_t ? uv.data[ti * 2 + 1] : 0.0);
                    if (!has_n) face_missing_n = 1;
                    if (v_len == v_cap) {
                        v_cap = v_cap ? v_cap * 2 : 64;
                        verts = (Vert3D *)realloc(verts, v_cap * sizeof(Vert3D));
                        if (!verts) abort();  /* LCOV_EXCL_LINE */
                    }
                    verts[v_len++] = vt;
                    face_cnt++;
                }
                if (!failed) {
                    if (face_cnt < 3) {
                        err = lube->error(vm, "%s:%d: OBJ face requires at least 3 vertices", origin, line_no);
                        failed = 1;
                    } else {
                        if (face_missing_n) {
                            Vert3D *a = &verts[face_start], *b = &verts[face_start + 1], *c = &verts[face_start + 2];
                            V3 fn = v3_norm(v3_cross(v3(b->px - a->px, b->py - a->py, b->pz - a->pz),
                                                     v3(c->px - a->px, c->py - a->py, c->pz - a->pz)));
                            for (size_t k = 0; k < face_cnt; k++) {
                                Vert3D *vk = &verts[face_start + k];
                                if (vk->nx == 0.0f && vk->ny == 0.0f && vk->nz == 0.0f) {
                                    vk->nx = (float)fn.x;
                                    vk->ny = (float)fn.y;
                                    vk->nz = (float)fn.z;
                                }
                            }
                        }
                        for (size_t k = 1; k + 1 < face_cnt; k++) {
                            if (i_len + 3 > i_cap) {
                                i_cap = i_cap ? i_cap * 2 : 128;
                                idx = (uint32_t *)realloc(idx, i_cap * sizeof(uint32_t));
                                if (!idx) abort();  /* LCOV_EXCL_LINE */
                            }
                            idx[i_len++] = (uint32_t)face_start;
                            idx[i_len++] = (uint32_t)(face_start + k);
                            idx[i_len++] = (uint32_t)(face_start + k + 1);
                        }
                    }
                }
            }
        }
        p = *eol == '\n' ? eol + 1 : eol;
        line_no++;
    }

    free(pos.data);
    free(uv.data);
    free(nrm.data);

    if (failed) {
        free(verts);
        free(idx);
        return err;
    }
    if (i_len == 0) {
        free(verts);
        free(idx);
        return lube->error(vm, "%s: OBJ contains no faces", origin);
    }

    void *data;
    LubeValue out = lube->new_foreign(vm, MeshType, &data);
    MeshObj *m = (MeshObj *)data;
    m->verts = verts;
    m->idx = idx;
    m->nverts = v_len;
    m->ntris = i_len / 3;
    return out;
}

FN(f_parse_obj) {
    const char *s = lube->str(argv[0], NULL);
    if (!s) return lube->error(vm, "parse_obj() expects a str, got %s", lube->type_name(argv[0]));
    int flip_v = 1;
    if (argc == 2) {
        if (lube->kind(argv[1]) != LUBE_BOOL) return lube->error(vm, "parse_obj(): flip_v must be a Bool");
        flip_v = lube->truthy(argv[1]);
    }
    return parse_obj_str(vm, s, flip_v, "<obj>");
}

FN(f_load_obj) {
    const char *path = lube->str(argv[0], NULL);
    if (!path) return lube->error(vm, "load_obj() expects a file path str, got %s", lube->type_name(argv[0]));
    int flip_v = 1;
    if (argc == 2) {
        if (lube->kind(argv[1]) != LUBE_BOOL) return lube->error(vm, "load_obj(): flip_v must be a Bool");
        flip_v = lube->truthy(argv[1]);
    }
    FILE *f = fopen(path, "rb");
    if (!f) return lube->error(vm, "load_obj(): cannot open '%s': %s", path, strerror(errno));
    size_t cap = 4096, len = 0;
    char *buf = (char *)malloc(cap);
    if (!buf) abort();  /* LCOV_EXCL_LINE */
    size_t got;
    while ((got = fread(buf + len, 1, cap - len - 1, f)) > 0) {
        len += got;
        if (cap - len <= 1) {
            cap *= 2;
            buf = (char *)realloc(buf, cap);
            if (!buf) abort();  /* LCOV_EXCL_LINE */
        }
    }
    fclose(f);
    buf[len] = '\0';
    LubeValue res = parse_obj_str(vm, buf, flip_v, path);
    free(buf);
    return res;
}

FN(p_mesh_vcount) {
    (void)vm;
    (void)argc;
    return lube->number_value((double)((const MeshObj *)lube->foreign(argv[0], MeshType))->nverts);
}

FN(p_mesh_tcount) {
    (void)vm;
    (void)argc;
    return lube->number_value((double)((const MeshObj *)lube->foreign(argv[0], MeshType))->ntris);
}

FN(m_mesh_bounds) {
    (void)argc;
    const MeshObj *m = (const MeshObj *)lube->foreign(argv[0], MeshType);
    V3 lo = v3(m->verts[0].px, m->verts[0].py, m->verts[0].pz);
    V3 hi = lo;
    for (size_t i = 1; i < m->nverts; i++) {
        double x = m->verts[i].px, y = m->verts[i].py, z = m->verts[i].pz;
        if (x < lo.x) lo.x = x;
        if (y < lo.y) lo.y = y;
        if (z < lo.z) lo.z = z;
        if (x > hi.x) hi.x = x;
        if (y > hi.y) hi.y = y;
        if (z > hi.z) hi.z = z;
    }
    LubeValue o = lube->new_object(vm);
    lube->object_set(vm, o, "min", make_vec3(vm, lo));
    lube->object_set(vm, o, "max", make_vec3(vm, hi));
    lube->object_set(vm, o, "center", make_vec3(vm, v3_scale(v3_add(lo, hi), 0.5)));
    lube->object_set(vm, o, "size", make_vec3(vm, v3_sub(hi, lo)));
    return o;
}

FN(m_mesh_compute_normals) {
    (void)vm;
    (void)argc;
    MeshObj *m = (MeshObj *)lube->foreign(argv[0], MeshType);
    mesh_recompute_normals(m);
    return lube->retain(argv[0]);
}

static M4 normal_matrix_of(const M4 *model) {
    M4 inv;
    if (m4_invert(model, &inv)) return m4_transpose(&inv);
    return *model;
}

FN(m_mesh_transform) {
    (void)argc;
    const MeshObj *src = (const MeshObj *)lube->foreign(argv[0], MeshType);
    const M4 *xf = (const M4 *)lube->foreign(argv[1], Mat4Type);
    if (!xf) return lube->error(vm, "Mesh.transform() expects a Mat4, got %s", lube->type_name(argv[1]));
    M4 nm = normal_matrix_of(xf);
    MeshObj *dst;
    LubeValue out = alloc_mesh(vm, src->nverts, src->ntris, &dst);
    memcpy(dst->idx, src->idx, src->ntris * 3 * sizeof(uint32_t));
    for (size_t i = 0; i < src->nverts; i++) {
        Vert3D v = src->verts[i];
        V3 p = m4_transform_point(xf, v3(v.px, v.py, v.pz));
        V3 n = v3_norm(m4_transform_dir(&nm, v3(v.nx, v.ny, v.nz)));
        v.px = (float)p.x; v.py = (float)p.y; v.pz = (float)p.z;
        v.nx = (float)n.x; v.ny = (float)n.y; v.nz = (float)n.z;
        dst->verts[i] = v;
    }
    return out;
}

FN(m_mesh_merge) {
    (void)argc;
    const MeshObj *a = (const MeshObj *)lube->foreign(argv[0], MeshType);
    const MeshObj *b = (const MeshObj *)lube->foreign(argv[1], MeshType);
    if (!b) return lube->error(vm, "Mesh.merge() expects a Mesh, got %s", lube->type_name(argv[1]));
    MeshObj *dst;
    LubeValue out = alloc_mesh(vm, a->nverts + b->nverts, a->ntris + b->ntris, &dst);
    memcpy(dst->verts, a->verts, a->nverts * sizeof(Vert3D));
    memcpy(dst->verts + a->nverts, b->verts, b->nverts * sizeof(Vert3D));
    memcpy(dst->idx, a->idx, a->ntris * 3 * sizeof(uint32_t));
    uint32_t base = (uint32_t)a->nverts;
    for (size_t i = 0; i < b->ntris * 3; i++)
        dst->idx[a->ntris * 3 + i] = b->idx[i] + base;
    return out;
}

/* ======================================================================
 * Software 3D Rasterizer Pipeline (Renderer)
 * ==================================================================== */

#define MAX_LIGHTS 8

typedef struct {
    int point;
    V3 v;
    float r, g, b;
    float range;
} Light3D;

typedef struct {
    float cx, cy, cz, cw;
    float wx, wy, wz;
    float nx, ny, nz;
    float u, v;
    float r, g, b, a;
    float dist;
} ClipVert;

typedef struct {
    int w, h;
    float *depth;
    float amb_r, amb_g, amb_b;
    Light3D lights[MAX_LIGHTS];
    int nlights;
    int fog_on;
    float fog_r, fog_g, fog_b, fog_near, fog_far;
    int shadow_size;
    int shadow_on;
    float shadow_bias;
    float *shadow_buf;
    M4 shadow_vp;
    ClipVert *scratch;
    size_t scratch_cap;
} RendererObj;

static void renderer_release(void *data) {
    RendererObj *r = (RendererObj *)data;
    free(r->depth);
    free(r->shadow_buf);
    free(r->scratch);
}

static int renderer_describe(const void *data, char *buf, size_t size) {
    const RendererObj *r = (const RendererObj *)data;
    return snprintf(buf, size, "Renderer(%d x %d, %d lights)", r->w, r->h, r->nlights);
}

static void ensure_depth(RendererObj *r, int w, int h) {
    if (r->w == w && r->h == h && r->depth) return;
    free(r->depth);
    r->w = w;
    r->h = h;
    size_t n = (size_t)w * (size_t)h;
    r->depth = (float *)malloc((n ? n : 1) * sizeof(float));
    if (!r->depth) abort();  /* LCOV_EXCL_LINE */
    for (size_t i = 0; i < n; i++) r->depth[i] = 1.0f;
}

static void reset_depth(RendererObj *r) {
    size_t n = (size_t)r->w * (size_t)r->h;
    for (size_t i = 0; i < n; i++) r->depth[i] = 1.0f;
}

static void set_default_light(RendererObj *r) {
    r->amb_r = r->amb_g = r->amb_b = 0.2f;
    r->nlights = 1;
    r->lights[0].point = 0;
    r->lights[0].v = v3_norm(v3(0.45, 0.8, 0.55));
    r->lights[0].r = r->lights[0].g = r->lights[0].b = 0.85f;
    r->lights[0].range = 0.0f;
}

FN(f_renderer) {
    int w = 0, h = 0;
    if (argc == 1)
        return lube->error(vm, "Renderer() expects 0 or 2 (width, height) arguments, got 1");
    if (argc == 2) {
        double dw, dh;
        LubeValue err;
        if (!get_num(vm, argv[0], "Renderer() width", &dw, &err) ||
            !get_num(vm, argv[1], "Renderer() height", &dh, &err))
            return err;
        if (!(dw >= 1.0 && dw <= 16384.0 && dw == floor(dw) &&
              dh >= 1.0 && dh <= 16384.0 && dh == floor(dh) && dw * dh <= 67108864.0))
            return lube->error(vm, "Renderer(): width and height must be integers in 1..16384");
        w = (int)dw;
        h = (int)dh;
    }
    void *data;
    LubeValue out = lube->new_foreign(vm, RendererType, &data);
    RendererObj *r = (RendererObj *)data;
    set_default_light(r);
    if (w > 0) ensure_depth(r, w, h);
    return out;
}

FN(p_ren_width) { (void)vm; (void)argc; return lube->number_value(((const RendererObj *)lube->foreign(argv[0], RendererType))->w); }
FN(p_ren_height) { (void)vm; (void)argc; return lube->number_value(((const RendererObj *)lube->foreign(argv[0], RendererType))->h); }
FN(p_ren_lights) { (void)vm; (void)argc; return lube->number_value(((const RendererObj *)lube->foreign(argv[0], RendererType))->nlights); }

FN(m_ren_clear) {
    RendererObj *r = (RendererObj *)lube->foreign(argv[0], RendererType);
    uint32_t *px;
    int w, h;
    if (!gfx_api->get_canvas(argv[1], &px, &w, &h))
        return lube->error(vm, "Renderer.clear() target must be a gfx.Window or gfx.Image, got %s", lube->type_name(argv[1]));
    uint32_t col = 0xFF000000u;
    LubeValue err;
    if (argc == 3 && !get_color(vm, argv[2], "Renderer.clear() color", &col, &err)) return err;
    ensure_depth(r, w, h);
    reset_depth(r);
    size_t n = (size_t)w * (size_t)h;
    for (size_t i = 0; i < n; i++) px[i] = col;
    return lube->nothing();
}

FN(m_ren_clear_depth) {
    RendererObj *r = (RendererObj *)lube->foreign(argv[0], RendererType);
    if (argc == 2) return lube->error(vm, "Renderer.clear_depth() expects 0 or 2 (width, height) arguments");
    if (argc == 3) {
        double dw, dh;
        LubeValue err;
        if (!get_num(vm, argv[1], "Renderer.clear_depth() width", &dw, &err) ||
            !get_num(vm, argv[2], "Renderer.clear_depth() height", &dh, &err))
            return err;
        if (!(dw >= 1.0 && dw <= 16384.0 && dw == floor(dw) &&
              dh >= 1.0 && dh <= 16384.0 && dh == floor(dh) && dw * dh <= 67108864.0))
            return lube->error(vm, "Renderer.clear_depth(): width and height must be integers in 1..16384");
        ensure_depth(r, (int)dw, (int)dh);
    }
    reset_depth(r);
    return lube->nothing();
}

FN(m_ren_depth_at) {
    (void)argc;
    const RendererObj *r = (const RendererObj *)lube->foreign(argv[0], RendererType);
    double dx, dy;
    LubeValue err;
    if (!get_num(vm, argv[1], "Renderer.depth_at() x", &dx, &err) ||
        !get_num(vm, argv[2], "Renderer.depth_at() y", &dy, &err))
        return err;
    if (!r->depth || dx != floor(dx) || dy != floor(dy) ||
        dx < 0.0 || dx >= (double)r->w || dy < 0.0 || dy >= (double)r->h)
        return lube->error(vm, "Renderer.depth_at(): coordinates out of depth buffer bounds");
    return lube->number_value((double)r->depth[(size_t)(int)dy * (size_t)r->w + (size_t)(int)dx]);
}

FN(m_ren_set_ambient) {
    RendererObj *r = (RendererObj *)lube->foreign(argv[0], RendererType);
    LubeValue err;
    if (argc == 2) {
        double v;
        if (!get_num(vm, argv[1], "Renderer.set_ambient()", &v, &err)) return err;
        r->amb_r = r->amb_g = r->amb_b = (float)(v < 0.0 ? 0.0 : v);
        return lube->retain(argv[0]);
    }
    if (argc == 4) {
        double ar, ag, ab;
        if (!get_num(vm, argv[1], "Renderer.set_ambient() r", &ar, &err) ||
            !get_num(vm, argv[2], "Renderer.set_ambient() g", &ag, &err) ||
            !get_num(vm, argv[3], "Renderer.set_ambient() b", &ab, &err))
            return err;
        r->amb_r = (float)(ar < 0.0 ? 0.0 : ar);
        r->amb_g = (float)(ag < 0.0 ? 0.0 : ag);
        r->amb_b = (float)(ab < 0.0 ? 0.0 : ab);
        return lube->retain(argv[0]);
    }
    return lube->error(vm, "Renderer.set_ambient() expects 1 (intensity) or 3 (r, g, b) Numbers");
}

FN(m_ren_clear_lights) {
    (void)vm;
    (void)argc;
    RendererObj *r = (RendererObj *)lube->foreign(argv[0], RendererType);
    r->nlights = 0;
    return lube->retain(argv[0]);
}

static int parse_dir_light(LubeVM *vm, int argc, const LubeValue *argv, const char *fn, Light3D *out, LubeValue *err) {
    V3 dir;
    double intensity = 1.0;
    uint32_t col = 0xFFFFFFFFu;
    if (!get_vec3(vm, argv[1], fn, &dir, err)) return 0;
    if (argc >= 3 && !get_num(vm, argv[2], fn, &intensity, err)) return 0;
    if (argc == 4 && !get_color(vm, argv[3], fn, &col, err)) return 0;
    if (v3_len(dir) < 1e-18) {
        *err = lube->error(vm, "%s: light direction must be non-zero", fn);
        return 0;
    }
    if (intensity < 0.0) intensity = 0.0;
    float cr, cg, cb, ca;
    unpack_argb(col, &cr, &cg, &cb, &ca);
    (void)ca;
    out->point = 0;
    out->v = v3_norm(dir);
    out->r = cr * (float)intensity;
    out->g = cg * (float)intensity;
    out->b = cb * (float)intensity;
    out->range = 0.0f;
    return 1;
}

FN(m_ren_set_light) {
    RendererObj *r = (RendererObj *)lube->foreign(argv[0], RendererType);
    Light3D l;
    LubeValue err;
    if (!parse_dir_light(vm, argc, argv, "Renderer.set_light()", &l, &err)) return err;
    r->lights[0] = l;
    r->nlights = 1;
    return lube->retain(argv[0]);
}

FN(m_ren_add_dir_light) {
    RendererObj *r = (RendererObj *)lube->foreign(argv[0], RendererType);
    if (r->nlights >= MAX_LIGHTS) return lube->error(vm, "Renderer.add_dir_light(): maximum of %d lights reached", MAX_LIGHTS);
    Light3D l;
    LubeValue err;
    if (!parse_dir_light(vm, argc, argv, "Renderer.add_dir_light()", &l, &err)) return err;
    r->lights[r->nlights++] = l;
    return lube->retain(argv[0]);
}

FN(m_ren_add_point_light) {
    RendererObj *r = (RendererObj *)lube->foreign(argv[0], RendererType);
    if (r->nlights >= MAX_LIGHTS) return lube->error(vm, "Renderer.add_point_light(): maximum of %d lights reached", MAX_LIGHTS);
    V3 pos;
    double intensity = 1.0, range = 20.0;
    uint32_t col = 0xFFFFFFFFu;
    LubeValue err;
    if (!get_vec3(vm, argv[1], "Renderer.add_point_light() pos", &pos, &err)) return err;
    if (argc >= 3 && !get_num(vm, argv[2], "Renderer.add_point_light() intensity", &intensity, &err)) return err;
    if (argc >= 4 && !get_color(vm, argv[3], "Renderer.add_point_light() color", &col, &err)) return err;
    if (argc == 5 && !get_num(vm, argv[4], "Renderer.add_point_light() range", &range, &err)) return err;
    if (!(range > 0.0)) return lube->error(vm, "Renderer.add_point_light(): range must be > 0");
    if (intensity < 0.0) intensity = 0.0;
    float cr, cg, cb, ca;
    unpack_argb(col, &cr, &cg, &cb, &ca);
    (void)ca;
    Light3D *l = &r->lights[r->nlights++];
    l->point = 1;
    l->v = pos;
    l->r = cr * (float)intensity;
    l->g = cg * (float)intensity;
    l->b = cb * (float)intensity;
    l->range = (float)range;
    return lube->retain(argv[0]);
}

FN(m_ren_set_fog) {
    (void)argc;
    RendererObj *r = (RendererObj *)lube->foreign(argv[0], RendererType);
    uint32_t col;
    double fn, ff;
    LubeValue err;
    if (!get_color(vm, argv[1], "Renderer.set_fog() color", &col, &err) ||
        !get_num(vm, argv[2], "Renderer.set_fog() near", &fn, &err) ||
        !get_num(vm, argv[3], "Renderer.set_fog() far", &ff, &err))
        return err;
    if (!(fn >= 0.0 && ff > fn)) return lube->error(vm, "Renderer.set_fog(): expected 0 <= near < far");
    float fa;
    unpack_argb(col, &r->fog_r, &r->fog_g, &r->fog_b, &fa);
    (void)fa;
    r->fog_near = (float)fn;
    r->fog_far = (float)ff;
    r->fog_on = 1;
    return lube->retain(argv[0]);
}

FN(m_ren_clear_fog) {
    (void)vm;
    (void)argc;
    RendererObj *r = (RendererObj *)lube->foreign(argv[0], RendererType);
    r->fog_on = 0;
    return lube->retain(argv[0]);
}

/* 2x2 Percentage-Closer Filtering (PCF) shadow map visibility in [0..1] (1 = lit, 0 = shadowed). */
static float sample_shadow_pcf(const RendererObj *r, V3 wp) {
    double cx, cy, cz, cw;
    m4_mul_vec4(&r->shadow_vp, wp.x, wp.y, wp.z, 1.0, &cx, &cy, &cz, &cw);
    double iw = fabs(cw) > 1e-12 ? 1.0 / cw : 1.0;
    double nx = cx * iw, ny = cy * iw, nz = cz * iw;
    if (nx < -1.0 || nx > 1.0 || ny < -1.0 || ny > 1.0 || nz < -1.0 || nz > 1.0)
        return 1.0f;
    int sz = r->shadow_size;
    float fx = (float)((nx + 1.0) * 0.5 * (double)sz) - 0.5f;
    float fy = (float)((1.0 - ny) * 0.5 * (double)sz) - 0.5f;
    float lz = (float)((nz + 1.0) * 0.5) - r->shadow_bias;
    int x0 = (int)floorf(fx), y0 = (int)floorf(fy);
    float tx = fx - (float)x0, ty = fy - (float)y0;
    int ix0 = x0 < 0 ? 0 : (x0 >= sz ? sz - 1 : x0);
    int ix1 = (x0 + 1) < 0 ? 0 : ((x0 + 1) >= sz ? sz - 1 : (x0 + 1));
    int iy0 = y0 < 0 ? 0 : (y0 >= sz ? sz - 1 : y0);
    int iy1 = (y0 + 1) < 0 ? 0 : ((y0 + 1) >= sz ? sz - 1 : (y0 + 1));
    float s00 = lz <= r->shadow_buf[(size_t)iy0 * (size_t)sz + (size_t)ix0] ? 1.0f : 0.0f;
    float s10 = lz <= r->shadow_buf[(size_t)iy0 * (size_t)sz + (size_t)ix1] ? 1.0f : 0.0f;
    float s01 = lz <= r->shadow_buf[(size_t)iy1 * (size_t)sz + (size_t)ix0] ? 1.0f : 0.0f;
    float s11 = lz <= r->shadow_buf[(size_t)iy1 * (size_t)sz + (size_t)ix1] ? 1.0f : 0.0f;
    return s00 * (1.0f - tx) * (1.0f - ty) + s10 * tx * (1.0f - ty) +
           s01 * (1.0f - tx) * ty + s11 * tx * ty;
}

typedef struct {
    float spec_str;
    float shininess;
    float sss;
    float sss_r, sss_g, sss_b;
    int use_shadows;
} ShadeParams;

/* Evaluates ambient + diffuse (+ optional subsurface skin wrap) and separate Blinn-Phong specular. */
static void shade_point(const RendererObj *r, V3 wp, V3 wn, V3 cam_pos, const ShadeParams *sp,
                        float *dr, float *dg, float *db, float *sr, float *sg, float *sb) {
    float tr = r->amb_r, tg = r->amb_g, tb = r->amb_b;
    float tsr = 0.0f, tsg = 0.0f, tsb = 0.0f;
    V3 view_dir = v3_norm(v3_sub(cam_pos, wp));
    for (int i = 0; i < r->nlights; i++) {
        const Light3D *l = &r->lights[i];
        V3 ldir;
        float atten = 1.0f;
        if (l->point) {
            V3 diff = v3_sub(l->v, wp);
            double d = v3_len(diff);
            if (d >= (double)l->range) continue;
            ldir = d > 1e-12 ? v3_scale(diff, 1.0 / d) : v3(0.0, 1.0, 0.0);
            float t = 1.0f - (float)(d / (double)l->range);
            atten = t * t;
        } else {
            ldir = l->v;
            if (i == 0 && sp->use_shadows && r->shadow_on) {
                V3 sp_pt = v3_add(wp, v3_scale(wn, (double)r->shadow_bias * 3.5));
                atten *= sample_shadow_pcf(r, sp_pt);
            }
        }
        double ndotl = v3_dot(wn, ldir);
        if (sp->sss > 0.0f) {
            float core = ndotl > 0.0 ? (float)ndotl : 0.0f;
            float wrap_v = ((float)ndotl + sp->sss) / (1.0f + sp->sss);
            if (wrap_v < 0.0f) wrap_v = 0.0f;
            float back = ndotl < 0.0 ? (float)(-ndotl) * 0.18f * sp->sss : 0.0f;
            float scat = (wrap_v > core ? (wrap_v - core) : 0.0f) + back;
            /* Subsurface scatter partially bleeds even into soft shadow penumbra */
            float sss_atten = atten * 0.7f + 0.3f * (l->point ? atten : 1.0f);
            tr += l->r * (core * atten + scat * sp->sss_r * sss_atten);
            tg += l->g * (core * atten + scat * sp->sss_g * sss_atten);
            tb += l->b * (core * atten + scat * sp->sss_b * sss_atten);
        } else if (ndotl > 0.0) {
            float diff_k = (float)ndotl * atten;
            tr += l->r * diff_k;
            tg += l->g * diff_k;
            tb += l->b * diff_k;
        }
        if (ndotl > 0.0 && sp->spec_str > 0.0f && atten > 0.0f) {
            V3 h = v3_norm(v3_add(ldir, view_dir));
            double ndoth = v3_dot(wn, h);
            if (ndoth > 0.0) {
                float spec_k = sp->spec_str * (float)pow(ndoth, (double)sp->shininess) * atten;
                tsr += l->r * spec_k;
                tsg += l->g * spec_k;
                tsb += l->b * spec_k;
            }
        }
    }
    *dr = tr; *dg = tg; *db = tb;
    *sr = tsr; *sg = tsg; *sb = tsb;
}

/* Signed distance to each of the 6 homogeneous frustum clip planes (>= 0 means inside). */
static float plane_eval(const ClipVert *v, int plane) {
    switch (plane) {
    case 0: return v->cw + v->cz;  /* near:   z >= -w */
    case 1: return v->cw - v->cz;  /* far:    z <=  w */
    case 2: return v->cw + v->cx;  /* left:   x >= -w */
    case 3: return v->cw - v->cx;  /* right:  x <=  w */
    case 4: return v->cw + v->cy;  /* bottom: y >= -w */
    default: return v->cw - v->cy; /* top:    y <=  w */
    }
}

static ClipVert lerp_clip_vert(const ClipVert *a, const ClipVert *b, float t) {
    ClipVert o;
    o.cx = a->cx + (b->cx - a->cx) * t;
    o.cy = a->cy + (b->cy - a->cy) * t;
    o.cz = a->cz + (b->cz - a->cz) * t;
    o.cw = a->cw + (b->cw - a->cw) * t;
    o.wx = a->wx + (b->wx - a->wx) * t;
    o.wy = a->wy + (b->wy - a->wy) * t;
    o.wz = a->wz + (b->wz - a->wz) * t;
    o.nx = a->nx + (b->nx - a->nx) * t;
    o.ny = a->ny + (b->ny - a->ny) * t;
    o.nz = a->nz + (b->nz - a->nz) * t;
    o.u = a->u + (b->u - a->u) * t;
    o.v = a->v + (b->v - a->v) * t;
    o.r = a->r + (b->r - a->r) * t;
    o.g = a->g + (b->g - a->g) * t;
    o.b = a->b + (b->b - a->b) * t;
    o.a = a->a + (b->a - a->a) * t;
    o.dist = a->dist + (b->dist - a->dist) * t;
    return o;
}

/* Sutherland-Hodgman polygon clipping against 1 homogeneous frustum plane. */
static int clip_poly_plane(const ClipVert *in, int nin, int plane, ClipVert *out) {
    int nout = 0;
    const ClipVert *prev = &in[nin - 1];
    float d_prev = plane_eval(prev, plane);
    for (int i = 0; i < nin; i++) {
        const ClipVert *cur = &in[i];
        float d_cur = plane_eval(cur, plane);
        if (d_cur >= 0.0f) {
            if (d_prev < 0.0f) {
                float t = d_prev / (d_prev - d_cur);
                out[nout++] = lerp_clip_vert(prev, cur, t);
            }
            out[nout++] = *cur;
        } else if (d_prev >= 0.0f) {
            float t = d_prev / (d_prev - d_cur);
            out[nout++] = lerp_clip_vert(prev, cur, t);
        }
        prev = cur;
        d_prev = d_cur;
    }
    return nout;
}

static uint32_t pack_color(float r, float g, float b, float a) {
    uint32_t ir = r <= 0.0f ? 0u : r >= 1.0f ? 255u : (uint32_t)(r * 255.0f + 0.5f);
    uint32_t ig = g <= 0.0f ? 0u : g >= 1.0f ? 255u : (uint32_t)(g * 255.0f + 0.5f);
    uint32_t ib = b <= 0.0f ? 0u : b >= 1.0f ? 255u : (uint32_t)(b * 255.0f + 0.5f);
    uint32_t ia = a <= 0.0f ? 0u : a >= 1.0f ? 255u : (uint32_t)(a * 255.0f + 0.5f);
    return (ia << 24) | (ir << 16) | (ig << 8) | ib;
}

static uint32_t blend_pixel(uint32_t dst, uint32_t src) {
    uint32_t sa = (src >> 24) & 0xFFu;
    if (sa == 255u) return src;
    if (sa == 0u) return dst;
    uint32_t ia = 255u - sa;
    uint32_t r = (((src >> 16) & 0xFFu) * sa + ((dst >> 16) & 0xFFu) * ia + 127u) / 255u;
    uint32_t g = (((src >> 8) & 0xFFu) * sa + ((dst >> 8) & 0xFFu) * ia + 127u) / 255u;
    uint32_t b = ((src & 0xFFu) * sa + (dst & 0xFFu) * ia + 127u) / 255u;
    uint32_t da = ((dst >> 24) & 0xFFu);
    uint32_t oa = sa + (da * ia + 127u) / 255u;
    return (oa << 24) | (r << 16) | (g << 8) | b;
}

static int wrap_coord(int c, int size, int clamp_mode) {
    if (clamp_mode) return c < 0 ? 0 : c >= size ? size - 1 : c;
    int m = c % size;
    return m < 0 ? m + size : m;
}

static void sample_texture(const uint32_t *tex, int tw, int th, float u, float v,
                           int bilinear, int clamp_mode,
                           float *or_c, float *og_c, float *ob_c, float *oa_c) {
    if (!bilinear) {
        int ix = wrap_coord((int)floorf(u * (float)tw), tw, clamp_mode);
        int iy = wrap_coord((int)floorf(v * (float)th), th, clamp_mode);
        unpack_argb(tex[(size_t)iy * (size_t)tw + (size_t)ix], or_c, og_c, ob_c, oa_c);
        return;
    }
    float fx = u * (float)tw - 0.5f;
    float fy = v * (float)th - 0.5f;
    int x0 = (int)floorf(fx), y0 = (int)floorf(fy);
    float tx = fx - (float)x0, ty = fy - (float)y0;
    int ix0 = wrap_coord(x0, tw, clamp_mode), ix1 = wrap_coord(x0 + 1, tw, clamp_mode);
    int iy0 = wrap_coord(y0, th, clamp_mode), iy1 = wrap_coord(y0 + 1, th, clamp_mode);
    float r00, g00, b00, a00, r10, g10, b10, a10, r01, g01, b01, a01, r11, g11, b11, a11;
    unpack_argb(tex[(size_t)iy0 * (size_t)tw + (size_t)ix0], &r00, &g00, &b00, &a00);
    unpack_argb(tex[(size_t)iy0 * (size_t)tw + (size_t)ix1], &r10, &g10, &b10, &a10);
    unpack_argb(tex[(size_t)iy1 * (size_t)tw + (size_t)ix0], &r01, &g01, &b01, &a01);
    unpack_argb(tex[(size_t)iy1 * (size_t)tw + (size_t)ix1], &r11, &g11, &b11, &a11);
    float w00 = (1.0f - tx) * (1.0f - ty), w10 = tx * (1.0f - ty);
    float w01 = (1.0f - tx) * ty, w11 = tx * ty;
    *or_c = r00 * w00 + r10 * w10 + r01 * w01 + r11 * w11;
    *og_c = g00 * w00 + g10 * w10 + g01 * w01 + g11 * w11;
    *ob_c = b00 * w00 + b10 * w10 + b01 * w01 + b11 * w11;
    *oa_c = a00 * w00 + a10 * w10 + a01 * w01 + a11 * w11;
}

/* Clips a 3D line segment in homogeneous clip space against all 6 frustum planes and draws it with optional Z-test. */
static int draw_clipped_line(RendererObj *r, uint32_t *fb, int w, int h,
                             ClipVert a, ClipVert b, uint32_t col, int depth_test, int depth_write) {
    float t0 = 0.0f, t1 = 1.0f;
    for (int p = 0; p < 6; p++) {
        float da = plane_eval(&a, p);
        float db = plane_eval(&b, p);
        if (da < 0.0f && db < 0.0f) return 0;
        if (da < 0.0f || db < 0.0f) {
            float t = da / (da - db);
            if (da < 0.0f) {
                if (t > t0) t0 = t;
            } else {
                if (t < t1) t1 = t;
            }
            if (t0 > t1) return 0;
        }
    }
    ClipVert c0 = lerp_clip_vert(&a, &b, t0);
    ClipVert c1 = lerp_clip_vert(&a, &b, t1);
    if (c0.cw <= 1e-6f || c1.cw <= 1e-6f) return 0;

    float iw0 = 1.0f / c0.cw, iw1 = 1.0f / c1.cw;
    float x0 = (c0.cx * iw0 + 1.0f) * 0.5f * (float)w;
    float y0 = (1.0f - c0.cy * iw0) * 0.5f * (float)h;
    float z0 = (c0.cz * iw0 + 1.0f) * 0.5f;
    float x1 = (c1.cx * iw1 + 1.0f) * 0.5f * (float)w;
    float y1 = (1.0f - c1.cy * iw1) * 0.5f * (float)h;
    float z1 = (c1.cz * iw1 + 1.0f) * 0.5f;

    float dx = x1 - x0, dy = y1 - y0;
    float adx = fabsf(dx), ady = fabsf(dy);
    int steps = (int)ceilf(adx > ady ? adx : ady);
    if (steps < 1) steps = 1;
    float inv_s = 1.0f / (float)steps;
    for (int i = 0; i <= steps; i++) {
        float t = (float)i * inv_s;
        int ix = (int)floorf(x0 + dx * t);
        int iy = (int)floorf(y0 + dy * t);
        if (ix >= 0 && ix < w && iy >= 0 && iy < h) {
            size_t idx = (size_t)iy * (size_t)w + (size_t)ix;
            float z = z0 + (z1 - z0) * t;
            if (!depth_test || z <= r->depth[idx]) {
                fb[idx] = blend_pixel(fb[idx], col);
                if (depth_write) r->depth[idx] = z;
            }
        }
    }
    return 1;
}

typedef struct {
    const uint32_t *tex;
    int tw, th;
    const uint32_t *norm_tex;
    int ntw, nth;
    float norm_str;
    const uint32_t *spec_tex;
    int stw, sth;
    int bilinear;
    int clamp_uv;
    int depth_test;
    int depth_write;
    int phong;
    int two_sided;
    V3 cam_pos;
    ShadeParams sp;
} RasterOpts;

/* Depth-only triangle rasterizer for directional shadow map pass. */
static void raster_shadow_tri(float *sbuf, int sw, const ClipVert *v0, const ClipVert *v1, const ClipVert *v2) {
    float iw0 = 1.0f / v0->cw, iw1 = 1.0f / v1->cw, iw2 = 1.0f / v2->cw;
    float x0 = (v0->cx * iw0 + 1.0f) * 0.5f * (float)sw;
    float y0 = (1.0f - v0->cy * iw0) * 0.5f * (float)sw;
    float z0 = (v0->cz * iw0 + 1.0f) * 0.5f;
    float x1 = (v1->cx * iw1 + 1.0f) * 0.5f * (float)sw;
    float y1 = (1.0f - v1->cy * iw1) * 0.5f * (float)sw;
    float z1 = (v1->cz * iw1 + 1.0f) * 0.5f;
    float x2 = (v2->cx * iw2 + 1.0f) * 0.5f * (float)sw;
    float y2 = (1.0f - v2->cy * iw2) * 0.5f * (float)sw;
    float z2 = (v2->cz * iw2 + 1.0f) * 0.5f;

    float area = (x2 - x0) * (y1 - y0) - (y2 - y0) * (x1 - x0);
    if (area <= 1e-6f) return;
    float inv_area = 1.0f / area;

    int min_x = (int)floorf(x0 < x1 ? (x0 < x2 ? x0 : x2) : (x1 < x2 ? x1 : x2));
    int max_x = (int)ceilf(x0 > x1 ? (x0 > x2 ? x0 : x2) : (x1 > x2 ? x1 : x2));
    int min_y = (int)floorf(y0 < y1 ? (y0 < y2 ? y0 : y2) : (y1 < y2 ? y1 : y2));
    int max_y = (int)ceilf(y0 > y1 ? (y0 > y2 ? y0 : y2) : (y1 > y2 ? y1 : y2));
    if (min_x < 0) min_x = 0;
    if (min_y < 0) min_y = 0;
    if (max_x >= sw) max_x = sw - 1;
    if (max_y >= sw) max_y = sw - 1;
    if (min_x > max_x || min_y > max_y) return;

    float dx12 = y2 - y1, dy12 = x1 - x2;
    float dx20 = y0 - y2, dy20 = x2 - x0;
    float dx01 = y1 - y0, dy01 = x0 - x1;
    float sx0 = (float)min_x + 0.5f, sy0 = (float)min_y + 0.5f;
    float w0_row = (x1 - x2) * (sy0 - y2) - (y1 - y2) * (sx0 - x2);
    float w1_row = (x2 - x0) * (sy0 - y0) - (y2 - y0) * (sx0 - x0);
    float w2_row = (x0 - x1) * (sy0 - y1) - (y0 - y1) * (sx0 - x1);

    for (int py = min_y; py <= max_y; py++) {
        float e0 = w0_row, e1 = w1_row, e2 = w2_row;
        size_t row_off = (size_t)py * (size_t)sw;
        for (int px = min_x; px <= max_x; px++) {
            if (e0 >= -1e-5f && e1 >= -1e-5f && e2 >= -1e-5f) {
                float b0 = e0 * inv_area, b1 = e1 * inv_area, b2 = 1.0f - b0 - b1;
                float z = b0 * z0 + b1 * z1 + b2 * z2;
                size_t idx = row_off + (size_t)px;
                if (z < sbuf[idx]) sbuf[idx] = z;
            }
            e0 += dx12; e1 += dx20; e2 += dx01;
        }
        w0_row += dy12; w1_row += dy20; w2_row += dy01;
    }
}

/* Perspective-correct barycentric triangle rasterizer. Expects screen-CCW (front-facing, area2 < 0) vertices. */
static void raster_tri(RendererObj *r, uint32_t *fb, int w, int h,
                       const ClipVert *v0, const ClipVert *v1, const ClipVert *v2,
                       const RasterOpts *opt) {
    float iw0 = 1.0f / v0->cw, iw1 = 1.0f / v1->cw, iw2 = 1.0f / v2->cw;
    float x0 = (v0->cx * iw0 + 1.0f) * 0.5f * (float)w;
    float y0 = (1.0f - v0->cy * iw0) * 0.5f * (float)h;
    float z0 = (v0->cz * iw0 + 1.0f) * 0.5f;

    float x1 = (v1->cx * iw1 + 1.0f) * 0.5f * (float)w;
    float y1 = (1.0f - v1->cy * iw1) * 0.5f * (float)h;
    float z1 = (v1->cz * iw1 + 1.0f) * 0.5f;

    float x2 = (v2->cx * iw2 + 1.0f) * 0.5f * (float)w;
    float y2 = (1.0f - v2->cy * iw2) * 0.5f * (float)h;
    float z2 = (v2->cz * iw2 + 1.0f) * 0.5f;

    /* Positive area for screen-space Y-down CCW triangle: (x2-x0)*(y1-y0) - (y2-y0)*(x1-x0) > 0 */
    float area = (x2 - x0) * (y1 - y0) - (y2 - y0) * (x1 - x0);
    if (area <= 1e-6f) return;
    float inv_area = 1.0f / area;

    float min_xf = x0 < x1 ? (x0 < x2 ? x0 : x2) : (x1 < x2 ? x1 : x2);
    float max_xf = x0 > x1 ? (x0 > x2 ? x0 : x2) : (x1 > x2 ? x1 : x2);
    float min_yf = y0 < y1 ? (y0 < y2 ? y0 : y2) : (y1 < y2 ? y1 : y2);
    float max_yf = y0 > y1 ? (y0 > y2 ? y0 : y2) : (y1 > y2 ? y1 : y2);

    int min_x = (int)floorf(min_xf);
    int max_x = (int)ceilf(max_xf);
    int min_y = (int)floorf(min_yf);
    int max_y = (int)ceilf(max_yf);
    if (min_x < 0) min_x = 0;
    if (min_y < 0) min_y = 0;
    if (max_x >= w) max_x = w - 1;
    if (max_y >= h) max_y = h - 1;
    if (min_x > max_x || min_y > max_y) return;

    float r0w = v0->r * iw0, g0w = v0->g * iw0, b0w = v0->b * iw0, a0w = v0->a * iw0;
    float r1w = v1->r * iw1, g1w = v1->g * iw1, b1w = v1->b * iw1, a1w = v1->a * iw1;
    float r2w = v2->r * iw2, g2w = v2->g * iw2, b2w = v2->b * iw2, a2w = v2->a * iw2;
    float u0w = v0->u * iw0, v0w = v0->v * iw0;
    float u1w = v1->u * iw1, v1w = v1->v * iw1;
    float u2w = v2->u * iw2, v2w = v2->v * iw2;
    float d0w = v0->dist * iw0, d1w = v1->dist * iw1, d2w = v2->dist * iw2;

    float wx0w = v0->wx * iw0, wy0w = v0->wy * iw0, wz0w = v0->wz * iw0;
    float wx1w = v1->wx * iw1, wy1w = v1->wy * iw1, wz1w = v1->wz * iw1;
    float wx2w = v2->wx * iw2, wy2w = v2->wy * iw2, wz2w = v2->wz * iw2;
    float nx0w = v0->nx * iw0, ny0w = v0->ny * iw0, nz0w = v0->nz * iw0;
    float nx1w = v1->nx * iw1, ny1w = v1->ny * iw1, nz1w = v1->nz * iw1;
    float nx2w = v2->nx * iw2, ny2w = v2->ny * iw2, nz2w = v2->nz * iw2;

    V3 tri_t = v3(1.0, 0.0, 0.0);
    double tbn_sign = 1.0;
    if (opt->phong && opt->norm_tex) {
        V3 dp1 = v3(v1->wx - v0->wx, v1->wy - v0->wy, v1->wz - v0->wz);
        V3 dp2 = v3(v2->wx - v0->wx, v2->wy - v0->wy, v2->wz - v0->wz);
        double du1 = v1->u - v0->u, dv1 = v1->v - v0->v;
        double du2 = v2->u - v0->u, dv2 = v2->v - v0->v;
        double det = du1 * dv2 - du2 * dv1;
        if (fabs(det) > 1e-9) {
            double id = 1.0 / det;
            tri_t = v3_norm(v3_scale(v3_sub(v3_scale(dp1, dv2), v3_scale(dp2, dv1)), id));
            V3 tri_b = v3_norm(v3_scale(v3_sub(v3_scale(dp2, du1), v3_scale(dp1, du2)), id));
            V3 n0 = v3(v0->nx, v0->ny, v0->nz);
            if (v3_dot(v3_cross(n0, tri_t), tri_b) < 0.0) tbn_sign = -1.0;
        }
    }

    float dx12 = y2 - y1, dy12 = x1 - x2;
    float dx20 = y0 - y2, dy20 = x2 - x0;
    float dx01 = y1 - y0, dy01 = x0 - x1;

    float sx0 = (float)min_x + 0.5f, sy0 = (float)min_y + 0.5f;
    float w0_row = (x1 - x2) * (sy0 - y2) - (y1 - y2) * (sx0 - x2);
    float w1_row = (x2 - x0) * (sy0 - y0) - (y2 - y0) * (sx0 - x0);
    float w2_row = (x0 - x1) * (sy0 - y1) - (y0 - y1) * (sx0 - x1);

    float fog_span = r->fog_on ? 1.0f / (r->fog_far - r->fog_near) : 0.0f;

    for (int py = min_y; py <= max_y; py++) {
        float e0 = w0_row, e1 = w1_row, e2 = w2_row;
        size_t row_off = (size_t)py * (size_t)w;
        for (int px = min_x; px <= max_x; px++) {
            if (e0 >= -1e-5f && e1 >= -1e-5f && e2 >= -1e-5f) {
                float b0 = e0 * inv_area;
                float b1 = e1 * inv_area;
                float b2 = 1.0f - b0 - b1;
                float z = b0 * z0 + b1 * z1 + b2 * z2;
                size_t idx = row_off + (size_t)px;
                if (!opt->depth_test || z < r->depth[idx]) {
                    float w_corr = 1.0f / (b0 * iw0 + b1 * iw1 + b2 * iw2);
                    float cr = (b0 * r0w + b1 * r1w + b2 * r2w) * w_corr;
                    float cg = (b0 * g0w + b1 * g1w + b2 * g2w) * w_corr;
                    float cb = (b0 * b0w + b1 * b1w + b2 * b2w) * w_corr;
                    float ca = (b0 * a0w + b1 * a1w + b2 * a2w) * w_corr;
                    float tu = (b0 * u0w + b1 * u1w + b2 * u2w) * w_corr;
                    float tv = (b0 * v0w + b1 * v1w + b2 * v2w) * w_corr;
                    if (opt->tex) {
                        float tr, tg, tb, ta;
                        sample_texture(opt->tex, opt->tw, opt->th, tu, tv, opt->bilinear, opt->clamp_uv,
                                       &tr, &tg, &tb, &ta);
                        cr *= tr;
                        cg *= tg;
                        cb *= tb;
                        ca *= ta;
                    }
                    if (opt->phong && ca > 0.0f) {
                        V3 wp = v3((b0 * wx0w + b1 * wx1w + b2 * wx2w) * w_corr,
                                   (b0 * wy0w + b1 * wy1w + b2 * wy2w) * w_corr,
                                   (b0 * wz0w + b1 * wz1w + b2 * wz2w) * w_corr);
                        V3 wn = v3_norm(v3((b0 * nx0w + b1 * nx1w + b2 * nx2w) * w_corr,
                                           (b0 * ny0w + b1 * ny1w + b2 * ny2w) * w_corr,
                                           (b0 * nz0w + b1 * nz1w + b2 * nz2w) * w_corr));
                        if (opt->two_sided && v3_dot(wn, v3_sub(opt->cam_pos, wp)) < 0.0)
                            wn = v3_scale(wn, -1.0);
                        if (opt->norm_tex) {
                            float nr, ng, nb, na;
                            sample_texture(opt->norm_tex, opt->ntw, opt->nth, tu, tv, opt->bilinear, opt->clamp_uv,
                                           &nr, &ng, &nb, &na);
                            (void)na;
                            double mx = (double)((nr * 2.0f - 1.0f) * opt->norm_str);
                            double my = (double)((ng * 2.0f - 1.0f) * opt->norm_str);
                            double mz = (double)(nb * 2.0f - 1.0f);
                            V3 tp = v3_sub(tri_t, v3_scale(wn, v3_dot(wn, tri_t)));
                            tp = v3_dot(tp, tp) > 1e-12 ? v3_norm(tp) : v3(1.0, 0.0, 0.0);
                            V3 bp = v3_scale(v3_cross(wn, tp), tbn_sign);
                            wn = v3_norm(v3(tp.x * mx + bp.x * my + wn.x * mz,
                                            tp.y * mx + bp.y * my + wn.y * mz,
                                            tp.z * mx + bp.z * my + wn.z * mz));
                        }
                        ShadeParams psp = opt->sp;
                        if (opt->spec_tex) {
                            float smr, smg, smb, sma;
                            sample_texture(opt->spec_tex, opt->stw, opt->sth, tu, tv, opt->bilinear, opt->clamp_uv,
                                           &smr, &smg, &smb, &sma);
                            (void)smg; (void)smb; (void)sma;
                            psp.spec_str *= smr;
                        }
                        float dr, dg, db, sr, sg, sb;
                        shade_point(r, wp, wn, opt->cam_pos, &psp, &dr, &dg, &db, &sr, &sg, &sb);
                        cr = cr * dr + sr;
                        cg = cg * dg + sg;
                        cb = cb * db + sb;
                    }
                    if (r->fog_on) {
                        float dist = (b0 * d0w + b1 * d1w + b2 * d2w) * w_corr;
                        float ft = (dist - r->fog_near) * fog_span;
                        if (ft > 0.0f) {
                            if (ft > 1.0f) ft = 1.0f;
                            cr += (r->fog_r - cr) * ft;
                            cg += (r->fog_g - cg) * ft;
                            cb += (r->fog_b - cb) * ft;
                        }
                    }
                    uint32_t out_c = pack_color(cr, cg, cb, ca);
                    if ((out_c >> 24) > 0u) {
                        fb[idx] = blend_pixel(fb[idx], out_c);
                        if (opt->depth_write) r->depth[idx] = z;
                    }
                }
            }
            e0 += dx12;
            e1 += dx20;
            e2 += dx01;
        }
        w0_row += dy12;
        w1_row += dy20;
        w2_row += dy01;
    }
}

enum { MODE_LIT = 0, MODE_FLAT = 1, MODE_UNLIT = 2, MODE_WIRE = 3, MODE_PHONG = 4 };
enum { CULL_BACK = 0, CULL_FRONT = 1, CULL_NONE = 2 };

FN(m_ren_begin_shadow) {
    RendererObj *r = (RendererObj *)lube->foreign(argv[0], RendererType);
    V3 dir, center = v3(0.0, 0.0, 0.0);
    double radius = 2.0, dsize = 512.0, bias = 0.004;
    LubeValue err;
    if (!get_vec3(vm, argv[1], "Renderer.begin_shadow_pass() dir", &dir, &err)) return err;
    if (argc >= 3 && !get_vec3(vm, argv[2], "Renderer.begin_shadow_pass() center", &center, &err)) return err;
    if (argc >= 4 && !get_num(vm, argv[3], "Renderer.begin_shadow_pass() radius", &radius, &err)) return err;
    if (argc >= 5 && !get_num(vm, argv[4], "Renderer.begin_shadow_pass() size", &dsize, &err)) return err;
    if (argc == 6 && !get_num(vm, argv[5], "Renderer.begin_shadow_pass() bias", &bias, &err)) return err;
    if (v3_len(dir) < 1e-18)
        return lube->error(vm, "Renderer.begin_shadow_pass(): light direction must be non-zero");
    if (!(radius > 0.0))
        return lube->error(vm, "Renderer.begin_shadow_pass(): radius must be > 0");
    if (!(dsize >= 16.0 && dsize <= 4096.0 && dsize == floor(dsize)))
        return lube->error(vm, "Renderer.begin_shadow_pass(): size must be an integer in 16..4096");
    if (!(bias >= 0.0))
        return lube->error(vm, "Renderer.begin_shadow_pass(): bias must be >= 0");
    int isz = (int)dsize;
    size_t n = (size_t)isz * (size_t)isz;
    if (r->shadow_size != isz || !r->shadow_buf) {
        free(r->shadow_buf);
        r->shadow_size = isz;
        r->shadow_buf = (float *)malloc(n * sizeof(float));
        if (!r->shadow_buf) abort();  /* LCOV_EXCL_LINE */
    }
    for (size_t i = 0; i < n; i++) r->shadow_buf[i] = 1.0f;
    V3 ld = v3_norm(dir);
    V3 eye = v3_add(center, v3_scale(ld, radius * 2.0));
    M4 lv = m4_look_at(eye, center, v3(0.0, 1.0, 0.0));
    M4 lp = m4_ortho(-radius, radius, -radius, radius, 0.05, radius * 4.0);
    r->shadow_vp = m4_mul(lp, lv);
    r->shadow_bias = (float)bias;
    r->shadow_on = 1;
    return lube->retain(argv[0]);
}

FN(m_ren_draw_shadow) {
    RendererObj *r = (RendererObj *)lube->foreign(argv[0], RendererType);
    if (!r->shadow_on)
        return lube->error(vm, "Renderer.draw_shadow(): call begin_shadow_pass() before draw_shadow()");
    const MeshObj *mesh = (const MeshObj *)lube->foreign(argv[1], MeshType);
    if (!mesh) return lube->error(vm, "Renderer.draw_shadow() expects a Mesh, got %s", lube->type_name(argv[1]));
    M4 model = m4_identity();
    if (argc == 3) {
        const M4 *xf = (const M4 *)lube->foreign(argv[2], Mat4Type);
        if (!xf) return lube->error(vm, "Renderer.draw_shadow() transform must be a Mat4");
        model = *xf;
    }
    if (mesh->nverts > r->scratch_cap) {
        r->scratch_cap = mesh->nverts;
        r->scratch = (ClipVert *)realloc(r->scratch, r->scratch_cap * sizeof(ClipVert));
        if (!r->scratch) abort();  /* LCOV_EXCL_LINE */
    }
    M4 mvp = m4_mul(r->shadow_vp, model);
    ClipVert *tv = r->scratch;
    for (size_t i = 0; i < mesh->nverts; i++) {
        const Vert3D *sv = &mesh->verts[i];
        double cx, cy, cz, cw;
        m4_mul_vec4(&mvp, sv->px, sv->py, sv->pz, 1.0, &cx, &cy, &cz, &cw);
        memset(&tv[i], 0, sizeof(ClipVert));
        tv[i].cx = (float)cx; tv[i].cy = (float)cy; tv[i].cz = (float)cz; tv[i].cw = (float)cw;
    }
    ClipVert buf_a[16], buf_b[16];
    for (size_t t = 0; t < mesh->ntris; t++) {
        buf_a[0] = tv[mesh->idx[t * 3 + 0]];
        buf_a[1] = tv[mesh->idx[t * 3 + 1]];
        buf_a[2] = tv[mesh->idx[t * 3 + 2]];
        int n = 3;
        ClipVert *src = buf_a, *dst = buf_b;
        for (int p = 0; p < 6 && n >= 3; p++) {
            n = clip_poly_plane(src, n, p, dst);
            ClipVert *tmp = src; src = dst; dst = tmp;
        }
        for (int k = 1; k + 1 < n; k++) {
            const ClipVert *v0 = &src[0], *v1 = &src[k], *v2 = &src[k + 1];
            float x0 = v0->cx / v0->cw, y0 = -v0->cy / v0->cw;
            float x1 = v1->cx / v1->cw, y1 = -v1->cy / v1->cw;
            float x2 = v2->cx / v2->cw, y2 = -v2->cy / v2->cw;
            float area2 = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
            if (area2 < 0.0f) raster_shadow_tri(r->shadow_buf, r->shadow_size, v0, v1, v2);
            else if (area2 > 0.0f) raster_shadow_tri(r->shadow_buf, r->shadow_size, v0, v2, v1);
        }
    }
    return lube->retain(argv[0]);
}

FN(m_ren_clear_shadows) {
    (void)vm;
    (void)argc;
    RendererObj *r = (RendererObj *)lube->foreign(argv[0], RendererType);
    r->shadow_on = 0;
    return lube->retain(argv[0]);
}

FN(m_ren_draw_mesh) {
    RendererObj *r = (RendererObj *)lube->foreign(argv[0], RendererType);
    uint32_t *fb;
    int w, h;
    if (!gfx_api->get_canvas(argv[1], &fb, &w, &h))
        return lube->error(vm, "Renderer.draw_mesh() target must be a gfx.Window or gfx.Image, got %s", lube->type_name(argv[1]));
    const MeshObj *mesh = (const MeshObj *)lube->foreign(argv[2], MeshType);
    if (!mesh) return lube->error(vm, "Renderer.draw_mesh() expects a Mesh, got %s", lube->type_name(argv[2]));
    const CamObj *cam = (const CamObj *)lube->foreign(argv[3], CameraType);
    if (!cam) return lube->error(vm, "Renderer.draw_mesh() expects a Camera, got %s", lube->type_name(argv[3]));

    M4 model = m4_identity();
    uint32_t tint_col = 0xFFFFFFFFu;
    int mode = MODE_LIT;
    int cull = CULL_BACK;
    RasterOpts ropt;
    memset(&ropt, 0, sizeof ropt);
    ropt.depth_test = 1;
    ropt.depth_write = 1;
    ropt.norm_str = 1.0f;
    ropt.sp.spec_str = 0.25f;
    ropt.sp.shininess = 32.0f;
    ropt.sp.sss = 0.0f;
    ropt.sp.sss_r = 0.90f;
    ropt.sp.sss_g = 0.24f;
    ropt.sp.sss_b = 0.14f;
    ropt.sp.use_shadows = 1;

    if (argc == 5) {
        if (lube->kind(argv[4]) != LUBE_OBJECT)
            return lube->error(vm, "Renderer.draw_mesh() options must be an Object, got %s", lube->type_name(argv[4]));
        LubeValue val, err;
        if (lube->object_get(vm, argv[4], "transform", &val)) {
            const M4 *xf = (const M4 *)lube->foreign(val, Mat4Type);
            if (!xf) return lube->error(vm, "draw_mesh(): transform must be a Mat4");
            model = *xf;
        }
        if (lube->object_get(vm, argv[4], "color", &val) && !get_color(vm, val, "draw_mesh() color", &tint_col, &err))
            return err;
        if (lube->object_get(vm, argv[4], "texture", &val)) {
            if (!gfx_api->get_image(val, &ropt.tex, &ropt.tw, &ropt.th))
                return lube->error(vm, "draw_mesh(): texture must be a gfx.Image");
        }
        if (lube->object_get(vm, argv[4], "normal_map", &val)) {
            if (!gfx_api->get_image(val, &ropt.norm_tex, &ropt.ntw, &ropt.nth))
                return lube->error(vm, "draw_mesh(): normal_map must be a gfx.Image");
        }
        if (lube->object_get(vm, argv[4], "normal_strength", &val)) {
            double ns;
            if (!get_num(vm, val, "draw_mesh() normal_strength", &ns, &err)) return err;
            ropt.norm_str = (float)ns;
        }
        if (lube->object_get(vm, argv[4], "specular_map", &val)) {
            if (!gfx_api->get_image(val, &ropt.spec_tex, &ropt.stw, &ropt.sth))
                return lube->error(vm, "draw_mesh(): specular_map must be a gfx.Image");
        }
        if (lube->object_get(vm, argv[4], "bilinear", &val)) {
            if (lube->kind(val) != LUBE_BOOL) return lube->error(vm, "draw_mesh(): bilinear must be a Bool");
            ropt.bilinear = lube->truthy(val);
        }
        if (lube->object_get(vm, argv[4], "wrap", &val)) {
            const char *ws = lube->str(val, NULL);
            if (!ws || (strcmp(ws, "repeat") != 0 && strcmp(ws, "clamp") != 0))
                return lube->error(vm, "draw_mesh(): wrap must be \"repeat\" or \"clamp\"");
            ropt.clamp_uv = strcmp(ws, "clamp") == 0;
        }
        if (lube->object_get(vm, argv[4], "mode", &val)) {
            const char *ms = lube->str(val, NULL);
            if (!ms) return lube->error(vm, "draw_mesh(): mode must be a str");
            if (!strcmp(ms, "lit")) mode = MODE_LIT;
            else if (!strcmp(ms, "phong")) mode = MODE_PHONG;
            else if (!strcmp(ms, "flat")) mode = MODE_FLAT;
            else if (!strcmp(ms, "unlit")) mode = MODE_UNLIT;
            else if (!strcmp(ms, "wireframe")) mode = MODE_WIRE;
            else return lube->error(vm, "draw_mesh(): mode must be \"lit\", \"phong\", \"flat\", \"unlit\", or \"wireframe\"");
        }
        if (lube->object_get(vm, argv[4], "cull", &val)) {
            const char *cs = lube->str(val, NULL);
            if (!cs) return lube->error(vm, "draw_mesh(): cull must be a str");
            if (!strcmp(cs, "back")) cull = CULL_BACK;
            else if (!strcmp(cs, "front")) cull = CULL_FRONT;
            else if (!strcmp(cs, "none")) cull = CULL_NONE;
            else return lube->error(vm, "draw_mesh(): cull must be \"back\", \"front\", or \"none\"");
        }
        if (lube->object_get(vm, argv[4], "depth_test", &val)) {
            if (lube->kind(val) != LUBE_BOOL) return lube->error(vm, "draw_mesh(): depth_test must be a Bool");
            ropt.depth_test = lube->truthy(val);
        }
        if (lube->object_get(vm, argv[4], "depth_write", &val)) {
            if (lube->kind(val) != LUBE_BOOL) return lube->error(vm, "draw_mesh(): depth_write must be a Bool");
            ropt.depth_write = lube->truthy(val);
        }
        if (lube->object_get(vm, argv[4], "specular", &val)) {
            double sp;
            if (!get_num(vm, val, "draw_mesh() specular", &sp, &err)) return err;
            ropt.sp.spec_str = (float)(sp < 0.0 ? 0.0 : sp);
        }
        if (lube->object_get(vm, argv[4], "shininess", &val)) {
            double sh;
            if (!get_num(vm, val, "draw_mesh() shininess", &sh, &err)) return err;
            if (!(sh > 0.0)) return lube->error(vm, "draw_mesh(): shininess must be > 0");
            ropt.sp.shininess = (float)sh;
        }
        if (lube->object_get(vm, argv[4], "sss", &val)) {
            double sss_v;
            if (!get_num(vm, val, "draw_mesh() sss", &sss_v, &err)) return err;
            ropt.sp.sss = (float)(sss_v < 0.0 ? 0.0 : (sss_v > 1.0 ? 1.0 : sss_v));
        }
        if (lube->object_get(vm, argv[4], "sss_color", &val)) {
            uint32_t sc;
            if (!get_color(vm, val, "draw_mesh() sss_color", &sc, &err)) return err;
            float sa;
            unpack_argb(sc, &ropt.sp.sss_r, &ropt.sp.sss_g, &ropt.sp.sss_b, &sa);
            (void)sa;
        }
        if (lube->object_get(vm, argv[4], "receive_shadows", &val)) {
            if (lube->kind(val) != LUBE_BOOL) return lube->error(vm, "draw_mesh(): receive_shadows must be a Bool");
            ropt.sp.use_shadows = lube->truthy(val);
        }
    }

    ropt.phong = (mode == MODE_PHONG);
    ropt.two_sided = (cull == CULL_NONE);
    ropt.cam_pos = cam->pos;

    ensure_depth(r, w, h);

    if (mesh->nverts > r->scratch_cap) {
        r->scratch_cap = mesh->nverts;
        r->scratch = (ClipVert *)realloc(r->scratch, r->scratch_cap * sizeof(ClipVert));
        if (!r->scratch) abort();  /* LCOV_EXCL_LINE */
    }

    M4 view = m4_look_at(cam->pos, cam->target, cam->up);
    M4 proj = cam_proj(cam, (double)w / (double)h);
    M4 vp = m4_mul(proj, view);
    M4 mvp = m4_mul(vp, model);
    M4 norm_mat = normal_matrix_of(&model);

    float tr, tg, tb, ta;
    unpack_argb(tint_col, &tr, &tg, &tb, &ta);

    /* Transform and optionally shade all vertices once per draw call. */
    ClipVert *tv = r->scratch;
    for (size_t i = 0; i < mesh->nverts; i++) {
        const Vert3D *sv = &mesh->verts[i];
        double cx, cy, cz, cw;
        m4_mul_vec4(&mvp, sv->px, sv->py, sv->pz, 1.0, &cx, &cy, &cz, &cw);
        V3 wp = m4_transform_point(&model, v3(sv->px, sv->py, sv->pz));
        V3 wn = v3_norm(m4_transform_dir(&norm_mat, v3(sv->nx, sv->ny, sv->nz)));
        ClipVert *dv = &tv[i];
        dv->cx = (float)cx;
        dv->cy = (float)cy;
        dv->cz = (float)cz;
        dv->cw = (float)cw;
        dv->wx = (float)wp.x;
        dv->wy = (float)wp.y;
        dv->wz = (float)wp.z;
        dv->nx = (float)wn.x;
        dv->ny = (float)wn.y;
        dv->nz = (float)wn.z;
        dv->u = sv->u;
        dv->v = sv->v;
        dv->dist = r->fog_on ? (float)v3_len(v3_sub(wp, cam->pos)) : 0.0f;
        float vr = sv->r * tr, vg = sv->g * tg, vb = sv->b * tb, va = sv->a * ta;
        if (mode == MODE_LIT) {
            float dr, dg, db, sr, sg, sb;
            shade_point(r, wp, wn, cam->pos, &ropt.sp, &dr, &dg, &db, &sr, &sg, &sb);
            vr *= (dr + sr);
            vg *= (dg + sg);
            vb *= (db + sb);
        }
        dv->r = vr;
        dv->g = vg;
        dv->b = vb;
        dv->a = va;
    }

    size_t drawn = 0;
    ClipVert buf_a[16], buf_b[16];

    for (size_t t = 0; t < mesh->ntris; t++) {
        ClipVert tri[3];
        tri[0] = tv[mesh->idx[t * 3 + 0]];
        tri[1] = tv[mesh->idx[t * 3 + 1]];
        tri[2] = tv[mesh->idx[t * 3 + 2]];

        /* Trivial frustum reject if all 3 vertices lie outside the same clip plane. */
        int reject = 0;
        for (int p = 0; p < 6; p++) {
            if (plane_eval(&tri[0], p) < 0.0f && plane_eval(&tri[1], p) < 0.0f && plane_eval(&tri[2], p) < 0.0f) {
                reject = 1;
                break;
            }
        }
        if (reject) continue;

        if (mode == MODE_FLAT) {
            V3 p0 = v3(tri[0].wx, tri[0].wy, tri[0].wz);
            V3 p1 = v3(tri[1].wx, tri[1].wy, tri[1].wz);
            V3 p2 = v3(tri[2].wx, tri[2].wy, tri[2].wz);
            V3 fn = v3_norm(v3_cross(v3_sub(p1, p0), v3_sub(p2, p0)));
            V3 centroid = v3_scale(v3_add(v3_add(p0, p1), p2), 1.0 / 3.0);
            if (cull == CULL_NONE && v3_dot(fn, v3_sub(cam->pos, centroid)) < 0.0)
                fn = v3_scale(fn, -1.0);
            float dr, dg, db, sr, sg, sb;
            shade_point(r, centroid, fn, cam->pos, &ropt.sp, &dr, &dg, &db, &sr, &sg, &sb);
            float lr = dr + sr, lg = dg + sg, lb = db + sb;
            for (int k = 0; k < 3; k++) {
                tri[k].r *= lr;
                tri[k].g *= lg;
                tri[k].b *= lb;
            }
        }

        if (mode == MODE_WIRE) {
            /* If all 3 vertices are in front of the near plane, apply face culling consistently. */
            if (cull != CULL_NONE && tri[0].cw > 1e-5f && tri[1].cw > 1e-5f && tri[2].cw > 1e-5f) {
                float x0 = tri[0].cx / tri[0].cw, y0 = -tri[0].cy / tri[0].cw;
                float x1 = tri[1].cx / tri[1].cw, y1 = -tri[1].cy / tri[1].cw;
                float x2 = tri[2].cx / tri[2].cw, y2 = -tri[2].cy / tri[2].cw;
                float area2 = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
                if (cull == CULL_BACK && area2 >= 0.0f) continue;
                if (cull == CULL_FRONT && area2 <= 0.0f) continue;
            }
            int any = 0;
            any |= draw_clipped_line(r, fb, w, h, tri[0], tri[1], tint_col, ropt.depth_test, ropt.depth_write);
            any |= draw_clipped_line(r, fb, w, h, tri[1], tri[2], tint_col, ropt.depth_test, ropt.depth_write);
            any |= draw_clipped_line(r, fb, w, h, tri[2], tri[0], tint_col, ropt.depth_test, ropt.depth_write);
            if (any) drawn++;
            continue;
        }

        /* 6-plane Sutherland-Hodgman frustum clipping. */
        memcpy(buf_a, tri, sizeof tri);
        int n = 3;
        ClipVert *src = buf_a, *dst = buf_b;
        for (int p = 0; p < 6 && n >= 3; p++) {
            n = clip_poly_plane(src, n, p, dst);
            ClipVert *tmp = src;
            src = dst;
            dst = tmp;
        }
        if (n < 3) continue;

        for (int k = 1; k + 1 < n; k++) {
            const ClipVert *v0 = &src[0], *v1 = &src[k], *v2 = &src[k + 1];
            if (v0->cw <= 1e-6f || v1->cw <= 1e-6f || v2->cw <= 1e-6f) continue;
            float x0 = v0->cx / v0->cw, y0 = -v0->cy / v0->cw;
            float x1 = v1->cx / v1->cw, y1 = -v1->cy / v1->cw;
            float x2 = v2->cx / v2->cw, y2 = -v2->cy / v2->cw;
            /* Screen-space Y-down signed area: < 0 is front-facing (CCW in 3D), > 0 is back-facing (CW in 3D). */
            float area2 = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
            if (area2 < 0.0f) {
                if (cull == CULL_FRONT) continue;
                raster_tri(r, fb, w, h, v0, v1, v2, &ropt);
                drawn++;
            } else if (area2 > 0.0f) {
                if (cull == CULL_BACK) continue;
                raster_tri(r, fb, w, h, v0, v2, v1, &ropt);
                drawn++;
            }
        }
    }

    return lube->number_value((double)drawn);
}

FN(m_ren_draw_line_3d) {
    RendererObj *r = (RendererObj *)lube->foreign(argv[0], RendererType);
    uint32_t *fb;
    int w, h;
    if (!gfx_api->get_canvas(argv[1], &fb, &w, &h))
        return lube->error(vm, "Renderer.draw_line_3d() target must be a gfx.Window or gfx.Image, got %s", lube->type_name(argv[1]));
    const CamObj *cam = (const CamObj *)lube->foreign(argv[2], CameraType);
    if (!cam) return lube->error(vm, "Renderer.draw_line_3d() expects a Camera, got %s", lube->type_name(argv[2]));
    V3 p0, p1;
    uint32_t col;
    LubeValue err;
    if (!get_vec3(vm, argv[3], "Renderer.draw_line_3d() p0", &p0, &err) ||
        !get_vec3(vm, argv[4], "Renderer.draw_line_3d() p1", &p1, &err) ||
        !get_color(vm, argv[5], "Renderer.draw_line_3d() color", &col, &err))
        return err;
    int depth_test = 1;
    if (argc == 7) {
        if (lube->kind(argv[6]) != LUBE_BOOL)
            return lube->error(vm, "Renderer.draw_line_3d(): depth_test must be a Bool");
        depth_test = lube->truthy(argv[6]);
    }
    ensure_depth(r, w, h);
    M4 vp = m4_mul(cam_proj(cam, (double)w / (double)h), m4_look_at(cam->pos, cam->target, cam->up));
    ClipVert c0, c1;
    memset(&c0, 0, sizeof c0);
    memset(&c1, 0, sizeof c1);
    double x, y, z, cw;
    m4_mul_vec4(&vp, p0.x, p0.y, p0.z, 1.0, &x, &y, &z, &cw);
    c0.cx = (float)x; c0.cy = (float)y; c0.cz = (float)z; c0.cw = (float)cw;
    m4_mul_vec4(&vp, p1.x, p1.y, p1.z, 1.0, &x, &y, &z, &cw);
    c1.cx = (float)x; c1.cy = (float)y; c1.cz = (float)z; c1.cw = (float)cw;
    return lube->boolean(draw_clipped_line(r, fb, w, h, c0, c1, col, depth_test, depth_test));
}

/* ======================================================================
 * Plugin Registration
 * ==================================================================== */

LUBE_PLUGIN(gfx3d) {
    lube = api;
    gfx_api = (const LubeGfxAPI *)api->require(plugin, "gfx");
    if (!gfx_api) return -1;  /* LCOV_EXCL_LINE */

    Vec3Type = api->type(plugin, "Vec3", sizeof(V3), NULL, vec3_describe);
    api->constructor(Vec3Type, f_vec3, 0, 3);
    api->property(Vec3Type, "x", p_vec3_x);
    api->property(Vec3Type, "y", p_vec3_y);
    api->property(Vec3Type, "z", p_vec3_z);
    api->op(Vec3Type, "len", op_vec3_len);
    api->op(Vec3Type, "[]", op_vec3_idx);
    api->op(Vec3Type, "+", op_vec3_add);
    api->op(Vec3Type, "-", op_vec3_sub);
    api->op(Vec3Type, "neg", op_vec3_neg);
    api->op(Vec3Type, "*", op_vec3_mul);
    api->op(Vec3Type, "/", op_vec3_div);
    api->op(Vec3Type, "==", op_vec3_eq);
    api->op(Vec3Type, "!=", op_vec3_ne);
    api->method(Vec3Type, "dot", m_vec3_dot, 2, 2);
    api->method(Vec3Type, "cross", m_vec3_cross, 2, 2);
    api->method(Vec3Type, "length", m_vec3_len, 1, 1);
    api->method(Vec3Type, "length_sq", m_vec3_len_sq, 1, 1);
    api->method(Vec3Type, "normalize", m_vec3_norm, 1, 1);
    api->method(Vec3Type, "distance", m_vec3_dist, 2, 2);
    api->method(Vec3Type, "lerp", m_vec3_lerp, 3, 3);
    api->method(Vec3Type, "reflect", m_vec3_reflect, 2, 2);
    api->method(Vec3Type, "to_list", m_vec3_to_list, 1, 1);

    Mat4Type = api->type(plugin, "Mat4", sizeof(M4), NULL, mat4_describe);
    api->constructor(Mat4Type, f_mat4, 0, 1);
    api->op(Mat4Type, "*", op_mat4_mul);
    api->op(Mat4Type, "==", op_mat4_eq);
    api->op(Mat4Type, "!=", op_mat4_ne);
    api->op(Mat4Type, "[]", m_mat4_at);
    api->method(Mat4Type, "at", m_mat4_at, 3, 3);
    api->method(Mat4Type, "to_list", m_mat4_to_list, 1, 1);
    api->method(Mat4Type, "transpose", m_mat4_transpose, 1, 1);
    api->method(Mat4Type, "inverse", m_mat4_inverse, 1, 1);
    api->method(Mat4Type, "transform_point", m_mat4_transform_point, 2, 2);
    api->method(Mat4Type, "transform_dir", m_mat4_transform_dir, 2, 2);

    CameraType = api->type(plugin, "Camera", sizeof(CamObj), NULL, camera_describe);
    api->constructor(CameraType, f_camera, 0, 1);
    api->property(CameraType, "pos", p_cam_pos);
    api->property(CameraType, "target", p_cam_target);
    api->property(CameraType, "up", p_cam_up);
    api->property(CameraType, "fov", p_cam_fov);
    api->property(CameraType, "near", p_cam_near);
    api->property(CameraType, "far", p_cam_far);
    api->property(CameraType, "ortho", p_cam_ortho);
    api->property(CameraType, "size", p_cam_size);
    api->method(CameraType, "look_at", m_cam_look_at, 3, 4);
    api->method(CameraType, "set_pos", m_cam_set_pos, 2, 2);
    api->method(CameraType, "set_target", m_cam_set_target, 2, 2);
    api->method(CameraType, "set_perspective", m_cam_set_persp, 2, 4);
    api->method(CameraType, "set_ortho", m_cam_set_ortho, 2, 4);
    api->method(CameraType, "orbit", m_cam_orbit, 4, 5);
    api->method(CameraType, "forward", m_cam_forward, 1, 1);
    api->method(CameraType, "right", m_cam_right, 1, 1);
    api->method(CameraType, "move_fps", m_cam_move_fps, 3, 4);
    api->method(CameraType, "rotate_fps", m_cam_rotate_fps, 3, 3);
    api->method(CameraType, "view_matrix", m_cam_view, 1, 1);
    api->method(CameraType, "proj_matrix", m_cam_proj, 2, 2);
    api->method(CameraType, "project", m_cam_project, 4, 4);
    api->method(CameraType, "unproject", m_cam_unproject, 6, 6);

    MeshType = api->type(plugin, "Mesh", sizeof(MeshObj), mesh_release, mesh_describe);
    api->constructor(MeshType, f_mesh, 1, 2);
    api->property(MeshType, "vertex_count", p_mesh_vcount);
    api->property(MeshType, "triangle_count", p_mesh_tcount);
    api->method(MeshType, "bounds", m_mesh_bounds, 1, 1);
    api->method(MeshType, "compute_normals", m_mesh_compute_normals, 1, 1);
    api->method(MeshType, "transform", m_mesh_transform, 2, 2);
    api->method(MeshType, "merge", m_mesh_merge, 2, 2);

    RendererType = api->type(plugin, "Renderer", sizeof(RendererObj), renderer_release, renderer_describe);
    api->constructor(RendererType, f_renderer, 0, 2);
    api->property(RendererType, "width", p_ren_width);
    api->property(RendererType, "height", p_ren_height);
    api->property(RendererType, "light_count", p_ren_lights);
    api->method(RendererType, "clear", m_ren_clear, 2, 3);
    api->method(RendererType, "clear_depth", m_ren_clear_depth, 1, 3);
    api->method(RendererType, "depth_at", m_ren_depth_at, 3, 3);
    api->method(RendererType, "set_ambient", m_ren_set_ambient, 2, 4);
    api->method(RendererType, "clear_lights", m_ren_clear_lights, 1, 1);
    api->method(RendererType, "set_light", m_ren_set_light, 2, 4);
    api->method(RendererType, "add_dir_light", m_ren_add_dir_light, 2, 4);
    api->method(RendererType, "add_point_light", m_ren_add_point_light, 2, 5);
    api->method(RendererType, "set_fog", m_ren_set_fog, 4, 4);
    api->method(RendererType, "clear_fog", m_ren_clear_fog, 1, 1);
    api->method(RendererType, "begin_shadow_pass", m_ren_begin_shadow, 2, 6);
    api->method(RendererType, "draw_shadow", m_ren_draw_shadow, 2, 3);
    api->method(RendererType, "clear_shadows", m_ren_clear_shadows, 1, 1);
    api->method(RendererType, "draw_mesh", m_ren_draw_mesh, 4, 5);
    api->method(RendererType, "draw_line_3d", m_ren_draw_line_3d, 6, 7);

    api->function(plugin, "vec3", f_vec3, 0, 3);
    api->function(plugin, "mat4", f_mat4, 0, 1);
    api->function(plugin, "identity", f_identity, 0, 0);
    api->function(plugin, "translate", f_translate, 1, 3);
    api->function(plugin, "scale", f_scale, 1, 3);
    api->function(plugin, "rotate_x", f_rotate_x, 1, 1);
    api->function(plugin, "rotate_y", f_rotate_y, 1, 1);
    api->function(plugin, "rotate_z", f_rotate_z, 1, 1);
    api->function(plugin, "rotate_axis", f_rotate_axis, 2, 2);
    api->function(plugin, "trs", f_trs, 3, 3);
    api->function(plugin, "look_at", f_look_at, 2, 3);
    api->function(plugin, "perspective", f_perspective, 4, 4);
    api->function(plugin, "ortho", f_ortho, 6, 6);
    api->function(plugin, "camera", f_camera, 0, 1);
    api->function(plugin, "mesh", f_mesh, 1, 2);
    api->function(plugin, "cube", f_cube, 0, 1);
    api->function(plugin, "plane", f_plane, 0, 4);
    api->function(plugin, "sphere", f_sphere, 0, 3);
    api->function(plugin, "cylinder", f_cylinder, 0, 4);
    api->function(plugin, "parse_obj", f_parse_obj, 1, 2);
    api->function(plugin, "load_obj", f_load_obj, 1, 2);
    api->function(plugin, "renderer", f_renderer, 0, 2);
    return LUBE_PLUGIN_API;
}
