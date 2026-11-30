/*
 * Background Printing: with it on in the Chooser, a job is written to
 * the PrintMonitor Documents folder (FindFolder 'prnt') as a spool file
 * when the program closes it, and printed afterwards, while the program
 * goes on, as PrintMonitor printed the LaserWriter driver's spool files.
 *
 * The background step is Blue Box's own, not PrintMonitor run as a
 * program: Blue Box runs one program at a time, and PrintMonitor prints
 * through the driver's private despooling interface (its PrGeneral
 * opcodes, the driver's resource file and 'PDEF's, its PAPA patched with
 * the job's printer), which our Printing Manager, being no driver file,
 * doesn't have.  So the step is ours: when the program waits for events
 * and no document is being printed, the oldest spool file is printed
 * where it was to go (the printer chosen when it was spooled), then
 * deleted; one waiting when the program quits is printed then, as
 * PrintMonitor went on after the program had gone.  Each job's end, or
 * its failure, is a notice through the Notification Manager (which the
 * host shows), as PrintMonitor's were.
 *
 * A spool file ('BBsp', creator 'BBox') holds the recorded pages
 * (machine_print_job's operations), the ImageWriter bitmaps if any, the
 * printer, the PDF folder, the document's title and the job's PostScript
 * features.  Its numbers are little-endian.
 */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "chooser.h"
#include "filemgr_internal.h"
#include "lw.h"
#include "tb_internal.h"

/* Version 2 has the colours, device colours, pages' own setup and the
 * job's PostScript choices too; version 1's are still read. */
static const char MAGIC[8] = { 'B', 'B', 'S', 'P', 'O', 'O', 'L', '2' };
static const char MAGIC1[8] = { 'B', 'B', 'S', 'P', 'O', 'O', 'L', '1' };
enum { SPOOL_DELAY_TICKS = 30 };

static int pending = -1;       /* spool files waiting: -1 not looked yet */
static uint32_t spooled_at;    /* when the last was written (ticks) */
static bool printing;          /* the background step is printing */
static char last[PATH_MAX];    /* the spool file written last */
static gaddr notice, notice_str;

/* ---- Writing ---- */

typedef struct {
    FILE *f;
    bool ok;
} out;

