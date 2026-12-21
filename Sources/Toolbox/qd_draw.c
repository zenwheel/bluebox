/*
 * QuickDraw drawing: every shape becomes a region, is clipped to the port,
 * and is filled with a pattern and transfer mode.  Pixels are 1-bit (and
 * 8-bit for offscreen pixmaps); colour goes through the port's foreground
 * and background.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "m68k.h"
#include "machine.h"
#include "qd_internal.h"
#include "tb_internal.h"
#include "trap.h"

enum { srcCopy = 0, srcOr, srcXor, srcBic, notSrcCopy, notSrcOr, notSrcXor, notSrcBic };
enum { patCopy = 8, patOr, patXor, patBic, notPatCopy, notPatOr, notPatXor, notPatBic };

bool qd_region_recording(void);
void qd_region_record(const hrgn *shape);
void qd_region_record_line(int h0, int v0, int h1, int v1);

/* Fill one row span [c0, c1) of bitmap row `row`. */
static void fill_span_1bpp(const pixdst *d, int row, int c0, int c1, uint8_t pat, int mode, uint32_t fg, uint32_t bk)
{
    gaddr rowp = d->base + (uint32_t)row * d->row_bytes;
    if (mode & 4)
        pat = (uint8_t)~pat;
    uint8_t fgm = fg ? 0xFF : 0x00, bkm = bk ? 0xFF : 0x00;
    for (int byte = c0 >> 3; byte <= (c1 - 1) >> 3; byte++) {
        int b0 = byte * 8 > c0 ? byte * 8 : c0;
        int b1 = byte * 8 + 8 < c1 ? byte * 8 + 8 : c1;
        uint8_t m = (uint8_t)((0xFF >> (b0 - byte * 8)) & (0xFF << (byte * 8 + 8 - b1)));
        gaddr a = rowp + (uint32_t)byte;
        uint8_t v = rd8(a), sel;
        switch (mode & 3) {
        case 0: v = (uint8_t)((v & ~m) | (((pat & fgm) | (~pat & bkm)) & m)); break;
        case 1: sel = pat & m; v = (uint8_t)((v & ~sel) | (fgm & sel)); break;
        case 2: v ^= pat & m; break;
        default: sel = pat & m; v = (uint8_t)((v & ~sel) | (bkm & sel)); break;
        }
        wr8(a, v);
    }
}

static uint16_t arith(int mode, uint32_t s, uint32_t d, uint32_t op);

/* The pen in an arithmetic mode (blend, addOver ... adMin) on a colour
 * port: the pattern picks the foreground or background colour as the
 * source, combined with each pixel as CopyBits combines them (programs
 * tint and dim this way: Netscape Navigator's buttons).  transparent
 * leaves alone the pixels whose source is the background colour: the
 * pattern's 0 bits, and its 1 bits too when the foreground is the same
 * colour.  Like the other pattern modes, 40..47 are 32..39 with the
 * pattern bit (8) set, and Color QuickDraw ignores that bit: The
 * Journeyman Project goes over its buttons in mode 44 with white on
 * white, which leaves them as they are. */
static bool fill_region_arith(gaddr port, const hrgn *r, const pixdst *d, const uint8_t pat[8], int mode)
{
    int am = mode & 0x3F;
    if (am >= 40 && am <= 47)
        am -= 8;
    if (am < 32 || am > 39 || d->depth == 1 || !qd_port_is_color(port))
        return false;
    uint16_t fg[3], bk[3], op[3];
    for (int k = 0; k < 3; k++) {
        fg[k] = rd16(port + CGrafPort_rgbFgColor_off + (uint32_t)k * 2);
        bk[k] = rd16(port + CGrafPort_rgbBkColor_off + (uint32_t)k * 2);
    }
    if (qd_cs_match && cs_qd_matching(port)) {
        cs_qd_match(port, fg);
        cs_qd_match(port, bk);
    }
    qd_port_op_color(port, op);
    bool fg_is_bk = qd_rgb_px(d->depth, d->ctab, fg) == qd_rgb_px(d->depth, d->ctab, bk);
    for (int i = 0; i < r->nbands; i++) {
        const rband *b = &r->bands[i];
        for (int y = b->top; y < b->bottom; y++) {
            int row = y - d->bounds.top;
            uint8_t p = pat[row & 7];
            for (int k = 0; k < b->n; k += 2) {
                int c0 = b->x[k] - d->bounds.left, c1 = b->x[k + 1] - d->bounds.left;
                for (int c = c0; c < c1; c++) {
                    int s = (p >> (7 - (c & 7))) & 1;
                    if (am == 36 && (!s || fg_is_bk)) /* transparent */
                        continue;
                    const uint16_t *src = s ? fg : bk;
                    uint16_t dc[3];
                    if (am == 36) {
                        memcpy(dc, src, sizeof dc);
                    } else {
                        qd_px_rgb(d->depth, d->ctab, get_px(d, c, row), dc);
                        for (int q = 0; q < 3; q++)
                            dc[q] = arith(am, src[q], dc[q], op[q]);
                    }
                    put_px(d, c, row, qd_rgb_px(d->depth, d->ctab, dc));
                }
            }
        }
    }
    return true;
}

/* A region's area in pixels, for the time drawing it takes. */
static uint64_t region_area(const hrgn *r)
{
    uint64_t n = 0;
    for (int i = 0; i < r->nbands; i++) {
        const rband *b = &r->bands[i];
        uint64_t w = 0;
        for (int k = 0; k + 1 < b->n; k += 2)
            w += (uint64_t)(b->x[k + 1] - b->x[k]);
        n += w * (uint64_t)(b->bottom - b->top);
    }
    return n;
}

void qd_fill_region(gaddr port, const hrgn *shape, const uint8_t pat[8], int mode)
{
    hrgn r;
    hrgn_init(&r);
    qd_port_clip(port, &r);
    hrgn_op(&r, shape, &r, RGN_SECT);
    machine_charge_pixels(region_area(&r));
    pixdst d = qd_port_pixels(port);
    bool watched = qd_drawn_area(&d, hrgn_bbox(&r));
    if (fill_region_arith(port, &r, &d, pat, mode)) {
        qd_drawn_resume(watched);
        hrgn_free(&r);
        return;
    }
    uint32_t fg, bk, inv = px_mask(d.depth);
    qd_port_bits(port, &fg, &bk);
    for (int i = 0; i < r.nbands; i++) {
        const rband *b = &r.bands[i];
        for (int y = b->top; y < b->bottom; y++) {
            int row = y - d.bounds.top;
            uint8_t p = pat[row & 7];
            for (int k = 0; k < b->n; k += 2) {
                int c0 = b->x[k] - d.bounds.left, c1 = b->x[k + 1] - d.bounds.left;
                if (d.depth == 1) {
                    fill_span_1bpp(&d, row, c0, c1, p, mode, fg, bk);
                } else {
                    /* A run at a time: the destination read first where
                     * the mode needs it. */
                    uint32_t vals[256];
                    for (int c = c0; c < c1;) {
                        int n = c1 - c < 256 ? c1 - c : 256;
                        if ((mode & 3) != 0)
                            qd_get_row(&d, c, c + n, row, vals);
                        for (int j = 0; j < n; j++) {
                            int s = (p >> (7 - ((c + j) & 7))) & 1;
                            vals[j] = apply_mode(mode, s, (mode & 3) ? vals[j] : 0, fg, bk, inv);
                        }
                        qd_put_row(&d, c, c + n, row, vals);
                        c += n;
                    }
                }
            }
        }
    }
    qd_drawn_resume(watched);
    hrgn_free(&r);
}

gaddr qd_fill_pixpat;

/* The port's pixel pattern for the pen (0), background (1) or fill (2)
 * when it has colours of its own. */
static gaddr port_pixpat(gaddr port, int which)
{
    if (!qd_port_is_color(port))
        return 0;
    uint32_t off = which == 0 ? CGrafPort_pnPixPat_off : which == 1 ? CGrafPort_bkPixPat_off : CGrafPort_fillPixPat_off;
    gaddr h = rd32(port + off);
    return h && rd32(h) && (int16_t)rd16(rd32(h) + PixPat_patType_off) != 0 ? h : 0;
}

/* Filling with a pixel pattern's own colours: on colour screens, in the
 * copy modes (the others, and one bit deep, use its black-and-white form).
 * The pattern lines up with the port's pixels, as 8x8 patterns do. */
static bool fill_region_pixpat(gaddr port, const hrgn *shape, gaddr pp, int mode)
{
    if (!pp || (mode & 3) != 0)
        return false;
    pixdst d = qd_port_pixels(port);
    if (d.depth == 1)
        return false;
    int w, h;
    uint16_t (*rgb)[3];
    if (!qd_pixpat_image(pp, &w, &h, &rgb))
        return false;
    uint32_t *px = bb_malloc(sizeof *px * (size_t)w * (size_t)h, BB_BYTES);
    bool matched = qd_cs_match && cs_qd_matching(port);
    for (int i = 0; i < w * h; i++) {
        uint16_t c[3] = { rgb[i][0], rgb[i][1], rgb[i][2] };
        if (matched)
            cs_qd_match(port, c);
        if (mode & 4)
            for (int k = 0; k < 3; k++)
                c[k] = (uint16_t)~c[k];
        px[i] = qd_rgb_px(d.depth, d.ctab, c);
    }
    bb_free(rgb);
    hrgn r;
    hrgn_init(&r);
    qd_port_clip(port, &r);
    hrgn_op(&r, shape, &r, RGN_SECT);
    bool watched = qd_drawn_area(&d, hrgn_bbox(&r));
    /* At 8, 16 and 32 bits each of the pattern's rows is laid out as
     * stored, repeated over the destination's width and one pattern more,
     * so a run is one copy from where it starts in the pattern.  Other
     * depths build each run's values. */
    int bytes = d.depth / 8;
    qrect box = hrgn_bbox(&r);
    int span = box.right - box.left;
    uint8_t *tiles = NULL;
    size_t tile_row = 0;
    if ((d.depth == 8 || d.depth == 16 || d.depth == 32) && span > 0) {
        tile_row = (size_t)(span + w) * (size_t)bytes;
        tiles = bb_malloc(tile_row * (size_t)h, BB_BYTES);
        for (int y = 0; y < h; y++)
            for (int x = 0; x < span + w; x++) {
                uint32_t v = px[(size_t)y * (size_t)w + (size_t)(x % w)];
                uint8_t *o = tiles + (size_t)y * tile_row + (size_t)x * (size_t)bytes;
                if (bytes == 1) {
                    o[0] = (uint8_t)v;
                } else if (bytes == 2) {
                    o[0] = (uint8_t)(v >> 8);
                    o[1] = (uint8_t)v;
                } else { /* as put_px stores it */
                    o[0] = 0;
                    o[1] = (uint8_t)(v >> 16);
                    o[2] = (uint8_t)(v >> 8);
                    o[3] = (uint8_t)v;
                }
            }
    }
    uint32_t vals[256];
    for (int i = 0; i < r.nbands; i++) {
        const rband *b = &r.bands[i];
        for (int y = b->top; y < b->bottom; y++) {
            int row = y - d.bounds.top, pr = ((row % h) + h) % h;
            const uint32_t *line = px + (size_t)pr * (size_t)w;
            for (int k = 0; k < b->n; k += 2) {
                int c = b->x[k] - d.bounds.left, end = b->x[k + 1] - d.bounds.left;
                if (tiles && end > c) {
                    if (__builtin_expect(g_qd_drawn_watch, 0))
                        qd_drawn(&d, c, row, end, row + 1);
                    gput(d.base + (uint32_t)row * d.row_bytes + (uint32_t)(c * bytes),
                         tiles + (size_t)pr * tile_row + (size_t)(((c % w) + w) % w) * (size_t)bytes,
                         (uint32_t)((end - c) * bytes));
                    continue;
                }
                while (c < end) {
                    int n = end - c < 256 ? end - c : 256;
                    for (int j = 0, at = ((c % w) + w) % w; j < n; j++) {
                        vals[j] = line[at];
                        if (++at == w)
                            at = 0;
                    }
                    qd_put_row(&d, c, c + n, row, vals);
                    c += n;
                }
            }
        }
    }
    bb_free(tiles);
    qd_drawn_resume(watched);
    hrgn_free(&r);
    bb_free(px);
    return true;
}

/* Highlighting (HiliteMode's bit cleared before an invert, or the pen's
 * hilite mode): the background colour and the highlight colour (HiliteRGB)
 * change places; other colours stay.  On one bit it is an ordinary invert. */
enum { hilite = 50 };

static bool hilite_requested(gaddr port)
{
    return !(rd8(LM_HiliteMode) & 0x80) || (GrafPort_pnMode(port) & 0x3F) == hilite;
}

static void hilite_region(gaddr port, const hrgn *shape)
{
    wr8(LM_HiliteMode, (uint8_t)(rd8(LM_HiliteMode) | 0x80)); /* for one operation only */
    pixdst d = qd_port_pixels(port);
    if (d.depth == 1) {
        qd_fill_region(port, shape, qd_pat_black, patXor);
        return;
    }
    hrgn r;
    hrgn_init(&r);
    qd_port_clip(port, &r);
    hrgn_op(&r, shape, &r, RGN_SECT);
    uint32_t fg, bk;
    qd_port_bits(port, &fg, &bk);
    uint16_t rgb[3] = { rd16(LM_HiliteRGB), rd16(LM_HiliteRGB + 2), rd16(LM_HiliteRGB + 4) };
    uint32_t hi = qd_rgb_px(d.depth, d.ctab, rgb);
    for (int i = 0; i < r.nbands; i++) {
        const rband *b = &r.bands[i];
        for (int y = b->top; y < b->bottom; y++)
            for (int k = 0; k < b->n; k += 2)
                for (int x = b->x[k]; x < b->x[k + 1]; x++) {
                    int c = x - d.bounds.left, row = y - d.bounds.top;
                    uint32_t v = get_px(&d, c, row);
                    if (v == bk)
                        put_px(&d, c, row, hi);
                    else if (v == hi)
                        put_px(&d, c, row, bk);
                }
    }
    hrgn_free(&r);
}

