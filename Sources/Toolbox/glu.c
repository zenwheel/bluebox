/*
 * GLU's tessellators and NURBS, for OpenGLUtility and Conix's gluShdLib
 * (opengl.c has the rest of GLU, on the host's): Blue Box's own, needing
 * no host OpenGL to tessellate, and holding all a program's objects in
 * saved state, so a hibernated program's tessellators and NURBS objects
 * come back with it.
 *
 * Tessellators: a polygon's contours are kept as the program gives them
 * and handed whole, in gluTessEndPolygon, to SGI's tessellator
 * (Sources/GLUTess), whose callbacks become the program's: begin, vertex,
 * end, edge flag, combine and error, and their _DATA forms with the
 * polygon's data.  Combine's arguments (the new vertex's coordinates,
 * the four vertices' data, their weights, the word for the new data)
 * are put in the tessellator object's own block in guest memory.  The
 * state errors (a missing begin or end) are the program's at the call,
 * as SGI's GLU reports them.
 *
 * NURBS: curves, surfaces and trim loops are copied as they come and
 * drawn at their end (glu_nurbs.c), into the current context
 * (GLU_NURBS_RENDERER, recorded into a display list being compiled like
 * the program's own calls) or to the program's callbacks
 * (GLU_NURBS_TESSELLATOR), each vertex's values in the object's block.
 *
 * A program's routines are transition vectors (GLU on Mac OS takes C
 * function pointers), or routine descriptors, called through Mixed Mode.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "glu_internal.h"
#include "sgi_tess.h"
#include "tb_internal.h"
#include "tb_protos_gen.h"

/* ---------------------------------------------------------------------- */
/* Arguments and the program's routines */

static uint32_t slot(ppc_cpu *c, int s) { return s < 8 ? c->gpr[3 + s] : rd32(c->gpr[1] + 24 + 4 * (uint32_t)s); }

static double get_double(gaddr a)
{
    uint64_t b = (uint64_t)rd32(a) << 32 | rd32(a + 4);
    double d;
    memcpy(&d, &b, 8);
    return d;
}
static void put_double(gaddr a, double d)
{
    uint64_t b;
    memcpy(&b, &d, 8);
    wr32(a, (uint32_t)(b >> 32));
    wr32(a + 4, (uint32_t)b);
}
static float get_float(gaddr a)
{
    uint32_t b = rd32(a);
    float f;
    memcpy(&f, &b, 4);
    return f;
}
static void put_float(gaddr a, float f)
{
    uint32_t b;
    memcpy(&b, &f, 4);
    wr32(a, b);
}

/* Call one of the program's routines with n word arguments. */
static uint32_t call_program(gaddr fn, const uint32_t *args, int n)
{
    if (!fn || g_cpu->halted)
        return 0;
    if (mm_is_descriptor(fn)) {
        uint32_t pi = 1; /* kCStackBased, no result, four-byte arguments */
        for (int i = 0; i < n; i++)
            pi |= 3u << (6 + 2 * i);
        return mm_call(fn, pi, args, n);
    }
    return ppc_call(fn, args, n);
}

void glu_call_error(gaddr fn, uint32_t err) { call_program(fn, &err, 1); }

/* ---------------------------------------------------------------------- */
/* Errors and strings */

static const struct {
    uint32_t code;
    const char *s;
} error_names[] = {
    { 0, "no error" },
    { 0x0500, "invalid enumerant" },
    { 0x0501, "invalid value" },
    { 0x0502, "invalid operation" },
    { 0x0503, "stack overflow" },
    { 0x0504, "stack underflow" },
    { 0x0505, "out of memory" },
    { 0x8031, "table too large" },
    { GLU_INVALID_ENUM, "invalid enumerant" },
    { GLU_INVALID_VALUE, "invalid value" },
    { GLU_OUT_OF_MEMORY, "out of memory" },
    { GLU_INCOMPATIBLE_GL_VERSION, "incompatible gl version" },
    { GLU_INVALID_OPERATION, "invalid operation" },
};

static const char *const nurbs_errors[37] = {
    "spline order un-supported", "too few knots", "valid knot range is empty", "decreasing knot sequence knot",
    "knot multiplicity greater than order of spline", "gluEndCurve() must follow gluBeginCurve()",
    "gluBeginCurve() must precede gluEndCurve()", "missing or extra geometric data",
    "can't draw piecewise linear trimming curves", "missing or extra domain data", "missing or extra domain data",
    "gluEndTrim() must precede gluEndSurface()", "gluBeginSurface() must precede gluEndSurface()",
    "curve of improper type passed as trim curve", "gluBeginSurface() must precede gluBeginTrim()",
    "gluEndTrim() must follow gluBeginTrim()", "gluBeginTrim() must precede gluEndTrim()",
    "invalid or missing trim curve", "gluBeginTrim() must precede gluPwlCurve()",
    "piecewise linear trimming curve referenced twice", "piecewise linear trimming curve and nurbs curve mixed",
    "improper usage of trim data type", "nurbs curve referenced twice",
    "nurbs curve and piecewise linear trimming curve mixed", "nurbs surface referenced twice", "invalid property",
    "gluEndSurface() must follow gluBeginSurface()", "intersecting or misoriented trim curves",
    "intersecting trim curves", "UNUSED", "unconnected trim curves", "unknown knot error",
    "negative vertex count encountered", "negative byte-stride encounteed", "unknown type descriptor",
    "null control point reference", "duplicate point on piecewise linear trimming curve",
};

static const char *const tess_errors[6] = {
    "gluTessBeginPolygon() must precede a gluTessEndPolygon()",
    "gluTessBeginContour() must precede a gluTessEndContour()",
    "gluTessEndPolygon() must follow a gluTessBeginPolygon()",
    "gluTessEndContour() must follow a gluTessBeginContour()",
    "a coordinate is too large",
    "need combine callback",
};

/* GLU's text for an error (GL's, GLU's, the tessellator's and NURBS'). */
const char *glu_error_text(uint32_t e)
{
    for (unsigned i = 0; i < sizeof error_names / sizeof error_names[0]; i++)
        if (error_names[i].code == e)
            return error_names[i].s;
    if (e >= GLU_NURBS_ERROR1 && e <= GLU_NURBS_ERROR37)
        return nurbs_errors[e - GLU_NURBS_ERROR1];
    if (e >= GLU_TESS_ERROR1 && e < GLU_TESS_ERROR1 + 6)
        return tess_errors[e - GLU_TESS_ERROR1];
    return NULL;
}

/* Each string the program has had, made once in the system heap. */
enum { MAX_STRINGS = 64 };
static struct {
    uint32_t code;
    gaddr s;
} strings[MAX_STRINGS];

