/*
 * Flash's drawing (qt_flash.c's shapes, morphs, glyphs and texts) into an
 * RGBA picture, antialiased as the Flash Player's high quality drew.
 *
 * A shape's fills are drawn per style set, each fill from the edges that
 * have it on one side only (Flash's fill0 and fill1), even-odd; then its
 * lines, each segment a band with round ends and joins, the bands
 * together by non-zero winding.  Curves (quadratic) are cut into lines
 * within a fifth of a pixel.  Coverage is four sub-scanlines a row, each
 * span's exact share of a pixel across.  Solid fills, linear and radial
 * gradients (the gradient square of -16384 to 16384 twips through the
 * style's matrix) and bitmaps (repeated or clipped, smoothed or not)
 * through the colour transform.  Device fonts' texts are drawn with
 * QuickDraw (a GWorld, the classic fonts), as the Mac's Flash handler
 * drew them.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "bbmem.h"
#include "qd_internal.h"
#include "qt_flash_internal.h"
#include "tb_internal.h"

typedef struct {
    float x0, y0, x1, y1;
} seg;

typedef struct {
    seg *s;
    int n, cap;
    float ymin, ymax, xmin, xmax;
} poly;

static void poly_add(poly *p, float x0, float y0, float x1, float y1)
{
    if (!isfinite(x0) || !isfinite(y0) || !isfinite(x1) || !isfinite(y1))
        return;
    p->xmin = fminf(p->xmin, fminf(x0, x1));
    p->xmax = fmaxf(p->xmax, fmaxf(x0, x1));
    if (y0 == y1)
        return;
    if (p->n >= p->cap) {
        int c = p->cap ? p->cap * 2 : 64;
        seg *g = bb_realloc(p->s, (size_t)c * sizeof *g, BB_TAG(seg));
        if (!g)
            return;
        p->s = g;
        p->cap = c;
    }
    p->s[p->n++] = (seg){ x0, y0, x1, y1 };
    p->ymin = fminf(p->ymin, fminf(y0, y1));
    p->ymax = fmaxf(p->ymax, fmaxf(y0, y1));
}

static void poly_init(poly *p)
{
    memset(p, 0, sizeof *p);
    p->ymin = p->xmin = 1e30f;
    p->ymax = p->xmax = -1e30f;
}

/* The points of a quadratic curve, flat to within a fifth of a pixel. */
static int curve_steps(float x0, float y0, float cx, float cy, float x1, float y1)
{
    float dd = fabsf(x0 - 2 * cx + x1) + fabsf(y0 - 2 * cy + y1);
    int n = (int)ceilf(sqrtf(dd * 0.25f / 0.2f));
    return n < 1 ? 1 : n > 100 ? 100 : n;
}

static void tx(fl_matrix m, float x, float y, float *ox, float *oy)
{
    *ox = (float)(m.a * x + m.c * y + m.tx);
    *oy = (float)(m.b * x + m.d * y + m.ty);
}

static void poly_edge(poly *p, const fl_edge *e, fl_matrix m, bool reverse)
{
    float x0, y0, cx, cy, x1, y1;
    tx(m, e->x0, e->y0, &x0, &y0);
    tx(m, e->cx, e->cy, &cx, &cy);
    tx(m, e->x1, e->y1, &x1, &y1);
    if (reverse) {
        float t = x0;
        x0 = x1, x1 = t;
        t = y0;
        y0 = y1, y1 = t;
    }
    if (!e->curve) {
        poly_add(p, x0, y0, x1, y1);
        return;
    }
    int n = curve_steps(x0, y0, cx, cy, x1, y1);
    float px = x0, py = y0;
    for (int i = 1; i <= n; i++) {
        float t = (float)i / n, u = 1 - t;
        float qx = u * u * x0 + 2 * u * t * cx + t * t * x1, qy = u * u * y0 + 2 * u * t * cy + t * t * y1;
        poly_add(p, px, py, qx, qy);
        px = qx, py = qy;
    }
}

/* ---- Paints ---- */

typedef struct {
    int kind;               /* 0 solid, 1 linear, 2 radial, 3 bitmap */
    uint8_t rgba[4];
    uint8_t ramp[256][4];
    fl_matrix inv;
    const fl_bitmap *bm;
    bool repeat, smooth;
    fl_cxform cx;
} paint;

