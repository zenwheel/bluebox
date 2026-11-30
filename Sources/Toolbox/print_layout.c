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

#include "colorsync.h"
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

/* Where a page's point goes on the sheet: x' = a x + c y + e,
 * y' = b x + d y + f (a scale, and for a turned page a quarter turn
 * clockwise as well). */
typedef struct {
    double a, b, c, d, e, f, s;
    bool turned;
} place;

static double tx(const place *p, double x, double y) { return p->a * x + p->c * y + p->e; }
static double ty(const place *p, double x, double y) { return p->b * x + p->d * y + p->f; }
static int16_t rnd(double v) { return (int16_t)lround(v); }
static mprect pr(const place *p, mprect r)
{
    double x0 = tx(p, r.left, r.top), y0 = ty(p, r.left, r.top), x1 = tx(p, r.right, r.bottom), y1 = ty(p, r.right, r.bottom);
    return (mprect){ rnd(fmin(y0, y1)), rnd(fmin(x0, x1)), rnd(fmax(y0, y1)), rnd(fmax(x0, x1)) };
}
static int16_t pl(const place *p, int d) { return (int16_t)(d ? fmax(1, lround(p->s * d)) : 0); }

/* ---- Colour ---- */

/* The Color Matching panel's Print for the job: Black and White (every
 * colour but white black, pictures dithered), Grayscale, or ColorSync
 * Color Matching to the printer profile (its world from the system
 * profile, once for graphics and once for pictures as Auto selection
 * picks their intents; pictures' through a table sampled from it). */
enum { LUT = 17 };
typedef struct {
    int mode;
    cs_xform *gfx, *img;
    uint32_t space;
    int n;
    float *lut;
} matching;

static int icc_intent(int intent, bool picture)
{
    switch (intent) {
    case LW_INTENT_PERCEPTUAL: return 0;
    case LW_INTENT_RELATIVE: return 1;
    case LW_INTENT_SATURATION: return 2;
    case LW_INTENT_ABSOLUTE: return 3;
    default: return picture ? 0 : 2; /* photographs perceptual, graphs and charts saturated */
    }
}

static void match_free(matching *m)
{
    cs_xform_free(m->gfx);
    if (m->img != m->gfx)
        cs_xform_free(m->img);
    bb_free(m->lut);
    memset(m, 0, sizeof *m);
}

static bool match_open(matching *m, const char *profile, int intent, const uint8_t *src, uint32_t ns, const uint8_t *dst,
                       uint32_t nd)
{
    (void)profile;
    cs_blob a = { src, ns }, b = { dst, nd };
    if (cs_space_channels(cs_be32(src + 16)) != 3)
        return false; /* QuickDraw's colours are RGB */
    for (int pic = 0; pic < 2; pic++) {
        cs_step st[2] = { { CS_STEP_TO_PCS, (uint32_t)icc_intent(intent, pic), a },
                          { CS_STEP_FROM_PCS, (uint32_t)icc_intent(intent, pic), b } };
        if (pic && icc_intent(intent, 1) == icc_intent(intent, 0)) {
            m->img = m->gfx;
            break;
        }
        cs_xform *x = cs_xform_new(st, 2);
        if (!x)
            return false;
        *(pic ? &m->img : &m->gfx) = x;
    }
    m->space = cs_xform_out_space(m->gfx);
    m->n = cs_space_channels(m->space);
    if (m->space != CS_SIG('R', 'G', 'B', ' ') && m->space != CS_SIG('C', 'M', 'Y', 'K') &&
        m->space != CS_SIG('G', 'R', 'A', 'Y'))
        return false;
    m->lut = bb_malloc(sizeof *m->lut * LUT * LUT * LUT * (size_t)m->n, BB_BYTES);
    if (!m->lut)
        return false;
    for (int r = 0; r < LUT; r++)
        for (int g = 0; g < LUT; g++)
            for (int bl = 0; bl < LUT; bl++) {
                double in[3] = { r / (LUT - 1.0), g / (LUT - 1.0), bl / (LUT - 1.0) }, out[CS_MAX_CHANNELS] = { 0 };
                cs_xform_run(m->img, in, out);
                float *e = m->lut + ((size_t)(r * LUT + g) * LUT + bl) * (size_t)m->n;
                for (int k = 0; k < m->n; k++)
                    e[k] = (float)fmin(1, fmax(0, out[k]));
            }
    return true;
}

