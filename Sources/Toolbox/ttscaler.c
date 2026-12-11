/*
 * A TrueType scaler: glyph outlines (simple and composite) scaled to a
 * size and filled, black and white, as the Font Manager's outline fonts
 * were drawn. Unhinted: the instructions are not run; instead thin strokes
 * keep a pixel where they fall between pixel centres (dropout control, as
 * the TrueType scaler's own does for small sizes).
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bbmem.h"
#include "forks.h"
#include "ttscaler.h"

static uint32_t u8(const tt_font *f, uint32_t at) { return at < f->len ? f->data[at] : 0; }
static uint32_t u16(const tt_font *f, uint32_t at) { return at + 2 <= f->len ? (uint32_t)f->data[at] << 8 | f->data[at + 1] : 0; }
static int s16(const tt_font *f, uint32_t at) { return (int16_t)u16(f, at); }
static uint32_t u32(const tt_font *f, uint32_t at) { return u16(f, at) << 16 | u16(f, at + 2); }
static uint32_t tag(const char *t) { return (uint32_t)t[0] << 24 | (uint32_t)t[1] << 16 | (uint32_t)t[2] << 8 | (uint8_t)t[3]; }

bool tt_open(tt_font *f, const uint8_t *data, uint32_t len)
{
    memset(f, 0, sizeof *f);
    f->data = data;
    f->len = len;
    uint32_t version = u32(f, 0);
    if (version != 0x00010000 && version != tag("true"))
        return false;
    uint32_t cmap = 0;
    int n = (int)u16(f, 4);
    for (int i = 0; i < n; i++) {
        uint32_t e = 12 + (uint32_t)i * 16, t = u32(f, e), off = u32(f, e + 8), l = u32(f, e + 12);
        if (off > len || l > len - off)
            continue;
        if (t == tag("head"))
            f->head = off;
        else if (t == tag("hhea"))
            f->hhea = off;
        else if (t == tag("hmtx"))
            f->hmtx = off;
        else if (t == tag("maxp"))
            f->maxp = off;
        else if (t == tag("cmap"))
            cmap = off;
        else if (t == tag("loca"))
            f->loca = off, f->loca_len = l;
        else if (t == tag("glyf"))
            f->glyf = off, f->glyf_len = l;
        else if (t == tag("hdmx"))
            f->hdmx = off;
    }
    if (!f->head || !f->hhea || !f->hmtx || !f->maxp || !cmap || !f->loca || !f->glyf)
        return false;
    f->units_per_em = (int)u16(f, f->head + 18);
    f->long_loca = u16(f, f->head + 50) != 0;
    f->num_glyphs = (int)u16(f, f->maxp + 4);
    f->num_hmetrics = (int)u16(f, f->hhea + 34);
    f->ascender = s16(f, f->hhea + 4);
    f->descender = s16(f, f->hhea + 6);
    f->line_gap = s16(f, f->hhea + 8);
    if (f->units_per_em == 0 || f->num_hmetrics == 0)
        return false;
    int subtables = (int)u16(f, cmap + 2);
    for (int i = 0; i < subtables; i++) {
        uint32_t e = cmap + 4 + (uint32_t)i * 8;
        uint32_t plat = u16(f, e), enc = u16(f, e + 2), at = cmap + u32(f, e + 4), format = u16(f, at);
        if (plat == 1 && enc == 0 && (format == 0 || format == 4 || format == 6))
            f->mac_map = at;
        else if ((plat == 0 || (plat == 3 && (enc == 1 || enc == 10))) && (format == 4 || format == 12) && !f->uni_map)
            f->uni_map = at;
    }
    return f->mac_map || f->uni_map;
}

static int cmap_lookup(const tt_font *f, uint32_t m, uint32_t c)
{
    switch (u16(f, m)) {
    case 0: return c < 256 ? (int)u8(f, m + 6 + c) : 0;
    case 6: {
        uint32_t first = u16(f, m + 6), count = u16(f, m + 8);
        return c >= first && c < first + count ? (int)u16(f, m + 10 + (c - first) * 2) : 0;
    }
    case 4: {
        uint32_t segs = u16(f, m + 6) / 2;
        uint32_t ends = m + 14, starts = ends + segs * 2 + 2, deltas = starts + segs * 2, ranges = deltas + segs * 2;
        for (uint32_t i = 0; i < segs; i++) {
            if (c > u16(f, ends + i * 2))
                continue;
            uint32_t start = u16(f, starts + i * 2), range = u16(f, ranges + i * 2), delta = u16(f, deltas + i * 2);
            if (c < start)
                return 0;
            if (range == 0)
                return (int)((c + delta) & 0xFFFF);
            uint32_t g = u16(f, ranges + i * 2 + range + (c - start) * 2);
            return g ? (int)((g + delta) & 0xFFFF) : 0;
        }
        return 0;
    }
    case 12: {
        uint32_t groups = u32(f, m + 12);
        for (uint32_t i = 0; i < groups; i++) {
            uint32_t e = m + 16 + i * 12, lo = u32(f, e), hi = u32(f, e + 4);
            if (c >= lo && c <= hi)
                return (int)(u32(f, e + 8) + (c - lo));
        }
        return 0;
    }
    }
    return 0;
}

int tt_glyph(const tt_font *f, uint8_t c)
{
    int g = f->mac_map ? cmap_lookup(f, f->mac_map, c) : cmap_lookup(f, f->uni_map, macroman_to_unicode(c));
    return g > 0 && g < f->num_glyphs ? g : 0;
}

int tt_advance(const tt_font *f, int g)
{
    int last = f->num_hmetrics - 1;
    return (int)u16(f, f->hmtx + (uint32_t)(g < last ? g : last) * 4);
}

int tt_device_advance(const tt_font *f, int g, int ppem)
{
    if (f->hdmx && u16(f, f->hdmx) == 0) {
        int records = (int)u16(f, f->hdmx + 2);
        uint32_t size = u32(f, f->hdmx + 4);
        for (int i = 0; i < records; i++) {
            uint32_t r = f->hdmx + 8 + (uint32_t)i * size;
            if (u8(f, r) == (uint32_t)ppem && g < f->num_glyphs && r + 2 + (uint32_t)g < f->len)
                return (int)u8(f, r + 2 + (uint32_t)g);
        }
    }
    return (int)floor((double)tt_advance(f, g) * ppem / f->units_per_em + 0.5);
}

/* ---- Outlines ---- */

