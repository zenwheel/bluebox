/*
 * LaserWriter 8's Layout and Color Matching, done to the recorded pages
 * before they go to the printer: several pages on each sheet (each made
 * smaller by the same amount and set in a grid, across or down first,
 * left to right or right to left), a border round each, and the
 * pictures in them made black and white (dithered, as the printer's
 * halftone would make them) or grey.  The small pages are not turned:
 * two to a sheet go along its longer side.  ColorSync's intent goes to
 * the host's drawing as the job's rendering-intent option; PostScript
 * Color Matching's is the job's PostScript (lw_color_features).
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lw.h"
#include "tb_internal.h"

typedef struct laid_out {
    machine_print_page *pages;
    int npages;
    machine_print_op **ops;   /* each sheet's ops */
    void **blocks;            /* everything else allocated */
    int nblocks, cap;
} laid_out;

static void *keep(laid_out *k, size_t size)
{
    if (k->nblocks == k->cap) {
        int cap = k->cap ? k->cap * 2 : 64;
        void **g = bb_realloc(k->blocks, sizeof *g * (size_t)cap, BB_BYTES);
        if (!g)
            return NULL;
        k->blocks = g;
        k->cap = cap;
    }
    void *p = bb_malloc(size ? size : 1, BB_BYTES);
    if (p)
        k->blocks[k->nblocks++] = p;
    return p;
}

void print_layout_free(laid_out *k)
{
    if (!k)
        return;
    for (int i = 0; i < k->nblocks; i++)
        bb_free(k->blocks[i]);
    bb_free(k->blocks);
    bb_free(k);
}

/* The grid for n a sheet: the larger count along the longer side. */
static void grid(int n, bool wide, int *cols, int *rows)
{
    int a = 1, b = 1;
    switch (n) {
    case 2: a = 2, b = 1; break;
    case 4: a = 2, b = 2; break;
    case 6: a = 3, b = 2; break;
    case 9: a = 3, b = 3; break;
    case 16: a = 4, b = 4; break;
    default: break;
    }
    *cols = wide ? a : b;
    *rows = wide ? b : a;
}

typedef struct {
    double s, x0, y0;     /* a point x, y of the page goes to x0 + s x, y0 + s y */
    int left, top;        /* the page's own origin */
} place;

static int16_t px(const place *p, int x) { return (int16_t)lround(p->x0 + p->s * (x - p->left)); }
static int16_t py(const place *p, int y) { return (int16_t)lround(p->y0 + p->s * (y - p->top)); }
static mprect pr(const place *p, mprect r) { return (mprect){ py(p, r.top), px(p, r.left), py(p, r.bottom), px(p, r.right) }; }
static int16_t pl(const place *p, int d) { return (int16_t)(d ? fmax(1, lround(p->s * d)) : 0); }

/* A picture's pixels as the Color Matching panel's Print says. */
static uint8_t *recolor(laid_out *k, const machine_print_op *op, int mode)
{
    size_t n = (size_t)op->image_w * (size_t)op->image_h;
    uint8_t *out = keep(k, n * 4);
    if (!out)
        return op->image;
    static const int bayer[4][4] = { { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 } };
    for (size_t i = 0; i < n; i++) {
        const uint8_t *c = op->image + 4 * i;
        int a = c[3];
        /* (premultiplied: the grey of the colour, over its coverage) */
        int y = (c[0] * 299 + c[1] * 587 + c[2] * 114) / 1000;
        if (mode == LW_COLOR_BW) {
            int x = (int)(i % (size_t)op->image_w), row = (int)(i / (size_t)op->image_w);
            int level = a ? y * 255 / a : 255;
            y = level * 16 > (bayer[row & 3][x & 3] * 2 + 1) * 255 / 2 ? a : 0;
        }
        out[4 * i] = out[4 * i + 1] = out[4 * i + 2] = (uint8_t)y;
        out[4 * i + 3] = (uint8_t)a;
    }
    return out;
}

