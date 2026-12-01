/*
 * The serial printers' Page Setup and Print dialogs and their pages: the
 * ImageWriter II's (Paper, Orientation, Tall Adjusted, 50 % Reduction,
 * No Gaps Between Pages; Quality Best, Faster or Draft, the pages, the
 * copies, Paper Feed Automatic or Hand Feed), the LQ ImageWriter's
 * (its papers with the envelope, Full Size, 66 % and 33 % Reductions;
 * Head Scan) and the StyleWriter's (its papers, a scale; Best or Faster,
 * Sheet Feeder or Manual), laid out as Apple's drivers' DITLs -8192 and
 * -8191 were.
 *
 * The print record is the drivers': 72 dots an inch down and 80 across
 * for the ImageWriters (72 with Tall Adjusted), 72 by 72 for the
 * StyleWriter; a reduction is a higher resolution, so the same drawing
 * takes less paper.  What the dialogs chose is kept in printX (offset
 * 82): 'bbIW', then the model, the quality, the flags, the paper and the
 * reduction, and at 92 the StyleWriter's scale.
 *
 * Each page is drawn in the printing port at the record's resolution.
 * When the printer's dots are those (Faster, full size) the port's
 * bitmap is the page; otherwise (Best's twice as many dots each way, a
 * reduction's fewer) the port also records the page as a picture, which
 * is drawn again into bands of a bitmap at the printer's resolution, as
 * the drivers' own spooling drew their pictures band by band.  A wide
 * page is turned to go through the printer the long way.  The
 * StyleWriter's pages are drawn again at 360 dots an inch (Best) or 180
 * (Faster) when its port connects to something (stylewriter.c sends
 * them); otherwise they print through the Mac (the print panel, or its
 * printer).
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "chooser.h"
#include "lw.h"
#include "tb_internal.h"

enum { PRINTX = 82, SIG = 0x62624957 /* 'bbIW' */, MODEL = 86, QUALITY = 87, FLAGS = 88, PAPER = 89, REDUCE = 90,
       SCALE = 92 };
enum { F_TALL = 1, F_HALF = 2, F_NOGAPS = 4, F_HAND = 8, F_UNI = 16 };

typedef struct {
    const char *name;
    double w, h; /* inches */
} paper;
static const paper iw_papers[] = { { "US Letter", 8.5, 11 }, { "A4 Letter", 8.25, 11.67 }, { "US Legal", 8.5, 14 },
                                   { "International Fanfold", 8.25, 12 }, { "Computer Paper", 14, 11 },
                                   { "Envelope (#10)", 4.125, 9.5 } };
static const paper sw_papers[] = { { "US Letter", 8.5, 11 }, { "A4 Letter", 8.27, 11.69 }, { "US Legal", 8.5, 14 },
                                   { "Envelope (#10)", 4.125, 9.5 } };

static gaddr picture; /* the page's, while it is drawn */

void raster_reset(void) { picture = 0; }

int raster_model(void) { return imagewriter_model(g_chooser.printer); }

static bool ours(gaddr rec) { return rd32(rec + PRINTX) == SIG && rd8(rec + MODEL) == raster_model(); }

static int npapers(int model) { return model == 2 ? 4 : model == 1 ? 6 : 5; }
static const paper *paper_of(int model, int i)
{
    int n = npapers(model);
    i = i >= 0 && i < n ? i : 0;
    return model == 2 ? &sw_papers[i] : &iw_papers[i];
}

/* The record's resolution, down and across: the model's, made higher by
 * a reduction or a scale below 100%. */
static void record_res(int model, int flags, int reduce, int scale, int *v, int *h)
{
    double f = 1;
    int base_h = model == 2 ? 72 : (flags & F_TALL) && model == 0 ? 72 : 80;
    if (model == 0 && (flags & F_HALF))
        f = 2;
    else if (model == 1)
        f = reduce == 1 ? 100.0 / 66 : reduce == 2 ? 100.0 / 33 : 1;
    else if (model == 2)
        f = 100.0 / (scale >= 25 && scale <= 400 ? scale : 100);
    *v = (int)lround(72 * f);
    *h = (int)lround(base_h * f);
    if (*v < 72) /* (a StyleWriter's enlargement: drawn at 72 and made bigger by the host) */
        *v = *h = 72;
}