typedef struct {
    float x, y;
    uint8_t on;
} tpoint;

typedef struct {
    tpoint *pts;
    int *ends; /* each contour's last point */
    int npts, ncont, cap_pts, cap_cont;
} toutline;

static void add_point(toutline *o, float x, float y, bool on)
{
    if (o->npts == o->cap_pts) {
        o->cap_pts = o->cap_pts ? o->cap_pts * 2 : 64;
        o->pts = bb_realloc(o->pts, (size_t)o->cap_pts * sizeof *o->pts, BB_BYTES);
    }
    o->pts[o->npts++] = (tpoint){ x, y, on };
}

static void end_contour(toutline *o)
{
    if (o->ncont == o->cap_cont) {
        o->cap_cont = o->cap_cont ? o->cap_cont * 2 : 8;
        o->ends = bb_realloc(o->ends, (size_t)o->cap_cont * sizeof *o->ends, BB_BYTES);
    }
    o->ends[o->ncont++] = o->npts - 1;
}

/* The transform a composite glyph's component is placed by. */
typedef struct {
    float a, b, c, d, dx, dy;
} xform;

static bool glyph_range(const tt_font *f, int g, uint32_t *from, uint32_t *to)
{
    if (g < 0 || g >= f->num_glyphs)
        return false;
    if (f->long_loca) {
        *from = u32(f, f->loca + (uint32_t)g * 4);
        *to = u32(f, f->loca + (uint32_t)g * 4 + 4);
    } else {
        *from = u16(f, f->loca + (uint32_t)g * 2) * 2;
        *to = u16(f, f->loca + (uint32_t)g * 2 + 2) * 2;
    }
    return *to > *from && *to <= f->glyf_len;
}

