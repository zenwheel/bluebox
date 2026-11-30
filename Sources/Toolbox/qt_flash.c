/*
 * Flash movies (SWF 1 to 5) as QuickTime 4 and 5's Flash media handler
 * played them: a Flash track's one sample is the whole SWF file, its
 * frames follow the movie's time at the SWF's frame rate, and its
 * actions that stop, play or move the main timeline stop, play or move
 * the QuickTime movie (qt_native.c and qt_wired.c pass those on).
 *
 * This file reads the SWF and keeps its timelines.  Every definition is
 * read when the movie opens: shapes and morphs (their styles and edges),
 * bitmaps (JPEG through the host's decoder, the lossless ones through
 * zlib), fonts and their glyphs, static and edit texts, buttons and
 * sprites.  A timeline (the main one, and each sprite's) is the places
 * of its frames' tags; a frame shown runs its control tags (PlaceObject,
 * PlaceObject2, RemoveObject, RemoveObject2) on the timeline's display
 * list and queues its DoActions, run once the frame's placements are
 * done (qt_flash_as.c).  Going back rebuilds a display list from the
 * first frame, keeping the clips that stay, as the Flash Player did.
 * Sprites placed are movie clips with timelines of their own, stepped
 * at the frame rate by qt_flash_tick whether the QuickTime movie plays
 * or not.  Buttons take the mouse (their up, over, down and hit states,
 * their condition actions), and clips their onClipEvent handlers.
 * Drawing is qt_flash_draw.c's, sound qt_flash_sound.c's.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <zlib.h>

#include "bbmem.h"
#include "hostvideo.h"
#include "qt_flash_internal.h"
#include "tb_internal.h"

/* ---- Reading ---- */

typedef struct {
    const uint8_t *p;
    uint32_t at, end;
    int bit;                /* bits of p[at] already read */
} br;

static void align(br *b)
{
    if (b->bit) {
        b->bit = 0;
        b->at++;
    }
}

static uint32_t ub(br *b, int n)
{
    uint32_t v = 0;
    while (n-- > 0) {
        if (b->at >= b->end)
            return v << (n + 1);
        v = v << 1 | ((b->p[b->at] >> (7 - b->bit)) & 1);
        if (++b->bit == 8) {
            b->bit = 0;
            b->at++;
        }
    }
    return v;
}

static int32_t sb(br *b, int n)
{
    if (n <= 0)
        return 0;
    uint32_t v = ub(b, n);
    if (n < 32 && (v & (1u << (n - 1))))
        v |= ~0u << n;
    return (int32_t)v;
}

static uint8_t u8(br *b)
{
    align(b);
    return b->at < b->end ? b->p[b->at++] : 0;
}

static uint16_t u16(br *b)
{
    uint16_t lo = u8(b);
    return (uint16_t)(lo | u8(b) << 8);
}

static uint32_t u32(br *b)
{
    uint32_t lo = u16(b);
    return lo | (uint32_t)u16(b) << 16;
}

static void rect(br *b, float r[4])
{
    align(b);
    int n = (int)ub(b, 5);
    for (int i = 0; i < 4; i++)
        r[i] = (float)sb(b, n);
    align(b);
}

static fl_matrix identity(void) { return (fl_matrix){ 1, 0, 0, 1, 0, 0 }; }

static fl_matrix matrix(br *b)
{
    align(b);
    fl_matrix m = identity();
    if (ub(b, 1)) {
        int n = (int)ub(b, 5);
        m.a = sb(b, n) / 65536.0;
        m.d = sb(b, n) / 65536.0;
    }
    if (ub(b, 1)) {
        int n = (int)ub(b, 5);
        m.b = sb(b, n) / 65536.0;
        m.c = sb(b, n) / 65536.0;
    }
    int n = (int)ub(b, 5);
    m.tx = sb(b, n);
    m.ty = sb(b, n);
    align(b);
    return m;
}

static fl_cxform cx_identity(void) { return (fl_cxform){ { 1, 1, 1, 1 }, { 0, 0, 0, 0 } }; }

static fl_cxform cxform(br *b, bool alpha)
{
    align(b);
    fl_cxform c = cx_identity();
    bool add = ub(b, 1), mul = ub(b, 1);
    int n = (int)ub(b, 4), k = alpha ? 4 : 3;
    if (mul)
        for (int i = 0; i < k; i++)
            c.mul[i] = sb(b, n) / 256.0f;
    if (add)
        for (int i = 0; i < k; i++)
            c.add[i] = (float)sb(b, n);
    align(b);
    return c;
}

static void color(br *b, uint8_t out[4], bool alpha)
{
    out[0] = u8(b);
    out[1] = u8(b);
    out[2] = u8(b);
    out[3] = alpha ? u8(b) : 255;
}

static void cstring(br *b, char *out, size_t n)
{
    align(b);
    size_t k = 0;
    while (b->at < b->end && b->p[b->at]) {
        if (k + 1 < n)
            out[k++] = (char)b->p[b->at];
        b->at++;
    }
    if (b->at < b->end)
        b->at++;
    if (n)
        out[k] = 0;
}

static char *cstring_dup(br *b)
{
    align(b);
    uint32_t s = b->at;
    while (b->at < b->end && b->p[b->at])
        b->at++;
    char *out = bb_strndup((const char *)b->p + s, b->at - s);
    if (b->at < b->end)
        b->at++;
    return out;
}

/* ---- The dictionary ---- */

static void define(qt_flash *f, uint16_t id, uint8_t kind, int32_t index)
{
    if (id >= f->ndict) {
        int n = id + 64;
        fl_char *d = bb_realloc(f->dict, (size_t)n * sizeof *d, BB_TAG(fl_char));
        if (!d)
            return;
        memset(d + f->ndict, 0, (size_t)(n - f->ndict) * sizeof *d);
        f->dict = d;
        f->ndict = n;
    }
    f->dict[id] = (fl_char){ kind, index };
}

static const fl_char *lookup(const qt_flash *f, uint16_t id)
{
    static const fl_char none = { CH_NONE, -1 };
    return id < f->ndict ? &f->dict[id] : &none;
}

/* Room for one more in a growing array (tag: the BB_TAG of its type). */
#define GROW(arr, n, T, tag)                                                           \
    __extension__({                                                                    \
        T *g_ = bb_realloc((arr), (size_t)((n) + 1) * sizeof(T), tag);                 \
        if (g_) {                                                                      \
            (arr) = g_;                                                                \
            memset(&(arr)[(n)], 0, sizeof(T));                                         \
        }                                                                              \
        g_ != NULL;                                                                    \
    })

/* ---- Shapes ---- */

static void gradient(br *b, fl_fill *fs, bool alpha, bool morph)
{
    fs->m = matrix(b);
    if (morph)
        fs->m2 = matrix(b);
    int n = u8(b) & 15;
    fs->nstops = (uint8_t)n;
    for (int i = 0; i < n; i++) {
        fs->stops[i].ratio = u8(b);
        color(b, fs->stops[i].rgba, alpha);
        if (morph) {
            fs->stops2[i].ratio = u8(b);
            color(b, fs->stops2[i].rgba, true);
        }
    }
    if (fs->type == 0x13)
        u16(b); /* the focal point: drawn as a radial one */
}

static bool fill_styles(br *b, fl_styles *st, int shape, bool morph)
{
    int n = u8(b);
    if (n == 0xFF && (shape >= 2 || morph))
        n = u16(b);
    st->fills = n ? bb_calloc((size_t)n, sizeof *st->fills, BB_TAG(fl_fill)) : NULL;
    if (n && !st->fills)
        return false;
    st->nfills = n;
    bool alpha = shape >= 3 || morph;
    for (int i = 0; i < n && b->at < b->end; i++) {
        fl_fill *fs = &st->fills[i];
        fs->type = u8(b);
        if (fs->type == 0) {
            color(b, fs->rgba, alpha);
            if (morph)
                color(b, fs->rgba2, true);
        } else if (fs->type == 0x10 || fs->type == 0x12 || fs->type == 0x13) {
            gradient(b, fs, alpha, morph);
        } else if (fs->type >= 0x40 && fs->type <= 0x43) {
            fs->bitmap = u16(b);
            fs->m = matrix(b);
            if (morph)
                fs->m2 = matrix(b);
        } else {
            return false;
        }
        if (!morph) {
            memcpy(fs->rgba2, fs->rgba, 4);
            fs->m2 = fs->m;
            memcpy(fs->stops2, fs->stops, sizeof fs->stops);
        }
    }
    n = u8(b);
    if (n == 0xFF && (shape >= 2 || morph))
        n = u16(b);
    st->lines = n ? bb_calloc((size_t)n, sizeof *st->lines, BB_TAG(fl_line)) : NULL;
    if (n && !st->lines)
        return false;
    st->nlines = n;
    for (int i = 0; i < n && b->at < b->end; i++) {
        fl_line *ls = &st->lines[i];
        ls->width = u16(b);
        ls->width2 = morph ? u16(b) : ls->width;
        color(b, ls->rgba, alpha);
        if (morph)
            color(b, ls->rgba2, true);
        else
            memcpy(ls->rgba2, ls->rgba, 4);
    }
    return true;
}

static bool add_edge(fl_edge **e, int *n, int *cap, fl_edge x)
{
    if (*n >= *cap) {
        int c = *cap ? *cap * 2 : 32;
        fl_edge *g = bb_realloc(*e, (size_t)c * sizeof *g, BB_TAG(fl_edge));
        if (!g)
            return false;
        *e = g;
        *cap = c;
    }
    (*e)[(*n)++] = x;
    return true;
}

/* Shape records: edges into *e (n of them); with styles (a shape's, not
 * a glyph's or a morph's end), new style sets into s. */
static bool shape_records(br *b, fl_shape *s, int shape, bool with_styles, bool morph, fl_edge **e, int *n)
{
    int cap = *n, fbits = (int)ub(b, 4), lbits = (int)ub(b, 4);
    float x = 0, y = 0;
    uint16_t f0 = 0, f1 = 0, ln = 0;
    uint16_t set = with_styles ? (uint16_t)s->nsets : 1;
    for (int guard = 0; b->at < b->end && guard < 1000000; guard++) {
        if (!ub(b, 1)) {
            uint32_t flags = ub(b, 5);
            if (!flags)
                break;
            if (flags & 1) {
                int nb = (int)ub(b, 5);
                x = (float)sb(b, nb);
                y = (float)sb(b, nb);
            }
            if (flags & 2)
                f0 = (uint16_t)ub(b, fbits);
            if (flags & 4)
                f1 = (uint16_t)ub(b, fbits);
            if (flags & 8)
                ln = (uint16_t)ub(b, lbits);
            if (flags & 16) {
                if (!with_styles || !GROW(s->sets, s->nsets, fl_styles, BB_TAG(fl_styles)))
                    return false;
                if (!fill_styles(b, &s->sets[s->nsets], shape, morph))
                    return false;
                s->nsets++;
                set = (uint16_t)s->nsets;
                f0 = f1 = ln = 0;
                fbits = (int)ub(b, 4);
                lbits = (int)ub(b, 4);
            }
            continue;
        }
        fl_edge ed = { x, y, 0, 0, 0, 0, false, f0, f1, ln, set };
        if (ub(b, 1)) {
            int nb = (int)ub(b, 4) + 2;
            float dx = 0, dy = 0;
            if (ub(b, 1)) {
                dx = (float)sb(b, nb);
                dy = (float)sb(b, nb);
            } else if (ub(b, 1)) {
                dy = (float)sb(b, nb);
            } else {
                dx = (float)sb(b, nb);
            }
            ed.x1 = x + dx;
            ed.y1 = y + dy;
            ed.cx = (x + ed.x1) / 2;
            ed.cy = (y + ed.y1) / 2;
        } else {
            int nb = (int)ub(b, 4) + 2;
            ed.curve = true;
            ed.cx = x + (float)sb(b, nb);
            ed.cy = y + (float)sb(b, nb);
            ed.x1 = ed.cx + (float)sb(b, nb);
            ed.y1 = ed.cy + (float)sb(b, nb);
        }
        x = ed.x1;
        y = ed.y1;
        if (!add_edge(e, n, &cap, ed))
            return false;
    }
    align(b);
    return true;
}