static gaddr guest_string(uint32_t code, const char *s)
{
    int free_slot = -1;
    for (int i = 0; i < MAX_STRINGS; i++) {
        if (strings[i].s && strings[i].code == code)
            return strings[i].s;
        if (!strings[i].s && free_slot < 0)
            free_slot = i;
    }
    if (free_slot < 0)
        return 0;
    size_t n = strlen(s) + 1;
    gaddr g = tb_NewPtr((int32_t)n, true, false);
    if (g) {
        gput(g, s, (uint32_t)n);
        strings[free_slot].code = code;
        strings[free_slot].s = g;
    }
    return g;
}

/* gluErrorString(error) */
static void glu_ErrorString(ppc_cpu *c)
{
    const char *s = glu_error_text(c->gpr[3]);
    c->gpr[3] = s ? guest_string(c->gpr[3], s) : 0;
    c->pc = c->lr;
}

/* GLU 1.3, with both of Apple's extensions. */
static const char glu_extensions[] = "GLU_EXT_nurbs_tessellator GLU_EXT_object_space_tess";

/* gluGetString(name) */
static void glu_GetString(ppc_cpu *c)
{
    uint32_t name = c->gpr[3];
    c->gpr[3] = name == GLU_VERSION ? guest_string(name, "1.3")
                : name == GLU_EXTENSIONS ? guest_string(name, glu_extensions)
                                         : 0;
    c->pc = c->lr;
}

/* gluCheckExtension(name, extensions): name a whole word of the list. */
static void glu_CheckExtension(ppc_cpu *c)
{
    gaddr name = c->gpr[3], list = c->gpr[4];
    c->gpr[3] = 0;
    c->pc = c->lr;
    if (!name || !list)
        return;
    uint32_t n = 0;
    while (n < 1024 && rd8(name + n))
        n++;
    if (!n)
        return;
    for (gaddr p = list; rd8(p);) {
        uint32_t k = 0;
        while (rd8(p + k) && rd8(p + k) != ' ')
            k++;
        bool same = k == n;
        for (uint32_t i = 0; same && i < n; i++)
            same = rd8(p + i) == rd8(name + i);
        if (same) {
            c->gpr[3] = 1;
            return;
        }
        p += k;
        while (rd8(p) == ' ')
            p++;
    }
}

/* ---------------------------------------------------------------------- */
/* Tessellators */

enum { T_DORMANT, T_IN_POLYGON, T_IN_CONTOUR };
enum { MAX_TESS = 256, TESS_CALLBACKS = GLU_TESS_COMBINE_DATA - GLU_TESS_BEGIN + 1 };
/* The tessellator's block in guest memory: its name, and combine's
 * arguments. */
enum { TB_COORDS = 0, TB_DATA = 24, TB_WEIGHT = 40, TB_OUT = 56, TB_SIZE = 64 };

typedef struct glu_tvertex {
    double xyz[3];
    gaddr data;
    uint32_t starts; /* the first of a contour */
} glu_tvertex;

typedef struct glu_tess {
    gaddr name;
    uint32_t state, winding, boundary_only, new_contour;
    double tolerance, normal[3];
    gaddr cb[TESS_CALLBACKS];
    gaddr polygon_data;
    glu_tvertex *v;
    uint32_t nv, cap;
    uint32_t busy; /* in gluTessEndPolygon, calling the program */
} glu_tess;

static glu_tess *tesses[MAX_TESS];

static glu_tess *tess_of(gaddr name)
{
    for (int i = 0; name && i < MAX_TESS; i++)
        if (tesses[i] && tesses[i]->name == name)
            return tesses[i];
    return NULL;
}

static gaddr tess_cb(glu_tess *t, uint32_t which) { return t->cb[which - GLU_TESS_BEGIN]; }

/* The error callback, with the polygon's data if it takes it. */
static void tess_error(glu_tess *t, uint32_t err)
{
    gaddr d = tess_cb(t, GLU_TESS_ERROR_DATA);
    if (d) {
        uint32_t a[2] = { err, t->polygon_data };
        call_program(d, a, 2);
    } else {
        call_program(tess_cb(t, GLU_TESS_ERROR), &err, 1);
    }
}

static void tess_begin_polygon(glu_tess *t, gaddr data);
static void tess_begin_contour(glu_tess *t);
static void tess_end_contour(glu_tess *t);

/* SGI's GotoState: a missing call is an error, then made (or, for a
 * missing end of polygon, the polygon dropped). */
static void tess_require(glu_tess *t, uint32_t state)
{
    while (t->state != state) {
        if (t->state < state) {
            if (t->state == T_DORMANT) {
                tess_error(t, GLU_TESS_MISSING_BEGIN_POLYGON);
                tess_begin_polygon(t, 0);
            } else {
                tess_error(t, GLU_TESS_MISSING_BEGIN_CONTOUR);
                tess_begin_contour(t);
            }
        } else if (t->state == T_IN_CONTOUR) {
            tess_error(t, GLU_TESS_MISSING_END_CONTOUR);
            tess_end_contour(t);
        } else {
            tess_error(t, GLU_TESS_MISSING_END_POLYGON);
            t->state = T_DORMANT;
            t->nv = 0;
        }
    }
}

static void tess_begin_polygon(glu_tess *t, gaddr data)
{
    tess_require(t, T_DORMANT);
    t->state = T_IN_POLYGON;
    t->nv = 0;
    t->polygon_data = data;
}
static void tess_begin_contour(glu_tess *t)
{
    tess_require(t, T_IN_POLYGON);
    t->state = T_IN_CONTOUR;
    t->new_contour = 1;
}
static void tess_end_contour(glu_tess *t)
{
    tess_require(t, T_IN_CONTOUR);
    t->state = T_IN_POLYGON;
}

static void tess_vertex(glu_tess *t, const double xyz[3], gaddr data)
{
    tess_require(t, T_IN_CONTOUR);
    double clamped[3];
    bool too_large = false;
    for (int i = 0; i < 3; i++) {
        double x = xyz[i];
        if (x < -GLU_TESS_MAX_COORD || x > GLU_TESS_MAX_COORD) {
            x = x < 0 ? -GLU_TESS_MAX_COORD : GLU_TESS_MAX_COORD;
            too_large = true;
        }
        clamped[i] = x;
    }
    if (too_large)
        tess_error(t, GLU_TESS_COORD_TOO_LARGE);
    if (t->nv == t->cap) {
        uint32_t cap = t->cap ? 2 * t->cap : 64;
        glu_tvertex *v = bb_realloc(t->v, sizeof *v * cap, BB_TAG(glu_tvertex));
        if (!v) {
            tess_error(t, GLU_OUT_OF_MEMORY);
            return;
        }
        t->v = v;
        t->cap = cap;
    }
    glu_tvertex *v = &t->v[t->nv++];
    memcpy(v->xyz, clamped, sizeof clamped);
    v->data = data;
    v->starts = t->new_contour;
    t->new_contour = 0;
}