/* TextEdit's selection: highlighted, as Color QuickDraw's TextEdit
 * clears HiliteMode's bit before each invert. */
void qd_hilite_region(gaddr port, const hrgn *shape) { hilite_region(port, shape); }

/* ---------------------------------------------------------------------- */
/* Shapes */

void qd_oval_region(hrgn *out, qrect r)
{
    hrgn_rect(out, (qrect){ 0, 0, 0, 0 });
    int w = r.right - r.left, h = r.bottom - r.top;
    if (w <= 0 || h <= 0)
        return;
    double a = w / 2.0, b = h / 2.0, cx = r.left + a, cy = r.top + b;
    for (int y = r.top; y < r.bottom; y++) {
        double dy = (y + 0.5 - cy) / b;
        double t = 1.0 - dy * dy;
        if (t < 0)
            continue;
        double dx = a * sqrt(t);
        int x0 = (int)lround(cx - dx), x1 = (int)lround(cx + dx);
        hrgn_add_row(out, y, x0, x1);
    }
}

void qd_rrect_region(hrgn *out, qrect r, int ow, int oh)
{
    int w = r.right - r.left, h = r.bottom - r.top;
    if (ow > w)
        ow = w;
    if (oh > h)
        oh = h;
    if (ow <= 0 || oh <= 0) {
        hrgn_rect(out, r);
        return;
    }
    hrgn_rect(out, (qrect){ 0, 0, 0, 0 });
    double a = ow / 2.0, b = oh / 2.0;
    for (int y = r.top; y < r.bottom; y++) {
        double inset = 0;
        double yc = y + 0.5;
        double dy = 0;
        if (yc < r.top + b)
            dy = (r.top + b - yc) / b;
        else if (yc > r.bottom - b)
            dy = (yc - (r.bottom - b)) / b;
        if (dy > 0) {
            double t = 1.0 - dy * dy;
            inset = a - (t > 0 ? a * sqrt(t) : 0);
        }
        hrgn_add_row(out, y, (int)lround(r.left + inset), (int)lround(r.right - inset));
    }
}

void qd_line_region(hrgn *out, int h0, int v0, int h1, int v1, int pw, int ph)
{
    hrgn_rect(out, (qrect){ 0, 0, 0, 0 });
    if (pw <= 0 || ph <= 0)
        return;
    int top = v0 < v1 ? v0 : v1, bottom = (v0 > v1 ? v0 : v1) + ph;
    int nrows = bottom - top;
    int16_t (*rows)[2] = bb_malloc((size_t)nrows * sizeof *rows, BB_BYTES);
    for (int i = 0; i < nrows; i++) {
        rows[i][0] = 32767;
        rows[i][1] = -32768;
    }
    int dx = abs(h1 - h0), dy = -abs(v1 - v0);
    int sx = h0 < h1 ? 1 : -1, sy = v0 < v1 ? 1 : -1;
    int err = dx + dy, x = h0, y = v0;
    for (;;) {
        for (int k = 0; k < ph; k++) {
            int i = y + k - top;
            if (x < rows[i][0])
                rows[i][0] = (int16_t)x;
            if (x + pw > rows[i][1])
                rows[i][1] = (int16_t)(x + pw);
        }
        if (x == h1 && y == v1)
            break;
        int e2 = 2 * err;
        if (e2 >= dy) {
            err += dy;
            x += sx;
        }
        if (e2 <= dx) {
            err += dx;
            y += sy;
        }
    }
    hrgn_from_rows(out, top, nrows, (const int16_t (*)[2])rows);
    bb_free(rows);
}

/* Restrict a region to an arc: angles in degrees clockwise from 12 o'clock. */
static void arc_mask(hrgn *shape, qrect r, int start, int angle)
{
    if (angle >= 360 || angle <= -360)
        return;
    if (angle < 0) {
        start += angle;
        angle = -angle;
    }
    start = ((start % 360) + 360) % 360;
    double cx = (r.left + r.right) / 2.0, cy = (r.top + r.bottom) / 2.0;
    double w = r.right - r.left, h = r.bottom - r.top;
    hrgn out;
    hrgn_init(&out);
    for (int i = 0; i < shape->nbands; i++) {
        const rband *b = &shape->bands[i];
        for (int y = b->top; y < b->bottom; y++) {
            for (int k = 0; k < b->n; k += 2) {
                int run = -1;
                for (int x = b->x[k]; x <= b->x[k + 1]; x++) {
                    bool in = false;
                    if (x < b->x[k + 1]) {
                        double dx = (x + 0.5 - cx) / (w ? w : 1), dyy = (y + 0.5 - cy) / (h ? h : 1);
                        double a = atan2(dx, -dyy) * 180.0 / M_PI;
                        if (a < 0)
                            a += 360;
                        double rel = a - start;
                        if (rel < 0)
                            rel += 360;
                        in = rel <= angle;
                    }
                    if (in && run < 0)
                        run = x;
                    if (!in && run >= 0) {
                        hrgn tmp;
                        hrgn_init(&tmp);
                        hrgn_rect(&tmp, (qrect){ (int16_t)y, (int16_t)run, (int16_t)(y + 1), (int16_t)x });
                        hrgn_op(&out, &out, &tmp, RGN_UNION);
                        hrgn_free(&tmp);
                        run = -1;
                    }
                }
            }
        }
    }
    hrgn_free(shape);
    *shape = out;
}

/* ---------------------------------------------------------------------- */
/* Verbs: frame, paint, erase, invert, fill */

enum { V_FRAME, V_PAINT, V_ERASE, V_INVERT, V_FILL };

static void pen_size(gaddr port, int *pw, int *ph)
{
    uint32_t s = rd32(port + GrafPort_pnSize_off);
    *pw = pt_h(s);
    *ph = pt_v(s);
}

/* The shape being drawn, for recording ports (printing) and pictures:
 * polygons and regions also keep their handle. */
static struct {
    int kind;
    qrect r;
    int a, b;
    gaddr poly, rgn;
} geom;

static void set_geom(int kind, qrect r, int a, int b)
{
    geom.kind = kind;
    geom.r = r;
    geom.a = a;
    geom.b = b;
    geom.poly = geom.rgn = 0;
}

/* The shape's opcode in a picture (frameRect ...), less the verb. */
static int pic_opbase(void)
{
    switch (geom.kind) {
    case MACHINE_PRINT_RECT: return 0x30;
    case MACHINE_PRINT_RRECT: return 0x40;
    case MACHINE_PRINT_OVAL: return 0x50;
    case MACHINE_PRINT_ARC: return 0x60;
    default: return geom.poly ? 0x70 : geom.rgn ? 0x80 : 0;
    }
}

static void record_verb(gaddr port, int verb, const hrgn *shape, const hrgn *frame, gaddr pat)
{
    uint8_t p[8];
    int mode;
    switch (verb) {
    case V_FRAME:
    case V_PAINT:
        if (verb == V_FRAME && GrafPort_pnVis(port) < 0)
            return;
        qd_port_pattern(port, 0, p);
        mode = GrafPort_pnMode(port);
        break;
    case V_ERASE:
        qd_port_pattern(port, 1, p);
        mode = patCopy;
        break;
    case V_INVERT:
        memcpy(p, qd_pat_black, 8);
        mode = patXor;
        break;
    default:
        gget(p, pat, 8);
        mode = patCopy;
        break;
    }
    qd_rec_shape(port, geom.kind, verb, geom.r, geom.a, geom.b, verb == V_FRAME ? frame : shape, p, mode);
}

/* Perform a verb on a filled shape; `frame` is the shape's outline region. */
static void do_verb(int verb, const hrgn *shape, const hrgn *frame, gaddr pat)
{
    gaddr port = qd_port();
    if (!port)
        return;
    if (qd_rec_active(port))
        record_verb(port, verb, shape, frame, pat);
    uint8_t p[8];
    if (qd_pic_of(port) && pic_opbase()) {
        if (verb == V_FILL)
            gget(p, pat, 8);
        qd_pic_shape(port, pic_opbase(), verb, geom.r, geom.a, geom.b, geom.poly ? geom.poly : geom.rgn, p);
    }
    /* Recording a region, a framed shape bounds it: what it encloses goes
     * in (exclusive-or with the rest), and nothing is drawn, the pen being
     * hidden while a region is open. */
    if (verb == V_FRAME && qd_region_recording()) {
        qd_region_record(shape);
        return;
    }
    /* A hidden pen draws nothing (a picture being recorded hides it). */
    if (GrafPort_pnVis(port) < 0)
        return;
    switch (verb) {
    case V_FRAME:
        if (fill_region_pixpat(port, frame, port_pixpat(port, 0), GrafPort_pnMode(port)))
            break;
        qd_port_pattern(port, 0, p);
        qd_fill_region(port, frame, p, GrafPort_pnMode(port));
        break;
    case V_PAINT:
        if ((GrafPort_pnMode(port) & 0x3F) == hilite) {
            hilite_region(port, shape);
            break;
        }
        if (fill_region_pixpat(port, shape, port_pixpat(port, 0), GrafPort_pnMode(port)))
            break;
        qd_port_pattern(port, 0, p);
        qd_fill_region(port, shape, p, GrafPort_pnMode(port));
        break;
    case V_ERASE:
        if (fill_region_pixpat(port, shape, port_pixpat(port, 1), patCopy))
            break;
        qd_port_pattern(port, 1, p);
        qd_fill_region(port, shape, p, patCopy);
        break;
    case V_INVERT:
        if (hilite_requested(port))
            hilite_region(port, shape);
        else
            qd_fill_region(port, shape, qd_pat_black, patXor);
        break;
    default:
        if (fill_region_pixpat(port, shape, qd_fill_pixpat, patCopy))
            break;
        gget(p, pat, 8);
        if (!qd_port_is_color(port))
            gmemcpy(port + GrafPort_fillPat_off, pat, 8);
        qd_fill_region(port, shape, p, patCopy);
        break;
    }
}

/* ---------------------------------------------------------------------- */
/* Bottlenecks: an application that puts its own procedures in the port's
 * grafProcs gets every drawing call; its procedures usually draw through
 * the Std routines.  Our own routines in the table are called directly. */

static gaddr bottleneck(uint32_t off)
{
    gaddr port = qd_port();
    gaddr procs = port ? GrafPort_grafProcs(port) : 0;
    gaddr p = procs ? rd32(procs + off) : 0;
    return p && native_index_for(p) < 0 ? p : 0;
}

/* The pattern a Std routine fills with: the port's fill pattern. */
static gaddr port_fill(int verb)
{
    gaddr port = qd_port();
    if (verb != V_FILL || !port)
        return 0;
    if (qd_port_is_color(port)) {
        gaddr pp = rd32(port + CGrafPort_fillPixPat_off);
        if (pp && rd32(pp))
            return rd32(pp) + PixPat_pat1Data_off;
    }
    return port + GrafPort_fillPat_off;
}

/* Before a Fill call goes to a bottleneck, the pattern goes in the port. */
static void set_fill(int verb, gaddr pat)
{
    gaddr dst = port_fill(verb);
    if (dst && pat)
        gmemcpy(dst, pat, 8);
}

/* A drawing in the current port's coordinates, given to the screen-mode
 * check when the port draws on the screen: what reaches it, within the
 * port's visRgn and clipRgn (an invisible window's drawing doesn't). */
static void note_screen_draw(qrect q)
{
    gaddr port = qd_port();
    if (!port || qd_port_pixels(port).base != rd32(LM_ScrnBase))
        return;
    hrgn clip, r;
    hrgn_init(&clip);
    hrgn_init(&r);
    qd_port_clip(port, &clip);
    hrgn_rect(&r, q);
    hrgn_op(&r, &r, &clip, RGN_SECT);
    qrect b = hrgn_bbox(&r);
    bool empty = hrgn_empty(&r);
    hrgn_free(&clip);
    hrgn_free(&r);
    if (empty)
        return;
    pixdst d = qd_port_pixels(port);
    display_note_screen_draw((qrect){ (int16_t)(b.top - d.bounds.top), (int16_t)(b.left - d.bounds.left),
                                      (int16_t)(b.bottom - d.bounds.top), (int16_t)(b.right - d.bounds.left) });
}

static void verb_rect(int verb, gaddr r, gaddr pat)
{
    qrect q = qrect_get(r);
    if (verb != V_FRAME)
        note_screen_draw(q);
    hrgn shape, frame, inner;
    hrgn_init(&shape);
    hrgn_init(&frame);
    hrgn_init(&inner);
    hrgn_rect(&shape, q);
    if (verb == V_FRAME) {
        int pw, ph;
        pen_size(qd_port(), &pw, &ph);
        hrgn_rect(&inner, (qrect){ (int16_t)(q.top + ph), (int16_t)(q.left + pw), (int16_t)(q.bottom - ph),
                                   (int16_t)(q.right - pw) });
        hrgn_op(&frame, &shape, &inner, RGN_DIFF);
    }
    set_geom(MACHINE_PRINT_RECT, q, 0, 0);
    do_verb(verb, &shape, &frame, pat);
    hrgn_free(&shape);
    hrgn_free(&frame);
    hrgn_free(&inner);
}

