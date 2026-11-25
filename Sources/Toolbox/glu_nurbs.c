/*
 * GLU's NURBS: curves and surfaces evaluated by Cox-de Boor (with their
 * first derivatives, for a surface's normals), sampled as GLU's
 * properties say (path length or parametric error in the window or in
 * object space, or a fixed number of steps per unit of the domain), each
 * Bezier span or patch culled when all its control points are outside
 * the view, trimmed by loops of piecewise linear and NURBS curves in the
 * domain.  A surface is a grid of samples, the same lines across every
 * patch (no cracks between patches): cells wholly inside the trimmed
 * region are drawn as strips, cells a trim curve crosses are clipped to
 * the region and triangulated by SGI's tessellator (Sources/GLUTess).
 * The output goes to a sink: the host's GL for gluNurbsRenderer, the
 * program's callbacks for GLU_NURBS_TESSELLATOR (glu.c).
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "glu_internal.h"
#include "sgi_tess.h"

enum { MAX_SPAN_STEPS = 256, MAX_SAMPLES = 1024 };

int glu_nurbs_type_dim(uint32_t type, int kind)
{
    if (kind == 3)
        return type == GLU_MAP1_TRIM_2 ? 2 : type == GLU_MAP1_TRIM_3 ? 3 : 0;
    uint32_t base = kind == 1 ? GLU_GL_MAP1_COLOR_4 : GLU_GL_MAP2_COLOR_4;
    static const int dims[9] = { 4, 1, 3, 1, 2, 3, 4, 3, 4 };
    return type >= base && type <= base + 8 ? dims[type - base] : 0;
}

int glu_nurbs_check_knots(const float *knots, int nknots, int order)
{
    if (order < 1 || order > GLU_NURBS_MAX_ORDER)
        return 1; /* spline order un-supported */
    if (nknots < 2 * order)
        return 2; /* too few knots */
    int mult = 1;
    for (int i = 1; i < nknots; i++) {
        if (knots[i] < knots[i - 1])
            return 4; /* decreasing knot sequence */
        mult = knots[i] == knots[i - 1] ? mult + 1 : 1;
        if (mult > order)
            return 5; /* knot multiplicity greater than order of spline */
    }
    if (!(knots[nknots - order] > knots[order - 1]))
        return 3; /* valid knot range is empty */
    return 0;
}

/* ---------------------------------------------------------------------- */
/* Evaluation */

static bool homogeneous(uint32_t type)
{
    return type == GLU_GL_MAP1_VERTEX_4 || type == GLU_GL_MAP2_VERTEX_4 || type == GLU_MAP1_TRIM_3;
}

/* The span (s with knots[s] < knots[s + 1]) holding u, for n control
 * points of degree p: the last such span at the domain's end. */
static int find_span(const float *k, int n, int p, double u)
{
    int s = -1;
    for (int i = p; i < n; i++)
        if (k[i] < k[i + 1] && (s < 0 || k[i] <= u))
            s = i;
    return s < 0 ? p : s;
}

/* The p + 1 basis functions not zero on span s at u, and their
 * derivatives (The NURBS Book's A2.3, first derivatives). */
static void basis(const float *k, int s, int p, double u, double *N, double *dN)
{
    double left[GLU_NURBS_MAX_ORDER + 1], right[GLU_NURBS_MAX_ORDER + 1];
    double ndu[GLU_NURBS_MAX_ORDER + 1][GLU_NURBS_MAX_ORDER + 1];
    ndu[0][0] = 1;
    for (int j = 1; j <= p; j++) {
        left[j] = u - k[s + 1 - j];
        right[j] = k[s + j] - u;
        double saved = 0;
        for (int r = 0; r < j; r++) {
            ndu[j][r] = right[r + 1] + left[j - r];
            double t = ndu[j][r] != 0 ? ndu[r][j - 1] / ndu[j][r] : 0;
            ndu[r][j] = saved + right[r + 1] * t;
            saved = left[j - r] * t;
        }
        ndu[j][j] = saved;
    }
    for (int j = 0; j <= p; j++) {
        N[j] = ndu[j][p];
        double d = 0;
        if (p > 0) {
            if (j >= 1 && ndu[p][j - 1] != 0)
                d += ndu[j - 1][p - 1] / ndu[p][j - 1];
            if (j <= p - 1 && ndu[p][j] != 0)
                d -= ndu[j][p - 1] / ndu[p][j];
        }
        dN[j] = p * d;
    }
}

static double clampd(double x, double lo, double hi) { return x < lo ? lo : x > hi ? hi : x; }

static double umin(const glu_nmap *m) { return m->uknots[m->uorder - 1]; }
static double umax(const glu_nmap *m) { return m->uknots[m->nu]; }
static double vmin(const glu_nmap *m) { return m->vknots[m->vorder - 1]; }
static double vmax(const glu_nmap *m) { return m->vknots[m->nv]; }