static bool load_glyph(const tt_font *f, int g, xform t, int depth, toutline *o)
{
    uint32_t from, to;
    if (depth > 8 || !glyph_range(f, g, &from, &to))
        return true; /* no outline: a space */
    uint32_t at = f->glyf + from, end = f->glyf + to;
    int contours = s16(f, at);
    if (contours >= 0) {
        uint32_t ends = at + 10;
        int npts = contours ? (int)u16(f, ends + (uint32_t)(contours - 1) * 2) + 1 : 0;
        uint32_t p = ends + (uint32_t)contours * 2;
        p += 2 + u16(f, p); /* the instructions */
        if (npts <= 0 || npts > 0x7FFF || p > end)
            return npts == 0;
        uint8_t *flags = bb_malloc((size_t)npts, BB_BYTES);
        for (int i = 0; i < npts;) {
            if (p >= end) {
                bb_free(flags);
                return false;
            }
            uint8_t fl = (uint8_t)u8(f, p++);
            int repeat = (fl & 8) ? (int)u8(f, p++) : 0;
            for (int k = 0; k <= repeat && i < npts; k++)
                flags[i++] = fl;
        }
        int *xs = bb_malloc((size_t)npts * sizeof(int), BB_BYTES), *ys = bb_malloc((size_t)npts * sizeof(int), BB_BYTES);
        int v = 0;
        for (int i = 0; i < npts; i++) {
            if (flags[i] & 2)
                v += (flags[i] & 0x10) ? (int)u8(f, p) : -(int)u8(f, p), p += 1;
            else if (!(flags[i] & 0x10))
                v += s16(f, p), p += 2;
            xs[i] = v;
        }
        v = 0;
        for (int i = 0; i < npts; i++) {
            if (flags[i] & 4)
                v += (flags[i] & 0x20) ? (int)u8(f, p) : -(int)u8(f, p), p += 1;
            else if (!(flags[i] & 0x20))
                v += s16(f, p), p += 2;
            ys[i] = v;
        }
        int c = 0;
        for (int i = 0; i < npts; i++) {
            float x = (float)xs[i], y = (float)ys[i];
            add_point(o, t.a * x + t.c * y + t.dx, t.b * x + t.d * y + t.dy, flags[i] & 1);
            if (c < contours && i == (int)u16(f, ends + (uint32_t)c * 2)) {
                end_contour(o);
                c++;
            }
        }
        bb_free(flags);
        bb_free(xs);
        bb_free(ys);
        return true;
    }
    /* A composite: other glyphs, each moved and perhaps scaled. */
    uint32_t p = at + 10;
    for (;;) {
        if (p + 4 > end)
            return false;
        uint32_t fl = u16(f, p), sub = u16(f, p + 2);
        p += 4;
        float dx, dy;
        if (fl & 1) {
            dx = (float)s16(f, p), dy = (float)s16(f, p + 2);
            p += 4;
        } else {
            dx = (float)(int8_t)u8(f, p), dy = (float)(int8_t)u8(f, p + 1);
            p += 2;
        }
        if (!(fl & 2)) /* matched points: not supported, placed at the origin */
            dx = dy = 0;
        xform m = { 1, 0, 0, 1, dx, dy };
        if (fl & 8) {
            m.a = m.d = (float)s16(f, p) / 16384.0f;
            p += 2;
        } else if (fl & 0x40) {
            m.a = (float)s16(f, p) / 16384.0f, m.d = (float)s16(f, p + 2) / 16384.0f;
            p += 4;
        } else if (fl & 0x80) {
            m.a = (float)s16(f, p) / 16384.0f, m.b = (float)s16(f, p + 2) / 16384.0f;
            m.c = (float)s16(f, p + 4) / 16384.0f, m.d = (float)s16(f, p + 6) / 16384.0f;
            p += 8;
        }
        /* The component's transform, then the composite's. */
        xform u = { t.a * m.a + t.c * m.b, t.b * m.a + t.d * m.b, t.a * m.c + t.c * m.d, t.b * m.c + t.d * m.d,
                    t.a * m.dx + t.c * m.dy + t.dx, t.b * m.dx + t.d * m.dy + t.dy };
        if (!load_glyph(f, (int)sub, u, depth + 1, o))
            return false;
        if (!(fl & 0x20))
            break;
    }
    return true;
}

/* ---- Outlines as PostScript ---- */

typedef struct {
    char *b;
    size_t len, cap;
} pbuf;

static void pput(pbuf *o, const char *fmt, double a, double b, double c, double d, double e, double f, int n)
{
    if (o->len + 128 > o->cap) {
        size_t cap = o->cap ? o->cap * 2 : 1024;
        char *g = bb_realloc(o->b, cap, BB_BYTES);
        if (!g)
            return;
        o->b = g;
        o->cap = cap;
    }
    double v[6] = { a, b, c, d, e, f };
    size_t at = o->len;
    for (int i = 0; i < n; i++)
        at += (size_t)snprintf(o->b + at, o->cap - at, "%d ", (int)lround(v[i]));
    at += (size_t)snprintf(o->b + at, o->cap - at, "%s\n", fmt);
    o->len = at;
}