static void rect_entry(int verb, gaddr r, gaddr pat)
{
    gaddr proc = bottleneck(QDProcs_rectProc_off);
    if (!proc) {
        verb_rect(verb, r, pat);
        return;
    }
    set_fill(verb, pat);
    gaddr sp0 = g_cpu->a[7];
    cpu_push16(g_cpu, (uint16_t)(verb << 8));
    cpu_push32(g_cpu, r);
    guest_call(proc);
    guest_result(sp0, 0);
}

void tb_FrameRect(gaddr r) { rect_entry(V_FRAME, r, 0); }
void tb_PaintRect(gaddr r) { rect_entry(V_PAINT, r, 0); }
void tb_EraseRect(gaddr r) { rect_entry(V_ERASE, r, 0); }
void tb_InvertRect(gaddr r) { rect_entry(V_INVERT, r, 0); }
void tb_FillRect(gaddr r, gaddr pat) { rect_entry(V_FILL, r, pat); }
void tb_StdRect(int8_t v, gaddr r) { verb_rect(v, r, port_fill(v)); }

static void verb_oval(int verb, gaddr r, gaddr pat)
{
    qrect q = qrect_get(r);
    hrgn shape, frame, inner;
    hrgn_init(&shape);
    hrgn_init(&frame);
    hrgn_init(&inner);
    qd_oval_region(&shape, q);
    if (verb == V_FRAME) {
        int pw, ph;
        pen_size(qd_port(), &pw, &ph);
        qd_oval_region(&inner, (qrect){ (int16_t)(q.top + ph), (int16_t)(q.left + pw), (int16_t)(q.bottom - ph),
                                        (int16_t)(q.right - pw) });
        hrgn_op(&frame, &shape, &inner, RGN_DIFF);
    }
    set_geom(MACHINE_PRINT_OVAL, q, 0, 0);
    do_verb(verb, &shape, &frame, pat);
    hrgn_free(&shape);
    hrgn_free(&frame);
    hrgn_free(&inner);
}

static void oval_entry(int verb, gaddr r, gaddr pat)
{
    gaddr proc = bottleneck(QDProcs_ovalProc_off);
    if (!proc) {
        verb_oval(verb, r, pat);
        return;
    }
    set_fill(verb, pat);
    gaddr sp0 = g_cpu->a[7];
    cpu_push16(g_cpu, (uint16_t)(verb << 8));
    cpu_push32(g_cpu, r);
    guest_call(proc);
    guest_result(sp0, 0);
}

void tb_FrameOval(gaddr r) { oval_entry(V_FRAME, r, 0); }
void tb_PaintOval(gaddr r) { oval_entry(V_PAINT, r, 0); }
void tb_EraseOval(gaddr r) { oval_entry(V_ERASE, r, 0); }
void tb_InvertOval(gaddr r) { oval_entry(V_INVERT, r, 0); }
void tb_FillOval(gaddr r, gaddr pat) { oval_entry(V_FILL, r, pat); }
void tb_StdOval(int8_t v, gaddr r) { verb_oval(v, r, port_fill(v)); }

static void verb_rrect(int verb, gaddr r, int ow, int oh, gaddr pat)
{
    qrect q = qrect_get(r);
    hrgn shape, frame, inner;
    hrgn_init(&shape);
    hrgn_init(&frame);
    hrgn_init(&inner);
    qd_rrect_region(&shape, q, ow, oh);
    if (verb == V_FRAME) {
        int pw, ph;
        pen_size(qd_port(), &pw, &ph);
        qd_rrect_region(&inner, (qrect){ (int16_t)(q.top + ph), (int16_t)(q.left + pw), (int16_t)(q.bottom - ph),
                                         (int16_t)(q.right - pw) },
                        ow - 2 * pw, oh - 2 * ph);
        hrgn_op(&frame, &shape, &inner, RGN_DIFF);
    }
    set_geom(MACHINE_PRINT_RRECT, q, ow, oh);
    do_verb(verb, &shape, &frame, pat);
    hrgn_free(&shape);
    hrgn_free(&frame);
    hrgn_free(&inner);
}

static void rrect_entry(int verb, gaddr r, int ow, int oh, gaddr pat)
{
    qrect q = qrect_get(r);
    walker_note_shape(qd_port(), q.top, q.left, q.bottom, q.right);
    gaddr proc = bottleneck(QDProcs_rRectProc_off);
    if (!proc) {
        verb_rrect(verb, r, ow, oh, pat);
        return;
    }
    set_fill(verb, pat);
    gaddr sp0 = g_cpu->a[7];
    cpu_push16(g_cpu, (uint16_t)(verb << 8));
    cpu_push32(g_cpu, r);
    cpu_push16(g_cpu, (uint16_t)ow);
    cpu_push16(g_cpu, (uint16_t)oh);
    guest_call(proc);
    guest_result(sp0, 0);
}

void tb_FrameRoundRect(gaddr r, int16_t ow, int16_t oh) { rrect_entry(V_FRAME, r, ow, oh, 0); }
void tb_PaintRoundRect(gaddr r, int16_t ow, int16_t oh) { rrect_entry(V_PAINT, r, ow, oh, 0); }
void tb_EraseRoundRect(gaddr r, int16_t ow, int16_t oh) { rrect_entry(V_ERASE, r, ow, oh, 0); }
void tb_InvertRoundRect(gaddr r, int16_t ow, int16_t oh) { rrect_entry(V_INVERT, r, ow, oh, 0); }
void tb_FillRoundRect(gaddr r, int16_t ow, int16_t oh, gaddr pat) { rrect_entry(V_FILL, r, ow, oh, pat); }
void tb_StdRRect(int8_t v, gaddr r, int16_t ow, int16_t oh) { verb_rrect(v, r, ow, oh, port_fill(v)); }

static void verb_arc(int verb, gaddr r, int start, int angle, gaddr pat)
{
    qrect q = qrect_get(r);
    hrgn shape, frame, inner;
    hrgn_init(&shape);
    hrgn_init(&frame);
    hrgn_init(&inner);
    qd_oval_region(&shape, q);
    if (verb == V_FRAME) {
        int pw, ph;
        pen_size(qd_port(), &pw, &ph);
        qd_oval_region(&inner, (qrect){ (int16_t)(q.top + ph), (int16_t)(q.left + pw), (int16_t)(q.bottom - ph),
                                        (int16_t)(q.right - pw) });
        hrgn_op(&frame, &shape, &inner, RGN_DIFF);
        arc_mask(&frame, q, start, angle);
    }
    arc_mask(&shape, q, start, angle);
    set_geom(MACHINE_PRINT_ARC, q, start, angle);
    do_verb(verb, &shape, &frame, pat);
    hrgn_free(&shape);
    hrgn_free(&frame);
    hrgn_free(&inner);
}

static void arc_entry(int verb, gaddr r, int start, int angle, gaddr pat)
{
    gaddr proc = bottleneck(QDProcs_arcProc_off);
    if (!proc) {
        verb_arc(verb, r, start, angle, pat);
        return;
    }
    set_fill(verb, pat);
    gaddr sp0 = g_cpu->a[7];
    cpu_push16(g_cpu, (uint16_t)(verb << 8));
    cpu_push32(g_cpu, r);
    cpu_push16(g_cpu, (uint16_t)start);
    cpu_push16(g_cpu, (uint16_t)angle);
    guest_call(proc);
    guest_result(sp0, 0);
}

void tb_FrameArc(gaddr r, int16_t start, int16_t angle) { arc_entry(V_FRAME, r, start, angle, 0); }
void tb_PaintArc(gaddr r, int16_t start, int16_t angle) { arc_entry(V_PAINT, r, start, angle, 0); }
void tb_EraseArc(gaddr r, int16_t start, int16_t angle) { arc_entry(V_ERASE, r, start, angle, 0); }
void tb_InvertArc(gaddr r, int16_t start, int16_t angle) { arc_entry(V_INVERT, r, start, angle, 0); }
void tb_FillArc(gaddr r, int16_t start, int16_t angle, gaddr pat) { arc_entry(V_FILL, r, start, angle, pat); }
void tb_StdArc(int8_t v, gaddr r, int16_t start, int16_t angle) { verb_arc(v, r, start, angle, port_fill(v)); }

static void verb_rgn(int verb, gaddr rh, gaddr pat)
{
    hrgn shape, frame, inner;
    hrgn_init(&shape);
    hrgn_init(&frame);
    hrgn_init(&inner);
    rgn_read(rh, &shape);
    if (verb != V_FRAME && rh && rd32(rh))
        note_screen_draw(qrect_get(rd32(rh) + 2)); /* its bounding box */
    if (verb == V_FRAME) {
        int pw, ph;
        pen_size(qd_port(), &pw, &ph);
        hrgn_copy(&inner, &shape);
        hrgn_inset(&inner, pw, ph);
        hrgn_op(&frame, &shape, &inner, RGN_DIFF);
    }
    set_geom(MACHINE_PRINT_REGION, hrgn_bbox(&shape), 0, 0);
    geom.rgn = rh;
    do_verb(verb, &shape, &frame, pat);
    hrgn_free(&shape);
    hrgn_free(&frame);
    hrgn_free(&inner);
}

static void rgn_entry(int verb, gaddr rh, gaddr pat)
{
    gaddr proc = bottleneck(QDProcs_rgnProc_off);
    if (!proc) {
        verb_rgn(verb, rh, pat);
        return;
    }
    set_fill(verb, pat);
    gaddr sp0 = g_cpu->a[7];
    cpu_push16(g_cpu, (uint16_t)(verb << 8));
    cpu_push32(g_cpu, rh);
    guest_call(proc);
    guest_result(sp0, 0);
}

void tb_FrameRgn(gaddr rh) { rgn_entry(V_FRAME, rh, 0); }
void tb_PaintRgn(gaddr rh) { rgn_entry(V_PAINT, rh, 0); }
void tb_EraseRgn(gaddr rh) { rgn_entry(V_ERASE, rh, 0); }
void tb_InvertRgn(gaddr rh) { rgn_entry(V_INVERT, rh, 0); }
void tb_FillRgn(gaddr rh, gaddr pat) { rgn_entry(V_FILL, rh, pat); }
void tb_StdRgn(int8_t v, gaddr rh) { verb_rgn(v, rh, port_fill(v)); }

/* ---------------------------------------------------------------------- */
/* Lines */

static void poly_add(gaddr poly, int h, int v);

static void line_to(int h, int v)
{
    gaddr port = qd_port();
    uint32_t loc = rd32(port + GrafPort_pnLoc_off);
    gaddr poly = GrafPort_polySave(port);
    if (poly) {
        if (rd16(rd32(poly)) == 10)
            poly_add(poly, pt_h(loc), pt_v(loc));
        poly_add(poly, h, v);
    }
    qd_region_record_line(pt_h(loc), pt_v(loc), h, v);
    qd_pic_line(port, pt_h(loc), pt_v(loc), h, v);
    if (GrafPort_pnVis(port) >= 0) {
        int pw, ph;
        pen_size(port, &pw, &ph);
        hrgn shape;
        hrgn_init(&shape);
        qd_line_region(&shape, pt_h(loc), pt_v(loc), h, v, pw, ph);
        uint8_t p[8];
        qd_port_pattern(port, 0, p);
        if (qd_rec_active(port))
            qd_rec_line(port, pt_h(loc), pt_v(loc), h, v, p, GrafPort_pnMode(port));
        if (!fill_region_pixpat(port, &shape, port_pixpat(port, 0), GrafPort_pnMode(port)))
            qd_fill_region(port, &shape, p, GrafPort_pnMode(port));
        hrgn_free(&shape);
    }
    wr32(port + GrafPort_pnLoc_off, make_pt((int16_t)v, (int16_t)h));
}

static void line_entry(int h, int v)
{
    gaddr proc = bottleneck(QDProcs_lineProc_off);
    if (!proc) {
        line_to(h, v);
        return;
    }
    gaddr sp0 = g_cpu->a[7];
    cpu_push32(g_cpu, make_pt((int16_t)v, (int16_t)h));
    guest_call(proc);
    guest_result(sp0, 0);
}

void tb_LineTo(int16_t h, int16_t v) { line_entry(h, v); }
void tb_StdLine(uint32_t p) { line_to(pt_h(p), pt_v(p)); }

void tb_Line(int16_t dh, int16_t dv)
{
    uint32_t loc = rd32(qd_port() + GrafPort_pnLoc_off);
    line_entry(pt_h(loc) + dh, pt_v(loc) + dv);
}

/* ---------------------------------------------------------------------- */
/* Polygons: polySize (2), polyBBox (8), then the points (v, h).  While a
 * polygon is open (polySave), lines add points and the pen is hidden. */

static void poly_add(gaddr poly, int h, int v)
{
    int32_t size = (int16_t)rd16(rd32(poly));
    tb_SetHandleSize(poly, size + 4);
    if (tb_GetHandleSize(poly) < size + 4)
        return; /* a locked polygon that can't grow: the point is left out */
    gaddr p = rd32(poly);
    wr32(p + (uint32_t)size, make_pt((int16_t)v, (int16_t)h));
    wr16(p, (uint16_t)(size + 4));
}

static void poly_bbox(gaddr poly)
{
    gaddr p = rd32(poly);
    int n = ((int16_t)rd16(p) - 10) / 4;
    qrect b = { 0, 0, 0, 0 };
    for (int i = 0; i < n; i++) {
        uint32_t pt = rd32(p + 10 + (uint32_t)i * 4);
        int v = pt_v(pt), h = pt_h(pt);
        if (i == 0 || v < b.top)
            b.top = (int16_t)v;
        if (i == 0 || v > b.bottom)
            b.bottom = (int16_t)v;
        if (i == 0 || h < b.left)
            b.left = (int16_t)h;
        if (i == 0 || h > b.right)
            b.right = (int16_t)h;
    }
    qrect_put(p + 2, b);
}

