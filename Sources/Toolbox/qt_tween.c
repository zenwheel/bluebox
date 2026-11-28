/*
 * Tweens (QuickTime 3 and 4): values between two others at a point in
 * time, from a 'twen' atom in a QT atom container: its type ('twnt'), the
 * start and end values ('data'), when it starts and lasts ('twst',
 * 'twdu'), whether a change since the last call is wanted ('flag'),
 * limits ('omin', 'omax'), sequences of other tweens ('seqe') and a
 * non-linear interpolation tween that bends the time ('intr').  QTNewTween
 * and QTDoTween compute them, handing each value to the program's data
 * procedure or into a handle; the tweener components ('twen', one per
 * type) do the same for programs and media that call them, and tween
 * tracks feed them to other tracks (qt_native.c).
 *
 * The types beyond the numbers, as QuickTime 3 and 4's documentation and
 * Movies.h give them:
 *   - path tweens ('gxmt', 'gxpr', 'gxmr', 'gxfp', 'gxxy', 'gxyx'): the
 *     data is a QuickDraw GX path (gxPaths: a contour count, then each
 *     contour's point count, its control bits, a long for each 32 points,
 *     set for an off-curve point, and its points as Fixed x, y), its
 *     quadratic curves through the points.  The value is the point the
 *     percent of the path's length along it: as a FixedPoint, as a
 *     MatrixRecord translated there, rotated to the path's direction
 *     there, or both.  'gxxy' gives the path's y (Fixed) where its x is
 *     the percent across its x extent, 'gxyx' the other way about.  A GX
 *     path is open here: the motion runs from its first point to its last.
 *   - polygons ('poly'): three four-sided polygons, each a count (4) and
 *     four FixedPoints: the first the shape the matrix maps (a sprite's
 *     or track's box), the second and third the start and end; the value
 *     is the MatrixRecord (perspective, as QuadToQuadMatrix's) mapping the
 *     first onto the second moved the percent of the way to the third.
 *   - QuickDraw 3D ('3sca' scale, '3tra' translate, '3rot' about an axis,
 *     '3rap' about a point, '3rax' and '3rvc' about an axis through a
 *     point, '3qua' a quaternion, '3mat' a TQ3Matrix4x4): the start and
 *     end transforms' data, the value a TQ3Matrix4x4 (row vectors, as
 *     QuickDraw 3D's); camera data ('3cam' TQ3CameraData, '3caa' with an
 *     angle-aspect camera's field of view and aspect) and sound
 *     localization ('3slc') interpolated as their numbers; '3nlr' (a
 *     matrix along a list of them) and '3vro' (a QuickTime VR object's
 *     calibration matrices).
 *   - 'atom' (a list of atoms in the data atom, the value the data of the
 *     one the percent reaches), 'mulm' (a count of MatrixRecords, the
 *     value along them) and 'spin' (two Fixed: the turns at the start and
 *     how many more; a MatrixRecord rotated so far).
 * Where the documentation leaves a layout out ('3slc', '3nlr', 'mulm',
 * 'spin', '3rvc'), the layout above is our reading of the type's name and
 * the records Movies.h and QD3D.h give; no corpus movie uses them.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "qt_atoms.h"
#include "qt_comp.h"
#include "qt_errors.h"
#include "qt_codec.h"
#include "qt_movie_internal.h"
#include "qt_tween.h"
#include "tb_internal.h"
#include "trap.h"

enum {
    kTweenTypeShort = 1, kTweenTypeLong = 2, kTweenTypeFixed = 3, kTweenTypePoint = 4, kTweenTypeQDRect = 5,
    kTweenTypeQDRegion = 6, kTweenTypeMatrix = 7, kTweenTypeRGBColor = 8, kTweenTypeGraphicsModeWithRGBColor = 9,
    kTweenTypeQTFloatSingle = 10, kTweenTypeQTFloatDouble = 11, kTweenTypeFixedPoint = 12,
    kTweenReturnDelta = 1,
};

#define FC(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))
enum {
    kTweenType3dScale = FC('3', 's', 'c', 'a'), kTweenType3dTranslate = FC('3', 't', 'r', 'a'),
    kTweenType3dRotate = FC('3', 'r', 'o', 't'), kTweenType3dRotateAboutPoint = FC('3', 'r', 'a', 'p'),
    kTweenType3dRotateAboutAxis = FC('3', 'r', 'a', 'x'), kTweenType3dRotateAboutVector = FC('3', 'r', 'v', 'c'),
    kTweenType3dQuaternion = FC('3', 'q', 'u', 'a'), kTweenType3dMatrix = FC('3', 'm', 'a', 't'),
    kTweenType3dCameraData = FC('3', 'c', 'a', 'm'), kTweenType3dAngleAspectCameraData = FC('3', 'c', 'a', 'a'),
    kTweenType3dSoundLocalizationData = FC('3', 's', 'l', 'c'), kTweenType3dMatrixNonLinear = FC('3', 'n', 'l', 'r'),
    kTweenType3dVRObject = FC('3', 'v', 'r', 'o'),
    kTweenTypePathToMatrixTranslation = FC('g', 'x', 'm', 't'), kTweenTypePathToMatrixRotation = FC('g', 'x', 'p', 'r'),
    kTweenTypePathToMatrixTranslationAndRotation = FC('g', 'x', 'm', 'r'),
    kTweenTypePathToFixedPoint = FC('g', 'x', 'f', 'p'), kTweenTypePathXtoY = FC('g', 'x', 'x', 'y'),
    kTweenTypePathYtoX = FC('g', 'x', 'y', 'x'), kTweenTypeAtomList = FC('a', 't', 'o', 'm'),
    kTweenTypePolygon = FC('p', 'o', 'l', 'y'), kTweenTypeMultiMatrix = FC('m', 'u', 'l', 'm'),
    kTweenTypeSpin = FC('s', 'p', 'i', 'n'),
};

static uint32_t four(const char *s) { return (uint32_t)s[0] << 24 | (uint32_t)s[1] << 16 | (uint32_t)s[2] << 8 | (uint8_t)s[3]; }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24), p[1] = (uint8_t)(v >> 16), p[2] = (uint8_t)(v >> 8), p[3] = (uint8_t)v; }
static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 8), p[1] = (uint8_t)v; }

/* The element layout of each type: the fields to interpolate ('h' short,
 * 'l' long, 'f' Fixed, 'r' Fract, 's' float, 'd' double, 'c' unsigned
 * short (colour), 'k' kept from the start (a mode)). */