static uint8_t clamp8(float v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v + 0.5f); }

static void apply_cx(const fl_cxform *cx, const uint8_t in[4], uint8_t out[4])
{
    if (!cx) {
        memcpy(out, in, 4);
        return;
    }
    for (int k = 0; k < 4; k++)
        out[k] = clamp8(in[k] * cx->mul[k] + cx->add[k]);
}

static void ramp(paint *pt, const fl_stop *stops, int n, const fl_cxform *cx)
{
    if (n <= 0) {
        memset(pt->ramp, 0, sizeof pt->ramp);
        return;
    }
    for (int i = 0; i < 256; i++) {
        int k = 0;
        while (k < n && stops[k].ratio < i)
            k++;
        uint8_t c[4];
        if (k == 0) {
            memcpy(c, stops[0].rgba, 4);
        } else if (k == n) {
            memcpy(c, stops[n - 1].rgba, 4);
        } else {
            const fl_stop *a = &stops[k - 1], *b = &stops[k];
            float t = b->ratio > a->ratio ? (float)(i - a->ratio) / (float)(b->ratio - a->ratio) : 1;
            for (int j = 0; j < 4; j++)
                c[j] = clamp8(a->rgba[j] + (b->rgba[j] - a->rgba[j]) * t);
        }
        apply_cx(cx, c, pt->ramp[i]);
    }
}

static void sample(const paint *pt, float x, float y, uint8_t out[4])
{
    switch (pt->kind) {
    case 0: memcpy(out, pt->rgba, 4); return;
    case 1:
    case 2: {
        double gx = pt->inv.a * x + pt->inv.c * y + pt->inv.tx, gy = pt->inv.b * x + pt->inv.d * y + pt->inv.ty;
        double t = pt->kind == 1 ? (gx + 16384) / 32768 : sqrt(gx * gx + gy * gy) / 16384;
        int i = (int)(t * 255 + 0.5);
        memcpy(out, pt->ramp[i < 0 ? 0 : i > 255 ? 255 : i], 4);
        return;
    }
    default: {
        const fl_bitmap *b = pt->bm;
        double bx = pt->inv.a * x + pt->inv.c * y + pt->inv.tx, by = pt->inv.b * x + pt->inv.d * y + pt->inv.ty;
        uint8_t c[4];
        if (pt->smooth) {
            double fx = bx - 0.5, fy = by - 0.5;
            int ix = (int)floor(fx), iy = (int)floor(fy);
            double ax = fx - ix, ay = fy - iy;
            float acc[4] = { 0, 0, 0, 0 };
            for (int k = 0; k < 4; k++) {
                int px = ix + (k & 1), py = iy + (k >> 1);
                if (pt->repeat) {
                    px = ((px % b->w) + b->w) % b->w;
                    py = ((py % b->h) + b->h) % b->h;
                } else {
                    px = px < 0 ? 0 : px >= b->w ? b->w - 1 : px;
                    py = py < 0 ? 0 : py >= b->h ? b->h - 1 : py;
                }
                double wgt = ((k & 1) ? ax : 1 - ax) * ((k >> 1) ? ay : 1 - ay);
                const uint8_t *s = b->rgba + ((size_t)py * (size_t)b->w + (size_t)px) * 4;
                for (int j = 0; j < 4; j++)
                    acc[j] += (float)(s[j] * wgt);
            }
            for (int j = 0; j < 4; j++)
                c[j] = clamp8(acc[j]);
        } else {
            int px = (int)floor(bx), py = (int)floor(by);
            if (pt->repeat) {
                px = ((px % b->w) + b->w) % b->w;
                py = ((py % b->h) + b->h) % b->h;
            } else {
                px = px < 0 ? 0 : px >= b->w ? b->w - 1 : px;
                py = py < 0 ? 0 : py >= b->h ? b->h - 1 : py;
            }
            memcpy(c, b->rgba + ((size_t)py * (size_t)b->w + (size_t)px) * 4, 4);
        }
        apply_cx(&pt->cx, c, out);
        return;
    }
    }
}

/* ---- Coverage ---- */