static int32_t new_shape(qt_flash *f)
{
    if (!GROW(f->shapes, f->nshapes, fl_shape, BB_TAG(fl_shape)))
        return -1;
    return f->nshapes++;
}

static void define_shape(qt_flash *f, br *b, int shape)
{
    uint16_t id = u16(b);
    int32_t k = new_shape(f);
    if (k < 0)
        return;
    fl_shape *s = &f->shapes[k];
    rect(b, s->bounds);
    memcpy(s->bounds2, s->bounds, sizeof s->bounds);
    if (!GROW(s->sets, s->nsets, fl_styles, BB_TAG(fl_styles)) || !fill_styles(b, &s->sets[0], shape, false))
        return;
    s->nsets = 1;
    shape_records(b, s, shape, true, false, &s->edges, &s->nedges);
    define(f, id, CH_SHAPE, k);
}

static void define_morph(qt_flash *f, br *b)
{
    uint16_t id = u16(b);
    int32_t k = new_shape(f);
    if (k < 0)
        return;
    fl_shape *s = &f->shapes[k];
    s->morph = true;
    rect(b, s->bounds);
    rect(b, s->bounds2);
    uint32_t off = u32(b);
    uint32_t end_at = b->at + off;
    if (!GROW(s->sets, s->nsets, fl_styles, BB_TAG(fl_styles)) || !fill_styles(b, &s->sets[0], 3, true))
        return;
    s->nsets = 1;
    shape_records(b, s, 3, false, true, &s->edges, &s->nedges);
    br e = { b->p, end_at, b->end, 0 };
    int n2 = 0;
    fl_edge *edges2 = NULL;
    shape_records(&e, s, 3, false, true, &edges2, &n2);
    /* the end's edges paired with the start's, in order */
    if (n2 < s->nedges)
        s->nedges = n2;
    s->edges2 = edges2;
    for (int i = 0; i < s->nedges; i++) {
        s->edges2[i].fill0 = s->edges[i].fill0;
        s->edges2[i].fill1 = s->edges[i].fill1;
        s->edges2[i].line = s->edges[i].line;
        s->edges2[i].set = s->edges[i].set;
        if (s->edges[i].curve || s->edges2[i].curve)
            s->edges[i].curve = s->edges2[i].curve = true;
    }
    define(f, id, CH_MORPH, k);
}

/* ---- Bitmaps ---- */

static int32_t new_bitmap(qt_flash *f, uint16_t id, int w, int h, uint8_t *rgba)
{
    if (!GROW(f->bitmaps, f->nbitmaps, fl_bitmap, BB_TAG(fl_bitmap))) {
        bb_free(rgba);
        return -1;
    }
    f->bitmaps[f->nbitmaps] = (fl_bitmap){ w, h, rgba };
    define(f, id, CH_BITMAP, f->nbitmaps);
    return f->nbitmaps++;
}

/* JPEG data, without the extra end and start markers Flash put first. */
static uint8_t *jpeg(const uint8_t *tables, uint32_t tl, const uint8_t *d, uint32_t n, int *w, int *h)
{
    if (n >= 4 && d[0] == 0xFF && d[1] == 0xD9 && d[2] == 0xFF && d[3] == 0xD8)
        d += 4, n -= 4;
    uint8_t *buf = bb_malloc(tl + n + 4, BB_BYTES);
    if (!buf)
        return NULL;
    uint32_t k = 0;
    if (tables && tl >= 4) {
        if (tables[0] == 0xFF && tables[1] == 0xD9 && tables[2] == 0xFF && tables[3] == 0xD8)
            tables += 4, tl -= 4;
        memcpy(buf, tables, tl);
        k = tl;
        if (k >= 2 && buf[k - 2] == 0xFF && buf[k - 1] == 0xD9)
            k -= 2; /* the tables' end marker */
        if (n >= 2 && d[0] == 0xFF && d[1] == 0xD8)
            d += 2, n -= 2; /* the image's start marker */
    }
    memcpy(buf + k, d, n);
    k += n;
    /* a stray end and start marker inside, as some exporters wrote */
    for (uint32_t i = 2; i + 4 <= k; i++)
        if (buf[i] == 0xFF && buf[i + 1] == 0xD9 && buf[i + 2] == 0xFF && buf[i + 3] == 0xD8) {
            memmove(buf + i, buf + i + 4, k - i - 4);
            k -= 4;
            break;
        }
    uint8_t *host = NULL;
    uint8_t *out = NULL;
    if (hostimage_decode(buf, k, &host, w, h) && host && *w > 0 && *h > 0) {
        size_t sz = (size_t)*w * (size_t)*h * 4;
        out = bb_malloc(sz, BB_BYTES);
        if (out)
            memcpy(out, host, sz);
    }
    if (host)
        bb_host_free(host);
    bb_free(buf);
    return out;
}

static uint8_t *inflate_all(const uint8_t *d, uint32_t n, uLongf want)
{
    uint8_t *out = bb_malloc(want ? want : 1, BB_BYTES);
    if (!out)
        return NULL;
    uLongf got = want;
    int r = uncompress(out, &got, d, n);
    if ((r != Z_OK && r != Z_BUF_ERROR) || got < want) {
        bb_free(out);
        return NULL;
    }
    return out;
}

static void define_bits(qt_flash *f, br *b, int tag, uint32_t len)
{
    uint16_t id = u16(b);
    uint32_t start = b->at, n = len - 2;
    int w = 0, h = 0;
    uint8_t *rgba = NULL;
    if (tag == 6) {
        rgba = jpeg(f->jpeg_tables_len ? f->swf + f->jpeg_tables : NULL, f->jpeg_tables_len, f->swf + start, n, &w, &h);
    } else if (tag == 21) {
        rgba = jpeg(NULL, 0, f->swf + start, n, &w, &h);
    } else if (tag == 35) {
        uint32_t aoff = u32(b);
        if (aoff > n - 4)
            return;
        rgba = jpeg(NULL, 0, f->swf + start + 4, aoff, &w, &h);
        uint8_t *alpha = rgba ? inflate_all(f->swf + start + 4 + aoff, n - 4 - aoff, (uLongf)w * (uLongf)h) : NULL;
        if (alpha) {
            for (size_t i = 0; i < (size_t)w * (size_t)h; i++) {
                uint8_t a = alpha[i];
                rgba[i * 4 + 3] = a;
                /* the colours were premultiplied */
                for (int k = 0; a && a < 255 && k < 3; k++) {
                    int v = rgba[i * 4 + k] * 255 / a;
                    rgba[i * 4 + k] = (uint8_t)(v > 255 ? 255 : v);
                }
            }
            bb_free(alpha);
        }
    }
    if (rgba)
        new_bitmap(f, id, w, h, rgba);
}

static void define_lossless(qt_flash *f, br *b, int tag, uint32_t len)
{
    uint32_t start = b->at;
    uint16_t id = u16(b);
    int format = u8(b), w = u16(b), h = u16(b);
    bool alpha = tag == 36;
    if (w <= 0 || h <= 0 || w > 8192 || h > 8192)
        return;
    int ncolors = format == 3 ? u8(b) + 1 : 0;
    uint32_t zs = b->at, zn = start + len > zs ? start + len - zs : 0;
    int cbytes = alpha ? 4 : 3;
    uint32_t row = format == 3 ? (uint32_t)(w + 3) & ~3u : format == 4 ? (uint32_t)(w * 2 + 3) & ~3u : (uint32_t)w * 4;
    uLongf want = (uLongf)ncolors * (uLongf)cbytes + (uLongf)row * (uLongf)h;
    uint8_t *raw = inflate_all(f->swf + zs, zn, want);
    if (!raw)
        return;
    uint8_t *rgba = bb_malloc((size_t)w * (size_t)h * 4, BB_BYTES);
    if (!rgba) {
        bb_free(raw);
        return;
    }
    const uint8_t *px = raw + ncolors * cbytes;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            uint8_t *o = rgba + ((size_t)y * (size_t)w + (size_t)x) * 4;
            if (format == 3) {
                int i = px[(size_t)y * row + (size_t)x];
                if (i < ncolors) {
                    memcpy(o, raw + i * cbytes, 3);
                    o[3] = alpha ? raw[i * cbytes + 3] : 255;
                } else {
                    memset(o, 0, 4);
                }
            } else if (format == 4) {
                const uint8_t *s = px + (size_t)y * row + (size_t)x * 2;
                uint16_t v = (uint16_t)(s[0] << 8 | s[1]);
                o[0] = (uint8_t)((v >> 10 & 31) * 255 / 31);
                o[1] = (uint8_t)((v >> 5 & 31) * 255 / 31);
                o[2] = (uint8_t)((v & 31) * 255 / 31);
                o[3] = 255;
            } else {
                const uint8_t *s = px + (size_t)y * row + (size_t)x * 4;
                o[0] = s[1], o[1] = s[2], o[2] = s[3];
                o[3] = alpha ? s[0] : 255;
            }
            /* Lossless2's colours were premultiplied */
            if (alpha && o[3] && o[3] < 255)
                for (int k = 0; k < 3; k++) {
                    int v = o[k] * 255 / o[3];
                    o[k] = (uint8_t)(v > 255 ? 255 : v);
                }
        }
    bb_free(raw);
    new_bitmap(f, id, w, h, rgba);
}

/* ---- Fonts and texts ---- */

static fl_font *font_of(qt_flash *f, uint16_t id)
{
    const fl_char *c = lookup(f, id);
    return c->kind == CH_FONT ? &f->fonts[c->index] : NULL;
}

static bool glyph_shapes(qt_flash *f, fl_font *ft, uint32_t base, const uint32_t *offs, int n, uint32_t end)
{
    ft->glyphs = n ? bb_calloc((size_t)n, sizeof *ft->glyphs, BB_TAG(fl_shape)) : NULL;
    if (n && !ft->glyphs)
        return false;
    ft->nglyphs = n;
    for (int i = 0; i < n; i++) {
        fl_shape *g = &ft->glyphs[i];
        if (!GROW(g->sets, g->nsets, fl_styles, BB_TAG(fl_styles)))
            return false;
        g->nsets = 1;
        uint32_t at = base + offs[i];
        if (at >= end)
            continue;
        br gb = { f->swf, at, end, 0 };
        shape_records(&gb, g, 1, false, false, &g->edges, &g->nedges);
        float bx0 = 1e9f, bx1 = -1e9f, by0 = 1e9f, by1 = -1e9f;
        for (int k = 0; k < g->nedges; k++) {
            const fl_edge *e = &g->edges[k];
            float xs[3] = { e->x0, e->cx, e->x1 }, ys[3] = { e->y0, e->cy, e->y1 };
            for (int j = 0; j < 3; j++) {
                bx0 = fminf(bx0, xs[j]), bx1 = fmaxf(bx1, xs[j]);
                by0 = fminf(by0, ys[j]), by1 = fmaxf(by1, ys[j]);
            }
        }
        float bb[4] = { bx0, bx1, by0, by1 };
        memcpy(g->bounds, bb, sizeof bb);
        memcpy(g->bounds2, bb, sizeof bb);
    }
    return true;
}