static const char *layout(uint32_t type)
{
    switch (type) {
    case kTweenTypeShort: return "h";
    case kTweenTypeLong: return "l";
    case kTweenTypeFixed: return "f";
    case kTweenTypePoint: return "hh";
    case kTweenTypeQDRect: case kTweenTypeQDRegion: return "hhhh";
    case kTweenTypeMatrix: return "ffrffrffr";
    case kTweenTypeRGBColor: return "ccc";
    case kTweenTypeGraphicsModeWithRGBColor: return "kccc";
    case kTweenTypeQTFloatSingle: return "s";
    case kTweenTypeQTFloatDouble: return "d";
    case kTweenTypeFixedPoint: return "ff";
    }
    return NULL;
}

static size_t field_size(char f) { return f == 'h' || f == 'c' ? 2 : f == 'd' ? 8 : 4; }

static size_t value_size(const char *l)
{
    size_t n = 0;
    for (; *l; l++)
        n += field_size(*l);
    return n;
}

static double get_field(const uint8_t *p, char f)
{
    switch (f) {
    case 'h': return (int16_t)be16(p);
    case 'c': return be16(p);
    case 'l': case 'k': return (int32_t)be32(p);
    case 'f': return (int32_t)be32(p) / 65536.0;
    case 'r': return (int32_t)be32(p) / 1073741824.0;
    case 's': { uint32_t w = be32(p); float v; memcpy(&v, &w, 4); return v; }
    case 'd': {
        uint64_t w = (uint64_t)be32(p) << 32 | be32(p + 4);
        double v;
        memcpy(&v, &w, 8);
        return v;
    }
    }
    return 0;
}

static void put_field(uint8_t *p, char f, double v)
{
    switch (f) {
    case 'h': put16(p, (uint16_t)(int16_t)lround(v)); break;
    case 'c': put16(p, (uint16_t)(v < 0 ? 0 : v > 65535 ? 65535 : lround(v))); break;
    case 'l': case 'k': put32(p, (uint32_t)(int32_t)llround(v)); break;
    case 'f': put32(p, (uint32_t)(int32_t)llround(v * 65536.0)); break;
    case 'r': put32(p, (uint32_t)(int32_t)llround(v * 1073741824.0)); break;
    case 's': { float x = (float)v; uint32_t w; memcpy(&w, &x, 4); put32(p, w); break; }
    case 'd': {
        uint64_t w;
        memcpy(&w, &v, 8);
        put32(p, (uint32_t)(w >> 32));
        put32(p + 4, (uint32_t)w);
        break;
    }
    }
}

/* A container's bytes. */
typedef struct {
    uint8_t *c;
    size_t n;
} bytes;

static bytes container_bytes(gaddr h)
{
    bytes b = { NULL, 0 };
    if (!h || !rd32(h))
        return b;
    b.n = (size_t)tb_GetHandleSize(h);
    b.c = bb_malloc(b.n ? b.n : 1, BB_BYTES);
    if (b.c)
        gget(b.c, rd32(h), (uint32_t)b.n);
    return b;
}

static const uint8_t *leaf(const bytes *b, uint32_t parent, uint32_t type, uint32_t id, uint32_t *len)
{
    *len = 0;
    uint32_t a = id ? qta_find(b->c, b->n, parent, type, id) : qta_index(b->c, b->n, parent, type, 1, NULL);
    return a ? qta_data(b->c, b->n, a, len) : NULL;
}

/* ---- Values beyond the numbers ---- */

static void put_fixed(uint8_t *p, double v) { put_field(p, 'f', v); }
static void put_float(uint8_t *p, double v) { put_field(p, 's', v); }
static double get_float(const uint8_t *p) { return get_field(p, 's'); }

/* A MatrixRecord (Fixed, Fixed, Fract by rows) of a 3x3 matrix. */
static void put_matrix(uint8_t *p, const double m[3][3])
{
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            put_field(p + i * 12 + j * 4, j == 2 ? 'r' : 'f', m[i][j]);
}

static void get_matrix(const uint8_t *p, double m[3][3])
{
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            m[i][j] = get_field(p + i * 12 + j * 4, j == 2 ? 'r' : 'f');
}

/* A GX path flattened: its points in order, the lengths to them. */
typedef struct {
    double (*pt)[2];
    double *at;
    int n;
    double minx, maxx, miny, maxy;
} polyline;

static void pl_add(polyline *l, double x, double y)
{
    if (!(l->n & 63))
        l->pt = bb_realloc(l->pt, (size_t)(l->n + 64) * sizeof *l->pt, BB_BYTES);
    if (!l->pt)
        return;
    l->pt[l->n][0] = x;
    l->pt[l->n][1] = y;
    l->n++;
}

/* gxPaths: contours of points, quadratic B-splines through them (two
 * off-curve points in a row have an on-curve point between them). */