static int by_ymin(const void *a, const void *b)
{
    const seg *s = a, *t = b;
    float u = fminf(s->y0, s->y1), v = fminf(t->y0, t->y1);
    return u < v ? -1 : u > v;
}

typedef struct {
    float x;
    int dir;
} cross;

static void blend(fl_canvas *cv, int x, int y, const uint8_t c[4], float cov)
{
    size_t i = (size_t)y * (size_t)cv->w + (size_t)x;
    if (cv->mask)
        cov *= cv->mask[i] / 255.0f;
    float a = c[3] / 255.0f * cov;
    if (a <= 0.002f)
        return;
    uint8_t *d = cv->rgba + i * 4;
    float da = d[3] / 255.0f;
    float oa = a + da * (1 - a);
    if (oa <= 0)
        return;
    for (int k = 0; k < 3; k++)
        d[k] = clamp8((c[k] * a + d[k] * da * (1 - a)) / oa);
    d[3] = clamp8(oa * 255);
}

#define SUB 4

static void fill_poly(fl_canvas *cv, poly *p, bool nonzero, const paint *pt)
{
    if (!p->n || p->ymax <= 0 || p->ymin >= cv->h || p->xmax <= 0 || p->xmin >= cv->w)
        return;
    qsort(p->s, (size_t)p->n, sizeof *p->s, by_ymin);
    int y0 = (int)floorf(p->ymin), y1 = (int)ceilf(p->ymax);
    y0 = y0 < 0 ? 0 : y0;
    y1 = y1 > cv->h ? cv->h : y1;
    int xa = (int)floorf(p->xmin), xb = (int)ceilf(p->xmax) + 1;
    xa = xa < 0 ? 0 : xa;
    xb = xb > cv->w ? cv->w : xb;
    if (xb <= xa)
        return;
    float *cov = bb_calloc((size_t)cv->w + 2, sizeof *cov, BB_BYTES);
    int *active = bb_calloc((size_t)p->n, sizeof *active, BB_BYTES);
    cross *cr = bb_calloc((size_t)p->n + 1, sizeof *cr, BB_BYTES);
    if (!cov || !active || !cr) {
        bb_free(cov), bb_free(active), bb_free(cr);
        return;
    }
    int next = 0, nactive = 0;
    for (int y = y0; y < y1; y++) {
        int lo = cv->w, hi = -1;
        for (int k = 0; k < SUB; k++) {
            float sy = y + (k + 0.5f) / SUB;
            while (next < p->n && fminf(p->s[next].y0, p->s[next].y1) <= sy)
                active[nactive++] = next++;
            int nc = 0;
            for (int i = 0; i < nactive;) {
                const seg *s = &p->s[active[i]];
                float top = fminf(s->y0, s->y1), bot = fmaxf(s->y0, s->y1);
                if (bot <= sy) {
                    active[i] = active[--nactive];
                    continue;
                }
                if (top <= sy) {
                    float t = (sy - s->y0) / (s->y1 - s->y0);
                    cr[nc].x = s->x0 + (s->x1 - s->x0) * t;
                    cr[nc].dir = s->y1 > s->y0 ? 1 : -1;
                    nc++;
                }
                i++;
            }
            /* by x */
            for (int i = 1; i < nc; i++) {
                cross c = cr[i];
                int j = i;
                while (j > 0 && cr[j - 1].x > c.x) {
                    cr[j] = cr[j - 1];
                    j--;
                }
                cr[j] = c;
            }
            int wind = 0;
            for (int i = 0; i + 1 < nc + 1 && i < nc; i++) {
                wind += cr[i].dir;
                bool in = nonzero ? wind != 0 : (wind & 1);
                if (!in || i + 1 >= nc)
                    continue;
                float a = cr[i].x, b = cr[i + 1].x;
                if (b <= a)
                    continue;
                a = a < 0 ? 0 : a;
                b = b > cv->w ? (float)cv->w : b;
                if (b <= a)
                    continue;
                int ia = (int)a, ib = (int)b;
                if (ib >= cv->w)
                    ib = cv->w - 1;
                if (ia == ib) {
                    cov[ia] += (b - a) / SUB;
                } else {
                    cov[ia] += (ia + 1 - a) / SUB;
                    for (int x = ia + 1; x < ib; x++)
                        cov[x] += 1.0f / SUB;
                    if (ib < cv->w)
                        cov[ib] += (b - ib) / SUB;
                }
                lo = ia < lo ? ia : lo;
                hi = ib > hi ? ib : hi;
            }
        }
        for (int x = lo; x <= hi && x < cv->w; x++) {
            float c = cov[x];
            cov[x] = 0;
            if (c <= 0.004f)
                continue;
            uint8_t col[4];
            sample(pt, x + 0.5f, y + 0.5f, col);
            blend(cv, x, y, col, c > 1 ? 1 : c);
        }
    }
    bb_free(cov), bb_free(active), bb_free(cr);
}