static void match_color(const matching *m, const uint16_t rgb[3], uint16_t out[4])
{
    double in[3] = { rgb[0] / 65535.0, rgb[1] / 65535.0, rgb[2] / 65535.0 }, o[CS_MAX_CHANNELS] = { 0 };
    cs_xform_run(m->gfx, in, o);
    for (int k = 0; k < 4; k++)
        out[k] = k < m->n ? (uint16_t)lround(fmin(1, fmax(0, o[k])) * 65535) : 0;
}

/* A picture's pixel through the sampled table (trilinear). */
static void match_pixel(const matching *m, const uint8_t rgb[3], uint8_t *out)
{
    double f[3];
    int i0[3];
    for (int k = 0; k < 3; k++) {
        double v = rgb[k] * (LUT - 1) / 255.0;
        i0[k] = (int)v;
        if (i0[k] >= LUT - 1)
            i0[k] = LUT - 2;
        f[k] = v - i0[k];
    }
    for (int c = 0; c < m->n; c++) {
        double acc = 0;
        for (int corner = 0; corner < 8; corner++) {
            int dr = corner & 1, dg = (corner >> 1) & 1, db = (corner >> 2) & 1;
            double w = (dr ? f[0] : 1 - f[0]) * (dg ? f[1] : 1 - f[1]) * (db ? f[2] : 1 - f[2]);
            acc += w * m->lut[((size_t)((i0[0] + dr) * LUT + i0[1] + dg) * LUT + i0[2] + db) * (size_t)m->n + c];
        }
        out[c] = (uint8_t)lround(fmin(1, fmax(0, acc)) * 255);
    }
}

static void mono(uint16_t rgb[3], int mode)
{
    unsigned y = (rgb[0] * 299u + rgb[1] * 587u + rgb[2] * 114u) / 1000u;
    if (mode == LW_COLOR_BW) /* as on a black and white screen: all but white is black */
        y = rgb[0] == 0xFFFF && rgb[1] == 0xFFFF && rgb[2] == 0xFFFF ? 0xFFFF : 0;
    rgb[0] = rgb[1] = rgb[2] = (uint16_t)y;
}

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

/* A picture's pixels matched to the printer profile. */
static uint8_t *matched_image(laid_out *k, const uint8_t *px, size_t n, const matching *m)
{
    uint8_t *out = keep(k, n * (size_t)m->n);
    for (size_t i = 0; out && i < n; i++) {
        const uint8_t *c = px + 4 * i;
        uint8_t rgb[3] = { 255, 255, 255 };
        if (c[3])
            for (int ch = 0; ch < 3; ch++)
                rgb[ch] = (uint8_t)(c[ch] * 255 / c[3] > 255 ? 255 : c[ch] * 255 / c[3]);
        match_pixel(m, rgb, out + i * (size_t)m->n);
    }
    return out;
}

/* A picture's pixels a quarter turn clockwise (ch bytes a pixel). */
static uint8_t *turn_pixels(laid_out *k, const uint8_t *px, int w, int h, int ch)
{
    uint8_t *out = keep(k, (size_t)w * (size_t)h * (size_t)ch);
    if (!out)
        return NULL;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            memcpy(out + ((size_t)x * (size_t)h + (size_t)(h - 1 - y)) * (size_t)ch, px + ((size_t)y * (size_t)w + (size_t)x) * (size_t)ch,
                   (size_t)ch);
    return out;
}