static bool read_path(const uint8_t *d, uint32_t len, polyline *l)
{
    memset(l, 0, sizeof *l);
    if (len < 4)
        return false;
    uint32_t contours = be32(d), at = 4;
    for (uint32_t c = 0; c < contours && at + 4 <= len; c++) {
        uint32_t count = be32(d + at);
        uint32_t words = (count + 31) / 32;
        if (count > 100000 || at + 4 + words * 4 + (uint64_t)count * 8 > len)
            break;
        const uint8_t *bits = d + at + 4, *pts = bits + words * 4;
        at += 4 + words * 4 + count * 8;
        double px = 0, py = 0, cx = 0, cy = 0;
        bool have = false, ctrl = false;
        for (uint32_t i = 0; i < count; i++) {
            bool off = (be32(bits + (i / 32) * 4) >> (31 - i % 32)) & 1;
            double x = (int32_t)be32(pts + i * 8) / 65536.0, y = (int32_t)be32(pts + i * 8 + 4) / 65536.0;
            if (!have) { /* the contour's first on-curve point */
                if (!off) {
                    px = x, py = y, have = true;
                    pl_add(l, x, y);
                }
                continue;
            }
            if (off && ctrl) { /* the implied point between two controls */
                double mx = (cx + x) / 2, my = (cy + y) / 2;
                for (int k = 1; k <= 16; k++) {
                    double t = k / 16.0, u = 1 - t;
                    pl_add(l, u * u * px + 2 * u * t * cx + t * t * mx, u * u * py + 2 * u * t * cy + t * t * my);
                }
                px = mx, py = my;
            }
            if (off) {
                cx = x, cy = y, ctrl = true;
                continue;
            }
            if (ctrl)
                for (int k = 1; k <= 16; k++) {
                    double t = k / 16.0, u = 1 - t;
                    pl_add(l, u * u * px + 2 * u * t * cx + t * t * x, u * u * py + 2 * u * t * cy + t * t * y);
                }
            else
                pl_add(l, x, y);
            px = x, py = y, ctrl = false;
        }
    }
    if (l->n < 1) {
        bb_free(l->pt);
        return false;
    }
    l->at = bb_malloc((size_t)l->n * sizeof *l->at, BB_BYTES);
    if (!l->at) {
        bb_free(l->pt);
        return false;
    }
    l->minx = l->maxx = l->pt[0][0];
    l->miny = l->maxy = l->pt[0][1];
    l->at[0] = 0;
    for (int i = 1; i < l->n; i++) {
        double dx = l->pt[i][0] - l->pt[i - 1][0], dy = l->pt[i][1] - l->pt[i - 1][1];
        l->at[i] = l->at[i - 1] + sqrt(dx * dx + dy * dy);
        l->minx = fmin(l->minx, l->pt[i][0]), l->maxx = fmax(l->maxx, l->pt[i][0]);
        l->miny = fmin(l->miny, l->pt[i][1]), l->maxy = fmax(l->maxy, l->pt[i][1]);
    }
    return true;
}

static void free_path(polyline *l)
{
    bb_free(l->pt);
    bb_free(l->at);
}

/* The point a length along the path. */
static void point_at(const polyline *l, double want, double *x, double *y, int *seg)
{
    int i = 1;
    while (i < l->n - 1 && l->at[i] < want)
        i++;
    double len = l->at[i] - l->at[i - 1], f = len > 0 ? (want - l->at[i - 1]) / len : 0;
    f = f < 0 ? 0 : f > 1 ? 1 : f;
    *x = l->pt[i - 1][0] + (l->pt[i][0] - l->pt[i - 1][0]) * f;
    *y = l->pt[i - 1][1] + (l->pt[i][1] - l->pt[i - 1][1]) * f;
    *seg = i;
}

/* The point the percent of the length along, and the direction there
 * (across a little of the path each side, so a curve's corners between
 * its flattened pieces don't show). */
static void along(const polyline *l, double p, double *x, double *y, double *angle)
{
    if (l->n == 1) {
        *x = l->pt[0][0], *y = l->pt[0][1], *angle = 0;
        return;
    }
    double total = l->at[l->n - 1], want = p * total, h = total / 256;
    int seg;
    point_at(l, want, x, y, &seg);
    double ax, ay, bx, by;
    int sa, sb;
    point_at(l, want - h < 0 ? 0 : want - h, &ax, &ay, &sa);
    point_at(l, want + h > total ? total : want + h, &bx, &by, &sb);
    if (fabs(bx - ax) + fabs(by - ay) < 1e-12)
        bx = l->pt[seg][0], by = l->pt[seg][1], ax = l->pt[seg - 1][0], ay = l->pt[seg - 1][1];
    *angle = atan2(by - ay, bx - ax);
}

/* Where the path crosses a coordinate (axis 0: x), the other coordinate;
 * the first crossing in the path's order. */
static double crossing(const polyline *l, int axis, double v)
{
    for (int i = 1; i < l->n; i++) {
        double a = l->pt[i - 1][axis], b = l->pt[i][axis];
        if ((v >= a && v <= b) || (v <= a && v >= b)) {
            double f = b != a ? (v - a) / (b - a) : 0;
            return l->pt[i - 1][!axis] + (l->pt[i][!axis] - l->pt[i - 1][!axis]) * f;
        }
    }
    return v <= (axis ? l->miny : l->minx) ? l->pt[0][!axis] : l->pt[l->n - 1][!axis];
}