static void copy_op(laid_out *k, machine_print_op *o, const machine_print_op *in, const place *p, mprect cell, int mode)
{
    *o = *in;
    o->r = pr(p, in->r);
    if (in->kind == MACHINE_PRINT_RRECT)
        o->a = pl(p, in->a), o->b = pl(p, in->b);
    o->h0 = px(p, in->h0), o->v0 = py(p, in->v0), o->h1 = px(p, in->h1), o->v1 = py(p, in->v1);
    o->pen_w = pl(p, in->pen_w), o->pen_h = pl(p, in->pen_h);
    if (in->kind == MACHINE_PRINT_TEXT) {
        o->size = (int16_t)fmax(1, lround(in->size * p->s));
        o->width = (int16_t)lround(in->width * p->s);
        o->rot_h = p->x0 + p->s * (in->rot_h - p->left);
        o->rot_v = p->y0 + p->s * (in->rot_v - p->top);
    }
    /* the clip, made smaller with the page and kept to its cell */
    o->clip = in->nclip ? keep(k, sizeof *o->clip * (size_t)in->nclip) : NULL;
    int nc = 0;
    for (int i = 0; o->clip && i < in->nclip; i++) {
        mprect c = pr(p, in->clip[i]);
        if (c.top < cell.top) c.top = cell.top;
        if (c.left < cell.left) c.left = cell.left;
        if (c.bottom > cell.bottom) c.bottom = cell.bottom;
        if (c.right > cell.right) c.right = cell.right;
        if (c.bottom > c.top && c.right > c.left)
            o->clip[nc++] = c;
    }
    o->nclip = nc;
    if (in->nrects) {
        o->rects = keep(k, sizeof *o->rects * (size_t)in->nrects);
        for (int i = 0; o->rects && i < in->nrects; i++)
            o->rects[i] = pr(p, in->rects[i]);
        if (!o->rects)
            o->nrects = 0;
    }
    if (in->kind == MACHINE_PRINT_IMAGE && in->image && (mode == LW_COLOR_BW || mode == LW_COLOR_GRAY))
        o->image = recolor(k, in, mode);
}

/* A frame round a small page: one line, or two a little apart. */
static int border_ops(machine_print_op *out, mprect r, int border, int res, mprect *clip)
{
    if (border == LW_BORDER_NONE)
        return 0;
    bool hair = border == LW_BORDER_HAIRLINE || border == LW_BORDER_DOUBLE_HAIRLINE;
    bool twice = border == LW_BORDER_DOUBLE_HAIRLINE || border == LW_BORDER_DOUBLE_THIN;
    int pen = hair ? (res >= 288 ? res / 288 : 1) : (res >= 72 ? res / 72 : 1);
    int gap = 2 * (res > 0 ? res : 72) / 72;
    int n = 0;
    for (int i = 0; i < (twice ? 2 : 1); i++) {
        machine_print_op *o = &out[n++];
        memset(o, 0, sizeof *o);
        o->kind = MACHINE_PRINT_RECT;
        o->verb = MACHINE_VERB_FRAME;
        int in = i * (gap + pen);
        o->r = (mprect){ (int16_t)(r.top + in), (int16_t)(r.left + in), (int16_t)(r.bottom - in), (int16_t)(r.right - in) };
        o->pen_w = o->pen_h = (int16_t)pen;
        memset(o->pattern, 0xFF, sizeof o->pattern);
        o->mode = 8; /* patCopy */
        o->fg_black = true;
        o->nclip = 1;
        o->clip = clip;
    }
    return n;
}