/* A map's raw (homogeneous) value at (u, v) and its partial derivatives
 * (either may be NULL); a curve ignores v. */
static void eval_raw(const glu_nmap *m, double u, double v, double *val, double *du, double *dv)
{
    double Nu[GLU_NURBS_MAX_ORDER], dNu[GLU_NURBS_MAX_ORDER], Nv[GLU_NURBS_MAX_ORDER], dNv[GLU_NURBS_MAX_ORDER];
    int pu = m->uorder - 1, pv = m->vorder > 0 ? m->vorder - 1 : 0;
    u = clampd(u, umin(m), umax(m));
    int su = find_span(m->uknots, m->nu, pu, u), sv = 0;
    basis(m->uknots, su, pu, u, Nu, dNu);
    if (m->vorder > 0) {
        v = clampd(v, vmin(m), vmax(m));
        sv = find_span(m->vknots, m->nv, pv, v);
        basis(m->vknots, sv, pv, v, Nv, dNv);
    } else {
        Nv[0] = 1, dNv[0] = 0;
    }
    int d = m->dim;
    for (int c = 0; c < d; c++) {
        double a = 0, au = 0, av = 0;
        for (int i = 0; i <= pu; i++)
            for (int j = 0; j <= pv; j++) {
                double w = m->ctl[((su - pu + i) * m->nv + (sv - pv + j)) * d + c];
                a += Nu[i] * Nv[j] * w;
                au += dNu[i] * Nv[j] * w;
                av += Nu[i] * dNv[j] * w;
            }
        val[c] = a;
        if (du)
            du[c] = au;
        if (dv)
            dv[c] = av;
    }
}

/* A map's value (divided when homogeneous: dim - 1 values then) and
 * its derivatives the same way. */
static int eval(const glu_nmap *m, double u, double v, double *val, double *du, double *dv)
{
    double r[4], ru[4], rv[4];
    eval_raw(m, u, v, r, ru, rv);
    int d = m->dim;
    if (!homogeneous(m->type)) {
        for (int c = 0; c < d; c++) {
            val[c] = r[c];
            if (du)
                du[c] = ru[c];
            if (dv)
                dv[c] = rv[c];
        }
        return d;
    }
    double w = r[d - 1] != 0 ? r[d - 1] : 1e-30;
    for (int c = 0; c < d - 1; c++) {
        val[c] = r[c] / w;
        if (du)
            du[c] = (ru[c] - val[c] * ru[d - 1]) / w;
        if (dv)
            dv[c] = (rv[c] - val[c] * rv[d - 1]) / w;
    }
    return d - 1;
}

void glu_nurbs_eval_curve(const glu_nmap *m, double u, float *out)
{
    double v[4];
    int n = eval(m, u, 0, v, NULL, NULL);
    for (int c = 0; c < n; c++)
        out[c] = (float)v[c];
}

/* ---------------------------------------------------------------------- */
/* Sampling */

/* A control point in object space, divided. */
static void object_point(const glu_nmap *m, int i, int j, double out[3])
{
    const float *p = m->ctl + (i * m->nv + j) * m->dim;
    double w = homogeneous(m->type) && p[m->dim - 1] != 0 ? p[m->dim - 1] : 1;
    int n = homogeneous(m->type) ? m->dim - 1 : m->dim;
    for (int c = 0; c < 3; c++)
        out[c] = c < n ? p[c] / w : 0;
}

/* Clip coordinates of a control point (the sampling matrices). */
static void clip_point(const glu_nprops *p, const glu_nmap *m, int i, int j, double out[4])
{
    const float *q = m->ctl + (i * m->nv + j) * m->dim;
    double in[4] = { 0, 0, 0, 1 };
    int n = homogeneous(m->type) ? m->dim - 1 : m->dim;
    for (int c = 0; c < n && c < 3; c++)
        in[c] = q[c];
    if (homogeneous(m->type))
        in[3] = q[m->dim - 1];
    double eye[4];
    for (int r = 0; r < 4; r++)
        eye[r] = p->model[r] * in[0] + p->model[4 + r] * in[1] + p->model[8 + r] * in[2] + p->model[12 + r] * in[3];
    for (int r = 0; r < 4; r++)
        out[r] = p->proj[r] * eye[0] + p->proj[4 + r] * eye[1] + p->proj[8 + r] * eye[2] + p->proj[12 + r] * eye[3];
}

/* A control point where the sampling method measures it: the window
 * (false when behind the eye) or object space. */
static bool measured_point(const glu_nprops *p, const glu_nmap *m, int i, int j, double out[3])
{
    if (p->sampling_method == GLU_PATH_LENGTH || p->sampling_method == GLU_PARAMETRIC_ERROR) {
        if (!p->have_matrices) {
            object_point(m, i, j, out);
            return true;
        }
        double c[4];
        clip_point(p, m, i, j, c);
        if (c[3] <= 1e-12)
            return false;
        out[0] = p->viewport[0] + p->viewport[2] * (c[0] / c[3] + 1) / 2;
        out[1] = p->viewport[1] + p->viewport[3] * (c[1] / c[3] + 1) / 2;
        out[2] = 0;
        return true;
    }
    object_point(m, i, j, out);
    return true;
}