static void define_font(qt_flash *f, br *b, uint32_t len)
{
    uint32_t start = b->at;
    uint16_t id = u16(b);
    if (!GROW(f->fonts, f->nfonts, fl_font, BB_TAG(fl_font)))
        return;
    fl_font *ft = &f->fonts[f->nfonts];
    uint32_t base = b->at, first = u16(b);
    int n = (int)(first / 2);
    uint32_t *offs = bb_calloc((size_t)(n ? n : 1), sizeof *offs, BB_BYTES);
    if (!offs)
        return;
    offs[0] = first;
    for (int i = 1; i < n; i++)
        offs[i] = u16(b);
    glyph_shapes(f, ft, base, offs, n, start + len);
    bb_free(offs);
    define(f, id, CH_FONT, f->nfonts++);
}

static void define_font_info(qt_flash *f, br *b, uint32_t len, bool v2)
{
    uint32_t start = b->at;
    fl_font *ft = font_of(f, u16(b));
    if (!ft)
        return;
    int nl = u8(b);
    snprintf(ft->name, sizeof ft->name, "%.*s", nl, (const char *)f->swf + b->at);
    b->at += (uint32_t)nl;
    ft->flags = u8(b);
    if (v2)
        u8(b);
    bool wide = ft->flags & 1;
    bb_free(ft->codes);
    ft->codes = bb_calloc((size_t)(ft->nglyphs ? ft->nglyphs : 1), 2, BB_BYTES);
    for (int i = 0; ft->codes && i < ft->nglyphs && b->at < start + len; i++)
        ft->codes[i] = wide ? u16(b) : u8(b);
}

static void define_font2(qt_flash *f, br *b, uint32_t len)
{
    uint32_t start = b->at;
    uint16_t id = u16(b);
    if (!GROW(f->fonts, f->nfonts, fl_font, BB_TAG(fl_font)))
        return;
    fl_font *ft = &f->fonts[f->nfonts];
    uint8_t flags = u8(b);
    u8(b); /* language */
    int nl = u8(b);
    snprintf(ft->name, sizeof ft->name, "%.*s", nl, (const char *)f->swf + b->at);
    b->at += (uint32_t)nl;
    ft->flags = flags;
    int n = u16(b);
    bool wide_off = flags & 0x08, wide_codes = flags & 0x04;
    uint32_t base = b->at;
    uint32_t *offs = bb_calloc((size_t)n + 1, sizeof *offs, BB_BYTES);
    if (!offs)
        return;
    for (int i = 0; i <= n; i++)
        offs[i] = wide_off ? u32(b) : u16(b);
    glyph_shapes(f, ft, base, offs, n, start + len);
    b->at = base + offs[n];
    b->bit = 0;
    bb_free(offs);
    ft->codes = bb_calloc((size_t)(n ? n : 1), 2, BB_BYTES);
    for (int i = 0; ft->codes && i < n; i++)
        ft->codes[i] = wide_codes ? u16(b) : u8(b);
    if ((flags & 0x80) && b->at < start + len) {
        ft->ascent = (int16_t)u16(b);
        ft->descent = (int16_t)u16(b);
        ft->leading = (int16_t)u16(b);
        ft->advance = bb_calloc((size_t)(n ? n : 1), 2, BB_BYTES);
        for (int i = 0; ft->advance && i < n; i++)
            ft->advance[i] = (int16_t)u16(b);
    }
    define(f, id, CH_FONT, f->nfonts++);
}

static void define_text(qt_flash *f, br *b, uint32_t len, bool alpha)
{
    uint32_t end = b->at + len;
    uint16_t id = u16(b);
    if (!GROW(f->texts, f->ntexts, fl_text, BB_TAG(fl_text)))
        return;
    fl_text *t = &f->texts[f->ntexts];
    rect(b, t->bounds);
    t->m = matrix(b);
    int gbits = u8(b), abits = u8(b);
    uint16_t font = 0, height = 0;
    uint8_t rgba[4] = { 0, 0, 0, 255 };
    float x = 0, y = 0;
    int cap = 0;
    while (b->at < end) {
        int first = u8(b);
        if (!first)
            break;
        if (first & 0x80) {
            if (first & 0x08)
                font = u16(b);
            if (first & 0x04)
                color(b, rgba, alpha);
            if (first & 0x01)
                x = (int16_t)u16(b);
            if (first & 0x02)
                y = (int16_t)u16(b);
            if (first & 0x08)
                height = u16(b);
            continue;
        }
        int n = first & 0x7F;
        for (int i = 0; i < n; i++) {
            uint16_t index = (uint16_t)ub(b, gbits);
            int32_t adv = sb(b, abits);
            if (t->nglyphs >= cap) {
                cap = cap ? cap * 2 : 16;
                fl_glyph *g = bb_realloc(t->glyphs, (size_t)cap * sizeof *g, BB_TAG(fl_glyph));
                if (!g)
                    return;
                t->glyphs = g;
            }
            fl_glyph *g = &t->glyphs[t->nglyphs++];
            *g = (fl_glyph){ font, index, height, x, y, { rgba[0], rgba[1], rgba[2], rgba[3] } };
            x += (float)adv;
        }
        align(b);
    }
    define(f, id, CH_TEXT, f->ntexts++);
}

static void define_edit(qt_flash *f, br *b)
{
    uint16_t id = u16(b);
    if (!GROW(f->edits, f->nedits, fl_edit, BB_TAG(fl_edit)))
        return;
    fl_edit *e = &f->edits[f->nedits];
    rect(b, e->bounds);
    uint8_t f1 = u8(b), f2 = u8(b);
    e->flags = (uint16_t)(f1 << 8 | f2);
    e->rgba[3] = 255;
    e->height = 240;
    if (e->flags & ET_HAS_FONT) {
        e->font = u16(b);
        e->height = u16(b);
    }
    if (e->flags & ET_HAS_COLOR)
        color(b, e->rgba, true);
    if (e->flags & ET_HAS_MAX)
        e->maxlen = u16(b);
    if (e->flags & ET_HAS_LAYOUT) {
        e->align = u8(b);
        e->lmargin = u16(b);
        e->rmargin = u16(b);
        e->indent = u16(b);
        e->leading = (int16_t)u16(b);
    }
    e->var = cstring_dup(b);
    e->text = (e->flags & ET_HAS_TEXT) ? cstring_dup(b) : bb_strdup("");
    define(f, id, CH_EDIT, f->nedits++);
}

/* ---- Buttons ---- */

static bool button_records(br *b, fl_button *bt, bool v2)
{
    int cap = 0;
    while (b->at < b->end) {
        uint8_t flags = u8(b);
        if (!flags)
            break;
        fl_brec r;
        r.states = flags & 15;
        r.id = u16(b);
        r.depth = u16(b);
        r.m = matrix(b);
        r.cx = v2 ? cxform(b, true) : cx_identity();
        if (bt->nrecs >= cap) {
            cap = cap ? cap * 2 : 8;
            fl_brec *g = bb_realloc(bt->recs, (size_t)cap * sizeof *g, BB_TAG(fl_brec));
            if (!g)
                return false;
            bt->recs = g;
        }
        bt->recs[bt->nrecs++] = r;
    }
    return true;
}

/* An action list's length: up to and with its 0. */
static uint32_t actions_len(const uint8_t *p, uint32_t at, uint32_t end)
{
    uint32_t s = at;
    while (at < end && p[at]) {
        if (p[at] & 0x80) {
            if (at + 3 > end)
                return end - s;
            at += 3 + (uint32_t)(p[at + 1] | p[at + 2] << 8);
        } else {
            at++;
        }
    }
    return (at < end ? at + 1 : end) - s;
}

static bool add_bact(fl_button *bt, uint32_t cond, uint32_t off, uint32_t len)
{
    fl_bact *g = bb_realloc(bt->acts, (size_t)(bt->nacts + 1) * sizeof *g, BB_TAG(fl_bact));
    if (!g)
        return false;
    bt->acts = g;
    bt->acts[bt->nacts++] = (fl_bact){ cond, off, len };
    return true;
}

static void define_button(qt_flash *f, br *b, uint32_t len, bool v2)
{
    uint32_t end = b->at + len;
    uint16_t id = u16(b);
    if (!GROW(f->buttons, f->nbuttons, fl_button, BB_TAG(fl_button)))
        return;
    fl_button *bt = &f->buttons[f->nbuttons];
    bt->cx = cx_identity();
    br rb = *b;
    rb.end = end;
    if (!v2) {
        button_records(&rb, bt, false);
        add_bact(bt, BC_OVER_DOWN_TO_OVER_UP, rb.at, actions_len(f->swf, rb.at, end));
    } else {
        bt->menu = u8(&rb) & 1;
        uint32_t aoff_at = rb.at;
        uint16_t aoff = u16(&rb);
        button_records(&rb, bt, true);
        if (aoff) {
            uint32_t at = aoff_at + aoff;
            while (at + 4 <= end) {
                uint16_t size = (uint16_t)(f->swf[at] | f->swf[at + 1] << 8);
                uint8_t c1 = f->swf[at + 2], c2 = f->swf[at + 3];
                uint32_t cond = c1 | (uint32_t)(c2 & 1) << 8 | (uint32_t)(c2 >> 1) << 9;
                uint32_t code = at + 4, stop = size ? at + size : end;
                if (stop > end)
                    stop = end;
                add_bact(bt, cond, code, actions_len(f->swf, code, stop));
                if (!size)
                    break;
                at += size;
            }
        }
    }
    define(f, id, CH_BUTTON, f->nbuttons++);
}

/* ---- Timelines ---- */

static int new_timeline(qt_flash *f)
{
    if (!GROW(f->tls, f->ntls, fl_timeline, BB_TAG(fl_timeline)))
        return -1;
    return f->ntls++;
}

/* The tags from at to end, as a timeline's: its frames' places and labels,
 * the definitions among them read (the main timeline's). */
static void read_definition(qt_flash *f, br *b, int tag, uint32_t len);

static void read_timeline(qt_flash *f, int k, uint32_t at, uint32_t end, int declared, bool defs)
{
    int cap = declared > 0 ? declared + 1 : 16;
    uint32_t *offs = bb_calloc((size_t)cap, sizeof *offs, BB_BYTES);
    if (!offs)
        return;
    int frames = 0;
    offs[0] = at;
    while (at + 2 <= end) {
        uint16_t h = (uint16_t)(f->swf[at] | f->swf[at + 1] << 8);
        at += 2;
        uint32_t code = h >> 6, len = h & 63;
        if (len == 63) {
            if (at + 4 > end)
                break;
            len = (uint32_t)f->swf[at] | (uint32_t)f->swf[at + 1] << 8 | (uint32_t)f->swf[at + 2] << 16 |
                  (uint32_t)f->swf[at + 3] << 24;
            at += 4;
        }
        if (len > end - at)
            len = end - at;
        if (code == 0)
            break;
        if (code == 1) {
            frames++;
            if (frames + 1 > cap) {
                cap *= 2;
                uint32_t *g = bb_realloc(offs, (size_t)cap * sizeof *g, BB_BYTES);
                if (!g)
                    break;
                offs = g;
            }
            offs[frames] = at + len;
        } else if (code == 43) {
            fl_timeline *tl = &f->tls[k];
            fl_label *g = bb_realloc(tl->labels, (size_t)(tl->nlabels + 1) * sizeof *g, BB_TAG(fl_label));
            if (g) {
                tl->labels = g;
                snprintf(g[tl->nlabels].name, sizeof g[0].name, "%.*s", (int)strnlen((const char *)f->swf + at, len),
                         (const char *)f->swf + at);
                g[tl->nlabels++].frame = frames + 1;
            }
        } else if (code == 18 || code == 45) {
            fls_stream_head(f, k, at, len);
        } else if (code == 19) {
            fls_stream_block(f, k, frames + 1, at, len);
        } else if (defs) {
            br b = { f->swf, at, at + len, 0 };
            read_definition(f, &b, (int)code, len);
        }
        at += len;
    }
    fl_timeline *tl = &f->tls[k];
    tl->frame_off = offs;
    tl->nframes = frames > 0 ? frames : 1;
    tl->end = end;
}