laid_out *print_lay_out(const machine_print_job *job, const machine_print_page *pages, int n, const lw_layout *l)
{
    laid_out *k = bb_malloc(sizeof *k, BB_BYTES);
    if (!k)
        return NULL;
    memset(k, 0, sizeof *k);
    int per = l->per_sheet >= 1 ? l->per_sheet : 1;
    int sheets = (n + per - 1) / per;
    k->pages = keep(k, sizeof *k->pages * (size_t)(sheets ? sheets : 1));
    mprect *clip = keep(k, sizeof *clip);
    if (!k->pages || !clip) {
        print_layout_free(k);
        return NULL;
    }
    *clip = job->paper;
    int W = job->page.right - job->page.left, H = job->page.bottom - job->page.top;
    int cols, rows;
    grid(per, W > H, &cols, &rows);
    double s = per > 1 ? fmin(1.0 / cols, 1.0 / rows) : 1;
    int res = job->vres > 0 ? job->vres : 72;
    for (int sh = 0; sh < sheets; sh++) {
        int nops = 0;
        for (int i = 0; i < per && sh * per + i < n; i++)
            nops += pages[sh * per + i].nops + 2;
        machine_print_op *ops = keep(k, sizeof *ops * (size_t)(nops ? nops : 1));
        if (!ops) {
            print_layout_free(k);
            return NULL;
        }
        int at = 0;
        for (int i = 0; i < per && sh * per + i < n; i++) {
            const machine_print_page *pg = &pages[sh * per + i];
            int c, r;
            if (l->down_first)
                r = i % rows, c = i / rows;
            else
                c = i % cols, r = i / cols;
            if (l->right_to_left)
                c = cols - 1 - c;
            double cw = (double)W / cols, ch = (double)H / rows;
            place p = { s, job->page.left + c * cw + (cw - s * W) / 2, job->page.top + r * ch + (ch - s * H) / 2,
                        job->page.left, job->page.top };
            mprect cell = { (int16_t)lround(job->page.top + r * ch), (int16_t)lround(job->page.left + c * cw),
                            (int16_t)lround(job->page.top + (r + 1) * ch), (int16_t)lround(job->page.left + (c + 1) * cw) };
            if (per == 1)
                cell = job->paper;
            for (int o = 0; o < pg->nops; o++)
                copy_op(k, &ops[at++], &pg->ops[o], &p, cell, l->color);
            at += border_ops(&ops[at], pr(&p, job->page), l->border, res, clip);
        }
        k->pages[sh] = (machine_print_page){ at, ops };
    }
    k->npages = sheets;
    return k;
}

const machine_print_page *print_laid_out_pages(const laid_out *k, int *n)
{
    *n = k ? k->npages : 0;
    return k ? k->pages : NULL;
}

/* The job's rendering intent for the host's drawing (ColorSync Color
 * Matching), as an option ("rendering-intent=..."), or "". */
const char *lw_color_option(const lw_layout *l)
{
    if (l->color != LW_COLOR_COLORSYNC)
        return l->color == LW_COLOR_BW || l->color == LW_COLOR_GRAY ? "print-color-mode=monochrome" : "";
    switch (l->intent) {
    case LW_INTENT_PERCEPTUAL: return "rendering-intent=perceptual";
    case LW_INTENT_RELATIVE: return "rendering-intent=relative";
    case LW_INTENT_SATURATION: return "rendering-intent=saturation";
    case LW_INTENT_ABSOLUTE: return "rendering-intent=absolute";
    default: return "rendering-intent=auto";
    }
}

/* PostScript Color Matching: the Level 2 printer's own colour rendering
 * for the intent chosen, set at the start of the job as LaserWriter 8
 * set it (malloc'd, or NULL). */
char *lw_color_features(const lw_layout *l)
{
    if (l->color != LW_COLOR_POSTSCRIPT)
        return NULL;
    static const char *const names[] = { "", "Perceptual", "RelativeColorimetric", "Saturation", "AbsoluteColorimetric" };
    const char *intent = l->intent > 0 && l->intent <= 4 ? names[l->intent] : "RelativeColorimetric";
    char *out = bb_malloc(256, BB_BYTES);
    if (out)
        snprintf(out, 256,
                 "[{\n%%%%BeginFeature: *ColorRendering %s\n/%s findcolorrendering pop /ColorRendering findresource "
                 "setcolorrendering\n%%%%EndFeature\n} stopped cleartomark\n",
                 intent, intent);
    return out;
}