/* Steps for one span of a control polygon of n points (i0 + k * di,
 * j0 + k * dj), of parameter length len. */
static int polygon_steps(const glu_nprops *p, const glu_nmap *m, int order, int i0, int j0, int di, int dj, double len,
                         float step_per_unit)
{
    double steps;
    switch (p->sampling_method) {
    case GLU_DOMAIN_DISTANCE: steps = ceil(len * step_per_unit); break;
    default: {
        double pts[GLU_NURBS_MAX_ORDER][3];
        for (int k = 0; k < order; k++)
            if (!measured_point(p, m, i0 + k * di, j0 + k * dj, pts[k]))
                return 16; /* behind the eye: some steps */
        bool error = p->sampling_method == GLU_PARAMETRIC_ERROR || p->sampling_method == GLU_OBJECT_PARAMETRIC_ERROR;
        if (error) {
            if (order <= 2)
                return 1;
            double most = 0;
            for (int k = 0; k + 2 < order; k++) {
                double s = 0;
                for (int c = 0; c < 3; c++) {
                    double d = pts[k + 2][c] - 2 * pts[k + 1][c] + pts[k][c];
                    s += d * d;
                }
                most = fmax(most, sqrt(s));
            }
            double tol = p->parametric_tolerance > 1e-6 ? p->parametric_tolerance : 1e-6;
            steps = ceil(sqrt((order - 1) * (order - 2) * most / (8 * tol)));
        } else {
            double length = 0;
            for (int k = 0; k + 1 < order; k++) {
                double s = 0;
                for (int c = 0; c < 3; c++) {
                    double d = pts[k + 1][c] - pts[k][c];
                    s += d * d;
                }
                length += sqrt(s);
            }
            double tol = p->sampling_tolerance > 1e-6 ? p->sampling_tolerance : 1e-6;
            steps = ceil(length / tol);
        }
    }
    }
    return steps < 1 ? 1 : steps > MAX_SPAN_STEPS ? MAX_SPAN_STEPS : (int)steps;
}

/* Sample parameters across a knot vector's domain: each span's steps
 * (by steps_of(span)), the domain's end last.  Returns the count; span[k]
 * says which span sample k starts. */
typedef struct {
    double *t;
    int *span;
    int n, cap;
} samples;

static bool samples_add(samples *s, double t, int span)
{
    if (s->n == s->cap) {
        int cap = s->cap ? 2 * s->cap : 64;
        double *t2 = bb_host_realloc(s->t, sizeof *t2 * (size_t)cap);
        if (!t2)
            return false;
        s->t = t2;
        int *sp = bb_host_realloc(s->span, sizeof *sp * (size_t)cap);
        if (!sp)
            return false;
        s->span = sp;
        s->cap = cap;
    }
    s->t[s->n] = t;
    s->span[s->n++] = span;
    return true;
}

static void samples_free(samples *s)
{
    bb_host_free(s->t);
    bb_host_free(s->span);
    memset(s, 0, sizeof *s);
}

/* Steps per span of a map in u (dir 0) or v (dir 1): the most any row of
 * control points across the other direction needs. */
static int span_steps(const glu_nprops *p, const glu_nmap *m, int dir, int span)
{
    const float *k = dir ? m->vknots : m->uknots;
    int order = dir ? m->vorder : m->uorder;
    double len = k[span + 1] - k[span];
    float per_unit = dir ? p->v_step : p->u_step;
    int most = 1, first = span - order + 1;
    int rows = dir ? m->nu : m->nv;
    for (int r = 0; r < rows; r++) {
        int n = dir ? polygon_steps(p, m, order, r, first, 0, 1, len, per_unit)
                    : polygon_steps(p, m, order, first, r, 1, 0, len, per_unit);
        if (n > most)
            most = n;
        if (p->sampling_method == GLU_DOMAIN_DISTANCE)
            break;
    }
    return most;
}

static bool make_samples(const glu_nprops *p, const glu_nmap *m, int dir, samples *out)
{
    const float *k = dir ? m->vknots : m->uknots;
    int order = dir ? m->vorder : m->uorder, n = dir ? m->nv : m->nu;
    int total = 0, steps[4096];
    int nspans = n - order + 1 < 4096 ? n - order + 1 : 4096;
    for (int s = 0; s < nspans; s++) {
        int span = order - 1 + s;
        steps[s] = k[span + 1] > k[span] ? span_steps(p, m, dir, span) : 0;
        total += steps[s];
    }
    /* Too many in all: fewer in each span, keeping at least one. */
    double scale = total > MAX_SAMPLES ? (double)MAX_SAMPLES / total : 1;
    for (int s = 0; s < nspans; s++) {
        int span = order - 1 + s;
        if (!steps[s])
            continue;
        int st = (int)ceil(steps[s] * scale);
        for (int i = 0; i < st; i++)
            if (!samples_add(out, k[span] + (k[span + 1] - k[span]) * i / st, span))
                return false;
    }
    return samples_add(out, k[n], out->n ? out->span[out->n - 1] : order - 1);
}