/* SGI's tessellator's callbacks, passed on to the program's. */
static void tcb_begin(unsigned int type, void *p)
{
    glu_tess *t = p;
    gaddr d = tess_cb(t, GLU_TESS_BEGIN_DATA);
    uint32_t a[2] = { type, t->polygon_data };
    call_program(d ? d : tess_cb(t, GLU_TESS_BEGIN), a, d ? 2 : 1);
}
static void tcb_edge_flag(unsigned char flag, void *p)
{
    glu_tess *t = p;
    gaddr d = tess_cb(t, GLU_TESS_EDGE_FLAG_DATA);
    uint32_t a[2] = { flag, t->polygon_data };
    call_program(d ? d : tess_cb(t, GLU_TESS_EDGE_FLAG), a, d ? 2 : 1);
}
static void tcb_vertex(void *data, void *p)
{
    glu_tess *t = p;
    gaddr d = tess_cb(t, GLU_TESS_VERTEX_DATA);
    uint32_t a[2] = { (uint32_t)(uintptr_t)data, t->polygon_data };
    call_program(d ? d : tess_cb(t, GLU_TESS_VERTEX), a, d ? 2 : 1);
}
static void tcb_end(void *p)
{
    glu_tess *t = p;
    gaddr d = tess_cb(t, GLU_TESS_END_DATA);
    uint32_t a[1] = { t->polygon_data };
    call_program(d ? d : tess_cb(t, GLU_TESS_END), a, d ? 1 : 0);
}
static void tcb_error(unsigned int err, void *p) { tess_error(p, err); }
static void tcb_combine(double coords[3], void *data[4], float weight[4], void **out, void *p)
{
    glu_tess *t = p;
    gaddr b = t->name;
    for (int i = 0; i < 3; i++)
        put_double(b + TB_COORDS + 8 * (uint32_t)i, coords[i]);
    for (int i = 0; i < 4; i++) {
        wr32(b + TB_DATA + 4 * (uint32_t)i, (uint32_t)(uintptr_t)data[i]);
        put_float(b + TB_WEIGHT + 4 * (uint32_t)i, weight[i]);
    }
    wr32(b + TB_OUT, 0);
    gaddr d = tess_cb(t, GLU_TESS_COMBINE_DATA);
    uint32_t a[5] = { b + TB_COORDS, b + TB_DATA, b + TB_WEIGHT, b + TB_OUT, t->polygon_data };
    call_program(d ? d : tess_cb(t, GLU_TESS_COMBINE), a, d ? 5 : 4);
    *out = (void *)(uintptr_t)rd32(b + TB_OUT);
}

static void tess_end_polygon(glu_tess *t)
{
    tess_require(t, T_IN_POLYGON);
    t->state = T_DORMANT;
    glutess *s = glutess_new();
    if (!s) {
        tess_error(t, GLU_OUT_OF_MEMORY);
        return;
    }
    glutess_property(s, GLU_TESS_WINDING_RULE, t->winding);
    glutess_property(s, GLU_TESS_BOUNDARY_ONLY, t->boundary_only);
    glutess_property(s, GLU_TESS_TOLERANCE, t->tolerance);
    glutess_normal(s, t->normal[0], t->normal[1], t->normal[2]);
    /* Only the kinds the program has: an edge flag routine makes SGI's
     * give separate triangles, no combine routine an error at a crossing. */
#define HAS(k) (tess_cb(t, k) || tess_cb(t, k##_DATA))
    if (HAS(GLU_TESS_BEGIN))
        glutess_callback(s, GLU_TESS_BEGIN_DATA, (void (*)(void))tcb_begin);
    if (HAS(GLU_TESS_EDGE_FLAG))
        glutess_callback(s, GLU_TESS_EDGE_FLAG_DATA, (void (*)(void))tcb_edge_flag);
    if (HAS(GLU_TESS_VERTEX))
        glutess_callback(s, GLU_TESS_VERTEX_DATA, (void (*)(void))tcb_vertex);
    if (HAS(GLU_TESS_END))
        glutess_callback(s, GLU_TESS_END_DATA, (void (*)(void))tcb_end);
    if (HAS(GLU_TESS_COMBINE))
        glutess_callback(s, GLU_TESS_COMBINE_DATA, (void (*)(void))tcb_combine);
#undef HAS
    glutess_callback(s, GLU_TESS_ERROR_DATA, (void (*)(void))tcb_error);
    t->busy++;
    glutess_begin_polygon(s, t);
    bool open = false;
    for (uint32_t i = 0; i < t->nv; i++) {
        if (t->v[i].starts || !open) {
            if (open)
                glutess_end_contour(s);
            glutess_begin_contour(s);
            open = true;
        }
        glutess_vertex(s, t->v[i].xyz, (void *)(uintptr_t)t->v[i].data);
    }
    if (open)
        glutess_end_contour(s);
    glutess_end_polygon(s);
    glutess_delete(s);
    t->busy--;
    t->nv = 0;
}

static void glu_NewTess(ppc_cpu *c)
{
    c->gpr[3] = 0;
    for (int i = 0; i < MAX_TESS; i++)
        if (!tesses[i]) {
            glu_tess *t = bb_calloc(1, sizeof *t, BB_TAG(glu_tess));
            gaddr name = t ? tb_NewPtr(TB_SIZE, true, true) : 0;
            if (!name) {
                bb_free(t);
                break;
            }
            t->name = name;
            t->winding = GLU_TESS_WINDING_ODD;
            tesses[i] = t;
            c->gpr[3] = name;
            break;
        }
    c->pc = c->lr;
}

static void tess_free(int i)
{
    tb_DisposePtr(tesses[i]->name);
    bb_free(tesses[i]->v);
    bb_free(tesses[i]);
    tesses[i] = NULL;
}

static void glu_DeleteTess(ppc_cpu *c)
{
    for (int i = 0; i < MAX_TESS; i++)
        if (tesses[i] && tesses[i]->name == c->gpr[3] && !tesses[i]->busy) {
            tess_require(tesses[i], T_DORMANT);
            tess_free(i);
            break;
        }
    c->pc = c->lr;
}