static void w32(out *o, uint32_t v)
{
    uint8_t b[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
    o->ok = o->ok && fwrite(b, 1, 4, o->f) == 4;
}

static void wbytes(out *o, const void *p, size_t n)
{
    w32(o, (uint32_t)n);
    if (n)
        o->ok = o->ok && fwrite(p, 1, n, o->f) == n;
}

static void wstr(out *o, const char *s) { wbytes(o, s ? s : "", s ? strlen(s) : 0); }

static void wrect(out *o, mprect r)
{
    w32(o, (uint32_t)(int32_t)r.top);
    w32(o, (uint32_t)(int32_t)r.left);
    w32(o, (uint32_t)(int32_t)r.bottom);
    w32(o, (uint32_t)(int32_t)r.right);
}

static void wdouble(out *o, double d)
{
    char t[40];
    snprintf(t, sizeof t, "%.17g", d);
    wstr(o, t);
}

static void wop(out *o, const machine_print_op *op)
{
    w32(o, (uint32_t)op->kind);
    w32(o, (uint32_t)op->verb);
    wrect(o, op->r);
    int16_t s[8] = { op->a, op->b, op->h0, op->v0, op->h1, op->v1, op->pen_w, op->pen_h };
    for (int i = 0; i < 8; i++)
        w32(o, (uint32_t)(int32_t)s[i]);
    wbytes(o, op->pattern, 8);
    w32(o, (uint32_t)op->mode);
    w32(o, op->fg_black);
    w32(o, (uint32_t)op->nclip);
    for (int i = 0; i < op->nclip; i++)
        wrect(o, op->clip[i]);
    w32(o, (uint32_t)op->nrects);
    for (int i = 0; i < op->nrects; i++)
        wrect(o, op->rects[i]);
    w32(o, (uint32_t)(int32_t)op->font_id);
    wstr(o, op->font_name);
    w32(o, (uint32_t)(int32_t)op->size);
    w32(o, (uint32_t)(int32_t)op->width);
    w32(o, op->face);
    wbytes(o, op->text, op->text ? (size_t)op->len : 0);
    wdouble(o, op->angle);
    wdouble(o, op->rot_h);
    wdouble(o, op->rot_v);
    w32(o, (uint32_t)(op->flip_h | op->flip_v << 1));
    w32(o, (uint32_t)op->image_w);
    w32(o, (uint32_t)op->image_h);
    wbytes(o, op->image, op->image ? (size_t)op->image_w * (size_t)op->image_h * 4 : 0);
    /* version 2 */
    w32(o, op->has_rgb);
    for (int i = 0; i < 3; i++)
        w32(o, (uint32_t)op->fg_rgb[i] << 16 | op->bk_rgb[i]);
    w32(o, op->dev_space);
    for (int i = 0; i < 4; i++)
        w32(o, (uint32_t)op->fg_dev[i] << 16 | op->bk_dev[i]);
    int ch = op->dev_space == fourcc("CMYK") ? 4 : op->dev_space == fourcc("GRAY") ? 1 : 3;
    wbytes(o, op->image_dev, op->image_dev ? (size_t)op->image_w * (size_t)op->image_h * (size_t)ch : 0);
}

static bool spool_folder(char *outp, size_t size) { return fm_find_folder(fourcc("prnt"), true, outp, size) == noErr; }

bool spool_wanted(const machine_print_job *job)
{
    /* the Print dialog's Background Printing panel, else the Chooser's */
    int in = lw_job_print_in();
    if (job->save_pdf || in == LW_PRINT_IN_FOREGROUND || (in == LW_PRINT_IN_CHOOSER && !lw_background()))
        return false;
    /* Not for the print panel: its choices are made now. */
    const char *p = g_chooser.printer;
    return !strncmp(p, "laserwriter:", 12) || !strncmp(p, "host:", 5) || !strncmp(p, "airprint:", 9) ||
           imagewriter_port(p) >= 0 ||
           (!strcmp(p, "pdf") && g_chooser.folder[0]);
}

bool spool_job(const machine_print_job *job, const iw_page *bitmaps, int nbitmaps, const char *spec,
               const char *folder, const char *features)
{
    char dir[PATH_MAX];
    if (!spool_folder(dir, sizeof dir))
        return false;
    /* named after the document, as LaserWriter 8's spool files were */
    char base[200];
    snprintf(base, sizeof base, "%s", job->title[0] ? job->title : "Untitled");
    for (char *c = base; *c; c++)
        if (*c == '/')
            *c = ':';
    char path[PATH_MAX * 2];
    struct stat st;
    for (int i = 1; i < 1000; i++) {
        if (i == 1)
            snprintf(path, sizeof path, "%s/%s", dir, base);
        else
            snprintf(path, sizeof path, "%s/%s %d", dir, base, i);
        if (stat(path, &st) != 0)
            break;
    }
    if (fm_create_file(path) != noErr)
        return false;
    uint8_t finfo[16] = { 'B', 'B', 's', 'p', 'B', 'B', 'o', 'x' };
    fm_set_info(path, finfo, NULL, 0, 0);
    out o = { fopen(path, "wb"), true };
    if (!o.f) {
        fm_delete(path);
        return false;
    }
    o.ok = fwrite(MAGIC, 1, 8, o.f) == 8;
    wstr(&o, spec);
    wstr(&o, folder);
    wstr(&o, job->title);
    wstr(&o, features);
    wrect(&o, job->page);
    wrect(&o, job->paper);
    w32(&o, (uint32_t)job->copies);
    w32(&o, (uint32_t)job->vres);
    w32(&o, (uint32_t)job->hres);
    w32(&o, (uint32_t)job->npages);
    for (int p = 0; p < job->npages; p++) {
        w32(&o, (uint32_t)job->pages[p].nops);
        for (int i = 0; i < job->pages[p].nops; i++)
            wop(&o, &job->pages[p].ops[i]);
        wstr(&o, job->pages[p].setup);
    }
    /* the job's PostScript and colour choices */
    wstr(&o, job->options);
    wstr(&o, job->profile);
    w32(&o, (uint32_t)(job->color_ps | job->ps_binary << 1 | job->fonts_per_page << 2 | job->flip_h << 3 |
                       job->flip_v << 4 | job->invert << 5 | job->precision << 6));
    w32(&o, (uint32_t)job->ps_level);
    wstr(&o, job->ps_color_space);
    wstr(&o, job->font_setup);
    wstr(&o, job->font_map);
    wstr(&o, job->prolog);
    w32(&o, (uint32_t)nbitmaps);
    for (int i = 0; i < nbitmaps; i++) {
        w32(&o, (uint32_t)bitmaps[i].width);
        w32(&o, (uint32_t)bitmaps[i].height);
        w32(&o, (uint32_t)bitmaps[i].rowbytes);
        wbytes(&o, bitmaps[i].bits, (size_t)bitmaps[i].rowbytes * (size_t)bitmaps[i].height);
    }
    bool ok = o.ok;
    ok = fclose(o.f) == 0 && ok;
    if (!ok) {
        fm_delete(path);
        return false;
    }
    if (pending < 0)
        pending = 0;
    pending++;
    spooled_at = rd32(LM_Ticks);
    snprintf(last, sizeof last, "%s", path);
    LOGF(LOG_TRAPS, "  Background Printing: %d page(s) of \"%s\" spooled to %s\n", job->npages, job->title, path);
    return true;
}

/* ---- Reading ---- */

typedef struct {
    const uint8_t *p, *end;
    bool ok;
} in;

static uint32_t r32(in *i)
{
    if (i->end - i->p < 4) {
        i->ok = false;
        return 0;
    }
    uint32_t v = (uint32_t)i->p[0] | (uint32_t)i->p[1] << 8 | (uint32_t)i->p[2] << 16 | (uint32_t)i->p[3] << 24;
    i->p += 4;
    return v;
}

/* A counted run of bytes, copied (with a 0 after it), or NULL when empty. */
static uint8_t *rbytes(in *i, size_t *n, size_t limit)
{
    *n = r32(i);
    if (!i->ok || *n > limit || (size_t)(i->end - i->p) < *n) {
        i->ok = false;
        *n = 0;
        return NULL;
    }
    if (!*n)
        return NULL;
    uint8_t *b = bb_malloc(*n + 1, BB_BYTES);
    if (!b) {
        i->ok = false;
        return NULL;
    }
    memcpy(b, i->p, *n);
    b[*n] = 0;
    i->p += *n;
    return b;
}

static void rstr(in *i, char *outs, size_t size)
{
    size_t n;
    uint8_t *b = rbytes(i, &n, 1 << 20);
    snprintf(outs, size, "%s", b ? (const char *)b : "");
    bb_free(b);
}

static mprect rrect(in *i)
{
    mprect r;
    r.top = (int32_t)r32(i);
    r.left = (int32_t)r32(i);
    r.bottom = (int32_t)r32(i);
    r.right = (int32_t)r32(i);
    return r;
}

static double rdouble(in *i)
{
    char t[40];
    rstr(i, t, sizeof t);
    return atof(t);
}

typedef struct {
    machine_print_job job;
    machine_print_page *pages;
    iw_page *bitmaps;
    int nbitmaps;
    char spec[512], folder[1024];
    char *features;
    char *csa, *font_setup, *font_map, *prolog;
} spooled;

static void free_spooled(spooled *s)
{
    for (int p = 0; s->pages && p < s->job.npages; p++) {
        for (int k = 0; k < s->pages[p].nops; k++) {
            machine_print_op *op = &s->pages[p].ops[k];
            bb_free(op->clip);
            bb_free(op->rects);
            bb_free(op->text);
            bb_free(op->image);
            bb_free(op->image_dev);
        }
        bb_free(s->pages[p].ops);
        bb_free((char *)s->pages[p].setup);
    }
    bb_free(s->csa);
    bb_free(s->font_setup);
    bb_free(s->font_map);
    bb_free(s->prolog);
    bb_free(s->pages);
    for (int i = 0; s->bitmaps && i < s->nbitmaps; i++)
        bb_free(s->bitmaps[i].bits);
    bb_free(s->bitmaps);
    bb_free(s->features);
    memset(s, 0, sizeof *s);
}

static bool read_op(in *i, machine_print_op *op, int version)
{
    memset(op, 0, sizeof *op);
    op->kind = (int)r32(i);
    op->verb = (int)r32(i);
    op->r = rrect(i);
    int16_t *s[8] = { &op->a, &op->b, &op->h0, &op->v0, &op->h1, &op->v1, &op->pen_w, &op->pen_h };
    for (int k = 0; k < 8; k++)
        *s[k] = (int16_t)r32(i);
    size_t n;
    uint8_t *pat = rbytes(i, &n, 8);
    if (pat)
        memcpy(op->pattern, pat, n);
    bb_free(pat);
    op->mode = (int)r32(i);
    op->fg_black = r32(i) != 0;
    op->nclip = (int)r32(i);
    if (op->nclip < 0 || op->nclip > 1 << 20)
        return false;
    op->clip = op->nclip ? bb_malloc(sizeof(mprect) * (size_t)op->nclip, BB_BYTES) : NULL;
    for (int k = 0; k < op->nclip && op->clip; k++)
        op->clip[k] = rrect(i);
    op->nrects = (int)r32(i);
    if (op->nrects < 0 || op->nrects > 1 << 20)
        return false;
    op->rects = op->nrects ? bb_malloc(sizeof(mprect) * (size_t)op->nrects, BB_BYTES) : NULL;
    for (int k = 0; k < op->nrects && op->rects; k++)
        op->rects[k] = rrect(i);
    op->font_id = (int16_t)r32(i);
    rstr(i, op->font_name, sizeof op->font_name);
    op->size = (int16_t)r32(i);
    op->width = (int16_t)r32(i);
    op->face = (uint8_t)r32(i);
    op->text = rbytes(i, &n, 1 << 20);
    op->len = (int)n;
    op->angle = rdouble(i);
    op->rot_h = rdouble(i);
    op->rot_v = rdouble(i);
    uint32_t flips = r32(i);
    op->flip_h = flips & 1;
    op->flip_v = (flips & 2) != 0;
    op->image_w = (int)r32(i);
    op->image_h = (int)r32(i);
    op->image = rbytes(i, &n, 1u << 30);
    if (op->image && n != (size_t)op->image_w * (size_t)op->image_h * 4)
        return false;
    if (version >= 2) {
        op->has_rgb = r32(i) != 0;
        for (int k = 0; k < 3; k++) {
            uint32_t v = r32(i);
            op->fg_rgb[k] = (uint16_t)(v >> 16), op->bk_rgb[k] = (uint16_t)v;
        }
        op->dev_space = r32(i);
        for (int k = 0; k < 4; k++) {
            uint32_t v = r32(i);
            op->fg_dev[k] = (uint16_t)(v >> 16), op->bk_dev[k] = (uint16_t)v;
        }
        op->image_dev = rbytes(i, &n, 1u << 30);
        int ch = op->dev_space == fourcc("CMYK") ? 4 : op->dev_space == fourcc("GRAY") ? 1 : 3;
        if (op->image_dev && n != (size_t)op->image_w * (size_t)op->image_h * (size_t)ch)
            return false;
    }
    return i->ok && (!op->nclip || op->clip) && (!op->nrects || op->rects);
}

static bool read_spool(const char *path, spooled *s)
{
    memset(s, 0, sizeof *s);
    FILE *f = fopen(path, "rb");
    if (!f)
        return false;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *data = len > 8 ? bb_malloc((size_t)len, BB_BYTES) : NULL;
    bool ok = data && fread(data, 1, (size_t)len, f) == (size_t)len && (!memcmp(data, MAGIC, 8) || !memcmp(data, MAGIC1, 8));
    int version = ok && !memcmp(data, MAGIC1, 8) ? 1 : 2;
    fclose(f);
    if (!ok) {
        bb_free(data);
        return false;
    }
    in i = { data + 8, data + len, true };
    rstr(&i, s->spec, sizeof s->spec);
    rstr(&i, s->folder, sizeof s->folder);
    rstr(&i, s->job.title, sizeof s->job.title);
    size_t n;
    s->features = (char *)rbytes(&i, &n, 1 << 24);
    s->job.page = rrect(&i);
    s->job.paper = rrect(&i);
    s->job.copies = (int)r32(&i);
    s->job.vres = (int)r32(&i);
    s->job.hres = (int)r32(&i);
    int np = (int)r32(&i);
    if (!i.ok || np < 0 || np > 100000) {
        bb_free(data);
        free_spooled(s);
        return false;
    }
    s->pages = np ? bb_calloc((size_t)np, sizeof *s->pages, BB_BYTES) : NULL;
    s->job.npages = s->pages ? np : 0;
    for (int p = 0; p < s->job.npages && i.ok; p++) {
        int nops = (int)r32(&i);
        if (nops < 0 || nops > 1 << 22) {
            i.ok = false;
            break;
        }
        s->pages[p].ops = nops ? bb_calloc((size_t)nops, sizeof(machine_print_op), BB_BYTES) : NULL;
        for (int k = 0; k < nops && s->pages[p].ops && i.ok; k++) {
            s->pages[p].nops = k + 1;
            if (!read_op(&i, &s->pages[p].ops[k], version))
                i.ok = false;
        }
        if (version >= 2 && i.ok)
            s->pages[p].setup = (char *)rbytes(&i, &n, 1 << 24);
    }
    if (version >= 2 && i.ok) {
        rstr(&i, s->job.options, sizeof s->job.options);
        rstr(&i, s->job.profile, sizeof s->job.profile);
        uint32_t fl = r32(&i);
        s->job.color_ps = fl & 1;
        s->job.ps_binary = (fl & 2) != 0;
        s->job.fonts_per_page = (fl & 4) != 0;
        s->job.flip_h = (fl & 8) != 0;
        s->job.flip_v = (fl & 16) != 0;
        s->job.invert = (fl & 32) != 0;
        s->job.precision = (fl & 64) != 0;
        s->job.ps_level = (int)r32(&i);
        s->csa = (char *)rbytes(&i, &n, 1 << 24);
        s->font_setup = (char *)rbytes(&i, &n, 1 << 28);
        s->font_map = (char *)rbytes(&i, &n, 1 << 20);
        s->prolog = (char *)rbytes(&i, &n, 1 << 20);
        s->job.ps_color_space = s->csa;
        s->job.font_setup = s->font_setup;
        s->job.font_map = s->font_map;
        s->job.prolog = s->prolog;
    } else if (version < 2) {
        s->job.color_ps = false; /* (grey, as version 1 printed) */
    }
    int nb = i.ok ? (int)r32(&i) : 0;
    if (i.ok && nb > 0 && nb < 100000) {
        s->bitmaps = bb_calloc((size_t)nb, sizeof *s->bitmaps, BB_BYTES);
        for (int b = 0; b < nb && s->bitmaps && i.ok; b++) {
            iw_page *pg = &s->bitmaps[b];
            pg->width = (int)r32(&i);
            pg->height = (int)r32(&i);
            pg->rowbytes = (int)r32(&i);
            pg->bits = rbytes(&i, &n, 1u << 28);
            s->nbitmaps = b + 1;
            if (n != (size_t)pg->rowbytes * (size_t)pg->height)
                i.ok = false;
        }
    }
    bb_free(data);
    s->job.pages = s->pages;
    s->job.features = s->features;
    if (!i.ok) {
        free_spooled(s);
        return false;
    }
    return true;
}

/* ---- The background step ---- */

/* A notice from PrintMonitor through the Notification Manager. */
static void post_notice(const char *mac)
{
    if (!notice) {
        notice = tb_NewPtr(NMRec_SIZEOF, true, true);
        notice_str = tb_NewPtr(256, true, true);
        if (!notice || !notice_str)
            return;
    } else {
        tb_NMRemove(notice);
    }
    size_t n = strlen(mac) > 255 ? 255 : strlen(mac);
    wr8(notice_str, (uint8_t)n);
    gput(notice_str + 1, mac, (uint32_t)n);
    gmemset(notice, 0, NMRec_SIZEOF);
    wr16(notice + NMRec_qType_off, 8 /* nmType */);
    wr32(notice + NMRec_nmStr_off, notice_str);
    wr32(notice + NMRec_nmResp_off, 0xFFFFFFFFu); /* taken away once shown */
    tb_NMInstall(notice);
}

/* ---- The queue as PrintMonitor shows it ---- */

/* PrintMonitor's choices, in its preferences ("PrintMonitor Prefs"):
 * printing stopped ('stop' 0, a byte), and each spool file's print time
 * ('ptim' named by the file's name: a Mac time, or 0xFFFFFFFF postponed). */
static const char PM_PREFS[] = "PrintMonitor Prefs";
static int stopped = -1;

bool spool_stopped(void)
{
    if (stopped < 0) {
        size_t n = 0;
        uint8_t *b = kit_prefs_get(PM_PREFS, fourcc("stop"), 0, NULL, &n);
        stopped = b && n >= 1 && b[0];
        bb_free(b);
    }
    return stopped == 1;
}

void spool_set_stopped(bool on)
{
    stopped = on;
    uint8_t b = on;
    kit_prefs_put(PM_PREFS, fourcc("stop"), 0, NULL, &b, 1);
    LOGF(LOG_TRAPS, "  PrintMonitor: printing %s\n", on ? "stopped" : "resumed");
}

static const char *base_name(const char *path)
{
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

uint32_t spool_print_time(const char *path)
{
    uint8_t m[256];
    size_t n = utf8_to_macroman(base_name(path), m, 255);
    m[n] = 0;
    size_t len = 0;
    uint8_t *b = kit_prefs_get(PM_PREFS, fourcc("ptim"), 0, (const char *)m, &len);
    uint32_t at = b && len >= 4 ? (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3] : 0;
    bb_free(b);
    return at;
}

void spool_set_print_time(const char *path, uint32_t at)
{
    uint8_t m[256];
    size_t n = utf8_to_macroman(base_name(path), m, 255);
    m[n] = 0;
    uint8_t b[4] = { (uint8_t)(at >> 24), (uint8_t)(at >> 16), (uint8_t)(at >> 8), (uint8_t)at };
    kit_prefs_put(PM_PREFS, fourcc("ptim"), 0, (const char *)m, b, 4);
    pending = -1;
}

uint32_t mac_now(void); /* osutil.c */

/* Whether a spool file's time has come (not postponed, not later). */
static bool due(const char *path)
{
    uint32_t at = spool_print_time(path);
    return at != 0xFFFFFFFFu && at <= mac_now();
}

static int by_age(const void *a, const void *b)
{
    const spool_entry *x = a, *y = b;
    bool ux = x->print_at == SPOOL_URGENT, uy = y->print_at == SPOOL_URGENT;
    if (ux != uy) /* urgent ones first */
        return ux ? -1 : 1;
    return x->spooled < y->spooled ? -1 : x->spooled > y->spooled ? 1 : strcmp(x->path, y->path);
}

const char *spool_last(void) { return last; }

static bool read_spool(const char *path, spooled *s);
static void free_spooled(spooled *s);

int spool_list(spool_entry *out, int max)
{
    const char *sys = fm_system_folder_host();
    char where[PATH_MAX], dir[PATH_MAX];
    snprintf(where, sizeof where, "%s/PrintMonitor Documents", sys ? sys : "");
    DIR *d = sys && realpath(where, dir) ? opendir(dir) : NULL;
    if (!d)
        return 0;
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) && n < max) {
        if (e->d_name[0] == '.')
            continue;
        spool_entry *x = &out[n];
        memset(x, 0, sizeof *x);
        snprintf(x->path, sizeof x->path, "%s/%s", dir, e->d_name);
        struct stat st;
        if (stat(x->path, &st) != 0 || !S_ISREG(st.st_mode) || fm_type_of_path(x->path) != fourcc("BBsp"))
            continue;
        x->spooled = (int64_t)st.st_mtime;
        x->print_at = spool_print_time(x->path);
        spooled sp;
        if (read_spool(x->path, &sp)) {
            snprintf(x->title, sizeof x->title, "%s", sp.job.title[0] ? sp.job.title : "Untitled");
            snprintf(x->printer, sizeof x->printer, "%s", sp.spec);
            x->pages = sp.job.npages;
            free_spooled(&sp);
        } else {
            snprintf(x->title, sizeof x->title, "%s", e->d_name);
        }
        n++;
    }
    closedir(d);
    qsort(out, (size_t)n, sizeof *out, by_age);
    return n;
}