static void read_definition(qt_flash *f, br *b, int tag, uint32_t len)
{
    switch (tag) {
    case 2: define_shape(f, b, 1); break;
    case 22: define_shape(f, b, 2); break;
    case 32: define_shape(f, b, 3); break;
    case 46: define_morph(f, b); break;
    case 6:
    case 21:
    case 35: define_bits(f, b, tag, len); break;
    case 8:
        f->jpeg_tables = b->at;
        f->jpeg_tables_len = len;
        break;
    case 20:
    case 36: define_lossless(f, b, tag, len); break;
    case 10: define_font(f, b, len); break;
    case 13: define_font_info(f, b, len, false); break;
    case 62: define_font_info(f, b, len, true); break;
    case 48: define_font2(f, b, len); break;
    case 11: define_text(f, b, len, false); break;
    case 33: define_text(f, b, len, true); break;
    case 37: define_edit(f, b); break;
    case 7: define_button(f, b, len, false); break;
    case 34: define_button(f, b, len, true); break;
    case 23: { /* DefineButtonCxform */
        const fl_char *c = lookup(f, u16(b));
        if (c->kind == CH_BUTTON)
            f->buttons[c->index].cx = cxform(b, false);
        break;
    }
    case 9: color(b, f->bg, false); break;
    case 39: { /* DefineSprite */
        uint16_t id = u16(b);
        int frames = u16(b);
        int k = new_timeline(f);
        if (k < 0)
            break;
        read_timeline(f, k, b->at, b->at + len - 4, frames, false);
        define(f, id, CH_SPRITE, k);
        break;
    }
    case 56: { /* ExportAssets: names for attachMovie */
        int n = u16(b);
        for (int i = 0; i < n && b->at < b->end; i++) {
            uint16_t id = u16(b);
            fl_label *g = bb_realloc(f->exports, (size_t)(f->nexports + 1) * sizeof *g, BB_TAG(fl_label));
            if (!g)
                break;
            f->exports = g;
            cstring(b, g[f->nexports].name, sizeof g[0].name);
            g[f->nexports++].frame = id;
        }
        break;
    }
    case 14: { /* DefineSound */
        int32_t k = fls_define(f, b->at, len);
        if (k >= 0)
            define(f, f->sounds[k].id, CH_SOUND, k);
        break;
    }
    case 17: { /* DefineButtonSound: the button's four transitions' sounds */
        const fl_char *c = lookup(f, u16(b));
        if (c->kind == CH_BUTTON && len > 2) {
            f->buttons[c->index].snd_at = b->at;
            f->buttons[c->index].snd_len = len - 2;
        }
        break;
    }
    default: break;
    }
}

int fl_frame_of_label(qt_flash *f, int tl, const char *label)
{
    if (tl < 0 || tl >= f->ntls || !label)
        return 0;
    for (int i = 0; i < f->tls[tl].nlabels; i++)
        if (!strcasecmp(f->tls[tl].labels[i].name, label))
            return f->tls[tl].labels[i].frame;
    return 0;
}

/* ---- Clips and their display lists ---- */

static int32_t new_clip(qt_flash *f, int32_t parent, uint16_t id, int tl)
{
    int32_t k = -1;
    for (int i = 0; i < f->nclips; i++)
        if (!f->clips[i].used) {
            k = i;
            break;
        }
    if (k < 0) {
        if (!GROW(f->clips, f->nclips, fl_clip, BB_TAG(fl_clip)))
            return -1;
        k = f->nclips++;
    }
    fl_clip *c = &f->clips[k];
    memset(c, 0, sizeof *c);
    c->used = true;
    c->gen = ++f->next_gen;
    c->parent = parent;
    c->id = id;
    c->tl = tl;
    c->playing = true;
    c->vars = fla_new_object(f, f->proto_clip);
    return k;
}

fl_place *fl_place_at(qt_flash *f, int32_t clip, int32_t depth)
{
    if (clip < 0 || clip >= f->nclips || !f->clips[clip].used)
        return NULL;
    fl_clip *c = &f->clips[clip];
    for (int i = 0; i < c->ndl; i++)
        if (c->dl[i].depth == depth)
            return &c->dl[i];
    return NULL;
}

fl_place *fl_place_of_clip(qt_flash *f, int32_t clip)
{
    if (clip < 0 || clip >= f->nclips || !f->clips[clip].used || f->clips[clip].parent < 0)
        return NULL;
    fl_clip *p = &f->clips[f->clips[clip].parent];
    for (int i = 0; i < p->ndl; i++)
        if (p->dl[i].clip == clip)
            return &p->dl[i];
    return NULL;
}

int32_t fl_child_named(qt_flash *f, int32_t clip, const char *name)
{
    if (clip < 0 || clip >= f->nclips || !f->clips[clip].used)
        return -1;
    fl_clip *c = &f->clips[clip];
    for (int i = 0; i < c->ndl; i++)
        if (c->dl[i].clip >= 0 && !strcasecmp(c->dl[i].name, name))
            return c->dl[i].clip;
    return -1;
}

static void free_place(fl_place *p)
{
    bb_free(p->text);
    p->text = NULL;
}

/* A clip gone: its children first, its unload event. */
static void drop_clip(qt_flash *f, int32_t k)
{
    if (k < 0 || k >= f->nclips || !f->clips[k].used)
        return;
    fl_clip *c = &f->clips[k];
    for (int i = 0; i < c->ndl; i++) {
        drop_clip(f, c->dl[i].clip);
        free_place(&c->dl[i]);
    }
    c = &f->clips[k];
    bb_free(c->dl);
    c->dl = NULL;
    c->ndl = c->capdl = 0;
    c->used = false;
    if (f->drag == k)
        f->drag = -1;
}

static void remove_at(qt_flash *f, int32_t clip, int i)
{
    fl_clip *c = &f->clips[clip];
    fl_place p = c->dl[i];
    memmove(&c->dl[i], &c->dl[i + 1], (size_t)(c->ndl - i - 1) * sizeof *c->dl);
    c->ndl--;
    if (p.clip >= 0) {
        /* its unload handler runs on the timeline it was on, the clip gone */
        for (int k = 0; k < p.nacts; k++)
            if (f->cacts[p.first + k].events & CE_UNLOAD)
                fl_queue(f, clip, f->cacts[p.first + k].off, f->cacts[p.first + k].len);
        drop_clip(f, p.clip);
    }
    free_place(&p);
    f->changed = true;
}

static fl_place *insert_at(qt_flash *f, int32_t clip, int32_t depth)
{
    fl_clip *c = &f->clips[clip];
    if (c->ndl >= c->capdl) {
        int cap = c->capdl ? c->capdl * 2 : 8;
        fl_place *g = bb_realloc(c->dl, (size_t)cap * sizeof *g, BB_TAG(fl_place));
        if (!g)
            return NULL;
        c->dl = g;
        c->capdl = cap;
    }
    int i = 0;
    while (i < c->ndl && c->dl[i].depth < depth)
        i++;
    memmove(&c->dl[i + 1], &c->dl[i], (size_t)(c->ndl - i) * sizeof *c->dl);
    c->ndl++;
    fl_place *p = &c->dl[i];
    memset(p, 0, sizeof *p);
    p->depth = depth;
    p->m = identity();
    p->cx = cx_identity();
    p->clip = -1;
    p->visible = true;
    f->changed = true;
    return p;
}

/* What a new place of a character starts with: a sprite's clip (its
 * first frame), an edit text's text. */
static void start_place(qt_flash *f, int32_t clip, fl_place *p)
{
    const fl_char *ch = lookup(f, p->id);
    int32_t depth = p->depth;
    if (ch->kind == CH_SPRITE) {
        int32_t k = new_clip(f, clip, p->id, ch->index);
        p = fl_place_at(f, clip, depth);
        if (!p || k < 0)
            return;
        p->clip = k;
        snprintf(f->clips[k].name, sizeof f->clips[k].name, "%s", p->name);
        fl_clip_goto(f, k, 1, true);
        p = fl_place_at(f, clip, depth);
        if (!p)
            return;
        for (int i = 0; i < p->nacts; i++)
            if (f->cacts[p->first + i].events & CE_LOAD)
                fl_queue(f, k, f->cacts[p->first + i].off, f->cacts[p->first + i].len);
    } else if (ch->kind == CH_EDIT) {
        bb_free(p->text);
        p->text = bb_strdup(f->edits[ch->index].text);
    }
}

/* PlaceObject and PlaceObject2 on a clip's display list; kept, the places
 * a rebuild took off, to keep the clips that stay. */
typedef struct {
    fl_place *p;
    int n;
} kept_list;

static fl_place *take_kept(kept_list *kept, int32_t depth, uint16_t id)
{
    for (int i = 0; kept && i < kept->n; i++)
        if (kept->p[i].depth == depth && kept->p[i].id == id) {
            fl_place *p = &kept->p[i];
            p->depth = INT32_MIN; /* taken */
            return p;
        }
    return NULL;
}