static void put_record(gaddr rec, int model, int quality, int flags, int pap, int reduce, int scale, bool wide)
{
    const paper *pp = paper_of(model, pap);
    double pw = pp->w * 72, ph = pp->h * 72;
    /* the drivers' margins: a quarter inch at the sides, half an inch at
     * the top (none with No Gaps Between Pages) */
    machine_page_setup ps;
    double top = flags & F_NOGAPS ? 0 : 36, bottom = flags & F_NOGAPS ? 0 : 4;
    if (model == 2)
        top = 36, bottom = 24;
    if (!wide)
        ps = (machine_page_setup){ pw, ph, 18, top, pw - 18, ph - bottom, false };
    else
        ps = (machine_page_setup){ ph, pw, top, 18, ph - bottom, pw - 18, true };
    int v, h;
    record_res(model, flags, reduce, scale, &v, &h);
    print_put_setup(rec, &ps, v, h);
    wr16(rec + 24, (uint16_t)(model == 2 ? 0x6503 : 0x0102)); /* wDev: the drivers' */
    wr8(rec + 31, flags & F_HAND ? 1 : 0);                     /* feed: hand */
    wr32(rec + PRINTX, SIG);
    wr8(rec + MODEL, (uint8_t)model);
    wr8(rec + QUALITY, (uint8_t)quality);
    wr8(rec + FLAGS, (uint8_t)flags);
    wr8(rec + PAPER, (uint8_t)pap);
    wr8(rec + REDUCE, (uint8_t)reduce);
    wr16(rec + SCALE, (uint16_t)scale);
}

void raster_default(gaddr rec)
{
    int model = raster_model();
    put_record(rec, model >= 0 ? model : 0, IW_FASTER, model == 0 ? 0 : model == 1 ? F_UNI : 0, 0, 0, 100, false);
}

typedef struct {
    int quality, flags, pap, reduce, scale;
    bool wide;
} settings;

static settings read_record(gaddr rec)
{
    if (!ours(rec))
        raster_default(rec);
    machine_page_setup ps;
    print_get_setup(rec, &ps);
    return (settings){ rd8(rec + QUALITY), rd8(rec + FLAGS), rd8(rec + PAPER), rd8(rec + REDUCE),
                       (int16_t)rd16(rec + SCALE), ps.landscape };
}

static const char *model_name(int model)
{
    return model == 2 ? "StyleWriter" : model == 1 ? "ImageWriter LQ" : "ImageWriter";
}

/* Radio buttons first..last, one of them on. */
static void radios(gaddr d, int first, int last, int on)
{
    for (int i = first; i <= last; i++)
        kit_set_value(d, i, i == on);
}

/* ---- Page Setup ---- */