/* ---- Lines ---- */

static void band(poly *p, float x0, float y0, float x1, float y1, float hw)
{
    float dx = x1 - x0, dy = y1 - y0, len = sqrtf(dx * dx + dy * dy);
    if (len < 1e-4f)
        return;
    float nx = -dy / len * hw, ny = dx / len * hw;
    float ax = x0 + nx, ay = y0 + ny, bx = x1 + nx, by = y1 + ny, cx = x1 - nx, cy = y1 - ny, ex = x0 - nx,
          ey = y0 - ny;
    poly_add(p, ax, ay, bx, by);
    poly_add(p, bx, by, cx, cy);
    poly_add(p, cx, cy, ex, ey);
    poly_add(p, ex, ey, ax, ay);
}

static void disc(poly *p, float x, float y, float r)
{
    int n = (int)(r * 2);
    n = n < 8 ? 8 : n > 32 ? 32 : n;
    float px = x + r, py = y;
    for (int i = 1; i <= n; i++) {
        double t = -2 * M_PI * i / n; /* turning as the bands do */
        float qx = x + r * (float)cos(t), qy = y + r * (float)sin(t);
        poly_add(p, px, py, qx, qy);
        px = qx, py = qy;
    }
}

static void stroke_edge(poly *p, const fl_edge *e, fl_matrix m, float hw)
{
    float x0, y0, cx, cy, x1, y1;
    tx(m, e->x0, e->y0, &x0, &y0);
    tx(m, e->cx, e->cy, &cx, &cy);
    tx(m, e->x1, e->y1, &x1, &y1);
    int n = e->curve ? curve_steps(x0, y0, cx, cy, x1, y1) : 1;
    float px = x0, py = y0;
    disc(p, x0, y0, hw);
    for (int i = 1; i <= n; i++) {
        float t = (float)i / n, u = 1 - t;
        float qx = e->curve ? u * u * x0 + 2 * u * t * cx + t * t * x1 : x1;
        float qy = e->curve ? u * u * y0 + 2 * u * t * cy + t * t * y1 : y1;
        band(p, px, py, qx, qy, hw);
        if (i < n && hw > 1.5f)
            disc(p, qx, qy, hw);
        px = qx, py = qy;
    }
    disc(p, x1, y1, hw);
}

/* ---- Shapes ---- */

static fl_matrix lerp_m(fl_matrix a, fl_matrix b, double t)
{
    return (fl_matrix){ a.a + (b.a - a.a) * t, a.b + (b.b - a.b) * t, a.c + (b.c - a.c) * t,
                        a.d + (b.d - a.d) * t, a.tx + (b.tx - a.tx) * t, a.ty + (b.ty - a.ty) * t };
}

static void lerp_c(const uint8_t a[4], const uint8_t b[4], double t, uint8_t out[4])
{
    for (int k = 0; k < 4; k++)
        out[k] = clamp8((float)(a[k] + (b[k] - a[k]) * t));
}