static void place_object(qt_flash *f, int32_t clip, br *b, uint32_t end, int tag, kept_list *kept)
{
    if (tag == 4) {
        uint16_t id = u16(b);
        int32_t depth = (int32_t)u16(b) - 16384;
        fl_matrix m = matrix(b);
        fl_cxform cx = b->at < end ? cxform(b, false) : cx_identity();
        fl_clip *c = &f->clips[clip];
        for (int i = 0; i < c->ndl; i++)
            if (c->dl[i].depth == depth) {
                remove_at(f, clip, i);
                break;
            }
        fl_place *p = insert_at(f, clip, depth);
        if (!p)
            return;
        p->id = id;
        p->m = m;
        p->cx = cx;
        start_place(f, clip, p);
        return;
    }
    uint8_t flags = u8(b);
    int32_t depth = (int32_t)u16(b) - 16384;
    bool move = flags & 0x01, has_char = flags & 0x02;
    uint16_t id = has_char ? u16(b) : 0;
    fl_matrix m = (flags & 0x04) ? matrix(b) : identity();
    fl_cxform cx = (flags & 0x08) ? cxform(b, true) : cx_identity();
    uint16_t ratio = (flags & 0x10) ? u16(b) : 0;
    char name[48] = "";
    if (flags & 0x20)
        cstring(b, name, sizeof name);
    int32_t clip_depth = (flags & 0x40) ? (int32_t)u16(b) - 16384 : 0;
    int first = f->ncacts, nacts = 0;
    if (flags & 0x80) {
        bool v6 = f->version >= 6;
        u16(b);
        if (v6)
            u32(b);
        else
            u16(b);
        while (b->at < end) {
            uint32_t ev = v6 ? u32(b) : u16(b);
            if (!ev)
                break;
            uint32_t size = u32(b);
            uint32_t code = b->at;
            if (v6 && (ev & 0x20000))
                code++; /* the key's code */
            /* the flags as read: the first byte's bits, then the second's */
            uint32_t events = (ev & 0xFF) | (ev & 0xFF00);
            fl_clipact *g = bb_realloc(f->cacts, (size_t)(f->ncacts + 1) * sizeof *g, BB_TAG(fl_clipact));
            if (!g)
                break;
            f->cacts = g;
            f->cacts[f->ncacts++] = (fl_clipact){ events, code, size - (code - b->at) };
            nacts++;
            b->at += size;
        }
    }
    fl_place *p = fl_place_at(f, clip, depth);
    if (move && p) {
        if (has_char && id != p->id) {
            /* another character in its place, its properties kept */
            if (p->clip >= 0) {
                drop_clip(f, p->clip);
                p = fl_place_at(f, clip, depth);
                p->clip = -1;
            }
            p->id = id;
            start_place(f, clip, p);
            p = fl_place_at(f, clip, depth);
            if (!p)
                return;
        }
        if (!p->scripted) {
            if (flags & 0x04)
                p->m = m;
            if (flags & 0x08)
                p->cx = cx;
        }
        if (flags & 0x10)
            p->ratio = ratio;
        if (flags & 0x20) {
            snprintf(p->name, sizeof p->name, "%s", name);
            if (p->clip >= 0)
                snprintf(f->clips[p->clip].name, sizeof f->clips[0].name, "%s", name);
        }
        if (flags & 0x40)
            p->clip_depth = clip_depth;
        f->changed = true;
        return;
    }
    if (!has_char)
        return;
    fl_place *old = take_kept(kept, depth, id);
    if (p)
        remove_at(f, clip, (int)(p - f->clips[clip].dl));
    p = insert_at(f, clip, depth);
    if (!p)
        return;
    p->id = id;
    p->m = m;
    p->cx = cx;
    p->ratio = ratio;
    p->clip_depth = clip_depth;
    snprintf(p->name, sizeof p->name, "%s", name);
    p->first = first;
    p->nacts = nacts;
    if (old) {
        /* the same character at the same depth: the clip stays as it is */
        p->clip = old->clip;
        p->text = old->text;
        p->scripted = old->scripted;
        p->visible = old->visible;
        if (old->scripted) {
            p->m = old->m;
            p->cx = old->cx;
        }
        old->clip = -1;
        old->text = NULL;
        if (p->clip >= 0 && f->clips[p->clip].used)
            f->clips[p->clip].parent = clip;
        return;
    }
    start_place(f, clip, p);
}

static void remove_object(qt_flash *f, int32_t clip, int32_t depth)
{
    fl_clip *c = &f->clips[clip];
    for (int i = 0; i < c->ndl; i++)
        if (c->dl[i].depth == depth) {
            remove_at(f, clip, i);
            return;
        }
}

/* A frame's control tags on a clip's display list, its actions queued. */
static void frame_tags(qt_flash *f, int32_t clip, int frame, bool actions, kept_list *kept)
{
    fl_clip *c = &f->clips[clip];
    const fl_timeline *tl = &f->tls[c->tl];
    if (frame < 1 || frame > tl->nframes || !tl->frame_off)
        return;
    uint32_t at = tl->frame_off[frame - 1], end = tl->end;
    while (at + 2 <= end) {
        uint16_t h = (uint16_t)(f->swf[at] | f->swf[at + 1] << 8);
        at += 2;
        uint32_t code = h >> 6, len = h & 63;
        if (len == 63) {
            if (at + 4 > end)
                return;
            len = (uint32_t)f->swf[at] | (uint32_t)f->swf[at + 1] << 8 | (uint32_t)f->swf[at + 2] << 16 |
                  (uint32_t)f->swf[at + 3] << 24;
            at += 4;
        }
        if (len > end - at)
            len = end - at;
        if (code == 0 || code == 1)
            return;
        br b = { f->swf, at, at + len, 0 };
        if (code == 4 || code == 26)
            place_object(f, clip, &b, at + len, (int)code, kept);
        else if (code == 5) {
            u16(&b);
            remove_object(f, clip, (int32_t)u16(&b) - 16384);
        } else if (code == 28)
            remove_object(f, clip, (int32_t)u16(&b) - 16384);
        else if (code == 12 && actions)
            fl_queue(f, clip, at, len);
        else if (code == 15 && actions)
            fls_start_tag(f, clip, at, len);
        else if (code == 19 && actions)
            fls_stream_frame(f, clip, frame);
        if (!f->clips[clip].used)
            return;
        at += len;
    }
}

void fl_clip_goto(qt_flash *f, int32_t clip, int frame, bool play)
{
    if (clip < 0 || clip >= f->nclips || !f->clips[clip].used)
        return;
    fl_clip *c = &f->clips[clip];
    int n = f->tls[c->tl].nframes;
    if (frame < 1)
        frame = 1;
    if (frame > n)
        frame = n;
    c->playing = play;
    if (frame == c->frame)
        return;
    if (frame > c->frame) {
        for (int k = c->frame + 1; k <= frame && f->clips[clip].used; k++) {
            if (clip == 0)
                f->snd_frame = k;
            frame_tags(f, clip, k, k == frame, NULL);
        }
    } else {
        /* back: the timeline's places taken off and the frames from the
         * first done again, the clips of the same characters kept */
        kept_list kept = { NULL, 0 };
        c = &f->clips[clip];
        int keep = 0;
        for (int i = 0; i < c->ndl; i++)
            if (c->dl[i].depth < 0)
                keep++;
        if (keep)
            kept.p = bb_calloc((size_t)keep, sizeof *kept.p, BB_TAG(fl_place));
        for (int i = 0; i < c->ndl;) {
            if (c->dl[i].depth < 0) {
                if (kept.p)
                    kept.p[kept.n++] = c->dl[i];
                memmove(&c->dl[i], &c->dl[i + 1], (size_t)(c->ndl - i - 1) * sizeof *c->dl);
                c->ndl--;
            } else {
                i++;
            }
        }
        for (int k = 1; k <= frame && f->clips[clip].used; k++) {
            if (clip == 0)
                f->snd_frame = k;
            frame_tags(f, clip, k, k == frame, &kept);
        }
        for (int i = 0; i < kept.n; i++) {
            if (kept.p[i].clip >= 0)
                drop_clip(f, kept.p[i].clip);
            free_place(&kept.p[i]);
        }
        bb_free(kept.p);
        f->changed = true;
    }
    if (f->clips[clip].used)
        f->clips[clip].frame = frame;
    if (clip == 0)
        f->snd_frame = 0;
    f->changed = true;
}

int32_t fl_duplicate(qt_flash *f, int32_t clip, const char *name, int32_t depth)
{
    fl_place *src = fl_place_of_clip(f, clip);
    if (!src)
        return -1;
    int32_t parent = f->clips[clip].parent;
    fl_place copy = *src;
    fl_place *old = fl_place_at(f, parent, depth);
    if (old)
        remove_at(f, parent, (int)(old - f->clips[parent].dl));
    fl_place *p = insert_at(f, parent, depth);
    if (!p)
        return -1;
    p->id = copy.id;
    p->m = copy.m;
    p->cx = copy.cx;
    p->visible = copy.visible;
    p->first = copy.first;
    p->nacts = copy.nacts;
    p->scripted = true;
    snprintf(p->name, sizeof p->name, "%s", name);
    start_place(f, parent, p);
    p = fl_place_at(f, parent, depth);
    return p ? p->clip : -1;
}

int32_t fl_attach(qt_flash *f, int32_t clip, const char *link, const char *name, int32_t depth)
{
    if (clip < 0 || clip >= f->nclips || !f->clips[clip].used)
        return -1;
    uint16_t id = 0;
    for (int i = 0; i < f->nexports; i++)
        if (!strcasecmp(f->exports[i].name, link))
            id = (uint16_t)f->exports[i].frame;
    if (!id || lookup(f, id)->kind != CH_SPRITE)
        return -1;
    fl_place *old = fl_place_at(f, clip, depth);
    if (old)
        remove_at(f, clip, (int)(old - f->clips[clip].dl));
    fl_place *p = insert_at(f, clip, depth);
    if (!p)
        return -1;
    p->id = id;
    p->scripted = true;
    snprintf(p->name, sizeof p->name, "%s", name);
    start_place(f, clip, p);
    p = fl_place_at(f, clip, depth);
    return p ? p->clip : -1;
}

void fl_remove_clip(qt_flash *f, int32_t clip)
{
    fl_place *p = fl_place_of_clip(f, clip);
    if (!p || p->depth < 0)
        return; /* only the clips a script made */
    int32_t parent = f->clips[clip].parent;
    remove_at(f, parent, (int)(p - f->clips[parent].dl));
}

/* ---- Matrices ---- */

fl_matrix fl_mul(fl_matrix a, fl_matrix b)
{
    /* a after b */
    return (fl_matrix){ a.a * b.a + a.c * b.b, a.b * b.a + a.d * b.b, a.a * b.c + a.c * b.d,
                        a.b * b.c + a.d * b.d, a.a * b.tx + a.c * b.ty + a.tx, a.b * b.tx + a.d * b.ty + a.ty };
}

fl_matrix fl_invert(fl_matrix m)
{
    double det = m.a * m.d - m.b * m.c;
    if (fabs(det) < 1e-12)
        return (fl_matrix){ 0, 0, 0, 0, 0, 0 };
    fl_matrix r = { m.d / det, -m.b / det, -m.c / det, m.a / det, 0, 0 };
    r.tx = -(r.a * m.tx + r.c * m.ty);
    r.ty = -(r.b * m.tx + r.d * m.ty);
    return r;
}

/* A clip's matrix to the stage. */
fl_matrix fl_clip_world(qt_flash *f, int32_t clip)
{
    fl_matrix m = identity();
    for (int guard = 0; clip >= 0 && guard < 64; guard++) {
        fl_place *p = fl_place_of_clip(f, clip);
        if (!p)
            break;
        m = fl_mul(p->m, m);
        clip = f->clips[clip].parent;
    }
    return m;
}

static void grow_box(float out[4], const float b[4], fl_matrix m)
{
    for (int k = 0; k < 4; k++) {
        double x = k & 1 ? b[1] : b[0], y = k & 2 ? b[3] : b[2];
        double X = m.a * x + m.c * y + m.tx, Y = m.b * x + m.d * y + m.ty;
        out[0] = fminf(out[0], (float)X), out[1] = fmaxf(out[1], (float)X);
        out[2] = fminf(out[2], (float)Y), out[3] = fmaxf(out[3], (float)Y);
    }
}

static void char_bounds(qt_flash *f, const fl_place *p, fl_matrix m, float out[4], int state)
{
    const fl_char *ch = lookup(f, p->id);
    switch (ch->kind) {
    case CH_SHAPE:
    case CH_MORPH: grow_box(out, f->shapes[ch->index].bounds, m); break;
    case CH_TEXT: grow_box(out, f->texts[ch->index].bounds, fl_mul(m, f->texts[ch->index].m)); break;
    case CH_EDIT: grow_box(out, f->edits[ch->index].bounds, m); break;
    case CH_SPRITE:
        if (p->clip >= 0)
            fl_clip_bounds(f, p->clip, m, out);
        break;
    case CH_BUTTON: {
        const fl_button *bt = &f->buttons[ch->index];
        for (int i = 0; i < bt->nrecs; i++)
            if (bt->recs[i].states & state) {
                fl_place q = { 0 };
                q.id = bt->recs[i].id;
                q.clip = -1;
                char_bounds(f, &q, fl_mul(m, bt->recs[i].m), out, 1);
            }
        break;
    }
    default: break;
    }
}