/* Whether the patch of spans (su, sv) (a curve: sv ignored) is outside
 * the view: all its control points beyond one clipping plane. */
static bool culled(const glu_nprops *p, const glu_nmap *m, int su, int sv)
{
    if (!p->culling || !p->have_matrices)
        return false;
    int out_all = 0x3F;
    int pv = m->vorder > 0 ? m->vorder - 1 : 0;
    for (int i = su - m->uorder + 1; i <= su && out_all; i++)
        for (int j = m->vorder > 0 ? sv - pv : 0; j <= (m->vorder > 0 ? sv : 0) && out_all; j++) {
            double c[4];
            clip_point(p, m, i, j, c);
            int out = (c[0] < -c[3]) | (c[0] > c[3]) << 1 | (c[1] < -c[3]) << 2 | (c[1] > c[3]) << 3 |
                      (c[2] < -c[3]) << 4 | (c[2] > c[3]) << 5;
            out_all &= out;
        }
    return out_all != 0;
}

/* ---------------------------------------------------------------------- */
/* Curves */

static const glu_nmap *find_map(const glu_nmap *maps, int nmaps, uint32_t a, uint32_t b)
{
    for (int i = 0; i < nmaps; i++)
        if (maps[i].type == a || maps[i].type == b)
            return &maps[i];
    return NULL;
}

static int tex_dim(const glu_nmap *t) { return t ? t->dim : 0; }

/* A curve's vertex at u, its attributes first. */
static void curve_point(const glu_nmap *vm, const glu_nmap *nm, const glu_nmap *cm, const glu_nmap *tm, double u,
                        const glu_nsink *sink)
{
    double v[4];
    float f[4];
    if (nm && sink->normals) {
        eval(nm, u, 0, v, NULL, NULL);
        for (int c = 0; c < 3; c++)
            f[c] = (float)v[c];
        sink->normal(sink->ctx, f);
    }
    if (cm) {
        eval(cm, u, 0, v, NULL, NULL);
        for (int c = 0; c < 4; c++)
            f[c] = (float)v[c];
        sink->color(sink->ctx, f);
    }
    if (tm) {
        int n = eval(tm, u, 0, v, NULL, NULL);
        for (int c = 0; c < n; c++)
            f[c] = (float)v[c];
        sink->texcoord(sink->ctx, f, tex_dim(tm));
    }
    eval(vm, u, 0, v, NULL, NULL);
    for (int c = 0; c < 3; c++)
        f[c] = (float)v[c];
    sink->vertex(sink->ctx, f);
}

void glu_nurbs_draw_curve(const glu_nmap *maps, int nmaps, const glu_nprops *p, const glu_nsink *sink)
{
    const glu_nmap *vm = find_map(maps, nmaps, GLU_GL_MAP1_VERTEX_3, GLU_GL_MAP1_VERTEX_4);
    if (!vm)
        return;
    const glu_nmap *nm = find_map(maps, nmaps, GLU_GL_MAP1_NORMAL, GLU_GL_MAP1_NORMAL);
    const glu_nmap *cm = find_map(maps, nmaps, GLU_GL_MAP1_COLOR_4, GLU_GL_MAP1_COLOR_4);
    const glu_nmap *tm = NULL;
    for (uint32_t t = GLU_GL_MAP1_TEXTURE_COORD_1; t <= GLU_GL_MAP1_TEXTURE_COORD_4 && !tm; t++)
        tm = find_map(maps, nmaps, t, t);
    samples s = { 0 };
    if (!make_samples(p, vm, 0, &s)) {
        samples_free(&s);
        return;
    }
    bool open = false;
    for (int k = 0; k + 1 < s.n; k++) {
        /* A culled span breaks the strip. */
        if (culled(p, vm, s.span[k], 0)) {
            if (open)
                sink->end(sink->ctx);
            open = false;
            continue;
        }
        if (!open) {
            sink->begin(sink->ctx, GLU_GL_LINE_STRIP);
            curve_point(vm, nm, cm, tm, s.t[k], sink);
            open = true;
        }
        curve_point(vm, nm, cm, tm, s.t[k + 1], sink);
    }
    if (open)
        sink->end(sink->ctx);
    samples_free(&s);
}

/* ---------------------------------------------------------------------- */
/* Surfaces */

typedef struct {
    const glu_nmap *vm, *nm, *cm, *tm;
    const glu_nsink *sink;
    float last_normal[3];
} surface;