bool raster_style_dialog(gaddr h)
{
    int model = raster_model();
    if (model < 0 || !h || !rd32(h))
        return false;
    gaddr rec = rd32(h);
    settings s = read_record(rec);
    int np = npapers(model);
    char scale[8];
    snprintf(scale, sizeof scale, "%d", s.scale >= 25 && s.scale <= 400 ? s.scale : 100);
    /* 1 OK, 2 Cancel, 3 the name, 4 "Paper:", 5.. the papers, then
     * Orientation (Tall, Wide) and the special effects */
    kit_item items[24];
    int n = 0;
    items[n++] = (kit_item){ 4, 400, 24, 460, KIT_BUTTON, "OK" };
    items[n++] = (kit_item){ 34, 400, 54, 460, KIT_BUTTON, "Cancel" };
    items[n++] = (kit_item){ 4, 4, 20, 384, KIT_STATIC, model_name(model) };
    items[n++] = (kit_item){ 24, 4, 40, 60, KIT_STATIC, "Paper:" };
    int first_paper = n + 1;
    for (int i = 0; i < np; i++)
        items[n++] = (kit_item){ (int16_t)(24 + 15 * (i / 2)), (int16_t)(i % 2 ? 218 : 68), (int16_t)(40 + 15 * (i / 2)),
                                 (int16_t)(i % 2 ? 383 : 208), KIT_RADIO, paper_of(model, i)->name };
    items[n++] = (kit_item){ 74, 4, 90, 88, KIT_STATIC, "Orientation:" };
    int tall = n + 1;
    items[n++] = (kit_item){ 92, 8, 108, 70, KIT_RADIO, model == 2 ? "Portrait" : "Tall" };
    items[n++] = (kit_item){ 108, 8, 124, 100, KIT_RADIO, model == 2 ? "Landscape" : "Wide" };
    int fx = n + 1;
    if (model == 0) {
        items[n++] = (kit_item){ 74, 106, 90, 211, KIT_STATIC, "Special Effects:" };
        items[n++] = (kit_item){ 74, 220, 90, 328, KIT_CHECK, "Tall Adjusted" };
        items[n++] = (kit_item){ 89, 220, 105, 342, KIT_CHECK, "50 % Reduction" };
        items[n++] = (kit_item){ 104, 220, 120, 401, KIT_CHECK, "No Gaps Between Pages" };
    } else if (model == 1) {
        items[n++] = (kit_item){ 74, 106, 90, 211, KIT_STATIC, "Special Effects:" };
        items[n++] = (kit_item){ 74, 218, 90, 399, KIT_CHECK, "No Gaps Between Pages" };
        items[n++] = (kit_item){ 106, 221, 122, 307, KIT_STATIC, "Reductions:" };
        items[n++] = (kit_item){ 90, 308, 106, 431, KIT_RADIO, "Full Size" };
        items[n++] = (kit_item){ 106, 308, 122, 431, KIT_RADIO, "66 % Reduction" };
        items[n++] = (kit_item){ 122, 308, 138, 430, KIT_RADIO, "33 % Reduction" };
    } else {
        items[n++] = (kit_item){ 76, 220, 92, 264, KIT_STATIC, "Scale:" };
        items[n++] = (kit_item){ 76, 268, 92, 300, KIT_EDIT, scale };
        items[n++] = (kit_item){ 76, 304, 92, 316, KIT_STATIC, "%" };
    }
    gaddr port = qd_port();
    gaddr d = kit_dialog(items, n, 470, model == 1 ? 150 : 134);
    if (!d)
        return false;
    int pap = s.pap < np ? s.pap : 0;
    bool wide = s.wide;
    int flags = s.flags, reduce = s.reduce;
    for (;;) {
        radios(d, first_paper, first_paper + np - 1, first_paper + pap);
        radios(d, tall, tall + 1, tall + wide);
        if (model == 0) {
            kit_set_value(d, fx + 1, (flags & F_TALL) != 0);
            kit_set_value(d, fx + 2, (flags & F_HALF) != 0);
            kit_set_value(d, fx + 3, (flags & F_NOGAPS) != 0);
        } else if (model == 1) {
            kit_set_value(d, fx + 1, (flags & F_NOGAPS) != 0);
            radios(d, fx + 3, fx + 5, fx + 3 + reduce);
        }
        int hit = kit_run(d, 1, 2);
        if (hit == 1 || hit == 2 || g_cpu->halted) {
            bool ok = hit == 1;
            if (ok) {
                int sc = 100;
                if (model == 2) {
                    char t[8];
                    kit_get_text(d, fx + 1, t, sizeof t);
                    sc = atoi(t) < 25 ? 25 : atoi(t) > 400 ? 400 : atoi(t);
                }
                put_record(rec, model, s.quality, flags, pap, reduce, sc, wide);
                LOGF(LOG_TRAPS, "  %s Page Setup: %s, %s, flags %d, reduction %d\n", model_name(model),
                     paper_of(model, pap)->name, wide ? "wide" : "tall", flags, reduce);
            }
            kit_close(d, port);
            return ok;
        }
        if (hit >= first_paper && hit < first_paper + np)
            pap = hit - first_paper;
        else if (hit == tall || hit == tall + 1)
            wide = hit == tall + 1;
        else if (model == 0 && hit > fx && hit <= fx + 3)
            flags ^= hit == fx + 1 ? F_TALL : hit == fx + 2 ? F_HALF : F_NOGAPS;
        else if (model == 1 && hit == fx + 1)
            flags ^= F_NOGAPS;
        else if (model == 1 && hit >= fx + 3 && hit <= fx + 5)
            reduce = hit - fx - 3;
    }
}

/* ---- Print ---- */