/* A clip's bounds through m (xmin, xmax, ymin, ymax); false if empty. */
bool fl_clip_bounds(qt_flash *f, int32_t clip, fl_matrix m, float out[4])
{
    float b[4] = { 1e30f, -1e30f, 1e30f, -1e30f };
    if (clip >= 0 && clip < f->nclips && f->clips[clip].used) {
        fl_clip *c = &f->clips[clip];
        for (int i = 0; i < c->ndl; i++)
            char_bounds(f, &c->dl[i], fl_mul(m, c->dl[i].m), b, 1 << c->dl[i].bstate);
    }
    if (b[0] > b[1])
        return false;
    out[0] = fminf(out[0], b[0]), out[1] = fmaxf(out[1], b[1]);
    out[2] = fminf(out[2], b[2]), out[3] = fmaxf(out[3], b[3]);
    return true;
}

/* ---- The mouse ---- */

static bool char_hit(qt_flash *f, uint16_t id, int32_t clip, fl_matrix m, double x, double y, int state)
{
    const fl_char *ch = lookup(f, id);
    fl_matrix inv = fl_invert(m);
    double lx = inv.a * x + inv.c * y + inv.tx, ly = inv.b * x + inv.d * y + inv.ty;
    switch (ch->kind) {
    case CH_SHAPE:
    case CH_MORPH: {
        const fl_shape *s = &f->shapes[ch->index];
        return lx >= s->bounds[0] && lx <= s->bounds[1] && ly >= s->bounds[2] && ly <= s->bounds[3] &&
               fl_shape_hit(s, lx, ly);
    }
    case CH_TEXT: {
        const fl_text *t = &f->texts[ch->index];
        return lx >= t->bounds[0] && lx <= t->bounds[1] && ly >= t->bounds[2] && ly <= t->bounds[3];
    }
    case CH_EDIT: {
        const fl_edit *e = &f->edits[ch->index];
        return lx >= e->bounds[0] && lx <= e->bounds[1] && ly >= e->bounds[2] && ly <= e->bounds[3];
    }
    case CH_SPRITE:
        if (clip >= 0) {
            fl_clip *c = &f->clips[clip];
            for (int i = 0; i < c->ndl; i++)
                if (c->dl[i].visible && !c->dl[i].clip_depth &&
                    char_hit(f, c->dl[i].id, c->dl[i].clip, fl_mul(m, c->dl[i].m), x, y, 1 << c->dl[i].bstate))
                    return true;
        }
        return false;
    case CH_BUTTON: {
        const fl_button *bt = &f->buttons[ch->index];
        for (int i = 0; i < bt->nrecs; i++)
            if ((bt->recs[i].states & state) && char_hit(f, bt->recs[i].id, -1, fl_mul(m, bt->recs[i].m), x, y, 1))
                return true;
        return false;
    }
    default: return false;
    }
}

bool fl_hit_clip(qt_flash *f, int32_t clip, double x, double y, bool shape)
{
    fl_matrix m = fl_clip_world(f, clip);
    if (!shape) {
        float b[4] = { 1e30f, -1e30f, 1e30f, -1e30f };
        return fl_clip_bounds(f, clip, m, b) && x >= b[0] && x <= b[1] && y >= b[2] && y <= b[3];
    }
    fl_place *p = fl_place_of_clip(f, clip);
    return char_hit(f, p ? p->id : 0, clip, m, x, y, 1);
}

/* The front-most button at (x, y) twips: its clip and depth. */
static bool button_at(qt_flash *f, int32_t clip, fl_matrix m, double x, double y, int32_t *bc, int32_t *bd)
{
    fl_clip *c = &f->clips[clip];
    for (int i = c->ndl - 1; i >= 0; i--) {
        fl_place *p = &c->dl[i];
        if (!p->visible)
            continue;
        const fl_char *ch = lookup(f, p->id);
        fl_matrix pm = fl_mul(m, p->m);
        if (ch->kind == CH_BUTTON && char_hit(f, p->id, -1, pm, x, y, 8)) {
            *bc = clip;
            *bd = p->depth;
            return true;
        }
        if (ch->kind == CH_SPRITE && p->clip >= 0 && button_at(f, p->clip, pm, x, y, bc, bd))
            return true;
        c = &f->clips[clip];
    }
    return false;
}

static void button_event(qt_flash *f, int32_t clip, int32_t depth, uint32_t cond, uint8_t state)
{
    fl_place *p = fl_place_at(f, clip, depth);
    if (!p)
        return;
    const fl_char *ch = lookup(f, p->id);
    if (ch->kind != CH_BUTTON)
        return;
    if (p->bstate != state) {
        p->bstate = state;
        f->changed = true;
    }
    const fl_button *bt = &f->buttons[ch->index];
    fls_button(f, clip, bt, cond);
    for (int i = 0; i < bt->nacts; i++)
        if (bt->acts[i].cond & cond & 0x1FF)
            fl_queue(f, clip, bt->acts[i].off, bt->acts[i].len);
}

static void clip_events_all(qt_flash *f, int32_t clip, uint32_t event)
{
    if (clip < 0 || clip >= f->nclips || !f->clips[clip].used)
        return;
    for (int i = 0; i < f->clips[clip].ndl; i++) {
        fl_place *p = &f->clips[clip].dl[i];
        int32_t k = p->clip;
        for (int j = 0; k >= 0 && j < p->nacts; j++)
            if (f->cacts[p->first + j].events & event)
                fl_queue(f, k, f->cacts[p->first + j].off, f->cacts[p->first + j].len);
        clip_events_all(f, k, event);
    }
}

void fl_clip_event(qt_flash *f, int32_t clip, uint32_t event) { clip_events_all(f, clip, event); }

bool qt_flash_mouse(qt_flash *f, double px, double py, bool down)
{
    if (!f)
        return false;
    double x = px * 20 + f->stage[0], y = py * 20 + f->stage[2];
    bool moved = x != f->mx || y != f->my;
    f->snd_event++; /* what the mouse does sounds, the movie playing or not */
    bool pressed = down && !f->down, released = !down && f->down;
    f->mx = x;
    f->my = y;
    f->down = down;
    int32_t bc = -1, bd = 0;
    bool hit = button_at(f, 0, identity(), x, y, &bc, &bd);
    bool same = hit && bc == f->over_clip && bd == f->over_depth;
    if (f->press_clip < 0) {
        if (!same && f->over_clip >= 0)
            button_event(f, f->over_clip, f->over_depth, BC_OVER_UP_TO_IDLE, 0);
        if (!same && hit)
            button_event(f, bc, bd, BC_IDLE_TO_OVER_UP, 1);
        f->over_clip = hit ? bc : -1;
        f->over_depth = bd;
        if (pressed && hit) {
            button_event(f, bc, bd, BC_OVER_UP_TO_OVER_DOWN, 2);
            f->press_clip = bc;
            f->press_depth = bd;
        }
    } else {
        bool on = hit && bc == f->press_clip && bd == f->press_depth;
        bool was_on = f->over_clip == f->press_clip && f->over_depth == f->press_depth;
        if (!on && was_on)
            button_event(f, f->press_clip, f->press_depth, BC_OVER_DOWN_TO_OUT_DOWN, 1);
        else if (on && !was_on)
            button_event(f, f->press_clip, f->press_depth, BC_OUT_DOWN_TO_OVER_DOWN, 2);
        f->over_clip = on ? f->press_clip : -1;
        f->over_depth = f->press_depth;
        if (released) {
            if (on) {
                button_event(f, f->press_clip, f->press_depth, BC_OVER_DOWN_TO_OVER_UP, 1);
            } else {
                button_event(f, f->press_clip, f->press_depth, BC_OUT_DOWN_TO_IDLE, 0);
                if (hit) {
                    button_event(f, bc, bd, BC_IDLE_TO_OVER_UP, 1);
                    f->over_clip = bc;
                    f->over_depth = bd;
                }
            }
            f->press_clip = -1;
        }
    }
    /* a dragged clip follows */
    if (f->drag >= 0 && f->drag < f->nclips && f->clips[f->drag].used && f->clips[f->drag].gen == f->drag_gen) {
        fl_place *p = fl_place_of_clip(f, f->drag);
        if (p) {
            fl_matrix inv = fl_invert(fl_clip_world(f, f->clips[f->drag].parent));
            double lx = inv.a * x + inv.c * y + inv.tx + f->drag_dx, ly = inv.b * x + inv.d * y + inv.ty + f->drag_dy;
            if (f->drag_constrain) {
                lx = fmax(f->drag_rect[0], fmin(f->drag_rect[2], lx));
                ly = fmax(f->drag_rect[1], fmin(f->drag_rect[3], ly));
            }
            if (p->m.tx != lx || p->m.ty != ly) {
                p->m.tx = lx;
                p->m.ty = ly;
                p->scripted = true;
                f->changed = true;
            }
        }
    }
    if (moved)
        clip_events_all(f, 0, CE_MOUSE_MOVE);
    if (pressed)
        clip_events_all(f, 0, CE_MOUSE_DOWN);
    if (released)
        clip_events_all(f, 0, CE_MOUSE_UP);
    fl_run_queue(f);
    f->snd_event--;
    return hit;
}

void qt_flash_key(qt_flash *f, int ch)
{
    if (!f)
        return;
    f->last_key = ch;
    f->snd_event++;
    /* buttons' key presses: on the main timeline and in clips */
    for (int32_t k = 0; k < f->nclips; k++) {
        if (!f->clips[k].used)
            continue;
        for (int i = 0; i < f->clips[k].ndl; i++) {
            const fl_char *c = lookup(f, f->clips[k].dl[i].id);
            if (c->kind != CH_BUTTON)
                continue;
            const fl_button *bt = &f->buttons[c->index];
            for (int j = 0; j < bt->nacts; j++)
                if ((int)(bt->acts[j].cond >> 9) == ch && ch)
                    fl_queue(f, k, bt->acts[j].off, bt->acts[j].len);
        }
    }
    clip_events_all(f, 0, CE_KEY_DOWN);
    clip_events_all(f, 0, CE_KEY_UP);
    fl_run_queue(f);
    f->snd_event--;
}

/* ---- Actions ---- */

void fl_queue(qt_flash *f, int32_t clip, uint32_t off, uint32_t len)
{
    if (clip < 0 || clip >= f->nclips || !len)
        return;
    if (f->nqueue >= f->capqueue) {
        int cap = f->capqueue ? f->capqueue * 2 : 16;
        if (cap > 4096)
            return;
        fl_queued *g = bb_realloc(f->queue, (size_t)cap * sizeof *g, BB_TAG(fl_queued));
        if (!g)
            return;
        f->queue = g;
        f->capqueue = cap;
    }
    f->queue[f->nqueue++] = (fl_queued){ clip, f->clips[clip].gen, off, len };
}

void fl_run_queue(qt_flash *f)
{
    if (f->depth)
        return; /* run by the outer one */
    f->depth++;
    for (int i = 0; i < f->nqueue && i < 10000; i++) {
        fl_queued q = f->queue[i];
        if (q.clip < f->nclips && f->clips[q.clip].used && f->clips[q.clip].gen == q.gen)
            fla_run(f, q.clip, q.off, q.len);
    }
    f->nqueue = 0;
    f->depth--;
    fla_collect(f);
}

void fl_request(qt_flash *f, int kind, int frame, const char *url, const char *target)
{
    if (f->nreqs >= 64)
        return;
    qt_flash_request *g = bb_realloc(f->reqs, (size_t)(f->nreqs + 1) * sizeof *g, BB_TAG(qt_flash_request));
    if (!g)
        return;
    f->reqs = g;
    qt_flash_request *r = &f->reqs[f->nreqs++];
    memset(r, 0, sizeof *r);
    r->kind = kind;
    r->frame = frame;
    snprintf(r->url, sizeof r->url, "%s", url ? url : "");
    snprintf(r->target, sizeof r->target, "%s", target ? target : "");
}