/* Draw the surface's vertex at (u, v), its attributes first. */
static void put(surface *S, double u, double v)
{
    const glu_nsink *k = S->sink;
    double val[4], du[4], dv[4];
    float f[4];
    if (k->normals) {
        if (S->nm) {
            eval(S->nm, u, v, val, NULL, NULL);
            for (int c = 0; c < 3; c++)
                f[c] = (float)val[c];
        } else {
            eval(S->vm, u, v, val, du, dv);
            double n[3] = { du[1] * dv[2] - du[2] * dv[1], du[2] * dv[0] - du[0] * dv[2], du[0] * dv[1] - du[1] * dv[0] };
            double len = sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            if (len < 1e-12) {
                /* A pole (a degenerate edge): its normal from just inside. */
                double cu = (umin(S->vm) + umax(S->vm)) / 2, cv = (vmin(S->vm) + vmax(S->vm)) / 2;
                eval(S->vm, u + (cu - u) * 1e-4, v + (cv - v) * 1e-4, val, du, dv);
                n[0] = du[1] * dv[2] - du[2] * dv[1], n[1] = du[2] * dv[0] - du[0] * dv[2];
                n[2] = du[0] * dv[1] - du[1] * dv[0];
                len = sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            }
            if (len >= 1e-12)
                for (int c = 0; c < 3; c++)
                    S->last_normal[c] = (float)(n[c] / len);
            memcpy(f, S->last_normal, sizeof S->last_normal);
        }
        k->normal(k->ctx, f);
    }
    if (S->cm) {
        eval(S->cm, u, v, val, NULL, NULL);
        for (int c = 0; c < 4; c++)
            f[c] = (float)val[c];
        k->color(k->ctx, f);
    }
    if (S->tm) {
        int n = eval(S->tm, u, v, val, NULL, NULL);
        for (int c = 0; c < n; c++)
            f[c] = (float)val[c];
        k->texcoord(k->ctx, f, S->tm->dim);
    }
    eval(S->vm, u, v, val, NULL, NULL);
    for (int c = 0; c < 3; c++)
        f[c] = (float)val[c];
    k->vertex(k->ctx, f);
}

/* A growable list of points in the domain. */
typedef struct {
    double (*p)[2];
    int n, cap;
} uvlist;

static bool uv_add(uvlist *l, double u, double v)
{
    if (l->n == l->cap) {
        int cap = l->cap ? 2 * l->cap : 64;
        double(*p)[2] = bb_host_realloc(l->p, sizeof *p * (size_t)cap);
        if (!p)
            return false;
        l->p = p;
        l->cap = cap;
    }
    l->p[l->n][0] = u;
    l->p[l->n][1] = v;
    l->n++;
    return true;
}

/* The trim loops as closed polygons in the domain: loop k's points from
 * start[k] to start[k + 1] (its first point not repeated at the end).
 * Returns 0 or the NURBS error. */
static int trim_loops(const glu_ntrim *trims, int ntrims, double du_density, double dv_density, uvlist *pts,
                      int **start_out, int *nloops_out)
{
    int nloops = 0;
    for (int i = 0; i < ntrims; i++)
        if (trims[i].loop + 1 > nloops)
            nloops = trims[i].loop + 1;
    int *start = bb_host_calloc((size_t)nloops + 1, sizeof *start);
    if (!start)
        return 0;
    *start_out = start;
    int kept = 0;
    for (int L = 0; L < nloops; L++) {
        start[kept] = pts->n;
        int first = pts->n;
        double end[2] = { 0, 0 }, begin[2] = { 0, 0 };
        bool any = false;
        for (int i = 0; i < ntrims; i++) {
            if (trims[i].loop != L)
                continue;
            const glu_nmap *m = &trims[i].map;
            int at = pts->n;
            if (m->pwl) {
                for (int k = 0; k < m->nu; k++) {
                    const float *q = m->ctl + k * m->dim;
                    double w = m->dim == 3 && q[2] != 0 ? q[2] : 1;
                    if (!uv_add(pts, q[0] / w, q[1] / w))
                        return 0;
                }
            } else {
                /* Steps per span from the length of its control polygon
                 * across the surface's grid. */
                int p = m->uorder - 1;
                for (int s = p; s < m->nu; s++) {
                    if (!(m->uknots[s + 1] > m->uknots[s]))
                        continue;
                    double len = 0;
                    for (int k = s - p; k < s; k++) {
                        double a[3], b[3];
                        object_point(m, k, 0, a);
                        object_point(m, k + 1, 0, b);
                        len += fabs(b[0] - a[0]) * du_density + fabs(b[1] - a[1]) * dv_density;
                    }
                    int st = (int)ceil(2 * len);
                    st = st < p ? p : st;
                    st = st < 1 ? 1 : st > MAX_SPAN_STEPS ? MAX_SPAN_STEPS : st;
                    for (int k = 0; k < st; k++) {
                        float f[3];
                        glu_nurbs_eval_curve(m, m->uknots[s] + (m->uknots[s + 1] - m->uknots[s]) * k / st, f);
                        if (!uv_add(pts, f[0], f[1]))
                            return 0;
                    }
                }
                float f[3];
                glu_nurbs_eval_curve(m, m->uknots[m->nu], f);
                if (!uv_add(pts, f[0], f[1]))
                    return 0;
            }
            if (pts->n == at)
                continue;
            /* Each piece starts where the last ended. */
            if (any) {
                double dx = pts->p[at][0] - end[0], dy = pts->p[at][1] - end[1];
                double scale = fmax(1e-6, fmax(fabs(end[0]), fabs(end[1])));
                if (sqrt(dx * dx + dy * dy) > 1e-3 * scale)
                    return 31; /* unconnected trim curves */
                memmove(pts->p + at, pts->p + at + 1, sizeof *pts->p * (size_t)(pts->n - at - 1));
                pts->n--;
            } else {
                begin[0] = pts->p[at][0], begin[1] = pts->p[at][1];
            }
            any = true;
            end[0] = pts->p[pts->n - 1][0], end[1] = pts->p[pts->n - 1][1];
        }
        if (!any)
            continue;
        /* And the loop closes. */
        double dx = begin[0] - end[0], dy = begin[1] - end[1];
        double scale = fmax(1e-6, fmax(fabs(end[0]), fabs(end[1])));
        if (sqrt(dx * dx + dy * dy) > 1e-3 * scale)
            return 31;
        if (pts->n - first > 1)
            pts->n--; /* the closing point is the first */
        if (pts->n - first >= 3)
            kept++;
        else
            pts->n = first;
    }
    start[kept] = pts->n;
    *nloops_out = kept;
    return 0;
}