bool raster_job_dialog(gaddr h)
{
    int model = raster_model();
    if (model < 0 || !h || !rd32(h))
        return false;
    gaddr rec = rd32(h);
    settings s = read_record(rec);
    kit_item items[24];
    int n = 0;
    items[n++] = (kit_item){ 4, 400, 24, 460, KIT_BUTTON, "Print" };
    items[n++] = (kit_item){ 34, 400, 54, 460, KIT_BUTTON, "Cancel" };
    items[n++] = (kit_item){ 4, 4, 20, 384, KIT_STATIC, model_name(model) };
    int y = model == 2 ? 30 : 24;
    items[n++] = (kit_item){ (int16_t)y, (int16_t)(model == 2 ? 152 : 4), (int16_t)(y + 16), (int16_t)(model == 2 ? 224 : 88),
                             KIT_STATIC, "Quality:" };
    int q = n + 1, nq = model == 2 ? 2 : 3;
    int qx = model == 2 ? 226 : 100;
    items[n++] = (kit_item){ (int16_t)y, (int16_t)qx, (int16_t)(y + 16), (int16_t)(qx + 64), KIT_RADIO, "Best" };
    items[n++] = (kit_item){ (int16_t)y, (int16_t)(qx + 72), (int16_t)(y + 16), (int16_t)(qx + 140), KIT_RADIO, "Faster" };
    if (nq == 3)
        items[n++] = (kit_item){ (int16_t)y, 244, (int16_t)(y + 16), 320, KIT_RADIO, "Draft" };
    int ry = model == 2 ? 66 : 48;
    items[n++] = (kit_item){ (int16_t)ry, 4, (int16_t)(ry + 16), 88, KIT_STATIC, model == 2 ? "Pages:" : "Page Range:" };
    int all = n + 1;
    items[n++] = (kit_item){ (int16_t)ry, 100, (int16_t)(ry + 16), 160, KIT_RADIO, "All" };
    items[n++] = (kit_item){ (int16_t)ry, 170, (int16_t)(ry + 16), 230, KIT_RADIO, "From:" };
    items[n++] = (kit_item){ (int16_t)ry, 234, (int16_t)(ry + 16), 266, KIT_EDIT, "" };
    items[n++] = (kit_item){ (int16_t)ry, 274, (int16_t)(ry + 16), 300, KIT_STATIC, "To:" };
    items[n++] = (kit_item){ (int16_t)ry, 304, (int16_t)(ry + 16), 336, KIT_EDIT, "" };
    int cy = model == 2 ? 30 : 68;
    items[n++] = (kit_item){ (int16_t)cy, 4, (int16_t)(cy + 16), 68, KIT_STATIC, "Copies:" };
    int copies = n + 1;
    items[n++] = (kit_item){ (int16_t)cy, (int16_t)(model == 2 ? 80 : 100), (int16_t)(cy + 16),
                             (int16_t)(model == 2 ? 112 : 132), KIT_EDIT, "1" };
    int fy = model == 2 ? 94 : 88;
    items[n++] = (kit_item){ (int16_t)fy, 4, (int16_t)(fy + 16), 92,
                             KIT_STATIC, model == 2 ? "Paper:" : model == 1 ? "Head Scan:" : "Paper Feed:" };
    int feed = n + 1;
    items[n++] = (kit_item){ (int16_t)fy, 100, (int16_t)(fy + 16), 200, KIT_RADIO,
                             model == 2 ? "Sheet Feeder" : model == 1 ? "Bidirectional" : "Automatic" };
    items[n++] = (kit_item){ (int16_t)fy, 204, (int16_t)(fy + 16), 330, KIT_RADIO,
                             model == 2 ? "Manual" : model == 1 ? "Unidirectional" : "Hand Feed" };
    gaddr port = qd_port();
    gaddr d = kit_dialog(items, n, 470, 120);
    if (!d)
        return false;
    tb_SelectDialogItemText(d, copies, 0, 32767);
    int quality = s.quality < nq ? s.quality : IW_FASTER, flags = s.flags;
    bool range = false;
    int other = model == 1 ? F_UNI : F_HAND;
    for (;;) {
        radios(d, q, q + nq - 1, q + quality);
        radios(d, all, all + 1, all + range);
        radios(d, feed, feed + 1, feed + ((flags & other) != 0));
        int hit = kit_run(d, 1, 2);
        if (hit == 1 || hit == 2 || g_cpu->halted) {
            bool ok = hit == 1;
            if (ok) {
                char t[16];
                kit_get_text(d, copies, t, sizeof t);
                int c = atoi(t) < 1 ? 1 : atoi(t) > 999 ? 999 : atoi(t);
                int first = 1, last = 9999;
                if (range) {
                    kit_get_text(d, all + 2, t, sizeof t);
                    first = atoi(t) > 0 ? atoi(t) : 1;
                    kit_get_text(d, all + 4, t, sizeof t);
                    last = atoi(t) > 0 ? atoi(t) : 9999;
                    if (last < first)
                        last = first;
                }
                put_record(rec, model, quality, flags, s.pap, s.reduce, s.scale, s.wide);
                wr16(rec + 62, (uint16_t)first);
                wr16(rec + 64, (uint16_t)last);
                wr16(rec + 66, (uint16_t)c);
                wr8(rec + 68, quality == IW_DRAFT ? 0 : 1); /* bJDocLoop: draft, else spool */
                LOGF(LOG_TRAPS, "  %s Print: quality %d, %d copies, pages %d to %d, flags %d\n", model_name(model),
                     quality, c, first, last, flags);
            }
            kit_close(d, port);
            return ok;
        }
        if (hit >= q && hit < q + nq)
            quality = hit - q;
        else if (hit == all || hit == all + 1)
            range = hit == all + 1;
        else if (hit == all + 2 || hit == all + 4)
            range = true;
        else if (hit == feed || hit == feed + 1)
            flags = hit == feed ? flags & ~other : flags | other;
    }
}