/* gluTessProperty(tess, which, double value) */
static void glu_TessProperty(ppc_cpu *c)
{
    glu_tess *t = tess_of(c->gpr[3]);
    double value = ppc_fpr(c, 1);
    if (t) {
        switch (c->gpr[4]) {
        case GLU_TESS_TOLERANCE:
            if (value >= 0 && value <= 1)
                t->tolerance = value;
            else
                tess_error(t, GLU_INVALID_VALUE);
            break;
        case GLU_TESS_WINDING_RULE: {
            uint32_t w = (uint32_t)value;
            if (w == value && w >= GLU_TESS_WINDING_ODD && w <= GLU_TESS_WINDING_ABS_GEQ_TWO)
                t->winding = w;
            else
                tess_error(t, GLU_INVALID_VALUE);
            break;
        }
        case GLU_TESS_BOUNDARY_ONLY: t->boundary_only = value != 0; break;
        default: tess_error(t, GLU_INVALID_ENUM); break;
        }
    }
    c->pc = c->lr;
}

/* gluGetTessProperty(tess, which, double *value) */
static void glu_GetTessProperty(ppc_cpu *c)
{
    glu_tess *t = tess_of(c->gpr[3]);
    gaddr out = c->gpr[5];
    if (t && out) {
        switch (c->gpr[4]) {
        case GLU_TESS_TOLERANCE: put_double(out, t->tolerance); break;
        case GLU_TESS_WINDING_RULE: put_double(out, t->winding); break;
        case GLU_TESS_BOUNDARY_ONLY: put_double(out, t->boundary_only); break;
        default:
            put_double(out, 0);
            tess_error(t, GLU_INVALID_ENUM);
            break;
        }
    }
    c->pc = c->lr;
}

/* gluTessNormal(tess, x, y, z) */
static void glu_TessNormal(ppc_cpu *c)
{
    glu_tess *t = tess_of(c->gpr[3]);
    if (t)
        for (int i = 0; i < 3; i++)
            t->normal[i] = ppc_fpr(c, 1 + i);
    c->pc = c->lr;
}

/* gluTessCallback(tess, which, fn) */
static void glu_TessCallback(ppc_cpu *c)
{
    glu_tess *t = tess_of(c->gpr[3]);
    uint32_t which = c->gpr[4];
    if (t) {
        if (which >= GLU_TESS_BEGIN && which <= GLU_TESS_COMBINE_DATA)
            t->cb[which - GLU_TESS_BEGIN] = c->gpr[5];
        else
            tess_error(t, GLU_INVALID_ENUM);
    }
    c->pc = c->lr;
}

/* gluTessVertex(tess, double location[3], data) */
static void glu_TessVertex(ppc_cpu *c)
{
    glu_tess *t = tess_of(c->gpr[3]);
    if (t && c->gpr[4]) {
        double xyz[3];
        for (int i = 0; i < 3; i++)
            xyz[i] = get_double(c->gpr[4] + 8 * (uint32_t)i);
        tess_vertex(t, xyz, c->gpr[5]);
    }
    c->pc = c->lr;
}

#define TESS_CALL(name, body)                                                                                         \
    static void glu_##name(ppc_cpu *c)                                                                                \
    {                                                                                                                 \
        glu_tess *t = tess_of(c->gpr[3]);                                                                             \
        if (t && !t->busy) {                                                                                          \
            body;                                                                                                     \
        }                                                                                                             \
        c->pc = c->lr;                                                                                                \
    }
TESS_CALL(TessBeginPolygon, tess_begin_polygon(t, c->gpr[4]))
TESS_CALL(TessBeginContour, tess_begin_contour(t))
TESS_CALL(TessEndContour, tess_end_contour(t))
TESS_CALL(TessEndPolygon, tess_end_polygon(t))
/* GLU 1.0's: one polygon with contours, the contours' kinds unused (as
 * in SGI's, where the winding rule decides). */
TESS_CALL(BeginPolygon, tess_begin_polygon(t, 0); tess_begin_contour(t))
TESS_CALL(NextContour, tess_end_contour(t); tess_begin_contour(t))
TESS_CALL(EndPolygon, tess_end_contour(t); tess_end_polygon(t))

/* ---------------------------------------------------------------------- */
/* NURBS */

enum { MAX_NURBS = 128, NURBS_CALLBACKS = GLU_NURBS_END_DATA - GLU_NURBS_BEGIN + 1 };
/* The object's block in guest memory: a vertex's values for the
 * callbacks. */
enum { NB_VERTEX = 0, NB_NORMAL = 16, NB_COLOR = 32, NB_TEXCOORD = 48, NB_SIZE = 64 };
enum { MAX_KNOTS = 1 << 16, MAX_POINTS = 1 << 20 };

typedef struct glu_nurbs {
    gaddr name;
    int32_t in_curve, in_surface, in_trim; /* 1 the program's, 2 implied */
    int32_t valid, loop;
    uint32_t auto_load, mode;
    bool loaded; /* gluLoadSamplingMatrices */
    glu_nprops props;
    gaddr cb[NURBS_CALLBACKS], cb_error, user_data;
    glu_nmap *maps;
    int32_t nmaps;
    glu_ntrim *trims;
    int32_t ntrims;
} glu_nurbs;

static glu_nurbs *nurbses[MAX_NURBS];

static glu_nurbs *nurbs_of(gaddr name)
{
    for (int i = 0; name && i < MAX_NURBS; i++)
        if (nurbses[i] && nurbses[i]->name == name)
            return nurbses[i];
    return NULL;
}

static void nurbs_error(glu_nurbs *n, uint32_t err) { call_program(n->cb_error, &err, 1); }
static void nurbs_errnum(glu_nurbs *n, int k) { nurbs_error(n, GLU_NURBS_ERROR1 + (uint32_t)k - 1); }

static void map_free(glu_nmap *m)
{
    bb_free(m->uknots);
    bb_free(m->vknots);
    bb_free(m->ctl);
    memset(m, 0, sizeof *m);
}

static void nurbs_clear(glu_nurbs *n)
{
    for (int i = 0; i < n->nmaps; i++)
        map_free(&n->maps[i]);
    for (int i = 0; i < n->ntrims; i++)
        map_free(&n->trims[i].map);
    bb_free(n->maps);
    bb_free(n->trims);
    n->maps = NULL;
    n->trims = NULL;
    n->nmaps = n->ntrims = 0;
    n->loop = 0;
}