char *tt_glyph_path(const tt_font *f, int glyph)
{
    toutline o = { 0 };
    xform id = { 1, 0, 0, 1, 0, 0 };
    if (!load_glyph(f, glyph, id, 0, &o)) {
        bb_free(o.pts);
        bb_free(o.ends);
        return NULL;
    }
    pbuf out = { bb_malloc(1024, BB_BYTES), 0, 1024 };
    if (!out.b) {
        bb_free(o.pts);
        bb_free(o.ends);
        return NULL;
    }
    out.b[0] = 0;
    int start = 0;
    for (int c = 0; c < o.ncont; c++) {
        int end = o.ends[c], n = end - start + 1;
        if (n < 2) {
            start = end + 1;
            continue;
        }
        const tpoint *p = o.pts + start;
        /* start at an on-curve point, or between two off-curve ones */
        int first = -1;
        for (int i = 0; i < n && first < 0; i++)
            if (p[i].on)
                first = i;
        float sx, sy;
        if (first >= 0) {
            sx = p[first].x, sy = p[first].y;
        } else {
            first = 0;
            sx = (p[0].x + p[1].x) / 2, sy = (p[0].y + p[1].y) / 2;
        }
        pput(&out, "m", sx, sy, 0, 0, 0, 0, 2);
        float cx = sx, cy = sy; /* the current point */
        bool have_ctl = false;
        float qx = 0, qy = 0;
        for (int k = 1; k <= n; k++) {
            const tpoint *t = &p[(first + k) % n];
            float x = t->x, y = t->y;
            if (t->on) {
                if (have_ctl) {
                    pput(&out, "c", cx + 2.0 / 3 * (qx - cx), cy + 2.0 / 3 * (qy - cy), x + 2.0 / 3 * (qx - x),
                         y + 2.0 / 3 * (qy - y), x, y, 6);
                    have_ctl = false;
                } else {
                    pput(&out, "l", x, y, 0, 0, 0, 0, 2);
                }
                cx = x, cy = y;
            } else if (have_ctl) {
                float mx = (qx + x) / 2, my = (qy + y) / 2;
                pput(&out, "c", cx + 2.0 / 3 * (qx - cx), cy + 2.0 / 3 * (qy - cy), mx + 2.0 / 3 * (qx - mx),
                     my + 2.0 / 3 * (qy - my), mx, my, 6);
                cx = mx, cy = my;
                qx = x, qy = y;
            } else {
                qx = x, qy = y;
                have_ctl = true;
            }
        }
        if (have_ctl)
            pput(&out, "c", cx + 2.0 / 3 * (qx - cx), cy + 2.0 / 3 * (qy - cy), sx + 2.0 / 3 * (qx - sx),
                 sy + 2.0 / 3 * (qy - sy), sx, sy, 6);
        pput(&out, "h", 0, 0, 0, 0, 0, 0, 0);
        start = end + 1;
    }
    bb_free(o.pts);
    bb_free(o.ends);
    return out.b;
}

bool tt_glyph_box(const tt_font *f, int glyph, int box[4])
{
    uint32_t from, to;
    box[0] = box[1] = box[2] = box[3] = 0;
    if (!glyph_range(f, glyph, &from, &to))
        return false;
    for (int i = 0; i < 4; i++)
        box[i] = s16(f, f->glyf + from + 2 + (uint32_t)i * 2);
    return true;
}

void tt_font_box(const tt_font *f, int box[4])
{
    for (int i = 0; i < 4; i++)
        box[i] = s16(f, f->head + 36 + (uint32_t)i * 2);
}

/* ---- Filling ---- */

typedef tt_edge tedge;
typedef tt_edges tedges;

void tt_edges_add(tt_edges *es, float x0, float y0, float x1, float y1)
{
    if (x0 == x1 && y0 == y1)
        return;
    if (es->n == es->cap) {
        es->cap = es->cap ? es->cap * 2 : 128;
        es->e = bb_realloc(es->e, (size_t)es->cap * sizeof *es->e, BB_BYTES);
    }
    es->e[es->n++] = (tt_edge){ x0, y0, x1, y1 };
}

#define add_edge tt_edges_add

/* A cubic curve (PostScript's, already in pixels) as straight edges, in
 * enough pieces that none strays much over a tenth of a pixel from it. */