gaddr tb_OpenPoly(void)
{
    gaddr port = qd_port();
    gaddr poly = tb_NewHandle(10, false, true);
    if (!poly)
        return 0;
    wr16(rd32(poly), 10);
    GrafPort_set_polySave(port, poly);
    tb_HidePen();
    return poly;
}

void tb_ClosePoly(void)
{
    gaddr port = qd_port();
    gaddr poly = GrafPort_polySave(port);
    if (!poly)
        return;
    poly_bbox(poly);
    GrafPort_set_polySave(port, 0);
    tb_ShowPen();
}

void tb_KillPoly(gaddr poly)
{
    if (poly)
        tb_DisposeHandle(poly);
}

void tb_OffsetPoly(gaddr poly, int16_t dh, int16_t dv)
{
    if (!poly || !rd32(poly))
        return;
    gaddr p = rd32(poly);
    int n = ((int16_t)rd16(p) - 10) / 4;
    for (int i = -1; i < n; i++) {
        /* i == -1: the bounding box's top-left; its bottom-right follows. */
        gaddr a = i < 0 ? p + 2 : p + 10 + (uint32_t)i * 4;
        for (int k = 0; k < (i < 0 ? 2 : 1); k++, a += 4) {
            uint32_t pt = rd32(a);
            wr32(a, make_pt((int16_t)(pt_v(pt) + dv), (int16_t)(pt_h(pt) + dh)));
        }
    }
}

/* The polygon's interior, even-odd, sampled at each row's centre. */
static void poly_region(gaddr poly, hrgn *out)
{
    gaddr p = rd32(poly);
    int n = ((int16_t)rd16(p) - 10) / 4;
    hrgn_rect(out, (qrect){ 0, 0, 0, 0 });
    if (n < 3)
        return;
    int (*e)[4] = bb_malloc((size_t)n * sizeof *e, BB_BYTES);
    for (int i = 0; i < n; i++) {
        uint32_t a = rd32(p + 10 + (uint32_t)i * 4), c = rd32(p + 10 + (uint32_t)((i + 1) % n) * 4);
        e[i][0] = pt_h(a);
        e[i][1] = pt_v(a);
        e[i][2] = pt_h(c);
        e[i][3] = pt_v(c);
    }
    hrgn_even_odd(out, (const int (*)[4])e, n);
    bb_free(e);
}

static void verb_poly(int verb, gaddr poly, gaddr pat)
{
    if (!poly || !rd32(poly))
        return;
    gaddr port = qd_port();
    hrgn shape, frame, seg;
    hrgn_init(&shape);
    hrgn_init(&frame);
    hrgn_init(&seg);
    /* The filled shape (the polygon closed and filled even-odd) is wanted
     * whatever the verb: it is what a region being formed records and what
     * the non-frame verbs fill.  A framed polygon inside OpenRgn/CloseRgn
     * must enclose its area, as FrameRect and FrameOval do (ImageReady 3.0
     * clips a palette tab's title to the tab's FramePoly region: an empty
     * one hid every title). */
    poly_region(poly, &shape);
    if (verb == V_FRAME) {
        /* The pen along each edge in turn; the polygon isn't closed for you. */
        gaddr p = rd32(poly);
        int n = ((int16_t)rd16(p) - 10) / 4, pw, ph;
        pen_size(port, &pw, &ph);
        for (int i = 0; i + 1 < n; i++) {
            uint32_t a = rd32(p + 10 + (uint32_t)i * 4), c = rd32(p + 14 + (uint32_t)i * 4);
            qd_line_region(&seg, pt_h(a), pt_v(a), pt_h(c), pt_v(c), pw, ph);
            hrgn_op(&frame, &frame, &seg, RGN_UNION);
        }
        if (n > 0) {
            uint32_t last = rd32(p + 10 + (uint32_t)(n - 1) * 4);
            wr32(port + GrafPort_pnLoc_off, last);
        }
    }
    set_geom(MACHINE_PRINT_REGION, qrect_get(rd32(poly) + 2), 0, 0);
    geom.poly = poly;
    do_verb(verb, &shape, &frame, pat);
    hrgn_free(&shape);
    hrgn_free(&frame);
    hrgn_free(&seg);
}

static void poly_entry(int verb, gaddr poly, gaddr pat)
{
    gaddr proc = bottleneck(QDProcs_polyProc_off);
    if (!proc) {
        verb_poly(verb, poly, pat);
        return;
    }
    set_fill(verb, pat);
    gaddr sp0 = g_cpu->a[7];
    cpu_push16(g_cpu, (uint16_t)(verb << 8));
    cpu_push32(g_cpu, poly);
    guest_call(proc);
    guest_result(sp0, 0);
}

void tb_FramePoly(gaddr poly) { poly_entry(V_FRAME, poly, 0); }
void tb_PaintPoly(gaddr poly) { poly_entry(V_PAINT, poly, 0); }
void tb_ErasePoly(gaddr poly) { poly_entry(V_ERASE, poly, 0); }
void tb_InvertPoly(gaddr poly) { poly_entry(V_INVERT, poly, 0); }
void tb_FillPoly(gaddr poly, gaddr pat) { poly_entry(V_FILL, poly, pat); }
void tb_StdPoly(int8_t v, gaddr poly) { verb_poly(v, poly, port_fill(v)); }

int8_t tb_GetPixel(int16_t h, int16_t v)
{
    pixdst d = qd_port_pixels(qd_port());
    late_frames_reading(d.base); /* the screen with its 3D frame waiting */
    if (h < d.bounds.left || h >= d.bounds.right || v < d.bounds.top || v >= d.bounds.bottom)
        return 0;
    uint32_t v0 = get_px(&d, h - d.bounds.left, v - d.bounds.top);
    if (d.depth == 1)
        return (int8_t)v0;
    uint16_t rgb[3];
    qd_px_rgb(d.depth, d.ctab, v0, rgb);
    return (rgb[0] * 30u + rgb[1] * 59u + rgb[2] * 11u) / 100u < 0x8000u; /* dark */
}

/* ---------------------------------------------------------------------- */
/* CopyBits */

/* A BitMap or PixMap given by address. */
static pixdst bits_at(gaddr bm)
{
    pixdst d;
    uint16_t rb = (uint16_t)rd16(bm + 4);
    d.base = (rb & 0x8000) ? qd_pixmap_base(bm, true) : rd32(bm);
    d.row_bytes = rb & 0x3FFF;
    d.bounds = qrect_get(bm + 6);
    d.depth = (rb & 0x8000) ? PixMap_pixelSize(bm) : 1;
    d.ctab = (rb & 0x8000) ? PixMap_pmTable(bm) : 0;
    if (!(rb & 0x8000) && d.base == GA_SCREEN) { /* screenBits on a deep screen */
        d.depth = qd_screen_depth();
        d.ctab = qd_screen_ctab();
    }
    if (d.depth < 1)
        d.depth = 1;
    pixdst_clamp(&d);
    return d;
}

/* Address of the current port's bitmap/pixmap structure. */
static gaddr port_bits_addr(gaddr port)
{
    if (qd_port_is_color(port))
        return rd32(rd32(port + CGrafPort_portPixMap_off));
    return port + GrafPort_portBits_off;
}

/* One source pixel onto a destination pixel.  A 1-bit source is drawn in
 * the port's colours; a deep one is converted through RGB. */
static uint32_t transfer(const pixdst *s, const pixdst *d, uint32_t sv, uint32_t dv, int m, uint32_t fg, uint32_t bk,
                         gaddr matched)
{
    uint32_t inv = px_mask(d->depth);
    if (s->depth == 1)
        return apply_mode(m, (int)sv, dv, fg, bk, inv);
    bool same = s->depth == d->depth && s->ctab == d->ctab && !matched;
    uint16_t rgb[3];
    qd_px_rgb(s->depth, s->ctab, sv, rgb);
    if (matched) /* ColorSync's matching: the port drawn into */
        cs_qd_match(matched, rgb);
    if (m & 4) {
        rgb[0] = (uint16_t)~rgb[0];
        rgb[1] = (uint16_t)~rgb[1];
        rgb[2] = (uint16_t)~rgb[2];
        same = false;
    }
    bool white = rgb[0] == 0xFFFF && rgb[1] == 0xFFFF && rgb[2] == 0xFFFF;
    uint32_t conv = same ? sv : qd_rgb_px(d->depth, d->ctab, rgb);
    switch (m & 3) {
    case 0: return conv;
    case 1: return white ? dv : conv;
    case 2: return white ? dv : dv ^ inv;
    default: return white ? dv : bk;
    }
}

/* The arithmetic modes on one colour component: source s, destination d,
 * OpColor component op. */
enum { blend = 32, addPin, addOver, subPin, transparent, addMax, subOver, adMin };

static uint16_t arith(int mode, uint32_t s, uint32_t d, uint32_t op)
{
    switch (mode) {
    case blend: return (uint16_t)((s * op + d * (65535 - op)) / 65535);
    case addPin: return (uint16_t)(s + d > op ? op : s + d);
    case addOver: return (uint16_t)(s + d);
    case subPin: return (uint16_t)((int32_t)d - (int32_t)s < (int32_t)op ? op : d - s);
    case addMax: return (uint16_t)(s > d ? s : d);
    case subOver: return (uint16_t)(d - s);
    default: return (uint16_t)(s < d ? s : d); /* adMin */
    }
}

/* A transfer's time on a 68000, after ROM QuickDraw's (Bill Atkinson's
 * BitBlt and RgnBlt, as in the Plus and the SE).  The work goes by the
 * scan line, not the pixel: each row sets up its masked first and last
 * words, so a sprite a few words wide cost about 300 cycles a row however
 * few pixels it had.  Between them an aligned srcCopy moves two words a
 * MOVE.L; a shifted copy or another mode takes each word through the
 * shift and the masks; and clipped to a region or a mask (CopyMask, a
 * maskRgn, a window's non-rectangular visRgn) every long of the bounding
 * box goes through a mask buffer the region is played into row by row.
 * The setup (CopyBits, StdBits, StretchBits, RgnBlt, BitBlt, hiding the
 * cursor) is about 5,000 cycles. */
enum {
    BLIT_CALL_CYCLES = 5000,
    BLIT_ROW_CYCLES = 250,      /* the row loop, the edge words, the unwound copy's call */
    BLIT_MASK_ROW_CYCLES = 300, /* the mask buffer brought to the row, the row's pointers */
    BLIT_FAST_WORD_CYCLES = 10, /* MOVE.L (A4)+,(A5)+: 20 cycles for two words */
    BLIT_WORD_CYCLES = 90,      /* fetched, shifted, masked, merged with the destination */
    BLIT_MASK_WORD_CYCLES = 88, /* RgnBlt's MASK0: 176 cycles a long */
};

static bool region_is_rect(const hrgn *r)
{
    for (int i = 0; i < r->nbands; i++)
        if (r->bands[i].n != 2 || (i && (r->bands[i].top != r->bands[i - 1].bottom ||
                                         r->bands[i].x[0] != r->bands[0].x[0] || r->bands[i].x[1] != r->bands[0].x[1])))
            return false;
    return true;
}

static uint64_t transfer_cycles(const hrgn *clip, bool masked, const pixdst *s, const pixdst *d, qrect sr, qrect dr,
                                int mode)
{
    qrect b = hrgn_bbox(clip);
    if (b.bottom <= b.top || b.right <= b.left)
        return BLIT_CALL_CYCLES;
    masked = masked || !region_is_rect(clip);
    uint64_t rows = (uint64_t)(b.bottom - b.top);
    int x0 = b.left - d->bounds.left, x1 = b.right - d->bounds.left; /* in the destination's words */
    uint64_t words = (uint64_t)(((x1 - 1) >> 4) - (x0 >> 4) + 1);
    if (masked)
        return BLIT_CALL_CYCLES + rows * (BLIT_MASK_ROW_CYCLES + words * BLIT_MASK_WORD_CYCLES);
    int shift = ((dr.left - d->bounds.left) - (sr.left - s->bounds.left)) & 15;
    bool same_size = sr.right - sr.left == dr.right - dr.left && sr.bottom - sr.top == dr.bottom - dr.top;
    bool fast = (mode & 0x3F) == srcCopy && shift == 0 && same_size;
    return BLIT_CALL_CYCLES + rows * (BLIT_ROW_CYCLES + words * (fast ? BLIT_FAST_WORD_CYCLES : BLIT_WORD_CYCLES));
}