bool qt_flash_request_next(qt_flash *f, qt_flash_request *r)
{
    if (!f || !f->nreqs)
        return false;
    *r = f->reqs[0];
    memmove(f->reqs, f->reqs + 1, (size_t)(f->nreqs - 1) * sizeof *f->reqs);
    f->nreqs--;
    return true;
}

/* ---- The movie ---- */

qt_flash *qt_flash_new(const uint8_t *data, uint32_t len)
{
    if (!data || len < 21 || data[1] != 'W' || data[2] != 'S' || (data[0] != 'F' && data[0] != 'C'))
        return NULL;
    uint32_t total = (uint32_t)data[4] | (uint32_t)data[5] << 8 | (uint32_t)data[6] << 16 | (uint32_t)data[7] << 24;
    qt_flash *f = bb_calloc(1, sizeof *f, BB_TAG(qt_flash));
    if (!f)
        return NULL;
    f->version = data[3];
    if (data[0] == 'C') {
        if (total < 8 || total > 64u << 20)
            goto fail;
        f->swf = bb_malloc(total, BB_BYTES);
        if (!f->swf)
            goto fail;
        memcpy(f->swf, data, 8);
        uLongf got = total - 8;
        int r = uncompress(f->swf + 8, &got, data + 8, len - 8);
        if (r != Z_OK && r != Z_BUF_ERROR)
            goto fail;
        f->len = (uint32_t)got + 8;
    } else {
        f->len = total && total <= len ? total : len;
        f->swf = bb_malloc(f->len, BB_BYTES);
        if (!f->swf)
            goto fail;
        memcpy(f->swf, data, f->len);
    }
    br b = { f->swf, 8, f->len, 0 };
    rect(&b, f->stage);
    uint16_t rate = u16(&b);
    f->rate = (rate >> 8) + (rate & 0xFF) / 256.0;
    if (f->rate <= 0)
        f->rate = 12;
    int frames = u16(&b);
    f->bg[0] = f->bg[1] = f->bg[2] = f->bg[3] = 255;
    f->drag = -1;
    f->over_clip = f->press_clip = -1;
    f->rand = 0x2545F491u;
    fla_init(f);
    if (new_timeline(f) != 0)
        goto fail;
    read_timeline(f, 0, b.at, f->len, frames, true);
    if (new_clip(f, -1, 0, 0) != 0)
        goto fail;
    f->clips[0].frame = 0;
    f->changed = true;
    return f;
fail:
    qt_flash_free(f);
    return NULL;
}

static void free_shape(fl_shape *s)
{
    for (int i = 0; i < s->nsets; i++) {
        bb_free(s->sets[i].fills);
        bb_free(s->sets[i].lines);
    }
    bb_free(s->sets);
    bb_free(s->edges);
    bb_free(s->edges2);
}

void qt_flash_free(qt_flash *f)
{
    if (!f)
        return;
    for (int i = 0; i < f->nclips; i++)
        if (f->clips[i].used) {
            for (int k = 0; k < f->clips[i].ndl; k++)
                free_place(&f->clips[i].dl[k]);
            bb_free(f->clips[i].dl);
        }
    bb_free(f->clips);
    for (int i = 0; i < f->nshapes; i++)
        free_shape(&f->shapes[i]);
    bb_free(f->shapes);
    for (int i = 0; i < f->nbitmaps; i++)
        bb_free(f->bitmaps[i].rgba);
    bb_free(f->bitmaps);
    for (int i = 0; i < f->nfonts; i++) {
        for (int k = 0; k < f->fonts[i].nglyphs; k++)
            free_shape(&f->fonts[i].glyphs[k]);
        bb_free(f->fonts[i].glyphs);
        bb_free(f->fonts[i].codes);
        bb_free(f->fonts[i].advance);
    }
    bb_free(f->fonts);
    for (int i = 0; i < f->ntexts; i++)
        bb_free(f->texts[i].glyphs);
    bb_free(f->texts);
    for (int i = 0; i < f->nedits; i++) {
        bb_free(f->edits[i].var);
        bb_free(f->edits[i].text);
    }
    bb_free(f->edits);
    for (int i = 0; i < f->nbuttons; i++) {
        bb_free(f->buttons[i].recs);
        bb_free(f->buttons[i].acts);
    }
    bb_free(f->buttons);
    for (int i = 0; i < f->ntls; i++) {
        bb_free(f->tls[i].frame_off);
        bb_free(f->tls[i].labels);
    }
    bb_free(f->tls);
    bb_free(f->cacts);
    bb_free(f->exports);
    bb_free(f->dict);
    bb_free(f->queue);
    bb_free(f->reqs);
    fla_free(f);
    fls_free(f);
    bb_free(f->swf);
    bb_free(f);
}

void qt_flash_stage(const qt_flash *f, int *w, int *h)
{
    *w = (int)lround((f->stage[1] - f->stage[0]) / 20.0);
    *h = (int)lround((f->stage[3] - f->stage[2]) / 20.0);
}

int qt_flash_version(const qt_flash *f) { return f->version; }
double qt_flash_rate(const qt_flash *f) { return f->rate; }
int qt_flash_frames(const qt_flash *f) { return f->tls[0].nframes; }
int qt_flash_current(const qt_flash *f) { return f->clips[0].frame; }
bool qt_flash_changed(const qt_flash *f) { return f->changed; }

int qt_flash_label(const qt_flash *f, const char *label) { return fl_frame_of_label((qt_flash *)f, 0, label); }

void qt_flash_seek(qt_flash *f, int frame)
{
    if (!f)
        return;
    int n = f->tls[0].nframes;
    frame = frame < 1 ? 1 : frame > n ? n : frame;
    int cur = f->clips[0].frame;
    if (frame == cur)
        return;
    if (frame > cur && frame - cur <= 8) {
        /* played: each frame's actions, stopping where one stopped the movie */
        for (int k = cur + 1; k <= frame; k++) {
            int before = f->nreqs;
            fl_clip_goto(f, 0, k, true);
            fl_run_queue(f);
            bool asked = false;
            for (int i = before; i < f->nreqs; i++)
                asked |= f->reqs[i].kind == QT_FLASH_STOP || f->reqs[i].kind == QT_FLASH_GOTO;
            if (asked || f->clips[0].frame != k)
                break;
        }
        return;
    }
    fl_clip_goto(f, 0, frame, true);
    fl_run_queue(f);
}

static void tick_clip(qt_flash *f, int32_t clip)
{
    if (clip < 0 || clip >= f->nclips || !f->clips[clip].used)
        return;
    uint32_t gen = f->clips[clip].gen;
    /* children first, as they were placed */
    for (int i = 0; i < f->clips[clip].ndl; i++) {
        int32_t k = f->clips[clip].dl[i].clip;
        if (k >= 0)
            tick_clip(f, k);
        if (!f->clips[clip].used || f->clips[clip].gen != gen)
            return;
    }
    fl_clip *c = &f->clips[clip];
    if (clip != 0 && c->playing) {
        int n = f->tls[c->tl].nframes;
        if (n > 1) {
            if (c->frame >= n)
                fl_clip_goto(f, clip, 1, true);
            else
                fl_clip_goto(f, clip, c->frame + 1, true);
        }
    }
    fl_place *p = fl_place_of_clip(f, clip);
    for (int i = 0; p && i < p->nacts; i++)
        if (f->cacts[p->first + i].events & CE_ENTER_FRAME)
            fl_queue(f, clip, f->cacts[p->first + i].off, f->cacts[p->first + i].len);
}

void qt_flash_tick(qt_flash *f)
{
    if (!f)
        return;
    if (f->clips[0].frame == 0)
        qt_flash_seek(f, 1);
    tick_clip(f, 0);
    fl_run_queue(f);
}

/* ---- Variables, for the media handler ---- */

static int32_t clip_of(qt_flash *f, const char *path)
{
    if (!path || !*path || !strcmp(path, "/"))
        return 0;
    return fla_clip_of_path(f, 0, path);
}

char *qt_flash_get_variable(qt_flash *f, const char *path, const char *name)
{
    if (!f)
        return NULL;
    int32_t c = clip_of(f, path);
    if (c < 0)
        return NULL;
    as_val v = fla_obj_get(f, f->clips[c].vars, name);
    return fla_to_cstr(f, v);
}

bool qt_flash_set_variable(qt_flash *f, const char *path, const char *name, const char *value)
{
    if (!f)
        return false;
    int32_t c = clip_of(f, path);
    if (c < 0)
        return false;
    fla_obj_set(f, f->clips[c].vars, name, fla_string(f, value));
    f->changed = true;
    return true;
}

bool qt_flash_button_actions(qt_flash *f, const char *path, uint32_t button, uint32_t transition)
{
    if (!f)
        return false;
    int32_t c = clip_of(f, path);
    if (c < 0)
        return false;
    const fl_char *ch = lookup(f, (uint16_t)button);
    bool any = false;
    f->snd_event++;
    if (ch->kind == CH_BUTTON) {
        const fl_button *bt = &f->buttons[ch->index];
        for (int i = 0; i < bt->nacts; i++)
            if (bt->acts[i].cond & transition) {
                fl_queue(f, c, bt->acts[i].off, bt->acts[i].len);
                any = true;
            }
    }
    fl_run_queue(f);
    f->snd_event--;
    return any;
}

void qt_flash_trace(qt_flash *f, char *out, int n)
{
    if (n <= 0)
        return;
    snprintf(out, (size_t)n, "%s", f && f->trace ? f->trace : "");
    if (f) {
        bb_free(f->trace);
        f->trace = NULL;
        f->trace_len = 0;
    }
}

/* ---- Drawing ---- */

static void cx_compose(fl_cxform *out, const fl_cxform *outer, const fl_cxform *inner)
{
    fl_cxform r;
    for (int k = 0; k < 4; k++) {
        r.mul[k] = outer->mul[k] * inner->mul[k];
        r.add[k] = outer->mul[k] * inner->add[k] + outer->add[k];
    }
    *out = r;
}

static void draw_list(qt_flash *f, fl_canvas *cv, int32_t clip, fl_matrix m, const fl_cxform *cx, int depth);