static void copy_op(laid_out *k, machine_print_op *o, const machine_print_op *in, const place *p, mprect cell,
                    const matching *m)
{
    *o = *in;
    o->r = pr(p, in->r);
    if (in->kind == MACHINE_PRINT_RRECT)
        o->a = pl(p, p->turned ? in->b : in->a), o->b = pl(p, p->turned ? in->a : in->b);
    if (in->kind == MACHINE_PRINT_ARC && p->turned)
        o->a = (int16_t)(in->a + 90); /* (its angles from 12 o'clock, clockwise) */
    o->pen_w = pl(p, p->turned ? in->pen_h : in->pen_w), o->pen_h = pl(p, p->turned ? in->pen_w : in->pen_h);
    o->h0 = rnd(tx(p, in->h0, in->v0)), o->v0 = rnd(ty(p, in->h0, in->v0));
    o->h1 = rnd(tx(p, in->h1, in->v1)), o->v1 = rnd(ty(p, in->h1, in->v1));
    if (in->kind == MACHINE_PRINT_LINE && p->turned) {
        /* the pen hangs below and right of its point: turned, left of it */
        o->h0 = (int16_t)(o->h0 - o->pen_w);
        o->h1 = (int16_t)(o->h1 - o->pen_w);
    }
    if (in->kind == MACHINE_PRINT_TEXT) {
        o->size = (int16_t)fmax(1, lround(in->size * p->s));
        o->width = (int16_t)lround(in->width * p->s);
        /* about the same centre, turned with the page */
        bool rotated = in->angle != 0 || in->flip_h || in->flip_v;
        double ch = rotated ? in->rot_h : in->h0, cv = rotated ? in->rot_v : in->v0;
        o->rot_h = tx(p, ch, cv);
        o->rot_v = ty(p, ch, cv);
        if (p->turned) {
            o->angle = in->angle + 90;
            o->h0 = rnd(o->rot_h + p->s * (in->h0 - ch));
            o->v0 = rnd(o->rot_v + p->s * (in->v0 - cv));
        }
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
    int mode = m->mode;
    if (in->has_rgb && (mode == LW_COLOR_BW || mode == LW_COLOR_GRAY)) {
        mono(o->fg_rgb, mode);
        mono(o->bk_rgb, mode);
    }
    if (in->kind == MACHINE_PRINT_IMAGE && in->image && (mode == LW_COLOR_BW || mode == LW_COLOR_GRAY))
        o->image = recolor(k, in, mode);
    if (m->gfx) { /* ColorSync Color Matching to the printer profile */
        uint16_t f[3] = { 0, 0, 0 }, b[3] = { 0xFFFF, 0xFFFF, 0xFFFF };
        if (in->has_rgb) {
            memcpy(f, in->fg_rgb, sizeof f);
            memcpy(b, in->bk_rgb, sizeof b);
        } else if (!in->fg_black) {
            f[0] = f[1] = f[2] = 0xFFFF;
        }
        match_color(m, f, o->fg_dev);
        match_color(m, b, o->bk_dev);
        o->dev_space = m->space;
        if (in->kind == MACHINE_PRINT_IMAGE && in->image)
            o->image_dev = matched_image(k, in->image, (size_t)in->image_w * (size_t)in->image_h, m);
    }
    if (in->kind == MACHINE_PRINT_IMAGE && p->turned && o->image) {
        o->image = turn_pixels(k, o->image, in->image_w, in->image_h, 4);
        if (o->image_dev)
            o->image_dev = turn_pixels(k, o->image_dev, in->image_w, in->image_h, m->n);
        o->image_w = in->image_h;
        o->image_h = in->image_w;
    }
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

/* The ColorSync world for the job, when it matches to a printer profile;
 * the profile forgotten when it can't be used. */
static void open_matching(matching *m, machine_print_job *job, const lw_layout *l)
{
    memset(m, 0, sizeof *m);
    m->mode = l->color;
    if (l->color != LW_COLOR_COLORSYNC || !job->profile[0])
        return;
    uint32_t ns = 0, nd = 0;
    uint8_t *src = cs_profile_bytes(NULL, &ns), *dst = cs_profile_bytes(job->profile, &nd);
    bool ok = src && dst && match_open(m, job->profile, l->intent, src, ns, dst, nd);
    bb_host_free(src);
    bb_host_free(dst);
    if (!ok) {
        LOGF(LOG_UNIMPL, "LaserWriter: the printer profile %s can't be matched to; colours as drawn\n", job->profile);
        match_free(m);
        m->mode = l->color;
        job->profile[0] = 0;
    }
}

laid_out *print_lay_out(machine_print_job *job, const machine_print_page *pages, int n, const lw_layout *l)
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
    matching m;
    open_matching(&m, job, l);
    int W = job->page.right - job->page.left, H = job->page.bottom - job->page.top;
    /* The grid, its larger count along the sheet's longer side; the small
     * pages turned a quarter when that makes them bigger (two or six a
     * sheet), as the sheet is then read turned. */
    int cols, rows;
    grid(per, W > H, &cols, &rows);
    double s = per > 1 ? fmin(1.0 / cols, 1.0 / rows) : 1;
    bool turned = false;
    if (per > 1) {
        int tc, tr;
        grid(per, H > W, &tc, &tr); /* the sheet as it is read, turned */
        double st = fmin((double)H / tc / W, (double)W / tr / H);
        if (st > s * 1.01) {
            turned = true;
            s = st;
            cols = tc;
            rows = tr;
        }
    }
    /* the frame the grid is laid out in: the sheet, or the sheet turned
     * a quarter anticlockwise (its right edge the top) */
    int FW = turned ? H : W, FH = turned ? W : H;
    int res = job->vres > 0 ? job->vres : 72;
    for (int sh = 0; sh < sheets; sh++) {
        int nops = 0;
        for (int i = 0; i < per && sh * per + i < n; i++)
            nops += pages[sh * per + i].nops + 2;
        machine_print_op *ops = keep(k, sizeof *ops * (size_t)(nops ? nops : 1));
        if (!ops) {
            match_free(&m);
            print_layout_free(k);
            return NULL;
        }
        int at = 0;
        const char *setup = NULL;
        for (int i = 0; i < per && sh * per + i < n; i++) {
            const machine_print_page *pg = &pages[sh * per + i];
            if (!setup)
                setup = pg->setup;
            int c, r;
            if (l->down_first)
                r = i % rows, c = i / rows;
            else
                c = i % cols, r = i / cols;
            if (l->right_to_left)
                c = cols - 1 - c;
            double cw = (double)FW / cols, ch = (double)FH / rows;
            /* the page's top left in the frame, then in the sheet */
            double fx = c * cw + (cw - s * W) / 2, fy = r * ch + (ch - s * H) / 2;
            place p = { s, 0, 0, s, 0, 0, s, false };
            mprect cell;
            if (!turned) {
                p.e = job->page.left + fx - s * job->page.left;
                p.f = job->page.top + fy - s * job->page.top;
                cell = (mprect){ (int16_t)lround(job->page.top + r * ch), (int16_t)lround(job->page.left + c * cw),
                                 (int16_t)lround(job->page.top + (r + 1) * ch), (int16_t)lround(job->page.left + (c + 1) * cw) };
            } else {
                /* frame (u, v) is the sheet's (W - v, u): the page turned clockwise */
                p = (place){ 0, s, -s, 0, 0, 0, s, true };
                p.e = job->page.left + W - fy + s * job->page.top;
                p.f = job->page.top + fx - s * job->page.left;
                cell = (mprect){ (int16_t)lround(job->page.top + c * cw), (int16_t)lround(job->page.left + W - (r + 1) * ch),
                                 (int16_t)lround(job->page.top + (c + 1) * cw), (int16_t)lround(job->page.left + W - r * ch) };
            }
            if (per == 1)
                cell = job->paper;
            for (int o = 0; o < pg->nops; o++)
                copy_op(k, &ops[at++], &pg->ops[o], &p, cell, &m);
            at += border_ops(&ops[at], pr(&p, job->page), l->border, res, clip);
        }
        k->pages[sh] = (machine_print_page){ at, ops, setup };
    }
    k->npages = sheets;
    match_free(&m);
    return k;
}

const machine_print_page *print_laid_out_pages(const laid_out *k, int *n)
{
    *n = k ? k->npages : 0;
    return k ? k->pages : NULL;
}

/* ---- What an operation paints ---- */

static void op_colors(const machine_print_op *op, machine_print_color *fg, machine_print_color *bk)
{
    memset(fg, 0, sizeof *fg);
    memset(bk, 0, sizeof *bk);
    if (op->dev_space) {
        int n = op->dev_space == CS_SIG('C', 'M', 'Y', 'K') ? 4 : op->dev_space == CS_SIG('G', 'R', 'A', 'Y') ? 1 : 3;
        fg->space = bk->space = op->dev_space;
        fg->n = bk->n = n;
        for (int i = 0; i < n; i++) {
            fg->v[i] = op->fg_dev[i] / 65535.0;
            bk->v[i] = op->bk_dev[i] / 65535.0;
        }
        return;
    }
    fg->space = bk->space = CS_SIG('R', 'G', 'B', ' ');
    fg->n = bk->n = 3;
    for (int i = 0; i < 3; i++) {
        fg->v[i] = op->has_rgb ? op->fg_rgb[i] / 65535.0 : op->fg_black ? 0 : 1;
        bk->v[i] = op->has_rgb ? op->bk_rgb[i] / 65535.0 : 1;
    }
}

bool machine_print_paint(const machine_print_op *op, machine_print_color *c)
{
    machine_print_color fg, bk;
    op_colors(op, &fg, &bk);
    double cov = 0;
    for (int i = 0; i < 8; i++)
        for (int b = 0; b < 8; b++)
            cov += (op->pattern[i] >> b) & 1;
    cov /= 64;
    if (op->mode & 4) /* notPat and notSrc */
        cov = 1 - cov;
    switch (op->mode & 3) {
    case 0: /* copy: the pattern's foreground over its background */
        *c = fg;
        for (int i = 0; i < c->n; i++)
            c->v[i] = cov * fg.v[i] + (1 - cov) * bk.v[i];
        c->alpha = 1;
        return true;
    case 1: /* or: the foreground where the pattern is set */
        *c = fg;
        c->alpha = cov;
        return cov > 0;
    case 2: /* xor: inverting, which paper can't */
        return false;
    default: /* bic: the background where it is set */
        *c = bk;
        c->alpha = cov;
        return cov > 0;
    }
}

void machine_print_ink(const machine_print_op *op, machine_print_color *c)
{
    machine_print_color fg, bk;
    op_colors(op, &fg, &bk);
    *c = (op->mode & 3) == 3 ? bk : fg; /* srcBic: the background */
    c->alpha = 1;
}

void machine_print_over_paper(const machine_print_color *c, double *out)
{
    for (int i = 0; i < c->n; i++) {
        double paper = c->space == CS_SIG('C', 'M', 'Y', 'K') ? 0 : 1;
        out[i] = c->alpha * c->v[i] + (1 - c->alpha) * paper;
    }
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

/* A colour rendering dictionary for a printer profile with tables (CMYK
 * and the others cs_ps_rendering has no form for): CIE XYZ, cube roots
 * of it as A, B and C, to the device through a table sampled from the
 * profile's own PCS to device transform for the intent. */
enum { CRD_GRID = 17 };
static char *table_rendering(const uint8_t *dst, uint32_t nd, int intent)
{
    cs_step st = { CS_STEP_FROM_PCS, (uint32_t)intent, { dst, nd } };
    cs_xform *x = cs_xform_new(&st, 1);
    if (!x)
        return NULL;
    int m = cs_space_channels(cs_xform_out_space(x));
    bool lab = cs_xform_in_space(x) == CS_SIG('L', 'a', 'b', ' ');
    size_t cap = (size_t)CRD_GRID * CRD_GRID * CRD_GRID * (size_t)m * 2 + CRD_GRID * 8 + 2048;
    char *out = bb_host_malloc(cap);
    if (!out || m < 1 || m > 4) {
        cs_xform_free(x);
        bb_host_free(out);
        return NULL;
    }
    size_t len = (size_t)snprintf(out, cap,
                                  "<<\n/ColorRenderingType 1\n/WhitePoint [%.4f %.4f %.4f]\n"
                                  "/EncodeABC [{%.4f div 0 max 1 min 0.33333 exp} bind {0 max 1 min 0.33333 exp} bind "
                                  "{%.4f div 0 max 1 min 0.33333 exp} bind]\n/RangeABC [0 1 0 1 0 1]\n/RenderTable [%d %d %d [\n",
                                  cs_d50[0], cs_d50[1], cs_d50[2], cs_d50[0], cs_d50[2], CRD_GRID, CRD_GRID, CRD_GRID);
    for (int a = 0; a < CRD_GRID; a++) {
        out[len++] = '<';
        for (int b = 0; b < CRD_GRID; b++)
            for (int c = 0; c < CRD_GRID; c++) {
                double g[3] = { a / (CRD_GRID - 1.0), b / (CRD_GRID - 1.0), c / (CRD_GRID - 1.0) };
                double xyz[3] = { g[0] * g[0] * g[0] * cs_d50[0], g[1] * g[1] * g[1], g[2] * g[2] * g[2] * cs_d50[2] };
                double in[3], o[CS_MAX_CHANNELS] = { 0 };
                if (lab)
                    cs_xyz_to_lab(xyz, cs_d50, in);
                else
                    memcpy(in, xyz, sizeof in);
                cs_xform_run(x, in, o);
                for (int k = 0; k < m; k++)
                    len += (size_t)snprintf(out + len, cap - len, "%02x", (int)lround(fmin(1, fmax(0, o[k])) * 255));
            }
        len += (size_t)snprintf(out + len, cap - len, ">\n");
    }
    len += (size_t)snprintf(out + len, cap - len, "] %d", m);
    for (int k = 0; k < m; k++)
        len += (size_t)snprintf(out + len, cap - len, " {} bind");
    snprintf(out + len, cap - len, "]\n>>\n");
    cs_xform_free(x);
    return out;
}

/* PostScript Color Matching: the Level 2 printer's own colour rendering
 * for the intent chosen, set at the start of the job as LaserWriter 8
 * set it, or with a printer profile chosen the rendering made from it
 * (malloc'd, or NULL). */
char *lw_color_features(const lw_layout *l)
{
    if (l->color != LW_COLOR_POSTSCRIPT)
        return NULL;
    static const char *const names[] = { "", "Perceptual", "RelativeColorimetric", "Saturation", "AbsoluteColorimetric" };
    const char *intent = l->intent > 0 && l->intent <= 4 ? names[l->intent] : "RelativeColorimetric";
    char path[PATH_MAX];
    char *crd = NULL;
    if (l->profile[0] && lw_profile_path(l->profile, path, sizeof path)) {
        uint32_t ns = 0, nd = 0;
        uint8_t *src = cs_profile_bytes(NULL, &ns), *dst = cs_profile_bytes(path, &nd);
        int ii = l->intent > 0 && l->intent <= 4 ? icc_intent(l->intent, false) : 1;
        if (src && dst) {
            crd = cs_ps_rendering((cs_blob){ src, ns }, (cs_blob){ dst, nd });
            if (!crd)
                crd = table_rendering(dst, nd, ii);
        }
        bb_host_free(src);
        bb_host_free(dst);
        if (!crd)
            LOGF(LOG_UNIMPL, "LaserWriter: no colour rendering from the profile %s; the printer's own\n", path);
    }
    size_t need = 512 + (crd ? strlen(crd) : 0);
    char *out = bb_malloc(need, BB_BYTES);
    if (out && crd)
        snprintf(out, need,
                 "[{\n%%%%BeginFeature: *ColorRendering %s\n%s/ProfileCRD exch /ColorRendering defineresource "
                 "setcolorrendering\n%%%%EndFeature\n} stopped cleartomark\n",
                 intent, crd);
    else if (out)
        snprintf(out, need,
                 "[{\n%%%%BeginFeature: *ColorRendering %s\n/%s findcolorrendering pop /ColorRendering findresource "
                 "setcolorrendering\n%%%%EndFeature\n} stopped cleartomark\n",
                 intent, intent);
    bb_host_free(crd);
    return out;
}

/* PostScript Color Matching's colour space for the job's colours: the
 * system profile's, CIE-based (bb_host_free), or NULL. */
char *lw_color_space(const lw_layout *l)
{
    if (l->color != LW_COLOR_POSTSCRIPT)
        return NULL;
    uint32_t ns = 0;
    uint8_t *src = cs_profile_bytes(NULL, &ns);
    char *csa = src ? cs_ps_color_space((cs_blob){ src, ns }) : NULL;
    bb_host_free(src);
    return csa;
}