/* The winding number of the trim loops about (u, v). */
static int winding(const uvlist *pts, const int *start, int nloops, double u, double v)
{
    int w = 0;
    for (int L = 0; L < nloops; L++) {
        int n = start[L + 1] - start[L];
        const double(*q)[2] = pts->p + start[L];
        for (int i = 0; i < n; i++) {
            const double *a = q[i], *b = q[(i + 1) % n];
            double side = (b[0] - a[0]) * (v - a[1]) - (u - a[0]) * (b[1] - a[1]);
            if (a[1] <= v && b[1] > v && side > 0)
                w++;
            else if (b[1] <= v && a[1] > v && side < 0)
                w--;
        }
    }
    return w;
}

/* The first sample at or after t (binary search). */
static int sample_at(const samples *s, double t)
{
    int lo = 0, hi = s->n - 1;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (s->t[mid] < t)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

/* Sutherland-Hodgman: a closed polygon clipped to one side of a line
 * (axis 0: u, 1: v; keep >= c when ge, else <= c). */
static int clip_side(const double (*in)[2], int n, double (*out)[2], int axis, double c, bool ge)
{
    int m = 0;
    for (int i = 0; i < n; i++) {
        const double *a = in[i], *b = in[(i + 1) % n];
        bool ia = ge ? a[axis] >= c : a[axis] <= c, ib = ge ? b[axis] >= c : b[axis] <= c;
        if (ia) {
            out[m][0] = a[0], out[m][1] = a[1];
            m++;
        }
        if (ia != ib) {
            double t = (c - a[axis]) / (b[axis] - a[axis]);
            out[m][axis] = c;
            out[m][1 - axis] = a[1 - axis] + t * (b[1 - axis] - a[1 - axis]);
            m++;
        }
    }
    return m;
}

/* Triangulating a cell's piece of the trimmed region. */
typedef struct {
    uvlist verts; /* the cell's points, then any the tessellator made */
    int *tri;
    int ntri, cap;
} cellpieces;

static void cell_begin(unsigned int type, void *data) { (void)type, (void)data; }
static void cell_edge(unsigned char flag, void *data) { (void)flag, (void)data; }
static void cell_vertex(void *v, void *data)
{
    cellpieces *c = data;
    if (c->ntri == c->cap) {
        int cap = c->cap ? 2 * c->cap : 96;
        int *t = bb_host_realloc(c->tri, sizeof *t * (size_t)cap);
        if (!t)
            return;
        c->tri = t;
        c->cap = cap;
    }
    c->tri[c->ntri++] = (int)((intptr_t)v - 1);
}
static void cell_combine(double coords[3], void *vd[4], float w[4], void **out, void *data)
{
    (void)vd, (void)w;
    cellpieces *c = data;
    *out = uv_add(&c->verts, coords[0], coords[1]) ? (void *)(intptr_t)c->verts.n : NULL;
}

/* The trimmed region within cell [u0, u1] x [v0, v1] as triangles (added
 * to pieces, three indices each into its points). */
static void cell_triangles(glutess *t, const uvlist *pts, const int *start, int nloops, double u0, double u1,
                           double v0, double v1, cellpieces *pc)
{
    int most = 0;
    for (int L = 0; L < nloops; L++)
        if (start[L + 1] - start[L] > most)
            most = start[L + 1] - start[L];
    size_t cap = (size_t)most * 2 + 8;
    double(*a)[2] = bb_host_malloc(sizeof *a * cap * 2);
    if (!a)
        return;
    double(*b)[2] = a + cap;
    glutess_begin_polygon(t, pc);
    for (int L = 0; L < nloops; L++) {
        int n = start[L + 1] - start[L];
        n = clip_side((const double(*)[2])(pts->p + start[L]), n, a, 0, u0, true);
        n = clip_side((const double(*)[2])a, n, b, 0, u1, false);
        n = clip_side((const double(*)[2])b, n, a, 1, v0, true);
        n = clip_side((const double(*)[2])a, n, b, 1, v1, false);
        if (n < 3)
            continue;
        glutess_begin_contour(t);
        for (int i = 0; i < n; i++) {
            if (!uv_add(&pc->verts, b[i][0], b[i][1]))
                break;
            double xyz[3] = { b[i][0], b[i][1], 0 };
            glutess_vertex(t, xyz, (void *)(intptr_t)pc->verts.n);
        }
        glutess_end_contour(t);
    }
    glutess_end_polygon(t);
    bb_host_free(a);
}

int glu_nurbs_draw_surface(const glu_nmap *maps, int nmaps, const glu_ntrim *trims, int ntrims,
                           const glu_nprops *p, const glu_nsink *sink)
{
    surface S = { 0 };
    S.vm = find_map(maps, nmaps, GLU_GL_MAP2_VERTEX_3, GLU_GL_MAP2_VERTEX_4);
    if (!S.vm)
        return 8; /* missing or extra geometric data */
    S.nm = find_map(maps, nmaps, GLU_GL_MAP2_NORMAL, GLU_GL_MAP2_NORMAL);
    S.cm = find_map(maps, nmaps, GLU_GL_MAP2_COLOR_4, GLU_GL_MAP2_COLOR_4);
    for (uint32_t t = GLU_GL_MAP2_TEXTURE_COORD_1; t <= GLU_GL_MAP2_TEXTURE_COORD_4 && !S.tm; t++)
        S.tm = find_map(maps, nmaps, t, t);
    S.sink = sink;
    S.last_normal[2] = 1;
    const glu_nmap *vm = S.vm;

    int err = 0;
    samples us = { 0 }, vs = { 0 };
    uvlist pts = { 0 };
    int *start = NULL, nloops = 0;
    uint8_t *cls = NULL;
    cellpieces pc = { 0 };
    glutess *t = NULL;
    if (!make_samples(p, vm, 0, &us) || !make_samples(p, vm, 1, &vs) || us.n < 2 || vs.n < 2)
        goto done;
    int ncu = us.n - 1, ncv = vs.n - 1;
    double u0 = us.t[0], u1 = us.t[us.n - 1], v0 = vs.t[0], v1 = vs.t[vs.n - 1];

    bool trimmed = ntrims > 0;
    if (trimmed) {
        err = trim_loops(trims, ntrims, ncu / fmax(u1 - u0, 1e-12), ncv / fmax(v1 - v0, 1e-12), &pts, &start, &nloops);
        if (err || !start)
            goto done;
    }

    /* Each cell: 0 outside, 1 inside, 2 crossed by a trim curve, 3 culled. */
    cls = bb_host_calloc((size_t)ncu * (size_t)ncv, 1);
    if (!cls)
        goto done;
    if (trimmed) {
        for (int L = 0; L < nloops; L++) {
            int n = start[L + 1] - start[L];
            const double(*q)[2] = pts.p + start[L];
            for (int i = 0; i < n; i++) {
                const double *a = q[i], *b = q[(i + 1) % n];
                double lu = fmin(a[0], b[0]), hu = fmax(a[0], b[0]), lv = fmin(a[1], b[1]), hv = fmax(a[1], b[1]);
                if (hu < u0 || lu > u1 || hv < v0 || lv > v1)
                    continue;
                int i0 = sample_at(&us, lu) - 1, i1 = sample_at(&us, hu);
                int j0 = sample_at(&vs, lv) - 1, j1 = sample_at(&vs, hv);
                i0 = i0 < 0 ? 0 : i0, j0 = j0 < 0 ? 0 : j0;
                i1 = i1 >= ncu ? ncu - 1 : i1, j1 = j1 >= ncv ? ncv - 1 : j1;
                for (int ci = i0; ci <= i1; ci++)
                    for (int cj = j0; cj <= j1; cj++)
                        cls[cj * ncu + ci] = 2;
            }
        }
    }
    for (int cj = 0; cj < ncv; cj++)
        for (int ci = 0; ci < ncu; ci++) {
            uint8_t *c = &cls[cj * ncu + ci];
            if (*c == 0)
                *c = !trimmed || winding(&pts, start, nloops, (us.t[ci] + us.t[ci + 1]) / 2,
                                         (vs.t[cj] + vs.t[cj + 1]) / 2) > 0;
            if (*c && culled(p, vm, us.span[ci], vs.span[cj]))
                *c = 3;
        }

    /* The crossed cells' triangles. */
    if (trimmed) {
        t = glutess_new();
        if (!t)
            goto done;
        glutess_property(t, GLU_TESS_WINDING_RULE, GLU_TESS_WINDING_POSITIVE);
        glutess_normal(t, 0, 0, 1);
        glutess_callback(t, GLU_TESS_BEGIN_DATA, (void (*)(void))cell_begin);
        glutess_callback(t, GLU_TESS_EDGE_FLAG_DATA, (void (*)(void))cell_edge); /* triangles only */
        glutess_callback(t, GLU_TESS_VERTEX_DATA, (void (*)(void))cell_vertex);
        glutess_callback(t, GLU_TESS_COMBINE_DATA, (void (*)(void))cell_combine);
        for (int cj = 0; cj < ncv; cj++)
            for (int ci = 0; ci < ncu; ci++)
                if (cls[cj * ncu + ci] == 2)
                    cell_triangles(t, &pts, start, nloops, us.t[ci], us.t[ci + 1], vs.t[cj], vs.t[cj + 1], &pc);
    }

    switch (p->display_mode) {
    case GLU_OUTLINE_PATCH:
        if (!trimmed) {
            sink->begin(sink->ctx, GLU_GL_LINE_LOOP);
            for (int i = 0; i < ncu; i++)
                put(&S, us.t[i], v0);
            for (int j = 0; j < ncv; j++)
                put(&S, u1, vs.t[j]);
            for (int i = ncu; i > 0; i--)
                put(&S, us.t[i], v1);
            for (int j = ncv; j > 0; j--)
                put(&S, u0, vs.t[j]);
            sink->end(sink->ctx);
        } else {
            for (int L = 0; L < nloops; L++) {
                sink->begin(sink->ctx, GLU_GL_LINE_LOOP);
                for (int i = start[L]; i < start[L + 1]; i++)
                    put(&S, pts.p[i][0], pts.p[i][1]);
                sink->end(sink->ctx);
            }
        }
        break;
    case GLU_OUTLINE_POLYGON: {
        bool any = false;
        for (int cj = 0; cj < ncv; cj++)
            for (int ci = 0; ci < ncu; ci++) {
                if (cls[cj * ncu + ci] != 1)
                    continue;
                if (!any)
                    sink->begin(sink->ctx, GLU_GL_LINES);
                any = true;
                double c[4][2] = { { us.t[ci], vs.t[cj] }, { us.t[ci + 1], vs.t[cj] },
                                   { us.t[ci + 1], vs.t[cj + 1] }, { us.t[ci], vs.t[cj + 1] } };
                for (int e = 0; e < 4; e++) {
                    put(&S, c[e][0], c[e][1]);
                    put(&S, c[(e + 1) % 4][0], c[(e + 1) % 4][1]);
                }
            }
        for (int k = 0; k + 2 < pc.ntri; k += 3) {
            if (!any)
                sink->begin(sink->ctx, GLU_GL_LINES);
            any = true;
            for (int e = 0; e < 3; e++) {
                const double *a = pc.verts.p[pc.tri[k + e]], *b = pc.verts.p[pc.tri[k + (e + 1) % 3]];
                put(&S, a[0], a[1]);
                put(&S, b[0], b[1]);
            }
        }
        if (any)
            sink->end(sink->ctx);
        break;
    }
    default: /* GLU_FILL */
        for (int cj = 0; cj < ncv; cj++) {
            bool open = false;
            for (int ci = 0; ci < ncu; ci++) {
                if (cls[cj * ncu + ci] != 1) {
                    if (open)
                        sink->end(sink->ctx);
                    open = false;
                    continue;
                }
                if (!open) {
                    sink->begin(sink->ctx, GLU_GL_TRIANGLE_STRIP);
                    put(&S, us.t[ci], vs.t[cj + 1]);
                    put(&S, us.t[ci], vs.t[cj]);
                    open = true;
                }
                put(&S, us.t[ci + 1], vs.t[cj + 1]);
                put(&S, us.t[ci + 1], vs.t[cj]);
            }
            if (open)
                sink->end(sink->ctx);
        }
        if (pc.ntri >= 3) {
            sink->begin(sink->ctx, GLU_GL_TRIANGLES);
            for (int k = 0; k + 2 < pc.ntri; k += 3)
                for (int e = 0; e < 3; e++)
                    put(&S, pc.verts.p[pc.tri[k + e]][0], pc.verts.p[pc.tri[k + e]][1]);
            sink->end(sink->ctx);
        }
        break;
    }

done:
    if (t)
        glutess_delete(t);
    samples_free(&us);
    samples_free(&vs);
    bb_host_free(pts.p);
    bb_host_free(start);
    bb_host_free(cls);
    bb_host_free(pc.verts.p);
    bb_host_free(pc.tri);
    return err;
}