static int16_t path_value(uint32_t type, const uint8_t *d, uint32_t dl, double p, uint8_t *out, size_t *len)
{
    polyline l;
    if (!read_path(d, dl, &l))
        return invalidAtomErr;
    double x, y, a;
    along(&l, p, &x, &y, &a);
    double m[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
    switch (type) {
    case kTweenTypePathToFixedPoint:
        put_fixed(out, x);
        put_fixed(out + 4, y);
        *len = 8;
        break;
    case kTweenTypePathXtoY:
        put_fixed(out, crossing(&l, 0, l.minx + p * (l.maxx - l.minx)));
        *len = 4;
        break;
    case kTweenTypePathYtoX:
        put_fixed(out, crossing(&l, 1, l.miny + p * (l.maxy - l.miny)));
        *len = 4;
        break;
    default:
        if (type != kTweenTypePathToMatrixTranslation) {
            m[0][0] = cos(a), m[0][1] = sin(a);
            m[1][0] = -sin(a), m[1][1] = cos(a);
        }
        if (type != kTweenTypePathToMatrixRotation)
            m[2][0] = x, m[2][1] = y;
        put_matrix(out, m);
        *len = 36;
    }
    free_path(&l);
    return noErr;
}

/* The polygon tween: three polygons of four points, each after its count. */
static int16_t polygon_value(const uint8_t *d, uint32_t dl, double p, uint8_t *out, size_t *len)
{
    if (dl < 3 * 36)
        return invalidAtomErr;
    double q[3][4][2];
    for (int k = 0; k < 3; k++)
        for (int i = 0; i < 4; i++) {
            q[k][i][0] = (int32_t)be32(d + k * 36 + 4 + i * 8) / 65536.0;
            q[k][i][1] = (int32_t)be32(d + k * 36 + 8 + i * 8) / 65536.0;
        }
    double to[4][2], m[3][3];
    for (int i = 0; i < 4; i++)
        for (int c = 0; c < 2; c++)
            to[i][c] = q[1][i][c] + (q[2][i][c] - q[1][i][c]) * p;
    if (!icm_quad_map(q[0], to, m))
        return invalidAtomErr;
    put_matrix(out, m);
    *len = 36;
    return noErr;
}

/* ---- QuickDraw 3D's: TQ3Matrix4x4, row vectors ---- */

typedef double mat4[4][4];

static void m4_identity(mat4 m)
{
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            m[i][j] = i == j;
}

static void m4_mul(const mat4 a, const mat4 b, mat4 o)
{
    mat4 r;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            r[i][j] = a[i][0] * b[0][j] + a[i][1] * b[1][j] + a[i][2] * b[2][j] + a[i][3] * b[3][j];
    memcpy(o, r, sizeof r);
}

static void put_m4(uint8_t *p, const mat4 m)
{
    for (int i = 0; i < 16; i++)
        put_float(p + i * 4, m[i / 4][i % 4]);
}

static void m4_translate(mat4 m, double x, double y, double z)
{
    m4_identity(m);
    m[3][0] = x, m[3][1] = y, m[3][2] = z;
}

/* A rotation about a unit axis through the origin (QuickDraw 3D's sense). */
static void m4_axis(mat4 m, double x, double y, double z, double r)
{
    double n = sqrt(x * x + y * y + z * z);
    if (n < 1e-12) {
        m4_identity(m);
        return;
    }
    x /= n, y /= n, z /= n;
    double c = cos(r), s = sin(r), t = 1 - c;
    m4_identity(m);
    m[0][0] = t * x * x + c, m[0][1] = t * x * y + s * z, m[0][2] = t * x * z - s * y;
    m[1][0] = t * x * y - s * z, m[1][1] = t * y * y + c, m[1][2] = t * y * z + s * x;
    m[2][0] = t * x * z + s * y, m[2][1] = t * y * z - s * x, m[2][2] = t * z * z + c;
}

/* About an axis through a point: there, turned, back. */
static void m4_about(mat4 m, const double at[3], const double ax[3], double r)
{
    mat4 a, b, c;
    m4_translate(a, -at[0], -at[1], -at[2]);
    m4_axis(b, ax[0], ax[1], ax[2], r);
    m4_translate(c, at[0], at[1], at[2]);
    m4_mul(a, b, m);
    m4_mul(m, c, m);
}

static void axis_vector(uint32_t axis, double v[3])
{
    v[0] = axis == 0, v[1] = axis == 1, v[2] = axis == 2; /* kQ3AxisX, Y, Z */
}

/* The floats of a value, the start and end, n of them from off. */
static void floats(const uint8_t *d, size_t size, size_t off, int n, double p, double *v)
{
    for (int i = 0; i < n; i++) {
        double a = get_float(d + off + (size_t)i * 4), z = get_float(d + size + off + (size_t)i * 4);
        v[i] = a + (z - a) * p;
    }
}

static int16_t three_d_value(uint32_t type, const uint8_t *d, uint32_t dl, double p, uint8_t *out, size_t *len)
{
    mat4 m;
    double v[20], ax[3];
    switch (type) {
    case kTweenType3dScale:
    case kTweenType3dTranslate:
        if (dl < 24)
            return invalidAtomErr;
        floats(d, 12, 0, 3, p, v);
        m4_identity(m);
        if (type == kTweenType3dScale)
            m[0][0] = v[0], m[1][1] = v[1], m[2][2] = v[2];
        else
            m[3][0] = v[0], m[3][1] = v[1], m[3][2] = v[2];
        break;
    case kTweenType3dRotate: /* TQ3RotateTransformData: axis, radians */
        if (dl < 16)
            return invalidAtomErr;
        floats(d, 8, 4, 1, p, v);
        axis_vector(be32(d), ax);
        m4_axis(m, ax[0], ax[1], ax[2], v[0]);
        break;
    case kTweenType3dRotateAboutPoint: /* axis, radians, the point */
        if (dl < 40)
            return invalidAtomErr;
        floats(d, 20, 4, 4, p, v);
        axis_vector(be32(d), ax);
        m4_about(m, v + 1, ax, v[0]);
        break;
    case kTweenType3dRotateAboutAxis: /* TQ3RotateAboutAxisTransformData: origin, orientation, radians */
    case kTweenType3dRotateAboutVector:
        if (dl < 56)
            return invalidAtomErr;
        floats(d, 28, 0, 7, p, v);
        m4_about(m, v, v + 3, v[6]);
        break;
    case kTweenType3dQuaternion: { /* w, x, y, z: the arc between them */
        if (dl < 32)
            return invalidAtomErr;
        double a[4], b[4];
        for (int i = 0; i < 4; i++)
            a[i] = get_float(d + i * 4), b[i] = get_float(d + 16 + i * 4);
        double dot = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
        if (dot < 0) {
            dot = -dot;
            for (int i = 0; i < 4; i++)
                b[i] = -b[i];
        }
        double ka = 1 - p, kb = p;
        if (dot < 0.9995) {
            double th = acos(dot), s = sin(th);
            ka = sin((1 - p) * th) / s, kb = sin(p * th) / s;
        }
        double q[4], n = 0;
        for (int i = 0; i < 4; i++)
            q[i] = ka * a[i] + kb * b[i], n += q[i] * q[i];
        n = n > 0 ? sqrt(n) : 1;
        double w = q[0] / n, x = q[1] / n, y = q[2] / n, z = q[3] / n;
        m4_identity(m);
        m[0][0] = 1 - 2 * (y * y + z * z), m[0][1] = 2 * (x * y + w * z), m[0][2] = 2 * (x * z - w * y);
        m[1][0] = 2 * (x * y - w * z), m[1][1] = 1 - 2 * (x * x + z * z), m[1][2] = 2 * (y * z + w * x);
        m[2][0] = 2 * (x * z + w * y), m[2][1] = 2 * (y * z - w * x), m[2][2] = 1 - 2 * (x * x + y * y);
        break;
    }
    case kTweenType3dMatrix:
        if (dl < 128)
            return invalidAtomErr;
        for (int i = 0; i < 16; i++) {
            double a = get_float(d + i * 4), z = get_float(d + 64 + i * 4);
            m[i / 4][i % 4] = a + (z - a) * p;
        }
        break;
    case kTweenType3dMatrixNonLinear: { /* a count, then matrices evenly along */
        uint32_t k = dl >= 4 ? be32(d) : 0;
        if (!k || 4 + (uint64_t)k * 64 > dl)
            return invalidAtomErr;
        double f = p * (k - 1);
        uint32_t i0 = (uint32_t)floor(f) < k - 1 ? (uint32_t)floor(f) : k - 1, i1 = i0 + 1 < k ? i0 + 1 : i0;
        f -= i0;
        for (int i = 0; i < 16; i++) {
            double a = get_float(d + 4 + i0 * 64 + (uint32_t)i * 4), z = get_float(d + 4 + i1 * 64 + (uint32_t)i * 4);
            m[i / 4][i % 4] = a + (z - a) * f;
        }
        break;
    }
    case kTweenType3dVRObject: /* rows, columns, two calibration matrices (and two reserved longs) */
        if (dl < 2 * 144)
            return invalidAtomErr;
        for (int i = 0; i < 16; i++) {
            double a = get_float(d + 8 + i * 4), z = get_float(d + 144 + 8 + i * 4);
            m[i / 4][i % 4] = a + (z - a) * p;
        }
        break;
    case kTweenType3dCameraData:           /* placement (3 points), range, view port: 17 floats */
    case kTweenType3dAngleAspectCameraData: { /* and field of view, aspect: 19 */
        int nf = type == kTweenType3dCameraData ? 17 : 19;
        if (dl < (uint32_t)nf * 8)
            return invalidAtomErr;
        floats(d, (size_t)nf * 4, 0, nf, p, v);
        for (int i = 0; i < nf; i++)
            put_float(out + i * 4, v[i]);
        *len = (size_t)nf * 4;
        return noErr;
    }
    case kTweenType3dSoundLocalizationData: { /* numbers, each half the data */
        size_t size = dl / 2;
        for (size_t i = 0; i + 4 <= size; i += 4) {
            double a = get_float(d + i), z = get_float(d + size + i);
            put_float(out + i, a + (z - a) * p);
        }
        *len = size & ~(size_t)3;
        return noErr;
    }
    default:
        return featureUnsupported;
    }
    put_m4(out, m);
    *len = 64;
    return noErr;
}

static bool is_3d(uint32_t t) { return t >> 24 == '3'; }
static bool is_path(uint32_t t) { return t >> 16 == ('g' << 8 | 'x'); }

/* A type whose tween this file computes. */
static bool known(uint32_t type)
{
    return layout(type) || is_path(type) || is_3d(type) || type == kTweenTypePolygon || type == kTweenTypeAtomList ||
           type == kTweenTypeMultiMatrix || type == kTweenTypeSpin;
}

/* A 'twen' atom anywhere in the container, by ID. */
static uint32_t find_tween(const bytes *b, uint32_t parent, uint32_t id, int depth)
{
    uint32_t a = qta_find(b->c, b->n, parent, four("twen"), id);
    if (a || depth > 8)
        return a;
    int n = qta_count(b->c, b->n, parent, 0);
    for (int i = 1; i <= n && !a; i++) {
        uint32_t k = qta_index(b->c, b->n, parent, 0, i, NULL);
        if (k && qta_count(b->c, b->n, k, 0))
            a = find_tween(b, k, id, depth + 1);
    }
    return a;
}

static int16_t value_at(const bytes *b, uint32_t tween, uint32_t data_atom, double percent, uint8_t **outp, size_t *len,
                        uint32_t *type_out, int depth);

/* The percent an interpolation tween makes of another: a path read as y
 * of x ('gxxy', both across the path's extent), else its value as Fixed. */
static double interpolated(const bytes *b, uint32_t tween, double p, int depth)
{
    uint32_t n;
    const uint8_t *id = leaf(b, tween, four("intr"), 0, &n);
    uint32_t it = id && n >= 4 ? find_tween(b, 0, be32(id), 0) : 0;
    if (!it || it == tween || depth > 8)
        return p;
    const uint8_t *t = leaf(b, it, four("twnt"), 0, &n);
    if (t && n >= 4 && be32(t) == kTweenTypePathXtoY) {
        uint32_t dl;
        const uint8_t *d = leaf(b, it, four("data"), 0, &dl);
        polyline l;
        if (!d || !read_path(d, dl, &l))
            return p;
        double y = crossing(&l, 0, l.minx + p * (l.maxx - l.minx));
        double q = l.maxy > l.miny ? (y - l.miny) / (l.maxy - l.miny) : p;
        free_path(&l);
        return q < 0 ? 0 : q > 1 ? 1 : q;
    }
    uint8_t *v = NULL;
    size_t vl;
    uint32_t vt;
    if (value_at(b, it, 0, p, &v, &vl, &vt, depth + 1) || vl < 4) {
        bb_free(v);
        return p;
    }
    double q = vt == kTweenTypeQTFloatSingle ? get_float(v) : vt == kTweenTypeShort ? (int16_t)be16(v) / 65536.0
                                                                                      : get_field(v, 'f');
    bb_free(v);
    return q < 0 ? 0 : q > 1 ? 1 : q;
}

/* A tween's value at percent (0 to 1), malloc'd into *outp (its size in
 * *len): from the data atom (the start then the end), within limits. */
static int16_t value_at(const bytes *b, uint32_t tween, uint32_t data_atom, double percent, uint8_t **outp, size_t *len,
                        uint32_t *type_out, int depth)
{
    *outp = NULL;
    *len = 0;
    if (depth > 8)
        return invalidAtomErr;
    uint32_t n;
    const uint8_t *t = leaf(b, tween, four("twnt"), 0, &n);
    uint32_t type = t && n >= 4 ? be32(t) : 0;
    if (type_out)
        *type_out = type;
    percent = interpolated(b, tween, percent, depth);
    /* a sequence: the entry for the percent, as a part of its own */
    int seqs = qta_count(b->c, b->n, tween, four("seqe"));
    if (seqs) {
        double from = 0;
        for (int i = 1; i <= seqs; i++) {
            uint32_t a = qta_index(b->c, b->n, tween, four("seqe"), i, NULL), sl;
            const uint8_t *e = qta_data(b->c, b->n, a, &sl);
            if (!e || sl < 12)
                continue;
            double to = (int32_t)be32(e) / 65536.0;
            if (percent <= to || i == seqs) {
                uint32_t sub = find_tween(b, 0, be32(e + 4), 0);
                uint32_t sd = sub ? qta_find(b->c, b->n, sub, four("data"), be32(e + 8)) : 0;
                double local = to > from ? (percent - from) / (to - from) : 1;
                return sub ? value_at(b, sub, sd, local < 0 ? 0 : local > 1 ? 1 : local, outp, len, type_out, depth + 1)
                           : invalidAtomErr;
            }
            from = to;
        }
    }
    if (!known(type))
        return featureUnsupported;
    uint32_t dl;
    const uint8_t *d = data_atom ? qta_data(b->c, b->n, data_atom, &dl) : leaf(b, tween, four("data"), 0, &dl);
    if (type == kTweenTypeAtomList) { /* the data's children: the one the percent reaches */
        uint32_t list = data_atom ? data_atom : qta_find(b->c, b->n, tween, four("data"), 1);
        if (!list)
            list = qta_index(b->c, b->n, tween, four("data"), 1, NULL);
        const uint8_t *et = leaf(b, tween, four("type"), 0, &n);
        uint32_t etype = et && n >= 4 ? be32(et) : 0;
        int count = list ? qta_count(b->c, b->n, list, etype) : 0;
        if (!count)
            return invalidAtomErr;
        int k = 1 + (int)floor(percent * count);
        uint32_t e = qta_index(b->c, b->n, list, etype, k > count ? count : k, NULL), el;
        const uint8_t *ed = qta_data(b->c, b->n, e, &el);
        if (!ed)
            return invalidAtomErr;
        *outp = bb_malloc(el ? el : 1, BB_BYTES);
        if (!*outp)
            return memFullErr;
        memcpy(*outp, ed, el);
        *len = el;
        return noErr;
    }
    if (!d)
        return invalidAtomErr;
    uint8_t *out = bb_calloc(1, 256, BB_BYTES);
    if (!out)
        return memFullErr;
    *outp = out;
    if (is_path(type))
        return path_value(type, d, dl, percent, out, len);
    if (type == kTweenTypePolygon)
        return polygon_value(d, dl, percent, out, len);
    if (is_3d(type))
        return three_d_value(type, d, dl, percent, out, len);
    if (type == kTweenTypeSpin) { /* turns at the start, and how many more */
        if (dl < 8)
            return invalidAtomErr;
        double turns = get_field(d, 'f') + get_field(d + 4, 'f') * percent, a = turns * 2 * M_PI;
        double m[3][3] = { { cos(a), sin(a), 0 }, { -sin(a), cos(a), 0 }, { 0, 0, 1 } };
        put_matrix(out, m);
        *len = 36;
        return noErr;
    }
    if (type == kTweenTypeMultiMatrix) { /* a count of matrices, evenly along */
        uint32_t k = dl >= 4 ? be32(d) : 0;
        if (!k || 4 + (uint64_t)k * 36 > dl)
            return invalidAtomErr;
        double f = percent * (k - 1), a[3][3], z[3][3], m[3][3];
        uint32_t i0 = (uint32_t)floor(f) < k - 1 ? (uint32_t)floor(f) : k - 1, i1 = i0 + 1 < k ? i0 + 1 : i0;
        f -= i0;
        get_matrix(d + 4 + i0 * 36, a);
        get_matrix(d + 4 + i1 * 36, z);
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 3; j++)
                m[i][j] = a[i][j] + (z[i][j] - a[i][j]) * f;
        put_matrix(out, m);
        *len = 36;
        return noErr;
    }
    const char *l = layout(type);
    size_t size = value_size(l);
    if (dl < 2 * size)
        return invalidAtomErr;
    uint32_t ml, xl;
    const uint8_t *mn = leaf(b, tween, four("omin"), 0, &ml), *mx = leaf(b, tween, four("omax"), 0, &xl);
    size_t at = 0;
    for (const char *f = l; *f; f++) {
        double a = get_field(d + at, *f), z = get_field(d + size + at, *f);
        double v = *f == 'k' ? a : a + (z - a) * percent;
        if (mn && ml >= at + field_size(*f) && v < get_field(mn + at, *f))
            v = get_field(mn + at, *f);
        if (mx && xl >= at + field_size(*f) && v > get_field(mx + at, *f))
            v = get_field(mx + at, *f);
        put_field(out + at, *f, v);
        at += field_size(*f);
    }
    *len = size;
    return noErr;
}