void tt_edges_cubic(tt_edges *es, float x0, float y0, float x1, float y1, float x2, float y2, float x3, float y3)
{
    float dd = fmaxf(fabsf(x0 - 2 * x1 + x2) + fabsf(y0 - 2 * y1 + y2), fabsf(x1 - 2 * x2 + x3) + fabsf(y1 - 2 * y2 + y3));
    int steps = 1 + (int)sqrtf(dd * 7.5f);
    steps = steps > 48 ? 48 : steps;
    float lx = x0, ly = y0;
    for (int i = 1; i <= steps; i++) {
        float t = (float)i / (float)steps, u = 1 - t;
        float a = u * u * u, b = 3 * u * u * t, c = 3 * u * t * t, d = t * t * t;
        float nx = a * x0 + b * x1 + c * x2 + d * x3, ny = a * y0 + b * y1 + c * y2 + d * y3;
        add_edge(es, lx, ly, nx, ny);
        lx = nx, ly = ny;
    }
}

void tt_edges_free(tt_edges *es)
{
    bb_free(es->e);
    es->e = NULL;
    es->n = es->cap = 0;
}

/* A quadratic curve as straight edges, cut into enough pieces that none
 * strays much over a tenth of a pixel from it. */
static void quad(tedges *es, float scale, float px, float py, float cx, float cy, float x, float y)
{
    float dd = (fabsf(px - 2 * cx + x) + fabsf(py - 2 * cy + y)) * scale;
    int steps = 1 + (int)sqrtf(dd * 2.5f);
    steps = steps > 32 ? 32 : steps;
    float lx = px * scale, ly = -py * scale;
    for (int i = 1; i <= steps; i++) {
        float t = (float)i / (float)steps, a = (1 - t) * (1 - t), b = 2 * (1 - t) * t, d = t * t;
        float nx = (a * px + b * cx + d * x) * scale, ny = -(a * py + b * cy + d * y) * scale;
        add_edge(es, lx, ly, nx, ny);
        lx = nx, ly = ny;
    }
}

/* The contours as straight edges, in pixels with y down. */
static void flatten(const toutline *o, float scale, tedges *es)
{
    int first = 0;
    for (int c = 0; c < o->ncont; c++) {
        int last = o->ends[c], n = last - first + 1;
        const tpoint *pt = o->pts + first;
        first = last + 1;
        if (n < 2)
            continue;
        /* Start on an on-curve point, or between two off-curve ones. */
        int s = 0;
        while (s < n && !pt[s].on)
            s++;
        float sx, sy;
        if (s == n) {
            sx = (pt[0].x + pt[1].x) / 2, sy = (pt[0].y + pt[1].y) / 2;
            s = 1;
        } else {
            sx = pt[s].x, sy = pt[s].y;
            s++;
        }
        float px = sx, py = sy, cx = 0, cy = 0;
        bool ctrl = false;
        for (int k = 0; k < n; k++) {
            const tpoint *q = &pt[(s + k) % n];
            float x = k == n - 1 && q->on ? sx : q->x, y = k == n - 1 && q->on ? sy : q->y;
            if (!q->on) {
                if (ctrl) { /* two control points: an on-curve point between them */
                    float mx = (cx + x) / 2, my = (cy + y) / 2;
                    quad(es, scale, px, py, cx, cy, mx, my);
                    px = mx, py = my;
                }
                cx = x, cy = y;
                ctrl = true;
            } else if (ctrl) {
                quad(es, scale, px, py, cx, cy, x, y);
                px = x, py = y;
                ctrl = false;
            } else {
                add_edge(es, px * scale, -py * scale, x * scale, -y * scale);
                px = x, py = y;
            }
        }
        /* Back to the start. */
        if (ctrl)
            quad(es, scale, px, py, cx, cy, sx, sy);
        else
            add_edge(es, px * scale, -py * scale, sx * scale, -sy * scale);
    }
}

typedef struct {
    float at;
    int dir;
} crossing;

static int cmp_crossing(const void *a, const void *b)
{
    float x = ((const crossing *)a)->at, y = ((const crossing *)b)->at;
    return x < y ? -1 : x > y;
}

/* The crossings of the line v = c + 0.5 (a row's centre, or a column's
 * when vertical), sorted, with each edge's direction. */