static void draw_char(qt_flash *f, fl_canvas *cv, const fl_place *p, fl_matrix m, const fl_cxform *cx, int depth)
{
    const fl_char *ch = lookup(f, p->id);
    switch (ch->kind) {
    case CH_SHAPE: fl_draw_shape(f, cv, &f->shapes[ch->index], m, cx, 0, NULL); break;
    case CH_MORPH: fl_draw_shape(f, cv, &f->shapes[ch->index], m, cx, p->ratio / 65535.0, NULL); break;
    case CH_TEXT: {
        const fl_text *t = &f->texts[ch->index];
        fl_matrix tm = fl_mul(m, t->m);
        for (int i = 0; i < t->nglyphs; i++) {
            const fl_glyph *g = &t->glyphs[i];
            fl_font *ft = font_of(f, g->font);
            if (!ft || g->index >= ft->nglyphs)
                continue;
            double s = g->height / 1024.0;
            fl_matrix gm = fl_mul(tm, (fl_matrix){ s, 0, 0, s, g->x, g->y });
            fl_draw_shape(f, cv, &ft->glyphs[g->index], gm, cx, 0, g->rgba);
        }
        break;
    }
    case CH_EDIT: {
        const fl_edit *e = &f->edits[ch->index];
        const char *text = p->text ? p->text : e->text;
        uint8_t rgba[4];
        for (int k = 0; k < 4; k++) {
            float v = e->rgba[k] * cx->mul[k] + cx->add[k];
            rgba[k] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
        }
        if (e->flags & ET_BORDER) {
            /* a white box with a black frame */
            fl_shape box = { 0 };
            fl_styles st = { 0 };
            fl_fill fills[2] = { { 0 }, { 0 } };
            fills[0].rgba[0] = fills[0].rgba[1] = fills[0].rgba[2] = fills[0].rgba[3] = 255;
            fills[1].rgba[3] = 255;
            st.fills = fills;
            st.nfills = 2;
            box.sets = &st;
            box.nsets = 1;
            const float *bd = e->bounds;
            float in = 20;
            fl_edge ed[8] = {
                { bd[0], bd[2], 0, 0, bd[1], bd[2], false, 0, 2, 0, 1 },
                { bd[1], bd[2], 0, 0, bd[1], bd[3], false, 0, 2, 0, 1 },
                { bd[1], bd[3], 0, 0, bd[0], bd[3], false, 0, 2, 0, 1 },
                { bd[0], bd[3], 0, 0, bd[0], bd[2], false, 0, 2, 0, 1 },
                { bd[0] + in, bd[2] + in, 0, 0, bd[1] - in, bd[2] + in, false, 1, 0, 0, 1 },
                { bd[1] - in, bd[2] + in, 0, 0, bd[1] - in, bd[3] - in, false, 1, 0, 0, 1 },
                { bd[1] - in, bd[3] - in, 0, 0, bd[0] + in, bd[3] - in, false, 1, 0, 0, 1 },
                { bd[0] + in, bd[3] - in, 0, 0, bd[0] + in, bd[2] + in, false, 1, 0, 0, 1 },
            };
            box.edges = ed;
            box.nedges = 8;
            fl_draw_shape(f, cv, &box, m, cx, 0, NULL);
        }
        if (!text || !*text)
            break;
        fl_font *ft = font_of(f, e->font);
        char plain[2048];
        size_t k = 0;
        bool in_tag = false;
        for (const char *s = text; *s && k + 1 < sizeof plain; s++) {
            if (e->flags & ET_HTML) {
                if (*s == '<') {
                    if ((!strncasecmp(s, "<br", 3) || !strncasecmp(s, "</p", 3)) && k)
                        plain[k++] = '\r';
                    in_tag = true;
                    continue;
                }
                if (*s == '>') {
                    in_tag = false;
                    continue;
                }
                if (in_tag)
                    continue;
                if (*s == '&') {
                    const char *ents[][2] = { { "&lt;", "<" }, { "&gt;", ">" }, { "&amp;", "&" }, { "&quot;", "\"" },
                                              { "&apos;", "'" }, { "&nbsp;", " " } };
                    bool done = false;
                    for (int j = 0; j < 6 && !done; j++)
                        if (!strncmp(s, ents[j][0], strlen(ents[j][0]))) {
                            plain[k++] = ents[j][1][0];
                            s += strlen(ents[j][0]) - 1;
                            done = true;
                        }
                    if (done)
                        continue;
                }
            }
            plain[k++] = (e->flags & ET_PASSWORD) && *s != '\r' && *s != '\n' ? '*' : *s;
        }
        plain[k] = 0;
        bool outlines = ft && ft->nglyphs && (e->flags & ET_OUTLINES);
        if (outlines) {
            /* the font's glyphs, laid out in lines across the box */
            double s = e->height / 1024.0;
            double x0 = e->bounds[0] + e->lmargin + 40, y = e->bounds[2] + 40;
            double asc = ft->ascent ? ft->ascent * s : e->height * 0.8;
            double line = (ft->ascent + ft->descent ? (ft->ascent + ft->descent) * s : e->height * 1.15) + e->leading;
            double width = e->bounds[1] - e->bounds[0] - e->lmargin - e->rmargin - 80;
            const char *q = plain;
            while (*q) {
                /* one line: up to a break, or as many words as fit */
                const char *eol = q;
                double w = 0;
                const char *last_space = NULL;
                double w_at_space = 0;
                while (*eol && *eol != '\r' && *eol != '\n') {
                    int gi = -1;
                    for (int j = 0; j < ft->nglyphs && ft->codes; j++)
                        if (ft->codes[j] == (uint8_t)*eol) {
                            gi = j;
                            break;
                        }
                    double adv = gi >= 0 && ft->advance ? ft->advance[gi] * s : e->height * 0.5;
                    if ((e->flags & ET_WORD_WRAP) && w + adv > width && eol > q) {
                        if (last_space) {
                            eol = last_space;
                            w = w_at_space;
                        }
                        break;
                    }
                    if (*eol == ' ')
                        last_space = eol, w_at_space = w;
                    w += adv;
                    eol++;
                }
                double x = x0 + (e->align == 1 ? width - w : e->align == 2 ? (width - w) / 2 : 0);
                for (const char *c = q; c < eol; c++) {
                    int gi = -1;
                    for (int j = 0; j < ft->nglyphs && ft->codes; j++)
                        if (ft->codes[j] == (uint8_t)*c) {
                            gi = j;
                            break;
                        }
                    if (gi >= 0)
                        fl_draw_shape(f, cv, &ft->glyphs[gi], fl_mul(m, (fl_matrix){ s, 0, 0, s, x, y + asc }), NULL,
                                      0, rgba);
                    x += gi >= 0 && ft->advance ? ft->advance[gi] * s : e->height * 0.5;
                }
                y += line;
                q = eol;
                if (*q == '\r' && q[1] == '\n')
                    q++;
                if (*q == '\r' || *q == '\n' || *q == ' ')
                    q++;
                if (!(e->flags & ET_MULTILINE) && !(e->flags & ET_WORD_WRAP))
                    break;
            }
        } else {
            const char *name = ft && ft->name[0] ? ft->name : "_sans";
            float box[4] = { e->bounds[0] + e->lmargin + 40, e->bounds[1] - e->rmargin - 40, e->bounds[2] + 40,
                             e->bounds[3] - 40 };
            fl_draw_device_text(cv, plain, name, e->height, rgba, m, box, e->align);
        }
        break;
    }
    case CH_BUTTON: {
        const fl_button *bt = &f->buttons[ch->index];
        int state = 1 << p->bstate;
        fl_cxform bcx;
        cx_compose(&bcx, cx, &bt->cx);
        /* by depth */
        for (int pass = 0; pass < bt->nrecs; pass++) {
            int best = -1;
            for (int i = 0; i < bt->nrecs; i++) {
                if (!(bt->recs[i].states & state))
                    continue;
                int rank = 0;
                for (int j = 0; j < bt->nrecs; j++)
                    if ((bt->recs[j].states & state) &&
                        (bt->recs[j].depth < bt->recs[i].depth || (bt->recs[j].depth == bt->recs[i].depth && j < i)))
                        rank++;
                if (rank == pass) {
                    best = i;
                    break;
                }
            }
            if (best < 0)
                break;
            fl_place q = { 0 };
            q.id = bt->recs[best].id;
            q.clip = -1;
            fl_cxform rcx;
            cx_compose(&rcx, &bcx, &bt->recs[best].cx);
            draw_char(f, cv, &q, fl_mul(m, bt->recs[best].m), &rcx, depth + 1);
        }
        break;
    }
    case CH_SPRITE:
        if (p->clip >= 0 && depth < 32)
            draw_list(f, cv, p->clip, m, cx, depth + 1);
        break;
    default: break;
    }
}

static void draw_list(qt_flash *f, fl_canvas *cv, int32_t clip, fl_matrix m, const fl_cxform *cx, int depth)
{
    if (clip < 0 || clip >= f->nclips || !f->clips[clip].used)
        return;
    fl_clip *c = &f->clips[clip];
    uint8_t *outer = cv->mask;
    uint8_t *mask = NULL;
    int32_t mask_to = INT32_MIN;
    size_t n = (size_t)cv->w * (size_t)cv->h;
    for (int i = 0; i < c->ndl; i++) {
        const fl_place *p = &c->dl[i];
        if (mask && p->depth > mask_to) {
            bb_free(mask);
            mask = NULL;
            cv->mask = outer;
        }
        if (!p->visible)
            continue;
        fl_matrix pm = fl_mul(m, p->m);
        fl_cxform pcx;
        cx_compose(&pcx, cx, &p->cx);
        if (p->clip_depth) {
            /* a mask: its shapes' coverage limits those up to its clip depth */
            bb_free(mask);
            cv->mask = outer;
            uint8_t *scratch = bb_calloc(n, 4, BB_BYTES);
            mask = bb_calloc(n ? n : 1, 1, BB_BYTES);
            if (!scratch || !mask) {
                bb_free(scratch);
                bb_free(mask);
                mask = NULL;
                continue;
            }
            fl_canvas mc = { scratch, cv->w, cv->h, NULL };
            fl_cxform white = { { 0, 0, 0, 1 }, { 255, 255, 255, 255 } };
            draw_char(f, &mc, p, pm, &white, depth);
            for (size_t k = 0; k < n; k++)
                mask[k] = (uint8_t)(outer ? scratch[k * 4 + 3] * outer[k] / 255 : scratch[k * 4 + 3]);
            bb_free(scratch);
            mask_to = p->clip_depth;
            cv->mask = mask;
            continue;
        }
        draw_char(f, cv, p, pm, &pcx, depth);
        c = &f->clips[clip];
    }
    bb_free(mask);
    cv->mask = outer;
}

void qt_flash_draw(qt_flash *f, uint8_t *rgba, int w, int h, const double view[4], bool opaque)
{
    if (!f || w <= 0 || h <= 0)
        return;
    if (f->clips[0].frame == 0)
        qt_flash_seek(f, 1);
    /* the edit texts bound to variables show them */
    for (int32_t k = 0; k < f->nclips; k++) {
        if (!f->clips[k].used)
            continue;
        for (int i = 0; i < f->clips[k].ndl; i++) {
            fl_place *p = &f->clips[k].dl[i];
            const fl_char *ch = lookup(f, p->id);
            if (ch->kind != CH_EDIT || !f->edits[ch->index].var || !f->edits[ch->index].var[0])
                continue;
            as_val v = fla_get_path_var(f, k, f->edits[ch->index].var);
            if (v.t == AV_UNDEF)
                continue;
            char *s = fla_to_cstr(f, v);
            if (s && (!p->text || strcmp(s, p->text))) {
                bb_free(p->text);
                p->text = s;
            } else {
                bb_free(s);
            }
        }
    }
    size_t n = (size_t)w * (size_t)h;
    for (size_t i = 0; i < n; i++) {
        if (opaque)
            memcpy(rgba + i * 4, f->bg, 3), rgba[i * 4 + 3] = 255;
        else
            memset(rgba + i * 4, 0, 4);
    }
    double x0 = f->stage[0], x1 = f->stage[1], y0 = f->stage[2], y1 = f->stage[3];
    if (view && (view[0] || view[1] || view[2] || view[3]) && view[2] > view[0] && view[3] > view[1]) {
        x0 = view[0], y0 = view[1], x1 = view[2], y1 = view[3];
    }
    if (x1 <= x0 || y1 <= y0)
        return;
    double sx = w / (x1 - x0), sy = h / (y1 - y0);
    fl_matrix m = { sx, 0, 0, sy, -x0 * sx, -y0 * sy };
    fl_canvas cv = { rgba, w, h, NULL };
    fl_cxform cx = cx_identity();
    draw_list(f, &cv, 0, m, &cx, 0);
    f->changed = false;
}