int16_t qt_tween_value(const uint8_t *c, size_t n, uint32_t tween, uint32_t data_atom, double percent, uint8_t **out,
                       size_t *len, uint32_t *type)
{
    bytes b = { (uint8_t *)c, n };
    return value_at(&b, tween, data_atom, percent < 0 ? 0 : percent > 1 ? 1 : percent, out, len, type, 0);
}

double qt_tween_percent(const uint8_t *c, size_t n, uint32_t tween, double at, double duration)
{
    bytes b = { (uint8_t *)c, n };
    uint32_t len;
    const uint8_t *st = leaf(&b, tween, four("twst"), 0, &len);
    double start = st && len >= 4 ? (int32_t)be32(st) : 0;
    const uint8_t *du = leaf(&b, tween, four("twdu"), 0, &len);
    double dur = du && len >= 4 ? (int32_t)be32(du) : duration;
    double p = dur > 0 ? (at - start) / dur : 1;
    return p < 0 ? 0 : p > 1 ? 1 : p;
}

/* A rectangular region of a QDRect value (big-endian), its handle. */
static gaddr region_of(const uint8_t *r)
{
    gaddr h = tb_NewRgn();
    gaddr rect = tb_NewPtr(8, false, true);
    gput(rect, r, 8);
    tb_RectRgn(h, rect);
    tb_DisposePtr(rect);
    return h;
}