static void copy_bits(gaddr src_bm, gaddr dst_bm, qrect sr, qrect dr, int mode, const hrgn *mask)
{
    /* Callers pass a PixMap via its handle's master pointer or directly; a
     * CGrafPort's portBits field holds the pixmap handle. */
    pixdst s = bits_at(src_bm), d = bits_at(dst_bm);
    late_frames_reading(s.base); /* the screen with its 3D frame waiting */
    pace_dest(d.base);
    gaddr port = qd_port();
    uint32_t fg = 1, bk = 0;
    if (port) {
        uint32_t pf, pb;
        qd_port_bits(port, &pf, &pb);
        /* The port's colours, at the destination's depth. */
        pixdst pd = qd_port_pixels(port);
        if (pd.depth == d.depth) {
            fg = pf;
            bk = pb;
        } else {
            uint16_t c[3];
            qd_px_rgb(pd.depth, pd.ctab, pf, c);
            fg = qd_rgb_px(d.depth, d.ctab, c);
            qd_px_rgb(pd.depth, pd.ctab, pb, c);
            bk = qd_rgb_px(d.depth, d.ctab, c);
        }
    } else if (d.depth != 1) {
        static const uint16_t black[3] = { 0, 0, 0 }, white[3] = { 0xFFFF, 0xFFFF, 0xFFFF };
        fg = qd_rgb_px(d.depth, d.ctab, black);
        bk = qd_rgb_px(d.depth, d.ctab, white);
    }
    hrgn clip, tmp;
    hrgn_init(&clip);
    hrgn_init(&tmp);
    hrgn_rect(&clip, dr);
    hrgn_rect(&tmp, d.bounds);
    hrgn_op(&clip, &clip, &tmp, RGN_SECT);
    if (port && port_bits_addr(port) == dst_bm) {
        qd_port_clip(port, &tmp);
        hrgn_op(&clip, &clip, &tmp, RGN_SECT);
    }
    if (mask)
        hrgn_op(&clip, &clip, mask, RGN_SECT);
    machine_charge_drawing(region_area(&clip), transfer_cycles(&clip, mask != NULL, &s, &d, sr, dr, mode));
    int sw = sr.right - sr.left, sh = sr.bottom - sr.top;
    int dw = dr.right - dr.left, dh = dr.bottom - dr.top;
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) {
        hrgn_free(&clip);
        hrgn_free(&tmp);
        return;
    }
    /* Drawn into a port ColorSync is matching: the source's colours
     * matched (the port's own, for 1-bit sources, already are). */
    gaddr matched = qd_cs_match && port && port_bits_addr(port) == dst_bm && cs_qd_matching(port) ? port : 0;
    int m = mode & 7;
    int arith_mode = mode & 0x3F; /* less ditherCopy (64), which copies */
    uint16_t op_color[3], bk_rgb[3] = { 0xFFFF, 0xFFFF, 0xFFFF };
    if (arith_mode >= blend && arith_mode <= adMin) {
        qd_port_op_color(port, op_color);
        if (port && qd_port_is_color(port))
            for (int i = 0; i < 3; i++)
                bk_rgb[i] = rd16(port + CGrafPort_rgbBkColor_off + (uint32_t)i * 2);
        if (matched)
            cs_qd_match(matched, bk_rgb);
    } else {
        arith_mode = 0;
        if (mode >= 32)
            m = srcCopy;
    }
    /* Indexed colour sources: each source value converted once. */
    uint32_t *lut_conv = NULL;
    uint8_t *lut_white = NULL;
    bool lut_same = false; /* values copied as they are */
    if (s.depth > 1 && s.depth <= 8) {
        int nv = 1 << s.depth;
        lut_conv = bb_malloc(sizeof *lut_conv * (size_t)nv, BB_BYTES);
        lut_white = bb_malloc((size_t)nv, BB_BYTES);
        /* Tables with the same seed are the same colours: indices copy as
         * they are (how programs put palette slots' indices on the screen). */
        bool same_seed = s.ctab && d.ctab && rd32(s.ctab) && rd32(d.ctab) && rd32(rd32(s.ctab)) == rd32(rd32(d.ctab));
        bool same_table = s.depth == d.depth && (s.ctab == d.ctab || same_seed) && !(m & 4) && !matched;
        lut_same = same_table;
        uint16_t colours[256][3];
        qd_px_rgb_all(s.depth, s.ctab, colours);
        for (int v = 0; matched && v < nv; v++)
            cs_qd_match(matched, colours[v]);
        /* The last few conversions kept, by both sides' colours and the
         * destination's table: a program copying from several tables in
         * turn (Sail Away's sprites) otherwise matched every colour of the
         * source against the destination's table at every call. */
        enum { NLUTS = 8 };
        static struct {
            bool used;
            uint64_t hash;
            gaddr dctab;
            uint32_t dseed;
            int sdepth, ddepth, inverted;
            uint32_t conv[256];
            uint8_t white[256];
        } luts[NLUTS];
        static int next_lut;
        uint64_t hash = 1469598103934665603ull;
        for (int v = 0; v < nv; v++)
            for (int c = 0; c < 3; c++)
                hash = (hash ^ colours[v][c]) * 1099511628211ull;
        if (d.depth > 1 && d.depth <= 8) { /* the destination's colours, which palette animation changes */
            uint16_t dcolours[256][3];
            qd_px_rgb_all(d.depth, d.ctab, dcolours);
            for (int v = 0; v < (1 << d.depth); v++)
                for (int c = 0; c < 3; c++)
                    hash = (hash ^ dcolours[v][c]) * 1099511628211ull;
            /* And its entries' values: which are reserved, and how they are
             * numbered, change what colours match. */
            gaddr dt = d.ctab ? rd32(d.ctab) : 0;
            if (dt) {
                int dn = (int16_t)rd16(dt + 6) + 1;
                hash = (hash ^ rd16(dt + 4)) * 1099511628211ull;
                for (int i = 0; i < dn && i < 256; i++)
                    hash = (hash ^ rd16(dt + 8 + (uint32_t)i * 8)) * 1099511628211ull;
            }
        }
        uint32_t dseed = d.ctab && rd32(d.ctab) ? rd32(rd32(d.ctab)) : 0;
        int hit = -1;
        for (int i = 0; i < NLUTS && hit < 0 && !same_table; i++)
            if (luts[i].used && luts[i].hash == hash && luts[i].dctab == d.ctab && luts[i].dseed == dseed &&
                luts[i].sdepth == s.depth && luts[i].ddepth == d.depth && luts[i].inverted == (m & 4))
                hit = i;
        if (hit >= 0) {
            memcpy(lut_conv, luts[hit].conv, sizeof *lut_conv * (size_t)nv);
            memcpy(lut_white, luts[hit].white, (size_t)nv);
        } else {
            for (int v = 0; v < nv; v++) {
                uint16_t rgb[3] = { colours[v][0], colours[v][1], colours[v][2] };
                if (m & 4) {
                    rgb[0] = (uint16_t)~rgb[0];
                    rgb[1] = (uint16_t)~rgb[1];
                    rgb[2] = (uint16_t)~rgb[2];
                }
                lut_white[v] = rgb[0] == 0xFFFF && rgb[1] == 0xFFFF && rgb[2] == 0xFFFF;
                lut_conv[v] = same_table ? (uint32_t)v : qd_rgb_px(d.depth, d.ctab, rgb);
            }
            if (!same_table) {
                int i = next_lut++ % NLUTS;
                luts[i].used = true;
                luts[i].hash = hash;
                luts[i].dctab = d.ctab;
                luts[i].dseed = dseed;
                luts[i].sdepth = s.depth;
                luts[i].ddepth = d.depth;
                luts[i].inverted = m & 4;
                memcpy(luts[i].conv, lut_conv, sizeof *lut_conv * (size_t)nv);
                memcpy(luts[i].white, lut_white, (size_t)nv);
            }
        }
    }
    /* The arithmetic modes work in RGB: an indexed side's colours decoded
     * once for the call, not searched for at every pixel (SimTower's
     * transparent copies spent most of its time there). */
    uint16_t (*s_rgb)[3] = NULL, (*d_rgb)[3] = NULL;
    if (arith_mode && s.depth <= 8) {
        s_rgb = bb_malloc(sizeof *s_rgb << s.depth, BB_BYTES);
        if (s.depth == 1)
            for (uint32_t v = 0; v < 2; v++)
                qd_px_rgb(1, s.ctab, v, s_rgb[v]);
        else
            qd_px_rgb_all(s.depth, s.ctab, s_rgb);
        for (int v = 0; matched && v < 1 << s.depth; v++)
            cs_qd_match(matched, s_rgb[v]);
    }
    if (arith_mode && arith_mode != transparent && d.depth <= 8) {
        d_rgb = bb_malloc(sizeof *d_rgb << d.depth, BB_BYTES);
        if (d.depth == 1)
            for (uint32_t v = 0; v < 2; v++)
                qd_px_rgb(1, d.ctab, v, d_rgb[v]);
        else
            qd_px_rgb_all(d.depth, d.ctab, d_rgb);
    }
    uint32_t inv = px_mask(d.depth);
    /* Read source rows first when source and destination overlap. */
    bool same = s.base == d.base;
    uint32_t *snap = NULL;
    if (same) {
        snap = bb_malloc((size_t)sw * (size_t)sh * sizeof *snap, BB_BYTES);
        for (int y = 0; y < sh; y++)
            for (int x = 0; x < sw; x++) {
                int sx = sr.left + x - s.bounds.left, sy = sr.top + y - s.bounds.top;
                bool ok = sx >= 0 && sy >= 0 && sx < s.bounds.right - s.bounds.left && sy < s.bounds.bottom - s.bounds.top;
                snap[(size_t)y * (size_t)sw + (size_t)x] = ok ? get_px(&s, sx, sy) : 0;
            }
    }
    /* The usual game copy: 8 bits to 8 bits, srcCopy, unscaled, the source
     * wholly inside its bitmap and apart from the destination: each run of
     * a row through the table at once rather than a pixel at a time. */
    bool rows8 = lut_conv && !arith_mode && (m & 3) == 0 && !snap && s.depth == 8 && d.depth == 8 && sw == dw &&
                 sh == dh && sr.left >= s.bounds.left && sr.top >= s.bounds.top && sr.right <= s.bounds.right &&
                 sr.bottom <= s.bounds.bottom;
    uint8_t *run = rows8 ? bb_malloc((size_t)sw, BB_BYTES) : NULL;
    uint8_t lut8[256];
    for (int v = 0; run && v < 256; v++)
        lut8[v] = (uint8_t)lut_conv[v];
    bool watched = qd_drawn_area(&d, hrgn_bbox(&clip));
    for (int i = 0; run && i < clip.nbands; i++) {
        const rband *b = &clip.bands[i];
        for (int y = b->top; y < b->bottom; y++) {
            gaddr srow = s.base + (uint32_t)(sr.top + (y - dr.top) - s.bounds.top) * s.row_bytes;
            gaddr drow = d.base + (uint32_t)(y - d.bounds.top) * d.row_bytes;
            for (int k = 0; k < b->n; k += 2) {
                int x0 = b->x[k], n = b->x[k + 1] - x0;
                gaddr from = srow + (uint32_t)(sr.left + (x0 - dr.left) - s.bounds.left);
                gaddr to = drow + (uint32_t)(x0 - d.bounds.left);
                if (lut_same) { /* (apart: the source isn't the destination's bitmap) */
                    gmemcpy(to, from, (uint32_t)n);
                    continue;
                }
                gget(run, from, (uint32_t)n);
                qd_map_bytes(run, (size_t)n, lut8);
                gput(to, run, (uint32_t)n);
            }
        }
    }
    /* Direct pixels to direct pixels (16 or 32 bits), srcCopy, unscaled,
     * the source inside its bitmap and apart from the destination, no
     * matching: a run of a row at a time, each pixel as transfer gives it
     * (an OpenGL frame shown in a 16-bit window, a frame a swap). */
    bool rows_direct = !run && !lut_conv && !arith_mode && m == 0 && !snap && !matched &&
                       (s.depth == 16 || s.depth == 32) && (d.depth == 16 || d.depth == 32) && sw == dw && sh == dh &&
                       sr.left >= s.bounds.left && sr.top >= s.bounds.top && sr.right <= s.bounds.right &&
                       sr.bottom <= s.bounds.bottom;
    uint8_t *drun = rows_direct ? bb_malloc((size_t)sw * 8, BB_BYTES) : NULL;
    bool same_px = s.depth == d.depth && s.ctab == d.ctab;
    uint32_t sbytes = (uint32_t)s.depth / 8, dbytes = (uint32_t)d.depth / 8;
    for (int i = 0; drun && i < clip.nbands; i++) {
        const rband *b = &clip.bands[i];
        uint8_t *out = drun + (size_t)sw * 4;
        for (int y = b->top; y < b->bottom; y++) {
            gaddr srow = s.base + (uint32_t)(sr.top + (y - dr.top) - s.bounds.top) * s.row_bytes;
            gaddr drow = d.base + (uint32_t)(y - d.bounds.top) * d.row_bytes;
            for (int k = 0; k < b->n; k += 2) {
                int x0 = b->x[k], n = b->x[k + 1] - x0;
                gaddr from = srow + (uint32_t)(sr.left + (x0 - dr.left) - s.bounds.left) * sbytes;
                if (same_px) {
                    gget(drun, from, (uint32_t)n * sbytes);
                    gput(drow + (uint32_t)(x0 - d.bounds.left) * dbytes, drun, (uint32_t)n * dbytes);
                    continue;
                }
                gget(drun, from, (uint32_t)n * sbytes);
                for (int x = 0; x < n; x++) {
                    const uint8_t *q = drun + (size_t)x * sbytes;
                    uint32_t sv = sbytes == 4 ? (uint32_t)q[0] << 24 | (uint32_t)q[1] << 16 | (uint32_t)q[2] << 8 | q[3]
                                              : (uint32_t)q[0] << 8 | q[1];
                    uint32_t v;
                    if (sbytes == 4 && dbytes == 2) /* qd_rgb_px(16) of qd_px_rgb(32): the top 5 bits */
                        v = (sv >> 9 & 0x7C00) | (sv >> 6 & 0x3E0) | (sv >> 3 & 0x1F);
                    else if (sbytes == dbytes) /* the colour alone */
                        v = sv & (sbytes == 4 ? 0xFFFFFFu : 0x7FFFu);
                    else {
                        uint16_t rgb[3];
                        qd_px_rgb(s.depth, s.ctab, sv, rgb);
                        v = qd_rgb_px(d.depth, d.ctab, rgb);
                    }
                    uint8_t *o = out + (size_t)x * dbytes;
                    if (dbytes == 4) {
                        o[0] = (uint8_t)(v >> 24);
                        o[1] = (uint8_t)(v >> 16);
                        o[2] = (uint8_t)(v >> 8);
                        o[3] = (uint8_t)v;
                    } else {
                        o[0] = (uint8_t)(v >> 8);
                        o[1] = (uint8_t)v;
                    }
                }
                gput(drow + (uint32_t)(x0 - d.bounds.left) * dbytes, out, (uint32_t)n * dbytes);
            }
        }
    }
    /* Everything else a run of a row at a time: the source's values, the
     * destination's where the mode reads them, the run worked out and
     * stored.  Unless source and destination share memory without being
     * the same bitmap (then a pixel at a time, below: a pixel stored may
     * be one read next). */
    uint64_t s_lo = s.base, s_hi = s_lo + (uint64_t)s.row_bytes * (uint64_t)(s.bounds.bottom - s.bounds.top);
    uint64_t d_lo = d.base, d_hi = d_lo + (uint64_t)d.row_bytes * (uint64_t)(d.bounds.bottom - d.bounds.top);
    bool spans = !run && !drun && (snap || s_hi <= d_lo || d_hi <= s_lo);
    bool need_dv = arith_mode ? arith_mode != transparent : (m & 3) != 0; /* (the copies don't read it) */
    int s_cols = s.bounds.right - s.bounds.left, s_rows = s.bounds.bottom - s.bounds.top;
    uint32_t memo_sv = 0, memo_out = 0;
    bool memo_ok = false;
    bool bits_to_bytes = spans && !snap && !arith_mode && !lut_conv && s.depth == 1 && d.depth == 8 && (m & 3) == 0 &&
                         sw == dw;
    uint8_t colour_of_bit[2] = { (uint8_t)apply_mode(m, 0, 0, fg, bk, inv), (uint8_t)apply_mode(m, 1, 0, fg, bk, inv) };
    for (int i = 0; spans && i < clip.nbands; i++) {
        const rband *b = &clip.bands[i];
        enum { CH = 256 };
        uint32_t sv[CH], dv[CH], out[CH];
        bool put[CH];
        for (int y = b->top; y < b->bottom; y++) {
            int syo = (int)((int64_t)(y - dr.top) * sh / dh);
            int sy = sr.top + syo - s.bounds.top, row = y - d.bounds.top;
            bool row_in = sy >= 0 && sy < s_rows;
            for (int k = 0; k < b->n; k += 2) {
                for (int x = b->x[k]; x < b->x[k + 1];) {
                    int n = b->x[k + 1] - x < CH ? b->x[k + 1] - x : CH, col0 = x - d.bounds.left;
                    if (bits_to_bytes) { /* a 1-bit source copied unscaled into 8 bits: each bit a colour */
                        int sx0 = sr.left + x - dr.left - s.bounds.left;
                        if (row_in && sx0 >= 0 && sx0 + n <= s_cols &&
                            mem_below_top(s.base + (uint32_t)sy * s.row_bytes, s.row_bytes) == s.row_bytes) {
                            const uint8_t *sp = gptr(s.base + (uint32_t)sy * s.row_bytes);
                            uint8_t o8[CH];
                            for (int j = 0; j < n; j++)
                                o8[j] = colour_of_bit[(sp[(sx0 + j) >> 3] >> (7 - ((sx0 + j) & 7))) & 1];
                            if (__builtin_expect(g_qd_drawn_watch, 0))
                                qd_drawn(&d, col0, row, col0 + n, row + 1);
                            gput(d.base + (uint32_t)row * d.row_bytes + (uint32_t)col0, o8, (uint32_t)n);
                            x += n;
                            continue;
                        }
                    }
                    if (!snap && sw == dw) { /* unscaled: the run's source pixels in a row */
                        int sx0 = sr.left + x - dr.left - s.bounds.left;
                        int j0 = sx0 < 0 ? -sx0 : 0, j1 = s_cols - sx0 < n ? s_cols - sx0 : n;
                        if (!row_in || j0 > n || j1 < j0)
                            j0 = j1 = 0;
                        for (int j = 0; j < n; j++)
                            put[j] = j >= j0 && j < j1;
                        memset(sv, 0, sizeof *sv * (size_t)n);
                        if (j1 > j0)
                            qd_get_row(&s, sx0 + j0, sx0 + j1, sy, sv + j0);
                    }
                    /* Scaled: each pixel's source column (x - dr.left) * sw / dw,
                     * stepped rather than divided. */
                    int64_t num = (int64_t)(x - dr.left) * sw;
                    int q = (int)(num / dw), rem = (int)(num % dw), qstep = sw / dw, rstep = sw % dw;
                    for (int j = 0; !(!snap && sw == dw) && j < n; j++) {
                        int sxo = q;
                        q += qstep;
                        rem += rstep;
                        if (rem >= dw) {
                            rem -= dw;
                            q++;
                        }
                        if (snap) {
                            sv[j] = snap[(size_t)syo * (size_t)sw + (size_t)sxo];
                            put[j] = true;
                            continue;
                        }
                        int sx = sr.left + sxo - s.bounds.left;
                        put[j] = row_in && sx >= 0 && sx < s_cols;
                        sv[j] = put[j] ? get_px(&s, sx, sy) : 0;
                    }
                    if (need_dv)
                        qd_get_row(&d, col0, col0 + n, row, dv);
                    for (int j = 0; j < n; j++) {
                        if (!put[j])
                            continue;
                        if (arith_mode) {
                            uint16_t sc[3], dc[3];
                            if (s_rgb)
                                memcpy(sc, s_rgb[sv[j] & ((1u << s.depth) - 1)], sizeof sc);
                            else {
                                qd_px_rgb(s.depth, s.ctab, sv[j], sc);
                                if (matched)
                                    cs_qd_match(matched, sc);
                            }
                            if (arith_mode == transparent) {
                                put[j] = memcmp(sc, bk_rgb, sizeof sc) != 0;
                                if (put[j])
                                    out[j] = qd_rgb_px(d.depth, d.ctab, sc);
                                continue;
                            }
                            if (d_rgb)
                                memcpy(dc, d_rgb[dv[j] & ((1u << d.depth) - 1)], sizeof dc);
                            else
                                qd_px_rgb(d.depth, d.ctab, dv[j], dc);
                            for (int c = 0; c < 3; c++)
                                dc[c] = arith(arith_mode, sc[c], dc[c], op_color[c]);
                            out[j] = qd_rgb_px(d.depth, d.ctab, dc);
                        } else if (lut_conv) {
                            uint32_t conv = lut_conv[sv[j]];
                            bool white = lut_white[sv[j]];
                            switch (m & 3) {
                            case 0: out[j] = conv; break;
                            case 1: out[j] = white ? dv[j] : conv; break;
                            case 2: out[j] = white ? dv[j] : dv[j] ^ inv; break;
                            default: out[j] = white ? dv[j] : bk; break;
                            }
                        } else if (s.depth == 1) { /* the port's colours, as transfer gives them */
                            out[j] = apply_mode(m, (int)sv[j], (m & 3) ? dv[j] : 0, fg, bk, inv);
                        } else if ((m & 3) == 0) { /* a copy: by the source's value alone */
                            if (!memo_ok || sv[j] != memo_sv) {
                                memo_sv = sv[j];
                                memo_out = transfer(&s, &d, sv[j], 0, m, fg, bk, matched);
                                memo_ok = true;
                            }
                            out[j] = memo_out;
                        } else {
                            out[j] = transfer(&s, &d, sv[j], dv[j], m, fg, bk, matched);
                        }
                    }
                    /* Stored by runs of the pixels that are; at whole
                     * bytes a pixel, a run with gaps (a transparent copy's
                     * sprite) as one, the gaps' pixels as they were. */
                    int gaps = 0;
                    for (int j = 0; j < n; j++)
                        gaps += !put[j];
                    if (gaps && gaps < n && (d.depth == 8 || d.depth == 16)) { /* (32: its pad byte kept) */
                        if (!need_dv)
                            qd_get_row(&d, col0, col0 + n, row, dv);
                        for (int j = 0; j < n; j++)
                            if (!put[j])
                                out[j] = dv[j];
                        qd_put_row(&d, col0, col0 + n, row, out);
                        x += n;
                        continue;
                    }
                    for (int j = 0; j < n;) {
                        if (!put[j]) {
                            j++;
                            continue;
                        }
                        int e = j;
                        while (e < n && put[e])
                            e++;
                        qd_put_row(&d, col0 + j, col0 + e, row, out + j);
                        j = e;
                    }
                    x += n;
                }
            }
        }
    }
    for (int i = 0; !run && !drun && !spans && i < clip.nbands; i++) {
        const rband *b = &clip.bands[i];
        for (int y = b->top; y < b->bottom; y++) {
            int syo = (int)((int64_t)(y - dr.top) * sh / dh);
            for (int k = 0; k < b->n; k += 2) {
                for (int x = b->x[k]; x < b->x[k + 1]; x++) {
                    int sxo = (int)((int64_t)(x - dr.left) * sw / dw);
                    uint32_t sv;
                    if (snap) {
                        sv = snap[(size_t)syo * (size_t)sw + (size_t)sxo];
                    } else {
                        int sx = sr.left + sxo - s.bounds.left, sy = sr.top + syo - s.bounds.top;
                        if (sx < 0 || sy < 0 || sx >= s.bounds.right - s.bounds.left || sy >= s.bounds.bottom - s.bounds.top)
                            continue;
                        sv = get_px(&s, sx, sy);
                    }
                    int col = x - d.bounds.left, row = y - d.bounds.top;
                    if (arith_mode) {
                        uint16_t sc[3], dc[3];
                        if (s_rgb)
                            memcpy(sc, s_rgb[sv & ((1u << s.depth) - 1)], sizeof sc);
                        else {
                            qd_px_rgb(s.depth, s.ctab, sv, sc);
                            if (matched)
                                cs_qd_match(matched, sc);
                        }
                        if (arith_mode == transparent) {
                            if (memcmp(sc, bk_rgb, sizeof sc))
                                put_px(&d, col, row, qd_rgb_px(d.depth, d.ctab, sc));
                            continue;
                        }
                        uint32_t dv = get_px(&d, col, row);
                        if (d_rgb)
                            memcpy(dc, d_rgb[dv & ((1u << d.depth) - 1)], sizeof dc);
                        else
                            qd_px_rgb(d.depth, d.ctab, dv, dc);
                        for (int c = 0; c < 3; c++)
                            dc[c] = arith(arith_mode, sc[c], dc[c], op_color[c]);
                        put_px(&d, col, row, qd_rgb_px(d.depth, d.ctab, dc));
                        continue;
                    }
                    if (lut_conv) {
                        uint32_t conv = lut_conv[sv], v;
                        bool white = lut_white[sv];
                        switch (m & 3) {
                        case 0: v = conv; break;
                        case 1: v = white ? get_px(&d, col, row) : conv; break;
                        case 2: v = white ? get_px(&d, col, row) : get_px(&d, col, row) ^ inv; break;
                        default: v = white ? get_px(&d, col, row) : bk; break;
                        }
                        put_px(&d, col, row, v);
                    } else {
                        put_px(&d, col, row, transfer(&s, &d, sv, get_px(&d, col, row), m, fg, bk, matched));
                    }
                }
            }
        }
    }
    qd_drawn_resume(watched);
    bb_free(snap);
    bb_free(run);
    bb_free(drun);
    bb_free(lut_conv);
    bb_free(lut_white);
    bb_free(s_rgb);
    bb_free(d_rgb);
    hrgn_free(&clip);
    hrgn_free(&tmp);
}