static bool make_paint(qt_flash *f, paint *pt, const fl_fill *fs, fl_matrix m, const fl_cxform *cx, double t)
{
    memset(pt, 0, sizeof *pt);
    if (fs->type == 0) {
        uint8_t c[4];
        lerp_c(fs->rgba, fs->rgba2, t, c);
        apply_cx(cx, c, pt->rgba);
        return true;
    }
    fl_matrix fm = t > 0 ? lerp_m(fs->m, fs->m2, t) : fs->m;
    if (fs->type == 0x10 || fs->type == 0x12 || fs->type == 0x13) {
        pt->kind = fs->type == 0x10 ? 1 : 2;
        fl_stop stops[16];
        int n = fs->nstops > 16 ? 16 : fs->nstops;
        for (int i = 0; i < n; i++) {
            stops[i].ratio = (uint8_t)(fs->stops[i].ratio + (fs->stops2[i].ratio - fs->stops[i].ratio) * t);
            lerp_c(fs->stops[i].rgba, fs->stops2[i].rgba, t, stops[i].rgba);
        }
        ramp(pt, stops, n, cx);
        pt->inv = fl_invert(fl_mul(m, fm));
        return true;
    }
    const fl_char *ch = fs->bitmap < f->ndict ? &f->dict[fs->bitmap] : NULL;
    if (!ch || ch->kind != CH_BITMAP)
        return false;
    pt->kind = 3;
    pt->bm = &f->bitmaps[ch->index];
    pt->repeat = fs->type == 0x40 || fs->type == 0x42;
    pt->smooth = fs->type == 0x40 || fs->type == 0x41;
    pt->cx = cx ? *cx : (fl_cxform){ { 1, 1, 1, 1 }, { 0, 0, 0, 0 } };
    pt->inv = fl_invert(fl_mul(m, fm));
    return pt->bm->w > 0 && pt->bm->h > 0;
}

void fl_draw_shape(qt_flash *f, fl_canvas *cv, const fl_shape *s, fl_matrix m, const fl_cxform *cx, double ratio,
                   const uint8_t *glyph_rgba)
{
    double t = s->morph ? (ratio < 0 ? 0 : ratio > 1 ? 1 : ratio) : 0;
    fl_edge *edges = s->edges;
    fl_edge *mixed = NULL;
    if (s->morph && s->edges2) {
        mixed = bb_malloc((size_t)(s->nedges ? s->nedges : 1) * sizeof *mixed, BB_TAG(fl_edge));
        if (!mixed)
            return;
        for (int i = 0; i < s->nedges; i++) {
            const fl_edge *a = &s->edges[i], *b = &s->edges2[i];
            mixed[i] = *a;
            mixed[i].x0 = (float)(a->x0 + (b->x0 - a->x0) * t);
            mixed[i].y0 = (float)(a->y0 + (b->y0 - a->y0) * t);
            mixed[i].cx = (float)(a->cx + (b->cx - a->cx) * t);
            mixed[i].cy = (float)(a->cy + (b->cy - a->cy) * t);
            mixed[i].x1 = (float)(a->x1 + (b->x1 - a->x1) * t);
            mixed[i].y1 = (float)(a->y1 + (b->y1 - a->y1) * t);
        }
        edges = mixed;
    }
    double scale = sqrt(fabs(m.a * m.d - m.b * m.c));
    for (int set = 1; set <= s->nsets; set++) {
        const fl_styles *st = &s->sets[set - 1];
        int nfills = glyph_rgba ? 1 : st->nfills;
        for (int fi = 1; fi <= nfills; fi++) {
            paint pt;
            if (glyph_rgba) {
                memset(&pt, 0, sizeof pt);
                apply_cx(cx, glyph_rgba, pt.rgba);
            } else if (!make_paint(f, &pt, &st->fills[fi - 1], m, cx, t)) {
                continue;
            }
            poly p;
            poly_init(&p);
            for (int i = 0; i < s->nedges; i++) {
                const fl_edge *e = &edges[i];
                if (e->set != set)
                    continue;
                bool l = e->fill0 == fi, r = e->fill1 == fi;
                if (l != r)
                    poly_edge(&p, e, m, l);
            }
            fill_poly(cv, &p, false, &pt);
            bb_free(p.s);
        }
        if (glyph_rgba)
            continue;
        for (int li = 1; li <= st->nlines; li++) {
            const fl_line *ls = &st->lines[li - 1];
            paint pt;
            memset(&pt, 0, sizeof pt);
            uint8_t c[4];
            lerp_c(ls->rgba, ls->rgba2, t, c);
            apply_cx(cx, c, pt.rgba);
            float hw = (float)((ls->width + (ls->width2 - ls->width) * t) * scale / 2);
            if (hw < 0.5f)
                hw = 0.5f;
            poly p;
            poly_init(&p);
            for (int i = 0; i < s->nedges; i++)
                if (edges[i].set == set && edges[i].line == li)
                    stroke_edge(&p, &edges[i], m, hw);
            fill_poly(cv, &p, true, &pt);
            bb_free(p.s);
        }
    }
    bb_free(mixed);
}