/* ---- QTNewTween, QTDoTween ---- */

#define MAX_TWEENS 64
typedef struct {
    gaddr token;         /* the QTTweener the program holds; 0 free */
    bytes b;
    uint32_t atom;
    int32_t max_time;
    uint8_t last[256];   /* the last value, for deltas */
    bool have_last;
} tweener;
static tweener tweens[MAX_TWEENS];

static tweener *tween_of(gaddr token)
{
    for (int i = 0; token && i < MAX_TWEENS; i++)
        if (tweens[i].token == token)
            return &tweens[i];
    return NULL;
}

int16_t tb_QTNewTween(gaddr tween, int32_t container, int32_t tweenAtom, int32_t maxTime)
{
    if (tween)
        wr32(tween, 0);
    if (!tween || !container)
        return qt_set_error(paramErr);
    tweener *t = NULL;
    for (int i = 0; i < MAX_TWEENS && !t; i++)
        if (!tweens[i].token)
            t = &tweens[i];
    if (!t)
        return qt_set_error(memFullErr);
    bytes b = container_bytes((gaddr)container);
    uint32_t n;
    if (!b.c || qta_type(b.c, (uint32_t)tweenAtom) != four("twen")) {
        bb_free(b.c);
        return qt_set_error(invalidAtomErr);
    }
    const uint8_t *ty = qta_data(b.c, b.n, qta_index(b.c, b.n, (uint32_t)tweenAtom, four("twnt"), 1, NULL), &n);
    if (!ty || n < 4 || (!known(be32(ty)) && !qta_count(b.c, b.n, (uint32_t)tweenAtom, four("seqe")))) {
        bb_free(b.c);
        return qt_set_error(ty ? featureUnsupported : invalidAtomErr);
    }
    *t = (tweener){ tb_NewPtr(4, false, true), b, (uint32_t)tweenAtom, maxTime, { 0 }, false };
    wr32(tween, t->token);
    return qt_set_error(noErr);
}