/* The program's callbacks as a sink (GLU_NURBS_TESSELLATOR). */
static gaddr ncb(glu_nurbs *n, uint32_t which, int *nargs)
{
    gaddr d = n->cb[which + (GLU_NURBS_BEGIN_DATA - GLU_NURBS_BEGIN) - GLU_NURBS_BEGIN];
    *nargs = d ? 1 : 0;
    return d ? d : n->cb[which - GLU_NURBS_BEGIN];
}
static void ncall(glu_nurbs *n, uint32_t which, uint32_t arg, bool has_arg)
{
    int extra;
    gaddr fn = ncb(n, which, &extra);
    uint32_t a[2] = { arg, n->user_data };
    if (!has_arg)
        a[0] = n->user_data;
    call_program(fn, a, (has_arg ? 1 : 0) + extra);
}
static void put_floats(gaddr at, const float *f, int k)
{
    for (int i = 0; i < k; i++)
        put_float(at + 4 * (uint32_t)i, f[i]);
}
static void tsink_begin(void *ctx, uint32_t mode) { ncall(ctx, GLU_NURBS_BEGIN, mode, true); }
static void tsink_vertex(void *ctx, const float v[3])
{
    glu_nurbs *n = ctx;
    put_floats(n->name + NB_VERTEX, v, 3);
    ncall(n, GLU_NURBS_VERTEX, n->name + NB_VERTEX, true);
}
static void tsink_normal(void *ctx, const float v[3])
{
    glu_nurbs *n = ctx;
    put_floats(n->name + NB_NORMAL, v, 3);
    ncall(n, GLU_NURBS_NORMAL, n->name + NB_NORMAL, true);
}
static void tsink_color(void *ctx, const float v[4])
{
    glu_nurbs *n = ctx;
    put_floats(n->name + NB_COLOR, v, 4);
    ncall(n, GLU_NURBS_COLOR, n->name + NB_COLOR, true);
}
static void tsink_texcoord(void *ctx, const float *v, int k)
{
    glu_nurbs *n = ctx;
    put_floats(n->name + NB_TEXCOORD, v, k);
    ncall(n, GLU_NURBS_TEXTURE_COORD, n->name + NB_TEXCOORD, true);
}
static void tsink_end(void *ctx) { ncall(ctx, GLU_NURBS_END, 0, false); }

/* The host's GL as a sink (GLU_NURBS_RENDERER). */
static void rsink_begin(void *ctx, uint32_t mode) { (void)ctx, hostgl_emit_begin(mode); }
static void rsink_vertex(void *ctx, const float v[3]) { (void)ctx, hostgl_emit_vertex(v); }
static void rsink_normal(void *ctx, const float v[3]) { (void)ctx, hostgl_emit_normal(v); }
static void rsink_color(void *ctx, const float v[4]) { (void)ctx, hostgl_emit_color(v); }
static void rsink_texcoord(void *ctx, const float *v, int k) { (void)ctx, hostgl_emit_texcoord(v, k); }
static void rsink_end(void *ctx) { (void)ctx, hostgl_emit_end(); }

static bool has_map(glu_nurbs *n, uint32_t type)
{
    for (int i = 0; i < n->nmaps; i++)
        if (n->maps[i].type == type)
            return true;
    return false;
}

/* Draw what was given (surface: a surface, else a curve). */
static void nurbs_draw(glu_nurbs *n, bool surface)
{
    glu_nsink sink = { 0 };
    sink.ctx = n;
    glu_nprops p = n->props;
    if (n->mode == GLU_NURBS_TESSELLATOR) {
        sink.begin = tsink_begin, sink.vertex = tsink_vertex, sink.normal = tsink_normal;
        sink.color = tsink_color, sink.texcoord = tsink_texcoord, sink.end = tsink_end;
        int extra;
        sink.normals = ncb(n, GLU_NURBS_NORMAL, &extra) != 0;
        p.have_matrices = n->auto_load ? hostgl_emit_matrices(p.model, p.proj, p.viewport) : n->loaded;
    } else {
        if (!hostgl_emit_ready())
            return;
        sink.begin = rsink_begin, sink.vertex = rsink_vertex, sink.normal = rsink_normal;
        sink.color = rsink_color, sink.texcoord = rsink_texcoord, sink.end = rsink_end;
        sink.normals = has_map(n, surface ? GLU_GL_MAP2_NORMAL : GLU_GL_MAP1_NORMAL) ||
                       (surface && hostgl_emit_enabled(GLU_GL_AUTO_NORMAL));
        p.have_matrices = n->auto_load ? hostgl_emit_matrices(p.model, p.proj, p.viewport) : n->loaded;
    }
    if (surface) {
        int err = glu_nurbs_draw_surface(n->maps, n->nmaps, n->trims, n->ntrims, &p, &sink);
        if (err)
            nurbs_errnum(n, err);
    } else if (has_map(n, GLU_GL_MAP1_VERTEX_3) || has_map(n, GLU_GL_MAP1_VERTEX_4)) {
        glu_nurbs_draw_curve(n->maps, n->nmaps, &p, &sink);
    } else if (n->nmaps) {
        nurbs_errnum(n, 8); /* missing or extra geometric data */
    }
}

static void nurbs_begin_curve(glu_nurbs *n, int how);
static void nurbs_end_curve(glu_nurbs *n);
static void nurbs_begin_surface(glu_nurbs *n, int how);
static void nurbs_end_surface(glu_nurbs *n);
static void nurbs_end_trim(glu_nurbs *n);

static void nurbs_begin_curve(glu_nurbs *n, int how)
{
    if (n->in_curve) {
        nurbs_errnum(n, 6);
        nurbs_end_curve(n);
    }
    n->in_curve = how;
    if (!n->in_trim && !n->in_surface) {
        nurbs_clear(n);
        n->valid = 1;
    }
}

static void nurbs_end_curve(glu_nurbs *n)
{
    if (!n->in_curve) {
        nurbs_errnum(n, 7);
        return;
    }
    n->in_curve = 0;
    if (n->in_trim || n->in_surface)
        return; /* a piece of a trim loop */
    if (n->valid)
        nurbs_draw(n, false);
    nurbs_clear(n);
}

static void nurbs_begin_surface(glu_nurbs *n, int how)
{
    if (n->in_surface) {
        nurbs_errnum(n, 27);
        nurbs_end_surface(n);
    }
    if (n->in_curve) {
        nurbs_errnum(n, 6);
        nurbs_end_curve(n);
    }
    nurbs_clear(n);
    n->in_surface = how;
    n->valid = 1;
}

static void nurbs_end_surface(glu_nurbs *n)
{
    if (n->in_trim) {
        nurbs_errnum(n, 12);
        nurbs_end_trim(n);
    }
    if (!n->in_surface) {
        nurbs_errnum(n, 13);
        return;
    }
    n->in_surface = 0;
    if (n->valid)
        nurbs_draw(n, true);
    nurbs_clear(n);
}