void raster_job_spec(gaddr rec, char *out, size_t size)
{
    snprintf(out, size, "%s", g_chooser.printer);
    if (!rec || !ours(rec))
        return;
    int quality = rd8(rec + QUALITY), flags = rd8(rec + FLAGS);
    size_t k = strlen(out);
    snprintf(out + k, size - k, "%s%s%s%s", quality == IW_BEST ? "/best" : quality == IW_DRAFT ? "/draft" : "",
             flags & F_TALL ? "/tall" : "", flags & F_UNI ? "/uni" : "", flags & F_HAND ? "/hand" : "");
}

/* ---- The pages ---- */

/* The printer's dots an inch for the record (0: the pages go through the
 * Mac, not as bitmaps). */
static bool device_res(gaddr rec, int *v, int *h)
{
    if (!ours(rec))
        return false;
    char spec[300];
    raster_job_spec(rec, spec, sizeof spec);
    if (rd8(rec + MODEL) == 2) {
        if (!stylewriter_on_port(spec))
            return false;
        *v = *h = stylewriter_res(rd8(rec + QUALITY));
        return true;
    }
    iw_mode m;
    imagewriter_mode(spec, &m);
    *v = m.vres;
    *h = m.hres;
    return m.quality != IW_DRAFT;
}

void raster_open_page(gaddr port, gaddr rec)
{
    if (picture) {
        tb_ClosePicture();
        tb_KillPicture(picture);
        picture = 0;
    }
    int v, h;
    if (!rec || !device_res(rec, &v, &h) || (v == (int16_t)rd16(rec + 4) && h == (int16_t)rd16(rec + 6)))
        return;
    /* drawn again at the printer's resolution: the page as a picture too */
    picture = tb_OpenPicture(port + GrafPort_portRect_off);
    tb_ShowPen(); /* (OpenPicture hides it: the port's own drawing goes on) */
}

static iw_page turned(const iw_page *in)
{
    /* a quarter turn, so the page's top runs down the left of the sheet */
    iw_page o = { in->height, in->width, (in->height + 7) / 8, NULL };
    o.bits = bb_calloc((size_t)o.rowbytes * (size_t)o.height, 1, BB_BYTES);
    for (int y = 0; o.bits && y < in->height; y++)
        for (int x = 0; x < in->width; x++)
            if ((in->bits[(size_t)y * (size_t)in->rowbytes + (size_t)(x >> 3)] >> (7 - (x & 7))) & 1) {
                int nx = in->height - 1 - y, ny = x;
                o.bits[(size_t)ny * (size_t)o.rowbytes + (size_t)(nx >> 3)] |= (uint8_t)(0x80 >> (nx & 7));
            }
    return o;
}