bool spool_cancel(const char *path)
{
    bool ok = fm_delete(path) == noErr;
    if (spool_print_time(path))
        spool_set_print_time(path, 0);
    pending = -1;
    LOGF(LOG_TRAPS, "  PrintMonitor: %s cancelled\n", path);
    return ok;
}

/* The oldest spool file whose time has come, or false.  (The folder isn't
 * made just to look: every program looks once, at its first event.) */
static bool oldest(char *path, size_t size)
{
    const char *sys = fm_system_folder_host();
    char where[PATH_MAX], dir[PATH_MAX];
    snprintf(where, sizeof where, "%s/PrintMonitor Documents", sys ? sys : "");
    /* (the File Manager's own spelling of it, as it names its files) */
    DIR *d = sys && realpath(where, dir) ? opendir(dir) : NULL;
    if (!d) {
        pending = 0;
        return false;
    }
    struct dirent *e;
    time_t best = 0;
    bool best_urgent = false;
    int count = 0;
    path[0] = 0;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.')
            continue;
        char p[PATH_MAX * 2];
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        struct stat st;
        if (stat(p, &st) != 0 || !S_ISREG(st.st_mode) || fm_type_of_path(p) != fourcc("BBsp"))
            continue;
        count++;
        if (!due(p))
            continue; /* Set Print Time: later, or postponed */
        bool urgent = spool_print_time(p) == SPOOL_URGENT;
        if (!path[0] || urgent > best_urgent ||
            (urgent == best_urgent && (st.st_mtime < best || (st.st_mtime == best && strcmp(p, path) < 0)))) {
            best = st.st_mtime;
            best_urgent = urgent;
            snprintf(path, size, "%s", p);
        }
    }
    closedir(d);
    pending = count;
    return path[0] != 0;
}