static void nurbs_begin_trim(glu_nurbs *n)
{
    if (!n->in_surface) {
        nurbs_errnum(n, 15);
        nurbs_begin_surface(n, 2);
    }
    if (n->in_trim) {
        nurbs_errnum(n, 16);
        nurbs_end_trim(n);
    }
    n->in_trim = 1;
}

static void nurbs_end_trim(glu_nurbs *n)
{
    if (!n->in_trim) {
        nurbs_errnum(n, 17);
        return;
    }
    if (n->in_curve) {
        n->in_curve = 0;
    }
    n->in_trim = 0;
    bool any = false;
    for (int i = 0; i < n->ntrims; i++)
        any = any || n->trims[i].loop == n->loop;
    if (!any) {
        nurbs_errnum(n, 18); /* invalid or missing trim curve */
        n->valid = 0;
    }
    n->loop++;
}

/* Copy count floats with stride (in floats) of dim each from the guest. */
static float *copy_points(gaddr src, int count, int stride, int dim)
{
    float *f = bb_malloc(sizeof *f * (size_t)count * (size_t)dim + 4, BB_BYTES);
    if (!f)
        return NULL;
    for (int i = 0; i < count; i++)
        for (int c = 0; c < dim; c++)
            f[i * dim + c] = get_float(src + 4 * (uint32_t)(i * stride + c));
    return f;
}
static float *copy_knots(gaddr src, int count) { return copy_points(src, count, 1, 1); }

/* Add a map to the curve or surface, or a piece to the trim loop; it is
 * the object's (freed with it) whether or not it is kept. */
static void nurbs_add(glu_nurbs *n, glu_nmap *m, bool trim)
{
    if (trim) {
        glu_ntrim *t = bb_realloc(n->trims, sizeof *t * (size_t)(n->ntrims + 1), BB_TAG(glu_ntrim));
        if (!t) {
            map_free(m);
            return;
        }
        n->trims = t;
        t[n->ntrims].loop = n->loop;
        t[n->ntrims++].map = *m;
        return;
    }
    for (int i = 0; i < n->nmaps; i++)
        if (n->maps[i].type == m->type) { /* the same kind again: the new one */
            map_free(&n->maps[i]);
            n->maps[i] = *m;
            return;
        }
    glu_nmap *ms = bb_realloc(n->maps, sizeof *ms * (size_t)(n->nmaps + 1), BB_TAG(glu_nmap));
    if (!ms) {
        map_free(m);
        return;
    }
    n->maps = ms;
    ms[n->nmaps++] = *m;
}

static int knot_error(glu_nurbs *n, int err)
{
    if (err) {
        nurbs_errnum(n, err);
        n->valid = 0;
    }
    return err;
}

/* gluNurbsCurve(nurb, knotCount, knots, stride, control, order, type) */
static void glu_NurbsCurve(ppc_cpu *c)
{
    glu_nurbs *n = nurbs_of(c->gpr[3]);
    int nknots = (int)c->gpr[4], stride = (int)c->gpr[6], order = (int)c->gpr[8];
    gaddr knots = c->gpr[5], ctl = c->gpr[7];
    uint32_t type = c->gpr[9];
    c->pc = c->lr;
    if (!n)
        return;
    if (n->in_surface && !n->in_trim) {
        nurbs_errnum(n, 22); /* a curve in a surface is a trim curve */
        n->valid = 0;
        return;
    }
    int dim = glu_nurbs_type_dim(type, n->in_trim ? 3 : 1);
    if (!dim) {
        int other = glu_nurbs_type_dim(type, n->in_trim ? 1 : 3);
        nurbs_errnum(n, other ? (n->in_trim ? 14 : 22) : 35);
        n->valid = 0;
        return;
    }
    if (!ctl) {
        nurbs_errnum(n, 36);
        n->valid = 0;
        return;
    }
    if (stride < 0) {
        nurbs_errnum(n, 34);
        n->valid = 0;
        return;
    }
    if (nknots > MAX_KNOTS || !knots)
        nknots = 0;
    float *k = nknots ? copy_knots(knots, nknots) : NULL;
    if (knot_error(n, nknots ? glu_nurbs_check_knots(k, nknots, order) : 2)) {
        bb_free(k);
        return;
    }
    glu_nmap m = { 0 };
    m.type = type, m.dim = dim, m.uorder = order, m.nu = nknots - order, m.nv = 1;
    m.uknots = k;
    m.ctl = copy_points(ctl, m.nu, stride ? stride : dim, dim);
    bool implied = !n->in_curve && !n->in_trim;
    if (implied)
        nurbs_begin_curve(n, 2);
    nurbs_add(n, &m, n->in_trim);
    if (implied)
        nurbs_end_curve(n);
}

/* gluPwlCurve(nurb, count, data, stride, type) */
static void glu_PwlCurve(ppc_cpu *c)
{
    glu_nurbs *n = nurbs_of(c->gpr[3]);
    int count = (int)c->gpr[4], stride = (int)c->gpr[6];
    gaddr data = c->gpr[5];
    uint32_t type = c->gpr[7];
    c->pc = c->lr;
    if (!n)
        return;
    int dim = glu_nurbs_type_dim(type, 3);
    if (!dim) {
        nurbs_errnum(n, glu_nurbs_type_dim(type, 1) ? 22 : 35);
        n->valid = 0;
        return;
    }
    if (count < 0) {
        nurbs_errnum(n, 33);
        n->valid = 0;
        return;
    }
    if (stride < 0) {
        nurbs_errnum(n, 34);
        n->valid = 0;
        return;
    }
    if (!n->in_trim) {
        nurbs_errnum(n, 19);
        return;
    }
    if (count > MAX_POINTS || !data)
        count = 0;
    glu_nmap m = { 0 };
    m.type = type, m.dim = dim, m.nu = count, m.nv = 1, m.pwl = 1;
    m.ctl = copy_points(data, count, stride ? stride : dim, dim);
    nurbs_add(n, &m, true);
}

/* gluNurbsSurface(nurb, sKnotCount, sKnots, tKnotCount, tKnots, sStride,
 * tStride, control, sOrder, tOrder, type) */