bool raster_close_page(gaddr port, gaddr rec, iw_page *out)
{
    memset(out, 0, sizeof *out);
    gaddr bits = rd32(port + GrafPort_portBits_off);
    int row = rd16(port + GrafPort_portBits_off + 4) & 0x3FFF;
    qrect b = qrect_get(port + GrafPort_portBits_off + 6);
    qrect frame = qrect_get(port + GrafPort_portRect_off);
    bool wide = false;
    if (rec && ours(rec)) {
        machine_page_setup ps;
        print_get_setup(rec, &ps);
        wide = ps.landscape;
    }
    iw_page pg = { 0, 0, 0, NULL };
    if (picture) {
        tb_ClosePicture();
        gaddr pic = picture;
        picture = 0;
        int v = 72, h = 72;
        device_res(rec, &v, &h);
        double sv = (double)v / (int16_t)rd16(rec + 4), sh = (double)h / (int16_t)rd16(rec + 6);
        int W = (int)lround((frame.right - frame.left) * sh), H = (int)lround((frame.bottom - frame.top) * sv);
        pg = (iw_page){ W, H, (W + 15) / 16 * 2, NULL };
        pg.bits = W > 0 && H > 0 ? bb_calloc((size_t)pg.rowbytes * (size_t)H, 1, BB_BYTES) : NULL;
        /* drawn in bands of the guest's memory, each its own port */
        int band = 32768 / pg.rowbytes;
        if (band < 8)
            band = 8;
        gaddr buf = pg.bits ? tb_NewPtr(pg.rowbytes * band, false, true) : 0;
        gaddr bp = buf ? tb_NewPtr(GrafPort_SIZEOF, false, true) : 0;
        gaddr dst = tb_NewPtr(8, false, true);
        if (bp && dst) {
            gaddr saved = qd_port();
            tb_OpenPort(bp);
            qrect_put(dst, (qrect){ 0, 0, (int16_t)H, (int16_t)W });
            for (int top = 0; top < H; top += band) {
                int rows = H - top < band ? H - top : band;
                qrect r = { (int16_t)top, 0, (int16_t)(top + rows), (int16_t)W };
                gmemset(buf, 0, (uint32_t)(pg.rowbytes * rows));
                wr32(bp + GrafPort_portBits_off, buf);
                wr16(bp + GrafPort_portBits_off + 4, (uint16_t)pg.rowbytes);
                qrect_put(bp + GrafPort_portBits_off + 6, r);
                qrect_put(bp + GrafPort_portRect_off, r);
                tb_RectRgn(GrafPort_visRgn(bp), bp + GrafPort_portRect_off);
                tb_RectRgn(GrafPort_clipRgn(bp), bp + GrafPort_portRect_off);
                qd_rec_suppress(true); /* (not a page of the job's) */
                tb_DrawPicture(pic, dst);
                qd_rec_suppress(false);
                gget(pg.bits + (size_t)top * (size_t)pg.rowbytes, buf, (uint32_t)(pg.rowbytes * rows));
            }
            tb_ClosePort(bp);
            tb_SetPort(saved);
        }
        if (bp)
            tb_DisposePtr(bp);
        if (buf)
            tb_DisposePtr(buf);
        if (dst)
            tb_DisposePtr(dst);
        tb_KillPicture(pic);
    } else {
        int w = b.right - b.left, hgt = b.bottom - b.top;
        if (!bits || w <= 0 || hgt <= 0 || row <= 0)
            return false;
        pg = (iw_page){ w, hgt, row, bb_malloc((size_t)row * (size_t)hgt, BB_BYTES) };
        if (pg.bits)
            gget(pg.bits, bits, (uint32_t)(row * hgt));
    }
    if (!pg.bits)
        return false;
    if (wide) {
        iw_page t = turned(&pg);
        bb_free(pg.bits);
        pg = t;
        if (!pg.bits)
            return false;
    }
    *out = pg;
    return true;
}

void raster_hand_feed(int page)
{
    char text[160];
    snprintf(text, sizeof text, "Insert a sheet of paper for page %d into the ImageWriter, then click OK.", page);
    kit_message(text);
}