/* ---- Hit testing (in the shape's own twips) ---- */

static int crossings(const fl_edge *e, double x, double y)
{
    int n = e->curve ? 8 : 1, c = 0;
    double px = e->x0, py = e->y0;
    for (int i = 1; i <= n; i++) {
        double t = (double)i / n, u = 1 - t;
        double qx = e->curve ? u * u * e->x0 + 2 * u * t * e->cx + t * t * e->x1 : e->x1;
        double qy = e->curve ? u * u * e->y0 + 2 * u * t * e->cy + t * t * e->y1 : e->y1;
        if ((py <= y) != (qy <= y)) {
            double xi = px + (y - py) * (qx - px) / (qy - py);
            if (xi > x)
                c++;
        }
        px = qx, py = qy;
    }
    return c;
}

static double seg_dist(double x, double y, double x0, double y0, double x1, double y1)
{
    double dx = x1 - x0, dy = y1 - y0, l = dx * dx + dy * dy;
    double t = l > 0 ? ((x - x0) * dx + (y - y0) * dy) / l : 0;
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    double ex = x0 + t * dx - x, ey = y0 + t * dy - y;
    return sqrt(ex * ex + ey * ey);
}

bool fl_shape_hit(const fl_shape *s, double x, double y)
{
    for (int set = 1; set <= s->nsets; set++) {
        const fl_styles *st = &s->sets[set - 1];
        int nfills = st->nfills ? st->nfills : 1;
        for (int fi = 1; fi <= nfills; fi++) {
            int c = 0;
            for (int i = 0; i < s->nedges; i++) {
                const fl_edge *e = &s->edges[i];
                if (e->set == set && (e->fill0 == fi) != (e->fill1 == fi))
                    c += crossings(e, x, y);
            }
            if (c & 1)
                return true;
        }
        for (int i = 0; i < s->nedges; i++) {
            const fl_edge *e = &s->edges[i];
            if (e->set != set || !e->line || e->line > st->nlines)
                continue;
            double hw = st->lines[e->line - 1].width / 2.0 + 20;
            if (seg_dist(x, y, e->x0, e->y0, e->x1, e->y1) <= hw)
                return true;
        }
    }
    return false;
}

/* ---- Device fonts, through QuickDraw ---- */

static int16_t family_of(const char *name)
{
    const char *tries[3] = { name, NULL, NULL };
    if (!strcasecmp(name, "_sans"))
        tries[0] = "Helvetica", tries[1] = "Geneva";
    else if (!strcasecmp(name, "_serif"))
        tries[0] = "Times", tries[1] = "New York";
    else if (!strcasecmp(name, "_typewriter"))
        tries[0] = "Courier", tries[1] = "Monaco";
    else
        tries[1] = "Geneva";
    gaddr s = tb_NewPtr(256 + 2, false, true);
    if (!s)
        return 0;
    int16_t num = 1; /* the application font */
    for (int i = 0; i < 3 && tries[i]; i++) {
        size_t n = strlen(tries[i]);
        n = n > 255 ? 255 : n;
        wr8(s, (uint8_t)n);
        gput(s + 1, tries[i], (uint32_t)n);
        wr16(s + 256, 0xFFFF);
        tb_GetFNum(s, s + 256);
        int16_t k = (int16_t)rd16(s + 256);
        if (k > 0 || (k == 0 && !strcasecmp(tries[i], "Chicago"))) {
            num = k;
            break;
        }
    }
    tb_DisposePtr(s);
    return num;
}