static gaddr resolve_bits(gaddr bm)
{
    if ((rd16(bm + 4) & 0xC000) == 0xC000)
        return rd32(rd32(bm));
    return bm;
}

/* Bits that are the port's own: its BitMap, or a colour port's PixMap. */
static bool is_port_bits(gaddr port, gaddr bits)
{
    return bits == port + GrafPort_portBits_off || bits == resolve_bits(port + GrafPort_portBits_off);
}

/* Copying into a printing port: record the source pixels as an image. */
static void record_copy(gaddr src_bitmap, gaddr src_rect, gaddr dst_rect)
{
    pixdst s = bits_at(resolve_bits(src_bitmap));
    qrect sr = qrect_get(src_rect);
    int w = sr.right - sr.left, h = sr.bottom - sr.top;
    if (w <= 0 || h <= 0 || w > 4096 || h > 4096)
        return;
    uint8_t *rgba = bb_malloc((size_t)w * (size_t)h * 4, BB_BYTES);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int sx = sr.left + x - s.bounds.left, sy = sr.top + y - s.bounds.top;
            bool in = sx >= 0 && sy >= 0 && sx < s.bounds.right - s.bounds.left && sy < s.bounds.bottom - s.bounds.top;
            uint16_t c[3] = { 0xFFFF, 0xFFFF, 0xFFFF };
            if (in)
                qd_px_rgb(s.depth, s.ctab, get_px(&s, sx, sy), c);
            uint8_t *p = rgba + ((size_t)y * (size_t)w + (size_t)x) * 4;
            p[0] = (uint8_t)(c[0] >> 8);
            p[1] = (uint8_t)(c[1] >> 8);
            p[2] = (uint8_t)(c[2] >> 8);
            p[3] = 255;
        }
    qd_rec_image(qd_port(), w, h, rgba, (qrect){ 0, 0, (int16_t)h, (int16_t)w }, qrect_get(dst_rect));
    bb_free(rgba);
}

/* Bytes for a picture's CopyBits opcode. */
typedef struct {
    uint8_t *p;
    size_t n, cap;
} picbuf;