int16_t tb_QTDisposeTween(int32_t tween)
{
    tweener *t = tween_of((gaddr)tween);
    if (!t)
        return qt_set_error(paramErr);
    bb_free(t->b.c);
    tb_DisposePtr(t->token);
    memset(t, 0, sizeof *t);
    return qt_set_error(noErr);
}

/* The value at a time: its percent of the tween's duration from its start. */
static int16_t tween_value(tweener *t, int32_t at, uint8_t **outp, size_t *len, uint32_t *type, double *percent)
{
    uint32_t n;
    double p = qt_tween_percent(t->b.c, t->b.n, t->atom, at, t->max_time);
    *percent = p;
    int16_t err = value_at(&t->b, t->atom, 0, p, outp, len, type, 0);
    if (err)
        return err;
    uint8_t *out = *outp;
    const uint8_t *fl = leaf(&t->b, t->atom, four("flag"), 0, &n);
    if (fl && n >= 4 && (be32(fl) & kTweenReturnDelta) && layout(*type)) {
        uint8_t now[256];
        memcpy(now, out, *len);
        const char *l = layout(*type);
        size_t o = 0;
        for (; l && *l; l++) {
            double v = get_field(out + o, *l) - (t->have_last ? get_field(t->last + o, *l) : get_field(out + o, *l));
            put_field(out + o, *l, v);
            o += field_size(*l);
        }
        memcpy(t->last, now, *len);
        t->have_last = true;
    }
    return noErr;
}

/* TweenerDataProc(TweenRecord *tr, void *data, long size, long seed, Handle desc,
 * ICMCompletionProcRecordPtr, UniversalProcPtr transferProc, void *refCon). */
static int32_t call_data_proc(gaddr proc, gaddr record, gaddr data, uint32_t size, gaddr refcon)
{
    cpu68k *c = g_cpu;
    gaddr sp0 = c->a[7];
    cpu_push32(c, 0);
    cpu_push32(c, record);
    cpu_push32(c, data);
    cpu_push32(c, size);
    cpu_push32(c, 0);
    cpu_push32(c, 0);
    cpu_push32(c, 0);
    cpu_push32(c, 0);
    cpu_push32(c, refcon);
    guest_call(proc);
    return (int32_t)guest_result(sp0, 4);
}

static int16_t deliver(gaddr container, uint32_t atom, uint32_t type, double percent, const uint8_t *v, size_t len,
                       gaddr result, gaddr result_size, gaddr proc, gaddr refcon, bool ptr)
{
    /* a region type delivers a RgnHandle */
    gaddr region = type == kTweenTypeQDRegion ? region_of(v) : 0;
    uint32_t n = region ? 4 : (uint32_t)len;
    gaddr data = tb_NewPtr((int32_t)n, false, true);
    if (region)
        wr32(data, region);
    else
        gput(data, v, n);
    int32_t r = noErr;
    if (proc) {
        gaddr tr = tb_NewPtr(40, false, true); /* TweenV1Record */
        wr32(tr, 1);
        wr32(tr + 4, container);
        wr32(tr + 8, atom);
        wr32(tr + 16, (uint32_t)(int32_t)lround(percent * 65536));
        wr32(tr + 20, proc);
        wr32(tr + 32, (uint32_t)(int32_t)lround(percent * 1073741824.0));
        r = call_data_proc(proc, tr, data, n, refcon);
        tb_DisposePtr(tr);
    } else if (ptr) {
        if (result && (!result_size || n <= (uint32_t)result_size))
            gmemcpy(result, data, n);
        else
            r = paramErr;
    } else if (result) {
        tb_SetHandleSize(result, (int32_t)n);
        if ((uint32_t)tb_GetHandleSize(result) == n)
            gmemcpy(rd32(result), data, n);
        else
            r = memFullErr;
        if (result_size)
            wr32(result_size, n);
    }
    tb_DisposePtr(data);
    if (region && proc) /* the procedure had it for the call */
        tb_DisposeRgn(region);
    return (int16_t)r;
}