void fl_draw_device_text(fl_canvas *cv, const char *text, const char *font, double height, const uint8_t rgba[4],
                         fl_matrix m, const float box[4], int align)
{
    if (!g_mem || !text || !*text)
        return;
    double scale = sqrt(fabs(m.a * m.d - m.b * m.c));
    float x0, y0, x1, y1;
    tx(m, box[0], box[2], &x0, &y0);
    tx(m, box[1], box[3], &x1, &y1);
    if (x1 < x0) {
        float t = x0;
        x0 = x1, x1 = t;
    }
    if (y1 < y0) {
        float t = y0;
        y0 = y1, y1 = t;
    }
    int bx = (int)floorf(x0), by = (int)floorf(y0);
    int bw = (int)ceilf(x1) - bx, bh = (int)ceilf(y1) - by;
    int size = (int)lround(height * scale);
    if (bw <= 0 || bh <= 0 || bw > 4096 || bh > 4096 || size < 1)
        return;
    size = size > 127 ? 127 : size;
    gaddr saved = tb_NewPtr(8, false, true), gwp = tb_NewPtr(4, false, true), r = tb_NewPtr(8, false, true);
    gaddr fi = tb_NewPtr(8, false, true), buf = tb_NewPtr(1024, false, false);
    if (!saved || !gwp || !r || !fi || !buf)
        goto out;
    qrect_put(r, (qrect){ 0, 0, (int16_t)bh, (int16_t)bw });
    tb_GetGWorld(saved, saved + 4);
    if (tb_NewGWorld(gwp, 32, r, 0, 0, 0) || !rd32(gwp))
        goto out;
    gaddr gw = rd32(gwp);
    tb_LockPixels(tb_GetGWorldPixMap(gw));
    tb_SetGWorld(gw, 0);
    tb_EraseRect(r);
    tb_TextFont(family_of(font));
    tb_TextSize((int16_t)size);
    tb_TextFace(0);
    tb_GetFontInfo(fi);
    int asc = (int16_t)rd16(fi), desc = (int16_t)rd16(fi + 2), lead = (int16_t)rd16(fi + 6);
    int line = asc + desc + lead, y = asc;
    const char *q = text;
    while (*q && y - asc < bh) {
        /* a line: up to a break, or the words that fit */
        const char *eol = q, *space = NULL;
        while (*eol && *eol != '\r' && *eol != '\n' && eol - q < 1000) {
            if (*eol == ' ')
                space = eol;
            gput(buf, q, (uint32_t)(eol - q + 1));
            if (tb_TextWidth(buf, 0, (int16_t)(eol - q + 1)) > bw && eol > q) {
                if (space)
                    eol = space;
                break;
            }
            eol++;
        }
        int n = (int)(eol - q);
        if (n > 0) {
            gput(buf, q, (uint32_t)n);
            int w = tb_TextWidth(buf, 0, (int16_t)n);
            int x = align == 1 ? bw - w : align == 2 ? (bw - w) / 2 : 0;
            tb_MoveTo((int16_t)x, (int16_t)y);
            tb_DrawText(buf, 0, (int16_t)n);
        }
        y += line;
        q = eol;
        if (*q == '\r' && q[1] == '\n')
            q++;
        if (*q)
            q++;
    }
    /* black on white: how dark a pixel is, its coverage */
    gaddr pm = rd32(tb_GetGWorldPixMap(gw));
    gaddr base = qd_pixmap_base(pm, true);
    uint32_t row = rd16(pm + PixMap_rowBytes_off) & 0x3FFF;
    for (int yy = 0; yy < bh; yy++)
        for (int xx = 0; xx < bw; xx++) {
            int X = bx + xx, Y = by + yy;
            if (X < 0 || Y < 0 || X >= cv->w || Y >= cv->h)
                continue;
            uint32_t px = rd32(base + (uint32_t)yy * row + (uint32_t)xx * 4);
            int lum = ((px >> 16 & 255) + (px >> 8 & 255) + (px & 255)) / 3;
            if (lum < 250)
                blend(cv, X, Y, rgba, (255 - lum) / 255.0f);
        }
    tb_SetGWorld(rd32(saved), rd32(saved + 4));
    tb_DisposeGWorld(gw);
out:
    if (saved)
        tb_DisposePtr(saved);
    if (gwp)
        tb_DisposePtr(gwp);
    if (r)
        tb_DisposePtr(r);
    if (fi)
        tb_DisposePtr(fi);
    if (buf)
        tb_DisposePtr(buf);
}