/* Print one spool file where it was to go; deleted after. */
static void print_one(const char *path)
{
    spooled s;
    char title[256] = "";
    if (!read_spool(path, &s)) {
        LOGF(LOG_UNIMPL, "Background Printing: %s can't be read; put aside\n", path);
        char aside[PATH_MAX * 2 + 8];
        snprintf(aside, sizeof aside, "%s.bad", path);
        uint8_t finfo[16] = { 'T', 'E', 'X', 'T', '?', '?', '?', '?' };
        fm_set_info(path, finfo, NULL, 0, 0);
        fm_rename(path, aside);
        return;
    }
    snprintf(title, sizeof title, "%s", s.job.title[0] ? s.job.title : "Untitled");
    if (spool_print_time(path))
        spool_set_print_time(path, 0); /* its time forgotten */
    printing = true;
    bool ok = print_dispatch(&s.job, s.spec, s.folder, s.bitmaps, s.nbitmaps);
    printing = false;
    LOGF(LOG_TRAPS, "  Background Printing: \"%s\" %s\n", title, ok ? "printed" : "not printed");
    uint8_t mac[300];
    size_t n = utf8_to_macroman(title, mac, 200);
    mac[n] = 0;
    char text[400];
    if (ok)
        snprintf(text, sizeof text, "PrintMonitor: \xD2%s\xD3 has finished printing.", (const char *)mac);
    else
        snprintf(text, sizeof text, "PrintMonitor: \xD2%s\xD3 could not be printed.", (const char *)mac);
    post_notice(text);
    free_spooled(&s);
    fm_delete(path);
    if (pending > 0)
        pending--;
}

void spool_idle(void)
{
    if (!pending || printing || print_job_in_progress() || g_cpu->halted || spool_stopped())
        return;
    if (pending > 0 && rd32(LM_Ticks) - spooled_at < SPOOL_DELAY_TICKS)
        return; /* the program has its event loop back first */
    char path[PATH_MAX * 2];
    if (oldest(path, sizeof path))
        print_one(path);
}

void spool_drain(void)
{
    if (!pending || printing || spool_stopped())
        return; /* (stopped: they wait for a later run) */
    char path[PATH_MAX * 2];
    for (int guard = 0; guard < 1000 && oldest(path, sizeof path); guard++)
        print_one(path);
}

int spool_pending(void)
{
    char path[PATH_MAX * 2];
    oldest(path, sizeof path);
    return pending < 0 ? 0 : pending;
}

void spool_reset(void)
{
    pending = -1;
    stopped = -1;
    spooled_at = 0;
    printing = false;
    notice = notice_str = 0;
    last[0] = 0;
}