int16_t tb_QTDoTween(int32_t tween, int32_t atTime, int32_t result, gaddr resultSize, int32_t tweenDataProc,
                     gaddr tweenDataRefCon)
{
    tweener *t = tween_of((gaddr)tween);
    if (!t)
        return qt_set_error(paramErr);
    uint8_t *v;
    size_t len;
    uint32_t type;
    double p;
    int16_t err = tween_value(t, atTime, &v, &len, &type, &p);
    if (!err)
        err = deliver(0, t->atom, type, p, v, len, (gaddr)result, resultSize, (gaddr)tweenDataProc, tweenDataRefCon,
                      false);
    bb_free(v);
    return qt_set_error(err);
}

int16_t tb_QTDoTweenPtr(int32_t tween, int32_t atTime, int32_t result, int32_t resultSize)
{
    tweener *t = tween_of((gaddr)tween);
    if (!t)
        return qt_set_error(paramErr);
    uint8_t *v;
    size_t len;
    uint32_t type;
    double p;
    int16_t err = tween_value(t, atTime, &v, &len, &type, &p);
    if (!err)
        err = deliver(0, t->atom, type, p, v, len, (gaddr)result, (gaddr)resultSize, 0, 0, true);
    bb_free(v);
    return qt_set_error(err);
}

/* ---- Tweener components ---- */

typedef struct {
    gaddr container;
    uint32_t tween, data;
} twen_state;

static int32_t twen_call(qtc_call *k)
{
    twen_state *st = k->self;
    if (!k->call)
        return qtcBadSelector;
    switch (k->what) {
    case 1: /* TweenerInitialize(tc, container, tweenAtom, dataAtom) */
        st->container = k->a[0];
        st->tween = k->a[1];
        st->data = k->a[2];
        return noErr;
    case 2: { /* TweenerDoTween(tc, TweenRecord *tr) */
        gaddr tr = k->a[0];
        if (!tr)
            return paramErr;
        gaddr container = rd32(tr + 4) ? rd32(tr + 4) : st->container;
        uint32_t atom = rd32(tr + 8) ? rd32(tr + 8) : st->tween, data = rd32(tr + 12) ? rd32(tr + 12) : st->data;
        double p = (int32_t)rd32(tr + 16) / 65536.0;
        bytes b = container_bytes(container);
        if (!b.c)
            return paramErr;
        uint8_t *v;
        size_t len;
        uint32_t type;
        int16_t err = value_at(&b, atom, data, p < 0 ? 0 : p > 1 ? 1 : p, &v, &len, &type, 0);
        bb_free(b.c);
        gaddr proc = rd32(tr + 20);
        if (!err && proc)
            err = deliver(container, atom, type, p, v, len, 0, 0, proc, rd32(tr + 24), false);
        bb_free(v);
        return err;
    }
    case 3: /* TweenerReset */
        return noErr;
    }
    return qtcBadSelector;
}

#define TWEN(sub, name) \
    { 0x7477656E, sub, 0x6170706C, 0, name, NULL, 0x00030000, { "Tweener" }, sizeof(twen_state), twen_call, 0 }
static qtc_class tweeners[] = {
    TWEN(kTweenTypeShort, "Short Tweener"), TWEN(kTweenTypeLong, "Long Tweener"),
    TWEN(kTweenTypeFixed, "Fixed Tweener"), TWEN(kTweenTypePoint, "Point Tweener"),
    TWEN(kTweenTypeQDRect, "Rect Tweener"), TWEN(kTweenTypeQDRegion, "Region Tweener"),
    TWEN(kTweenTypeMatrix, "Matrix Tweener"), TWEN(kTweenTypeRGBColor, "RGB Color Tweener"),
    TWEN(kTweenTypeGraphicsModeWithRGBColor, "Graphics Mode Tweener"),
    TWEN(kTweenTypeQTFloatSingle, "Float Tweener"), TWEN(kTweenTypeQTFloatDouble, "Double Tweener"),
    TWEN(kTweenTypeFixedPoint, "Fixed Point Tweener"),
    TWEN(kTweenTypePathToMatrixTranslation, "Path To Matrix Translation Tweener"),
    TWEN(kTweenTypePathToMatrixRotation, "Path To Matrix Rotation Tweener"),
    TWEN(kTweenTypePathToMatrixTranslationAndRotation, "Path To Matrix Translation And Rotation Tweener"),
    TWEN(kTweenTypePathToFixedPoint, "Path To Fixed Point Tweener"), TWEN(kTweenTypePathXtoY, "Path X To Y Tweener"),
    TWEN(kTweenTypePathYtoX, "Path Y To X Tweener"), TWEN(kTweenTypePolygon, "Polygon Tweener"),
    TWEN(kTweenTypeAtomList, "Atom List Tweener"), TWEN(kTweenTypeMultiMatrix, "Multi-Matrix Tweener"),
    TWEN(kTweenTypeSpin, "Spin Tweener"), TWEN(kTweenType3dScale, "3D Scale Tweener"),
    TWEN(kTweenType3dTranslate, "3D Translate Tweener"), TWEN(kTweenType3dRotate, "3D Rotate Tweener"),
    TWEN(kTweenType3dRotateAboutPoint, "3D Rotate About Point Tweener"),
    TWEN(kTweenType3dRotateAboutAxis, "3D Rotate About Axis Tweener"),
    TWEN(kTweenType3dRotateAboutVector, "3D Rotate About Vector Tweener"),
    TWEN(kTweenType3dQuaternion, "3D Quaternion Tweener"), TWEN(kTweenType3dMatrix, "3D Matrix Tweener"),
    TWEN(kTweenType3dCameraData, "3D Camera Tweener"),
    TWEN(kTweenType3dAngleAspectCameraData, "3D Angle Aspect Camera Tweener"),
    TWEN(kTweenType3dSoundLocalizationData, "3D Sound Localization Tweener"),
    TWEN(kTweenType3dMatrixNonLinear, "3D Non-Linear Matrix Tweener"),
    TWEN(kTweenType3dVRObject, "3D VR Object Tweener"),
};

void qt_tween_register(void)
{
    for (int i = 0; i < MAX_TWEENS; i++)
        bb_free(tweens[i].b.c);
    memset(tweens, 0, sizeof tweens);
    for (size_t i = 0; i < sizeof tweeners / sizeof tweeners[0]; i++)
        qtc_register(&tweeners[i]);
}