static void glu_NurbsSurface(ppc_cpu *c)
{
    glu_nurbs *n = nurbs_of(c->gpr[3]);
    int nu_k = (int)slot(c, 1), nv_k = (int)slot(c, 3), sstride = (int)slot(c, 5), tstride = (int)slot(c, 6);
    gaddr uk = slot(c, 2), vk = slot(c, 4), ctl = slot(c, 7);
    int uorder = (int)slot(c, 8), vorder = (int)slot(c, 9);
    uint32_t type = slot(c, 10);
    c->pc = c->lr;
    if (!n)
        return;
    int dim = glu_nurbs_type_dim(type, 2);
    if (!dim) {
        nurbs_errnum(n, 35);
        n->valid = 0;
        return;
    }
    if (sstride < 0 || tstride < 0) {
        nurbs_errnum(n, 34);
        n->valid = 0;
        return;
    }
    if (nu_k > MAX_KNOTS || !uk)
        nu_k = 0;
    if (nv_k > MAX_KNOTS || !vk)
        nv_k = 0;
    float *ku = nu_k ? copy_knots(uk, nu_k) : NULL, *kv = nv_k ? copy_knots(vk, nv_k) : NULL;
    if (knot_error(n, nu_k ? glu_nurbs_check_knots(ku, nu_k, uorder) : 2) ||
        knot_error(n, nv_k ? glu_nurbs_check_knots(kv, nv_k, vorder) : 2)) {
        bb_free(ku);
        bb_free(kv);
        return;
    }
    glu_nmap m = { 0 };
    m.type = type, m.dim = dim, m.uorder = uorder, m.vorder = vorder;
    m.nu = nu_k - uorder, m.nv = nv_k - vorder;
    m.uknots = ku, m.vknots = kv;
    if ((int64_t)m.nu * m.nv > MAX_POINTS || !ctl) {
        nurbs_errnum(n, ctl ? 33 : 36);
        n->valid = 0;
        bb_free(ku);
        bb_free(kv);
        return;
    }
    m.ctl = bb_malloc(sizeof *m.ctl * (size_t)m.nu * (size_t)m.nv * (size_t)dim + 4, BB_BYTES);
    if (m.ctl)
        for (int i = 0; i < m.nu; i++)
            for (int j = 0; j < m.nv; j++)
                for (int k = 0; k < dim; k++)
                    m.ctl[(i * m.nv + j) * dim + k] =
                        get_float(ctl + 4 * (uint32_t)(i * (sstride ? sstride : dim * m.nv) + j * (tstride ? tstride : dim) + k));
    bool implied = !n->in_surface;
    if (implied)
        nurbs_begin_surface(n, 2);
    nurbs_add(n, &m, false);
    if (implied)
        nurbs_end_surface(n);
}

static void nurbs_defaults(glu_nurbs *n)
{
    n->props.sampling_tolerance = 50;
    n->props.parametric_tolerance = 0.5f;
    n->props.u_step = n->props.v_step = 100;
    n->props.sampling_method = GLU_PATH_LENGTH;
    n->props.display_mode = GLU_FILL;
    n->props.culling = 0;
    n->auto_load = 1;
    n->mode = GLU_NURBS_RENDERER;
}

static void new_nurbs(ppc_cpu *c, uint32_t mode)
{
    c->gpr[3] = 0;
    for (int i = 0; i < MAX_NURBS; i++)
        if (!nurbses[i]) {
            glu_nurbs *n = bb_calloc(1, sizeof *n, BB_TAG(glu_nurbs));
            gaddr name = n ? tb_NewPtr(NB_SIZE, true, true) : 0;
            if (!name) {
                bb_free(n);
                break;
            }
            n->name = name;
            nurbs_defaults(n);
            n->mode = mode;
            nurbses[i] = n;
            c->gpr[3] = name;
            break;
        }
    c->pc = c->lr;
}
static void glu_NewNurbsRenderer(ppc_cpu *c) { new_nurbs(c, GLU_NURBS_RENDERER); }
/* Apple's GLU_EXT_nurbs_tessellator: one whose output is the callbacks. */
static void glu_NewNurbsTessellatorEXT(ppc_cpu *c) { new_nurbs(c, GLU_NURBS_TESSELLATOR); }

static void nurbs_free(int i)
{
    nurbs_clear(nurbses[i]);
    tb_DisposePtr(nurbses[i]->name);
    bb_free(nurbses[i]);
    nurbses[i] = NULL;
}

static void glu_DeleteNurbsRenderer(ppc_cpu *c)
{
    for (int i = 0; i < MAX_NURBS; i++)
        if (nurbses[i] && nurbses[i]->name == c->gpr[3]) {
            nurbs_free(i);
            break;
        }
    c->pc = c->lr;
}

#define NURBS_CALL(name, body)                                                                                        \
    static void glu_##name(ppc_cpu *c)                                                                                \
    {                                                                                                                 \
        glu_nurbs *n = nurbs_of(c->gpr[3]);                                                                           \
        if (n) {                                                                                                      \
            body;                                                                                                     \
        }                                                                                                             \
        c->pc = c->lr;                                                                                                \
    }
NURBS_CALL(BeginCurve, nurbs_begin_curve(n, 1))
NURBS_CALL(EndCurve, nurbs_end_curve(n))
NURBS_CALL(BeginSurface, nurbs_begin_surface(n, 1))
NURBS_CALL(EndSurface, nurbs_end_surface(n))
NURBS_CALL(BeginTrim, nurbs_begin_trim(n))
NURBS_CALL(EndTrim, nurbs_end_trim(n))
/* gluNurbsCallbackData(nurb, userData), and Apple's EXT name for it. */
NURBS_CALL(NurbsCallbackData, n->user_data = c->gpr[4])

/* gluNurbsCallback(nurb, which, fn) */
static void glu_NurbsCallback(ppc_cpu *c)
{
    glu_nurbs *n = nurbs_of(c->gpr[3]);
    uint32_t which = c->gpr[4];
    if (n) {
        if (which == GLU_ERROR)
            n->cb_error = c->gpr[5];
        else if (which >= GLU_NURBS_BEGIN && which <= GLU_NURBS_END_DATA)
            n->cb[which - GLU_NURBS_BEGIN] = c->gpr[5];
        else
            nurbs_error(n, GLU_INVALID_ENUM);
    }
    c->pc = c->lr;
}