static void pb_put(picbuf *b, const void *data, size_t n)
{
    if (b->n + n > b->cap) {
        b->cap = (b->n + n) * 2 + 256;
        b->p = bb_realloc(b->p, b->cap, BB_BYTES);
    }
    memcpy(b->p + b->n, data, n);
    b->n += n;
}

static void pb16(picbuf *b, int v)
{
    uint8_t x[2] = { (uint8_t)(v >> 8), (uint8_t)v };
    pb_put(b, x, 2);
}

static void pb32(picbuf *b, uint32_t v)
{
    pb16(b, (int)(v >> 16));
    pb16(b, (int)(v & 0xFFFF));
}

static void pb_rect(picbuf *b, qrect r)
{
    pb16(b, r.top);
    pb16(b, r.left);
    pb16(b, r.bottom);
    pb16(b, r.right);
}

/* PackBits: runs of a repeated byte, or literal stretches, up to 128. */
static void pb_packbits(picbuf *b, const uint8_t *in, size_t n, int count_bytes)
{
    picbuf row = { 0 };
    for (size_t i = 0; i < n;) {
        size_t run = 1;
        while (i + run < n && run < 128 && in[i + run] == in[i])
            run++;
        if (run >= 2) {
            uint8_t hdr[2] = { (uint8_t)(1 - (int)run), in[i] };
            pb_put(&row, hdr, 2);
            i += run;
            continue;
        }
        size_t lit = 0;
        while (i + lit < n && lit < 128 && !(i + lit + 1 < n && in[i + lit] == in[i + lit + 1]))
            lit++;
        if (!lit)
            lit = 1;
        uint8_t hdr = (uint8_t)(lit - 1);
        pb_put(&row, &hdr, 1);
        pb_put(&row, in + i, lit);
        i += lit;
    }
    if (count_bytes == 2)
        pb16(b, (int)row.n);
    else {
        uint8_t c = (uint8_t)row.n;
        pb_put(b, &c, 1);
    }
    pb_put(b, row.p, row.n);
    bb_free(row.p);
}

/* Copying into a port recording a picture: the source rectangle as a
 * BitsRect, PackBitsRect or DirectBitsRect (with Rgn when masked). */
static void record_copy_pic(gaddr port, gaddr src_bitmap, gaddr src_rect, gaddr dst_rect, int mode, gaddr mask)
{
    pixdst s = bits_at(resolve_bits(src_bitmap));
    qrect sr = qrect_get(src_rect);
    int w = sr.right - sr.left, h = sr.bottom - sr.top;
    if (w <= 0 || h <= 0 || w > 8192 || h > 8192)
        return;
    bool direct = s.depth > 8;
    int depth = direct ? 32 : s.depth;
    uint32_t rb = direct ? (uint32_t)w * 4 : (uint32_t)((w * depth + 15) / 16) * 2;
    bool packed = rb >= 8;
    picbuf b = { 0 };
    int code;
    if (direct) {
        code = 0x9A;
        pb32(&b, 0x000000FF);
    } else {
        code = packed ? 0x98 : 0x90;
    }
    if (mask)
        code |= 1;
    pb16(&b, (int)(rb | (depth > 1 ? 0x8000u : 0)));
    pb_rect(&b, sr);
    if (depth > 1) {
        pb16(&b, 0);                  /* pmVersion */
        pb16(&b, direct ? 4 : 0);     /* packType */
        pb32(&b, 0);                  /* packSize */
        pb32(&b, 72u << 16);          /* hRes */
        pb32(&b, 72u << 16);          /* vRes */
        pb16(&b, direct ? 16 : 0);    /* pixelType */
        pb16(&b, depth);              /* pixelSize */
        pb16(&b, direct ? 3 : 1);     /* cmpCount */
        pb16(&b, direct ? 8 : depth); /* cmpSize */
        pb32(&b, 0);                  /* planeBytes */
        pb32(&b, 0);                  /* pmTable */
        pb32(&b, 0);                  /* pmReserved */
        if (!direct) {
            int n = 1 << depth;
            pb32(&b, 0);              /* ctSeed */
            pb16(&b, 0);              /* ctFlags */
            pb16(&b, n - 1);
            for (int v = 0; v < n; v++) {
                uint16_t c[3];
                qd_px_rgb(s.depth, s.ctab, (uint32_t)v, c);
                pb16(&b, v);
                pb16(&b, c[0]);
                pb16(&b, c[1]);
                pb16(&b, c[2]);
            }
        }
    }
    pb_rect(&b, sr);
    pb_rect(&b, qrect_get(dst_rect));
    pb16(&b, mode);
    if (mask && rd32(mask)) {
        uint32_t len = rd16(rd32(mask));
        uint8_t *m = bb_malloc(len ? len : 1, BB_BYTES);
        gget(m, rd32(mask), len);
        pb_put(&b, m, len);
        bb_free(m);
    }
    uint8_t *row = bb_calloc(rb + 8, 1, BB_BYTES), *planes = direct ? bb_malloc((size_t)w * 3, BB_BYTES) : NULL;
    for (int y = 0; y < h; y++) {
        memset(row, 0, rb);
        for (int x = 0; x < w; x++) {
            int sx = sr.left + x - s.bounds.left, sy = sr.top + y - s.bounds.top;
            bool in = sx >= 0 && sy >= 0 && sx < s.bounds.right - s.bounds.left && sy < s.bounds.bottom - s.bounds.top;
            uint32_t v = in ? get_px(&s, sx, sy) : 0;
            if (direct) {
                uint16_t c[3] = { 0xFFFF, 0xFFFF, 0xFFFF };
                if (in)
                    qd_px_rgb(s.depth, s.ctab, v, c);
                for (int k = 0; k < 3; k++) {
                    planes[(size_t)k * (size_t)w + (size_t)x] = (uint8_t)(c[k] >> 8);
                    row[x * 4 + 1 + k] = (uint8_t)(c[k] >> 8);
                }
            } else {
                int bit = x * depth;
                row[bit >> 3] |= (uint8_t)(v << (8 - depth - (bit & 7)));
            }
        }
        if (direct && packed)
            pb_packbits(&b, planes, (size_t)w * 3, rb > 250 ? 2 : 1);
        else if (packed)
            pb_packbits(&b, row, rb, rb > 250 ? 2 : 1);
        else
            pb_put(&b, row, rb);
    }
    bb_free(row);
    bb_free(planes);
    qd_pic_bits(port, code, b.p, (uint32_t)b.n);
    bb_free(b.p);
}

static void copy_bits_entry(gaddr src_bitmap, gaddr dst_bitmap, gaddr src_rect, gaddr dst_rect, int16_t mode,
                            gaddr mask);

void tb_CopyBits(gaddr src_bitmap, gaddr dst_bitmap, gaddr src_rect, gaddr dst_rect, int16_t mode, gaddr mask)
{
    if (g_log_mask & LOG_TRAPS) {
        gaddr sb = resolve_bits(src_bitmap), db = resolve_bits(dst_bitmap);
        qrect sr = qrect_get(src_rect), dr = qrect_get(dst_rect), sbb = qrect_get(sb + 6), dbb = qrect_get(db + 6);
        log_printf("  CopyBits %08X rb %04X (%d,%d,%d,%d) [%d,%d,%d,%d] -> %08X rb %04X (%d,%d,%d,%d) [%d,%d,%d,%d] "
                   "mode %d", rd32(sb), rd16(sb + 4), sbb.top, sbb.left, sbb.bottom, sbb.right, sr.top, sr.left,
                   sr.bottom, sr.right, rd32(db), rd16(db + 4), dbb.top, dbb.left, dbb.bottom, dbb.right, dr.top, dr.left,
                   dr.bottom, dr.right, mode);
        if (mask && rd32(mask)) {
            gaddr m = rd32(mask);
            log_printf(" mask (%d,%d,%d,%d) size %u", (int16_t)rd16(m + 2), (int16_t)rd16(m + 4), (int16_t)rd16(m + 6),
                       (int16_t)rd16(m + 8), rd16(m));
        }
        log_printf("\n");
    }
    /* Into the current port: through its bitsProc, when it has one. */
    gaddr port = qd_port();
    gaddr proc = bottleneck(QDProcs_bitsProc_off);
    if (proc && port && is_port_bits(port, resolve_bits(dst_bitmap))) {
        gaddr sp0 = g_cpu->a[7];
        cpu_push32(g_cpu, src_bitmap);
        cpu_push32(g_cpu, src_rect);
        cpu_push32(g_cpu, dst_rect);
        cpu_push16(g_cpu, (uint16_t)mode);
        cpu_push32(g_cpu, mask);
        guest_call(proc);
        guest_result(sp0, 0);
        return;
    }
    copy_bits_entry(src_bitmap, dst_bitmap, src_rect, dst_rect, mode, mask);
}

void tb_StdBits(gaddr src_bitmap, gaddr src_rect, gaddr dst_rect, int16_t mode, gaddr mask)
{
    copy_bits_entry(src_bitmap, qd_port() + GrafPort_portBits_off, src_rect, dst_rect, mode, mask);
}

static void copy_bits_entry(gaddr src_bitmap, gaddr dst_bitmap, gaddr src_rect, gaddr dst_rect, int16_t mode,
                            gaddr mask)
{
    gaddr port = qd_port();
    gaddr db = resolve_bits(dst_bitmap);
    bool into_port = port && is_port_bits(port, db);
    if (rd32(db) == rd32(LM_ScrnBase) && into_port)
        note_screen_draw(qrect_get(dst_rect));
    if (into_port) {
        qrect dr = qrect_get(dst_rect);
        walker_note_drawn(port, dr.top, dr.left, dr.bottom, dr.right);
    }
    if (walker_watching()) {
        pixdst s = bits_at(resolve_bits(src_bitmap)), d = bits_at(db);
        walker_note_copy(s.base, s.bounds, qrect_get(src_rect), d.base, d.bounds, qrect_get(dst_rect));
    }
    if (into_port && qd_rec_active(port) && !qd_rec_suppressed())
        record_copy(src_bitmap, src_rect, dst_rect);
    if (into_port && qd_pic_of(port))
        record_copy_pic(port, src_bitmap, src_rect, dst_rect, mode, mask);
    /* Into a port with its pen hidden (recording a picture): nothing drawn. */
    if (into_port && GrafPort_pnVis(port) < 0)
        return;
    hrgn m;
    hrgn_init(&m);
    if (mask)
        rgn_read(mask, &m);
    copy_bits(resolve_bits(src_bitmap), resolve_bits(dst_bitmap), qrect_get(src_rect), qrect_get(dst_rect), mode,
              mask ? &m : NULL);
    hrgn_free(&m);
}

/* The nonzero pixels of a mask's rectangle as a region placed at dst. */
static void mask_region(gaddr mask_bm, qrect mr, qrect dr, hrgn *out)
{
    pixdst mk = bits_at(resolve_bits(mask_bm));
    int w = mr.right - mr.left;
    int16_t *runs = bb_malloc(sizeof *runs * (size_t)(w + 2), BB_BYTES);
    for (int y = mr.top; y < mr.bottom; y++) {
        int n = 0;
        bool on = false;
        for (int x = mr.left; x <= mr.right; x++) {
            bool px = x < mr.right && y >= mk.bounds.top && y < mk.bounds.bottom && x >= mk.bounds.left &&
                      x < mk.bounds.right && get_px(&mk, x - mk.bounds.left, y - mk.bounds.top) != 0;
            if (px != on) {
                runs[n++] = (int16_t)(x - mr.left + dr.left);
                on = px;
            }
        }
        hrgn_add_runs(out, y - mr.top + dr.top, runs, n);
    }
    bb_free(runs);
}

void tb_CopyMask(gaddr srcbp, gaddr mskbp, gaddr dstbp, gaddr srcrp, gaddr mskrp, gaddr dstrp)
{
    /* Mask bitmap -> region, then a masked copy. */
    qrect dr = qrect_get(dstrp);
    hrgn mask;
    hrgn_init(&mask);
    mask_region(mskbp, qrect_get(mskrp), dr, &mask);
    copy_bits(resolve_bits(srcbp), resolve_bits(dstbp), qrect_get(srcrp), dr, srcCopy, &mask);
    hrgn_free(&mask);
}

void tb_ScrollRect(gaddr rp, int16_t dh, int16_t dv, gaddr updatergn)
{
    gaddr port = qd_port();
    qrect r = qrect_get(rp);
    hrgn vis, moved, update;
    hrgn_init(&vis);
    hrgn_init(&moved);
    hrgn_init(&update);
    qd_port_clip(port, &vis);
    hrgn_rect(&moved, r);
    hrgn_op(&vis, &vis, &moved, RGN_SECT);
    hrgn_copy(&moved, &vis);
    hrgn_offset(&moved, dh, dv);
    hrgn_op(&moved, &moved, &vis, RGN_SECT);
    /* Copy the pixels that stay visible. */
    pixdst d = qd_port_pixels(port);
    qrect bb = hrgn_bbox(&moved);
    int w = bb.right - bb.left, h = bb.bottom - bb.top;
    if (w > 0 && h > 0) {
        /* A row at a time (System Info's Display benchmark scrolls its
         * window for so many ticks), taking the time it took on a Mac. */
        machine_charge_pixels(region_area(&moved));
        uint32_t *buf = bb_malloc((size_t)w * (size_t)h * sizeof *buf, BB_BYTES);
        int c0 = bb.left - dh - d.bounds.left, cols = d.bounds.right - d.bounds.left;
        int rows = d.bounds.bottom - d.bounds.top;
        for (int y = 0; y < h; y++) {
            int row = bb.top + y - dv - d.bounds.top;
            uint32_t *v = buf + (size_t)y * (size_t)w;
            if (c0 >= 0 && c0 + w <= cols && row >= 0 && row < rows)
                qd_get_row(&d, c0, c0 + w, row, v);
            else
                for (int x = 0; x < w; x++)
                    v[x] = get_px(&d, c0 + x, row);
        }
        for (int i = 0; i < moved.nbands; i++) {
            const rband *b = &moved.bands[i];
            for (int y = b->top; y < b->bottom; y++)
                for (int k = 0; k < b->n; k += 2)
                    qd_put_row(&d, b->x[k] - d.bounds.left, b->x[k + 1] - d.bounds.left, y - d.bounds.top,
                               buf + (size_t)(y - bb.top) * (size_t)w + (size_t)(b->x[k] - bb.left));
        }
        bb_free(buf);
    }
    /* What was uncovered is erased and reported for updating. */
    hrgn_op(&update, &vis, &moved, RGN_DIFF);
    uint8_t p[8];
    qd_port_pattern(port, 1, p);
    qd_fill_region(port, &update, p, patCopy);
    if (updatergn)
        rgn_write(updatergn, &update);
    hrgn_free(&vis);
    hrgn_free(&moved);
    hrgn_free(&update);
}