static int crossings(const tedges *es, float c, bool vertical, crossing *out)
{
    int n = 0;
    for (int i = 0; i < es->n; i++) {
        const tedge *e = &es->e[i];
        float a0 = vertical ? e->x0 : e->y0, a1 = vertical ? e->x1 : e->y1;
        float b0 = vertical ? e->y0 : e->x0, b1 = vertical ? e->y1 : e->x1;
        if ((a0 <= c && c < a1) || (a1 <= c && c < a0)) {
            out[n].at = b0 + (c - a0) * (b1 - b0) / (a1 - a0);
            out[n].dir = a1 > a0 ? 1 : -1;
            n++;
        }
    }
    qsort(out, (size_t)n, sizeof *out, cmp_crossing);
    return n;
}

bool tt_render(const tt_font *f, int glyph, int ppem, uint8_t **bits, int *w, int *h, int *left, int *top)
{
    *bits = NULL;
    *w = *h = *left = *top = 0;
    toutline o = { 0 };
    xform id = { 1, 0, 0, 1, 0, 0 };
    if (!load_glyph(f, glyph, id, 0, &o) || o.ncont == 0) {
        bb_free(o.pts);
        bb_free(o.ends);
        return false;
    }
    tedges es = { 0 };
    flatten(&o, (float)ppem / (float)f->units_per_em, &es);
    bb_free(o.pts);
    bb_free(o.ends);
    bool ok = tt_edges_fill(&es, bits, w, h, left, top);
    bb_free(es.e);
    return ok;
}

bool tt_edges_fill(const tt_edges *e, uint8_t **bits, int *w, int *h, int *left, int *top)
{
    tt_edges es = *e;
    *bits = NULL;
    *w = *h = *left = *top = 0;
    if (es.n == 0)
        return false;
    float minx = es.e[0].x0, maxx = minx, miny = es.e[0].y0, maxy = miny;
    for (int i = 0; i < es.n; i++) {
        const tedge *e = &es.e[i];
        minx = fminf(minx, fminf(e->x0, e->x1)), maxx = fmaxf(maxx, fmaxf(e->x0, e->x1));
        miny = fminf(miny, fminf(e->y0, e->y1)), maxy = fmaxf(maxy, fmaxf(e->y0, e->y1));
    }
    int c0 = (int)floorf(minx), c1 = (int)ceilf(maxx), r0 = (int)floorf(miny), r1 = (int)ceilf(maxy);
    if (c1 <= c0)
        c1 = c0 + 1;
    if (r1 <= r0)
        r1 = r0 + 1;
    int W = c1 - c0, H = r1 - r0;
    uint8_t *img = bb_malloc((size_t)W * (size_t)H, BB_BYTES);
    memset(img, 0, (size_t)W * (size_t)H);
    crossing *xs = bb_malloc((size_t)es.n * sizeof *xs, BB_BYTES);
    /* Rows: the pixels whose centres are inside; a span between two
     * centres keeps the pixel it is in. */
    for (int r = 0; r < H; r++) {
        int n = crossings(&es, (float)(r0 + r) + 0.5f, false, xs);
        int wind = 0;
        for (int k = 0; k + 1 < n; k++) {
            wind += xs[k].dir;
            if (!wind)
                continue;
            float a = xs[k].at - (float)c0, b = xs[k + 1].at - (float)c0;
            int from = (int)ceilf(a - 0.5f), to = (int)ceilf(b - 0.5f);
            if (from >= to && b > a)
                from = (int)floorf((a + b) / 2), to = from + 1;
            for (int c = from < 0 ? 0 : from; c < to && c < W; c++)
                img[r * W + c] = 1;
        }
    }
    /* Columns: only the spans between two centres (a thin horizontal stroke). */
    for (int c = 0; c < W; c++) {
        int n = crossings(&es, (float)(c0 + c) + 0.5f, true, xs);
        int wind = 0;
        for (int k = 0; k + 1 < n; k++) {
            wind += xs[k].dir;
            if (!wind)
                continue;
            float a = xs[k].at - (float)r0, b = xs[k + 1].at - (float)r0;
            if ((int)ceilf(a - 0.5f) >= (int)ceilf(b - 0.5f) && b > a) {
                int r = (int)floorf((a + b) / 2);
                if (r >= 0 && r < H)
                    img[r * W + c] = 1;
            }
        }
    }
    bb_free(xs);
    *bits = img;
    *w = W, *h = H, *left = c0, *top = r0;
    return true;
}

/* ---- The strike ---- */