/* gluNurbsProperty(nurb, property, float value) */
static void glu_NurbsProperty(ppc_cpu *c)
{
    glu_nurbs *n = nurbs_of(c->gpr[3]);
    float v = (float)ppc_fpr(c, 1);
    c->pc = c->lr;
    if (!n)
        return;
    glu_nprops *p = &n->props;
    uint32_t e = (uint32_t)v;
    switch (c->gpr[4]) {
    case GLU_SAMPLING_TOLERANCE:
        if (v <= 0)
            goto bad;
        p->sampling_tolerance = v;
        return;
    case GLU_PARAMETRIC_TOLERANCE:
        if (v <= 0)
            goto bad;
        p->parametric_tolerance = v;
        return;
    case GLU_U_STEP:
    case GLU_V_STEP:
        if (v <= 0)
            goto bad;
        *(c->gpr[4] == GLU_U_STEP ? &p->u_step : &p->v_step) = v;
        return;
    case GLU_SAMPLING_METHOD:
        if (e != GLU_PATH_LENGTH && e != GLU_PARAMETRIC_ERROR && e != GLU_DOMAIN_DISTANCE &&
            e != GLU_OBJECT_PATH_LENGTH && e != GLU_OBJECT_PARAMETRIC_ERROR)
            goto bad;
        p->sampling_method = e;
        return;
    case GLU_DISPLAY_MODE:
        if (e != GLU_FILL && e != GLU_OUTLINE_POLYGON && e != GLU_OUTLINE_PATCH)
            goto bad;
        p->display_mode = e;
        return;
    case GLU_CULLING: p->culling = v != 0; return;
    case GLU_AUTO_LOAD_MATRIX: n->auto_load = v != 0; return;
    case GLU_NURBS_MODE:
        if (e != GLU_NURBS_RENDERER && e != GLU_NURBS_TESSELLATOR)
            goto bad;
        n->mode = e;
        return;
    default: nurbs_error(n, GLU_INVALID_ENUM); return;
    }
bad:
    nurbs_error(n, GLU_INVALID_VALUE);
}

/* gluGetNurbsProperty(nurb, property, float *data) */
static void glu_GetNurbsProperty(ppc_cpu *c)
{
    glu_nurbs *n = nurbs_of(c->gpr[3]);
    gaddr out = c->gpr[5];
    c->pc = c->lr;
    if (!n || !out)
        return;
    glu_nprops *p = &n->props;
    float v;
    switch (c->gpr[4]) {
    case GLU_SAMPLING_TOLERANCE: v = p->sampling_tolerance; break;
    case GLU_PARAMETRIC_TOLERANCE: v = p->parametric_tolerance; break;
    case GLU_U_STEP: v = p->u_step; break;
    case GLU_V_STEP: v = p->v_step; break;
    case GLU_SAMPLING_METHOD: v = (float)p->sampling_method; break;
    case GLU_DISPLAY_MODE: v = (float)p->display_mode; break;
    case GLU_CULLING: v = (float)p->culling; break;
    case GLU_AUTO_LOAD_MATRIX: v = (float)n->auto_load; break;
    case GLU_NURBS_MODE: v = (float)n->mode; break;
    default: nurbs_error(n, GLU_INVALID_ENUM); return;
    }
    put_float(out, v);
}

/* gluLoadSamplingMatrices(nurb, model[16], perspective[16], view[4]) */
static void glu_LoadSamplingMatrices(ppc_cpu *c)
{
    glu_nurbs *n = nurbs_of(c->gpr[3]);
    if (n && c->gpr[4] && c->gpr[5] && c->gpr[6]) {
        for (int i = 0; i < 16; i++) {
            n->props.model[i] = get_float(c->gpr[4] + 4 * (uint32_t)i);
            n->props.proj[i] = get_float(c->gpr[5] + 4 * (uint32_t)i);
        }
        for (int i = 0; i < 4; i++)
            n->props.viewport[i] = (int32_t)rd32(c->gpr[6] + 4 * (uint32_t)i);
        n->loaded = true;
    }
    c->pc = c->lr;
}

/* ---------------------------------------------------------------------- */

static const ppc_export glu_exports[] = {
    { "gluErrorString", glu_ErrorString },
    { "gluGetString", glu_GetString },
    { "gluCheckExtension", glu_CheckExtension },
    { "gluNewTess", glu_NewTess },
    { "gluDeleteTess", glu_DeleteTess },
    { "gluTessProperty", glu_TessProperty },
    { "gluGetTessProperty", glu_GetTessProperty },
    { "gluTessNormal", glu_TessNormal },
    { "gluTessCallback", glu_TessCallback },
    { "gluTessVertex", glu_TessVertex },
    { "gluTessBeginPolygon", glu_TessBeginPolygon },
    { "gluTessBeginContour", glu_TessBeginContour },
    { "gluTessEndContour", glu_TessEndContour },
    { "gluTessEndPolygon", glu_TessEndPolygon },
    { "gluBeginPolygon", glu_BeginPolygon },
    { "gluNextContour", glu_NextContour },
    { "gluEndPolygon", glu_EndPolygon },
    { "gluNewNurbsRenderer", glu_NewNurbsRenderer },
    { "gluNewNurbsTessellatorEXT", glu_NewNurbsTessellatorEXT },
    { "gluDeleteNurbsRenderer", glu_DeleteNurbsRenderer },
    { "gluDeleteNurbsTessellatorEXT", glu_DeleteNurbsRenderer },
    { "gluBeginCurve", glu_BeginCurve },
    { "gluEndCurve", glu_EndCurve },
    { "gluNurbsCurve", glu_NurbsCurve },
    { "gluBeginSurface", glu_BeginSurface },
    { "gluEndSurface", glu_EndSurface },
    { "gluNurbsSurface", glu_NurbsSurface },
    { "gluBeginTrim", glu_BeginTrim },
    { "gluEndTrim", glu_EndTrim },
    { "gluPwlCurve", glu_PwlCurve },
    { "gluNurbsCallback", glu_NurbsCallback },
    { "gluNurbsCallbackData", glu_NurbsCallbackData },
    { "gluNurbsCallbackDataEXT", glu_NurbsCallbackData },
    { "gluNurbsProperty", glu_NurbsProperty },
    { "gluGetNurbsProperty", glu_GetNurbsProperty },
    { "gluLoadSamplingMatrices", glu_LoadSamplingMatrices },
};

void (*glu_export_fn(const char *name))(ppc_cpu *)
{
    for (unsigned i = 0; i < sizeof glu_exports / sizeof glu_exports[0]; i++)
        if (!strcmp(glu_exports[i].name, name))
            return glu_exports[i].fn;
    return NULL;
}

/* Guest memory is gone (a new program): its objects' blocks with it. */
void glu_reset(void)
{
    memset(strings, 0, sizeof strings);
    for (int i = 0; i < MAX_TESS; i++)
        if (tesses[i]) {
            bb_free(tesses[i]->v);
            bb_free(tesses[i]);
            tesses[i] = NULL;
        }
    for (int i = 0; i < MAX_NURBS; i++)
        if (nurbses[i]) {
            nurbs_clear(nurbses[i]);
            bb_free(nurbses[i]);
            nurbses[i] = NULL;
        }
}