/* The white pixels of a bitmap (rows of srcr bytes, w by h) reachable
 * from the starting points, marked.  Pixels are marked as they are pushed,
 * so each is on the stack once at most. */
static void bit_flood(gaddr srcp, int16_t srcr, int w, int h, uint8_t *mark, const int *starts, int nstarts)
{
    int *stack = bb_malloc((size_t)w * (size_t)h * 2 * sizeof *stack, BB_BYTES);
    int sp = 0;
#define PUSH(px, py)                                                                                     \
    do {                                                                                                 \
        int x_ = (px), y_ = (py);                                                                        \
        if (x_ >= 0 && y_ >= 0 && x_ < w && y_ < h && !mark[y_ * w + x_] &&                              \
            !((rd8(srcp + (uint32_t)(y_ * srcr + (x_ >> 3))) >> (7 - (x_ & 7))) & 1)) {                  \
            mark[y_ * w + x_] = 1;                                                                       \
            stack[sp++] = x_;                                                                            \
            stack[sp++] = y_;                                                                            \
        }                                                                                                \
    } while (0)
    for (int i = 0; i < nstarts; i++)
        PUSH(starts[2 * i], starts[2 * i + 1]);
    while (sp) {
        int y = stack[--sp], x = stack[--sp];
        PUSH(x + 1, y);
        PUSH(x - 1, y);
        PUSH(x, y + 1);
        PUSH(x, y - 1);
    }
#undef PUSH
    bb_free(stack);
}

void tb_SeedFill(gaddr srcp, gaddr dstp, int16_t srcr, int16_t dstr, int16_t height, int16_t width, int16_t seedh,
                 int16_t seedv)
{
    /* Flood fill of white pixels from the seed; destination gets the filled area. */
    int w = width * 16, h = height;
    if (w <= 0 || h <= 0)
        return;
    uint8_t *vis = bb_calloc((size_t)w * (size_t)h, 1, BB_BYTES);
    int seed[2] = { seedh, seedv };
    bit_flood(srcp, srcr, w, h, vis, seed, 1);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            gaddr a = dstp + (uint32_t)(y * dstr + (x >> 3));
            uint8_t m = (uint8_t)(0x80 >> (x & 7));
            wr8(a, vis[y * w + x] ? (uint8_t)(rd8(a) | m) : (uint8_t)(rd8(a) & ~m));
        }
    bb_free(vis);
}

void tb_CalcMask(gaddr srcp, gaddr dstp, int16_t srcr, int16_t dstr, int16_t height, int16_t width)
{
    /* Mask = everything not reachable from the edges through white pixels. */
    int w = width * 16, h = height;
    if (w <= 0 || h <= 0)
        return;
    uint8_t *outside = bb_calloc((size_t)w * (size_t)h, 1, BB_BYTES);
    int *edge = bb_malloc((size_t)(4 * (w + h)) * sizeof *edge, BB_BYTES);
    int n = 0;
    for (int x = 0; x < w; x++) {
        edge[2 * n] = x; edge[2 * n++ + 1] = 0;
        edge[2 * n] = x; edge[2 * n++ + 1] = h - 1;
    }
    for (int y = 0; y < h; y++) {
        edge[2 * n] = 0; edge[2 * n++ + 1] = y;
        edge[2 * n] = w - 1; edge[2 * n++ + 1] = y;
    }
    bit_flood(srcp, srcr, w, h, outside, edge, n);
    bb_free(edge);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            gaddr a = dstp + (uint32_t)(y * dstr + (x >> 3));
            uint8_t m = (uint8_t)(0x80 >> (x & 7));
            wr8(a, outside[y * w + x] ? (uint8_t)(rd8(a) & ~m) : (uint8_t)(rd8(a) | m));
        }
    bb_free(outside);
}

/* ---------------------------------------------------------------------- */
/* Colour masks and copying through them */

/* CopyDeepMask: the mask's nonzero pixels, placed on dstRect, limit the
 * copy (with maskRgn too).  The mask is not scaled. */
void tb_CopyDeepMask(gaddr src, gaddr mask, gaddr dst, gaddr src_rect, gaddr mask_rect, gaddr dst_rect, int16_t mode,
                     gaddr mask_rgn)
{
    qrect dr = qrect_get(dst_rect);
    hrgn shape, row;
    hrgn_init(&shape);
    hrgn_init(&row);
    mask_region(mask, qrect_get(mask_rect), dr, &shape);
    if (mask_rgn) {
        rgn_read(mask_rgn, &row);
        hrgn_op(&shape, &shape, &row, RGN_SECT);
    }
    copy_bits(resolve_bits(src), resolve_bits(dst), qrect_get(src_rect), dr, mode, &shape);
    hrgn_free(&shape);
    hrgn_free(&row);
}

/* Flood fills over a colour image, producing a 1-bit mask in dst. */
static void set_mask_bit(gaddr dst, int col, int row, bool on)
{
    pixdst d = bits_at(resolve_bits(dst));
    if (col >= 0 && row >= 0 && col < d.bounds.right - d.bounds.left && row < d.bounds.bottom - d.bounds.top)
        put_px(&d, col, row, on ? 1 : 0);
}

/* Which pixels a colour fill passes through.  Without a matchProc that is
 * decided by the seed colour: SeedCFill fills through it, CalcCMask stops
 * at it.  A matchProc is a colour search procedure, called with each
 * pixel's colour while the matchData is in the device's gdRefCon: a
 * position of 1 makes the pixel a boundary, as black is to SeedFill and
 * CalcMask, and 0 lets the fill through.  Director's matte ink passes one
 * that answers 1 for all but the background colour (Safari's tiles). */
typedef struct {
    const pixdst *s;
    uint32_t key;
    bool through_key; /* no matchProc: SeedCFill passes the key, CalcCMask all else */
    gaddr proc;
    uint32_t cache_v[256];
    uint8_t cache_state[256]; /* 0 unknown, 1 passable, 2 boundary */
} matcher;

static bool proc_boundary(matcher *m, uint32_t v, bool *handled)
{
    cpu68k *c = g_cpu;
    uint16_t rgb[3];
    qd_px_rgb(m->s->depth, m->s->ctab, v, rgb);
    c->a[7] -= 12;
    gaddr rgbp = c->a[7], posp = c->a[7] + 8;
    wr16(rgbp, rgb[0]);
    wr16(rgbp + 2, rgb[1]);
    wr16(rgbp + 4, rgb[2]);
    wr32(posp, 0);
    /* FUNCTION (VAR rgb: RGBColor; VAR position: LONGINT): BOOLEAN */
    cpu_push16(c, 0);
    cpu_push32(c, rgbp);
    cpu_push32(c, posp);
    guest_call(m->proc);
    *handled = (guest_result(rgbp, 2) >> 8) != 0;
    bool boundary = rd32(posp) != 0;
    c->a[7] += 12;
    return boundary;
}

static bool passable(matcher *m, uint32_t v)
{
    if (!m->proc || g_cpu->halted)
        return (v == m->key) == m->through_key;
    unsigned slot = (v ^ (v >> 8) ^ (v >> 16)) & 255;
    if (m->cache_state[slot] && m->cache_v[slot] == v)
        return m->cache_state[slot] == 1;
    bool handled;
    bool boundary = proc_boundary(m, v, &handled);
    bool pass = handled ? !boundary : (v == m->key) == m->through_key;
    m->cache_v[slot] = v;
    m->cache_state[slot] = pass ? 1 : 2;
    return pass;
}

static void flood(matcher *m, qrect sr, uint8_t *mark, int sx, int sy)
{
    /* Pixels are marked as they are pushed, so each is on the stack once. */
    const pixdst *s = m->s;
    int w = sr.right - sr.left, h = sr.bottom - sr.top;
    if (sx < 0 || sy < 0 || sx >= w || sy >= h || mark[sy * w + sx] ||
        !passable(m, get_px(s, sr.left + sx - s->bounds.left, sr.top + sy - s->bounds.top)))
        return;
    int *stack = bb_malloc(sizeof(int) * 2 * (size_t)(w * h), BB_BYTES);
    int n = 0;
    mark[sy * w + sx] = 1;
    stack[n++] = sx;
    stack[n++] = sy;
    while (n) {
        int y = stack[--n], x = stack[--n];
        int nb[8] = { x + 1, y, x - 1, y, x, y + 1, x, y - 1 };
        for (int k = 0; k < 8; k += 2) {
            int nx = nb[k], ny = nb[k + 1];
            if (nx < 0 || ny < 0 || nx >= w || ny >= h || mark[ny * w + nx])
                continue;
            if (!passable(m, get_px(s, sr.left + nx - s->bounds.left, sr.top + ny - s->bounds.top)))
                continue;
            mark[ny * w + nx] = 1;
            stack[n++] = nx;
            stack[n++] = ny;
        }
    }
    bb_free(stack);
}

/* The matchData goes in the current device's gdRefCon while a fill runs. */
static gaddr match_device(gaddr proc, int32_t data, uint32_t *saved)
{
    gaddr gdh = rd32(LM_TheGDevice);
    if (!proc || !gdh || !rd32(gdh))
        return 0;
    *saved = rd32(rd32(gdh) + GDevice_gdRefCon_off);
    wr32(rd32(gdh) + GDevice_gdRefCon_off, (uint32_t)data);
    return gdh;
}

static void match_done(gaddr gdh, uint32_t saved)
{
    if (gdh)
        wr32(rd32(gdh) + GDevice_gdRefCon_off, saved);
}

/* SeedCFill: the area around (seedH, seedV) of the seed pixel's colour. */
void tb_SeedCFill(gaddr src, gaddr dst, gaddr src_rect, gaddr dst_rect, int16_t seed_h, int16_t seed_v, gaddr proc,
                  int32_t data)
{
    pixdst s = bits_at(resolve_bits(src));
    qrect sr = qrect_get(src_rect);
    int w = sr.right - sr.left, h = sr.bottom - sr.top;
    if (w <= 0 || h <= 0 || seed_h < sr.left || seed_v < sr.top || seed_h >= sr.right || seed_v >= sr.bottom)
        return;
    uint8_t *mark = bb_calloc((size_t)(w * h), 1, BB_BYTES);
    matcher *m = bb_calloc(1, sizeof *m, BB_TAG(matcher));
    m->s = &s;
    m->key = get_px(&s, seed_h - s.bounds.left, seed_v - s.bounds.top);
    m->through_key = true;
    m->proc = proc;
    uint32_t saved = 0;
    gaddr gdh = match_device(proc, data, &saved);
    flood(m, sr, mark, seed_h - sr.left, seed_v - sr.top);
    match_done(gdh, saved);
    qrect dr = qrect_get(dst_rect);
    pixdst d = bits_at(resolve_bits(dst));
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            set_mask_bit(dst, dr.left - d.bounds.left + x, dr.top - d.bounds.top + y, mark[y * w + x]);
    bb_free(m);
    bb_free(mark);
}

/* CalcCMask: what can't be reached from the rectangle's edges without
 * crossing pixels of the seed colour (or the matchProc's boundary). */
void tb_CalcCMask(gaddr src, gaddr dst, gaddr src_rect, gaddr dst_rect, gaddr seed_rgb, gaddr proc, int32_t data)
{
    pixdst s = bits_at(resolve_bits(src));
    qrect sr = qrect_get(src_rect);
    int w = sr.right - sr.left, h = sr.bottom - sr.top;
    if (w <= 0 || h <= 0)
        return;
    uint16_t rgb[3] = { rd16(seed_rgb), rd16(seed_rgb + 2), rd16(seed_rgb + 4) };
    uint8_t *mark = bb_calloc((size_t)(w * h), 1, BB_BYTES);
    matcher *m = bb_calloc(1, sizeof *m, BB_TAG(matcher));
    m->s = &s;
    m->key = qd_rgb_px(s.depth, s.ctab, rgb);
    m->through_key = false;
    m->proc = proc;
    uint32_t saved = 0;
    gaddr gdh = match_device(proc, data, &saved);
    for (int x = 0; x < w; x++) {
        flood(m, sr, mark, x, 0);
        flood(m, sr, mark, x, h - 1);
    }
    for (int y = 0; y < h; y++) {
        flood(m, sr, mark, 0, y);
        flood(m, sr, mark, w - 1, y);
    }
    match_done(gdh, saved);
    qrect dr = qrect_get(dst_rect);
    pixdst d = bits_at(resolve_bits(dst));
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            set_mask_bit(dst, dr.left - d.bounds.left + x, dr.top - d.bounds.top + y, !mark[y * w + x]);
    bb_free(m);
    bb_free(mark);
}