static void put16(uint8_t *p, int v)
{
    p[0] = (uint8_t)((unsigned)v >> 8);
    p[1] = (uint8_t)v;
}

bool tt_make_nfnt(const tt_font *f, int ppem, uint8_t **nfnt, uint32_t *len)
{
    enum { N = TT_STRIKE_GLYPHS };
    tt_strike_glyph g[N];
    memset(g, 0, sizeof g);
    float scale = (float)ppem / (float)f->units_per_em;
    for (int c = 0; c < N; c++) {
        int gl = c < 256 ? tt_glyph(f, (uint8_t)c) : 0;
        if (c < 256 && gl == 0)
            continue;
        g[c].present = true;
        g[c].adv = tt_device_advance(f, gl, ppem);
        tt_render(f, gl, ppem, &g[c].bits, &g[c].w, &g[c].h, &g[c].left, &g[c].top);
    }
    bool ok = tt_build_nfnt(g, (int)floorf((float)f->ascender * scale + 0.5f),
                            (int)floorf((float)-f->descender * scale + 0.5f),
                            (int)floorf((float)f->line_gap * scale + 0.5f), nfnt, len);
    for (int c = 0; c < N; c++)
        bb_free(g[c].bits);
    return ok;
}

bool tt_build_nfnt(tt_strike_glyph *g, int ascent, int descent, int leading, uint8_t **nfnt, uint32_t *len)
{
    enum { N = TT_STRIKE_GLYPHS };
    int kern = 0, widmax = 0, total = 0;
    for (int c = 0; c < N; c++) {
        if (!g[c].present)
            continue;
        if (g[c].adv > 255)
            g[c].adv = 255;
        if (g[c].adv < 0)
            g[c].adv = 0;
        if (g[c].bits) {
            if (-g[c].top > ascent)
                ascent = -g[c].top;
            if (g[c].top + g[c].h > descent)
                descent = g[c].top + g[c].h;
            if (g[c].left < kern)
                kern = g[c].left;
            total += g[c].w;
        }
        if (g[c].adv > widmax)
            widmax = g[c].adv;
    }
    int rows = ascent + descent;
    int row_words = (total + 15) / 16;
    if (row_words == 0)
        row_words = 1;
    bool ok = rows > 0 && total < 32768;
    uint32_t image = (uint32_t)row_words * 2u * (uint32_t)rows;
    uint32_t size = 26 + image + (N + 1) * 2 + (N + 1) * 2;
    uint8_t *out = ok ? bb_malloc(size, BB_BYTES) : NULL;
    if (out) {
        memset(out, 0, size);
        uint8_t *img = out + 26, *loc = img + image, *ow = loc + (N + 1) * 2;
        int x = 0, rect = 0;
        for (int c = 0; c < N; c++) {
            put16(loc + c * 2, x);
            if (!g[c].present) {
                put16(ow + c * 2, 0xFFFF);
                continue;
            }
            int off = g[c].left - kern;
            if (off > 255)
                off = 255;
            put16(ow + c * 2, off << 8 | g[c].adv);
            for (int r = 0; r < g[c].h; r++) {
                int y = ascent + g[c].top + r;
                if (y < 0 || y >= rows)
                    continue;
                for (int k = 0; k < g[c].w; k++)
                    if (g[c].bits[r * g[c].w + k]) {
                        int px = x + k;
                        img[(uint32_t)y * (uint32_t)row_words * 2u + (uint32_t)(px >> 3)] |= (uint8_t)(0x80 >> (px & 7));
                    }
            }
            if (g[c].bits && off + g[c].w > rect)
                rect = off + g[c].w;
            x += g[c].w;
        }
        put16(loc + N * 2, x);
        put16(ow + N * 2, 0xFFFF);
        uint32_t owtloc = (uint32_t)(ow - out - 16) / 2;
        put16(out, 0x9000); /* a proportional font */
        put16(out + 2, 0);
        put16(out + 4, 255);
        put16(out + 6, widmax);
        put16(out + 8, kern);
        put16(out + 10, owtloc > 0xFFFF ? (int)(owtloc >> 16) : -descent); /* nDescent, or owTLoc's high word */
        put16(out + 12, rect);
        put16(out + 14, rows);
        put16(out + 16, (int)(owtloc & 0xFFFF));
        put16(out + 18, ascent);
        put16(out + 20, descent);
        put16(out + 22, leading);
        put16(out + 24, row_words);
        *nfnt = out;
        *len = size;
    }
    return out != NULL;
}
