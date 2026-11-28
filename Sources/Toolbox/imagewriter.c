/*
 * The ImageWriter on a serial port: the Chooser's ImageWriter (ours, or
 * Apple's driver's Chooser entry) or LQ ImageWriter on the modem or
 * printer port, its pages sent through the Serial Driver to what that
 * port connects to on the host (serial.c: a device, a TCP connection, a
 * file ...), as the ImageWriter drivers sent them.  Each page's bitmap,
 * as QuickDraw drew it (rasterprint.c: in the printing port, or drawn
 * again from the page's picture at twice the resolution for Best), goes
 * in bands of eight rows, each band a graphics command (ESC G and four
 * digits of the count, then a byte a column, its low bit the top dot), a
 * return and a line feed; a form feed ends the page.  The dots across
 * are the pitch's: ESC n 72 an inch (Tall Adjusted), ESC N 80 (the
 * driver's Faster), ESC p 144 and ESC P 160 (Best).  Down, Faster's
 * bands are 16/144 inch apart (ESC T16); Best's are 144 an inch, the
 * head's eight pins 1/72 inch apart, so each band of sixteen rows is two
 * passes, the even rows, a feed of 1/144 (ESC T01), the odd rows, then
 * 15/144 (ESC T15).  Draft prints the page's text in the printer's own
 * font at its place (ESC N, the head put at a dot column with ESC F, line
 * feeds to the line), as the drivers' draft mode did, the pictures left
 * out.  Head Scan (the LQ's) is ESC < for both directions, ESC > for one;
 * the ImageWriter II's driver printed in one.  Hand Feed waits for a
 * sheet before each page.  The port is 9600 baud, eight data bits, no
 * parity, XON/XOFF, as the driver set it.
 *
 * Inferred, not read from the drivers' code: Best's two passes and their
 * feeds, Draft's ESC F, and the LQ's commands (its own 216-dot mode is
 * not known: its Best prints as the ImageWriter II's).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lw.h"
#include "tb_internal.h"

enum { ESC = 0x1B, MAX_DOTS = 576 /* 8 inches at 72 */ };

/* The models' spec prefixes: "imagewriter:", "lq-imagewriter:", "stylewriter:". */
static const char *const prefixes[3] = { "imagewriter:", "lq-imagewriter:", "stylewriter:" };

int imagewriter_model(const char *spec)
{
    for (int m = 0; spec && m < 3; m++)
        if (!strncmp(spec, prefixes[m], strlen(prefixes[m])))
            return m;
    return -1;
}

int imagewriter_port(const char *spec)
{
    int m = imagewriter_model(spec);
    if (m < 0)
        return -1;
    const char *p = spec + strlen(prefixes[m]);
    size_t n = strcspn(p, "/");
    if (n == 5 && !strncmp(p, "modem", 5))
        return 0;
    if (n == 7 && !strncmp(p, "printer", 7))
        return 1;
    return -1;
}

/* A job's spec: the printer's, then "/best", "/draft", "/tall", "/uni",
 * "/hand" as its dialogs chose. */
void imagewriter_mode(const char *spec, iw_mode *m)
{
    memset(m, 0, sizeof *m);
    m->model = imagewriter_model(spec);
    m->quality = IW_FASTER;
    const char *s = spec ? strchr(spec, '/') : NULL;
    while (s) {
        s++;
        size_t n = strcspn(s, "/");
        if (n == 4 && !strncmp(s, "best", 4))
            m->quality = IW_BEST;
        else if (n == 5 && !strncmp(s, "draft", 5))
            m->quality = IW_DRAFT;
        else if (n == 4 && !strncmp(s, "tall", 4))
            m->tall = true;
        else if (n == 3 && !strncmp(s, "uni", 3))
            m->uni = true;
        else if (n == 4 && !strncmp(s, "hand", 4))
            m->hand = true;
        s = strchr(s, '/');
    }
    /* the dots an inch the bitmaps are in */
    m->hres = m->tall ? 72 : 80;
    m->vres = 72;
    if (m->quality == IW_BEST)
        m->hres *= 2, m->vres *= 2;
    if (m->model == 0)
        m->uni = true;
}

typedef struct {
    uint8_t *b;
    size_t len, cap;
} obuf;

static void put(obuf *o, const void *p, size_t n)
{
    if (o->len + n > o->cap) {
        size_t want = (o->len + n) * 2 + 4096;
        uint8_t *g = bb_realloc(o->b, want, BB_BYTES);
        if (!g)
            return;
        o->b = g;
        o->cap = want;
    }
    memcpy(o->b + o->len, p, n);
    o->len += n;
}

static void put_str(obuf *o, const char *s) { put(o, s, strlen(s)); }

static bool dot(const iw_page *pg, int x, int y)
{
    if (x < 0 || y < 0 || x >= pg->width || y >= pg->height)
        return false;
    return (pg->bits[(size_t)y * (size_t)pg->rowbytes + (size_t)(x >> 3)] >> (7 - (x & 7))) & 1;
}

static uint8_t column(const iw_page *pg, int x, int y, int step)
{
    uint8_t b = 0;
    for (int k = 0; k < 8; k++)
        if (dot(pg, x, y + k * step))
            b |= (uint8_t)(1 << k);
    return b;
}

/* One pass of eight pins: rows y, y + step, ... */
static void pass(obuf *o, const iw_page *pg, int width, int y, int step, uint8_t *band)
{
    int last = -1;
    for (int x = 0; x < width; x++) {
        band[x] = column(pg, x, y, step);
        if (band[x])
            last = x;
    }
    if (last >= 0) {
        char head[8];
        snprintf(head, sizeof head, "%cG%04d", ESC, last + 1);
        put_str(o, head);
        put(o, band, (size_t)last + 1);
    }
}

/* The setup the driver sent first: the pitch, the line feed, the head's
 * direction. */
static void setup(obuf *o, const iw_mode *m)
{
    uint8_t pitch = m->quality == IW_DRAFT ? 'N' : m->hres == 72 ? 'n' : m->hres == 80 ? 'N' : m->hres == 144 ? 'p' : 'P';
    uint8_t b[8] = { ESC, pitch, ESC, 'T', '1', '6', ESC, (uint8_t)(m->uni ? '>' : '<') };
    put(o, b, sizeof b);
}

/* Line feeds down by n 144ths of an inch. */
static void feed(obuf *o, int n)
{
    while (n > 0) {
        int k = n > 99 ? 99 : n;
        char t[12];
        snprintf(t, sizeof t, "%cT%02d\n", ESC, k);
        put_str(o, t);
        n -= k;
    }
    put_str(o, "\033T16");
}

typedef struct {
    int v, h, len;
    const uint8_t *text;
} draft_run;

static int by_place(const void *a, const void *b)
{
    const draft_run *x = a, *y = b;
    return x->v != y->v ? x->v - y->v : x->h - y->h;
}

/* Draft: the page's text runs, line by line, in the printer's font. */
static void draft_page(obuf *o, const machine_print_page *pg, int vres, int hres)
{
    draft_run *runs = bb_malloc(sizeof *runs * (size_t)(pg->nops ? pg->nops : 1), BB_BYTES);
    if (!runs)
        return;
    int n = 0;
    for (int i = 0; i < pg->nops; i++) {
        const machine_print_op *op = &pg->ops[i];
        if (op->kind != MACHINE_PRINT_TEXT || op->len <= 0 || !op->nclip)
            continue;
        /* (in 144ths down and the pica's 80 dots across) */
        runs[n++] = (draft_run){ op->v0 * 144 / (vres > 0 ? vres : 72), op->h0 * 80 / (hres > 0 ? hres : 72), op->len,
                                 op->text };
    }
    qsort(runs, (size_t)n, sizeof *runs, by_place);
    int at = 0; /* the paper's place, in 144ths from the top of the page */
    for (int i = 0; i < n; i++) {
        draft_run *r = &runs[i];
        if (r->v > at + 4) {
            put_str(o, "\r");
            feed(o, r->v - at);
            at = r->v;
        }
        char pos[12];
        snprintf(pos, sizeof pos, "%cF%04d", ESC, r->h < 0 ? 0 : r->h > 9999 ? 9999 : r->h);
        put_str(o, pos);
        for (int k = 0; k < r->len; k++) {
            uint8_t c = r->text[k];
            put(o, c >= 32 && c < 127 ? &c : (const uint8_t *)"?", 1);
        }
    }
    put_str(o, "\r");
    bb_free(runs);
}

/* One page's bytes. */
static void page_bytes(obuf *o, const iw_page *pg, const machine_print_page *text, const iw_mode *m, int vres,
                       int hres, uint8_t *band)
{
    if (m->quality == IW_DRAFT) {
        if (text)
            draft_page(o, text, vres, hres);
    } else if (pg) {
        int max = 8 * m->hres; /* eight inches across */
        int width = pg->width < max ? pg->width : max;
        if (m->vres == 144) {
            for (int y = 0; y < pg->height; y += 16) {
                pass(o, pg, width, y, 2, band);
                put_str(o, "\r\033T01\n");
                pass(o, pg, width, y + 1, 2, band);
                put_str(o, "\r\033T15\n\033T16");
            }
        } else {
            for (int y = 0; y < pg->height; y += 8) {
                pass(o, pg, width, y, 1, band);
                put_str(o, "\r\n");
            }
        }
    }
    put_str(o, "\f");
}

uint8_t *imagewriter_bytes(const iw_page *pages, int n, const machine_print_job *job, const iw_mode *m, size_t *len)
{
    obuf o = { NULL, 0, 0 };
    setup(&o, m);
    int copies = job && job->copies > 0 ? job->copies : 1;
    int npages = m->quality == IW_DRAFT && job ? job->npages : n;
    uint8_t *band = bb_malloc(8 * 160 + 8, BB_BYTES);
    for (int c = 0; c < copies && band; c++)
        for (int p = 0; p < npages; p++)
            page_bytes(&o, p < n ? &pages[p] : NULL, job && p < job->npages ? &job->pages[p] : NULL, m,
                       job ? job->vres : 72, job ? job->hres : 72, band);
    bb_free(band);
    *len = o.len;
    return o.b;
}

static void write_port(int port, const uint8_t *b, size_t len)
{
    for (size_t off = 0; off < len;) {
        int k = len - off > 4096 ? 4096 : (int)(len - off);
        serial_port_write(port, b + off, k);
        off += (size_t)k;
    }
}

bool imagewriter_print(const iw_page *pages, int n, const machine_print_job *job, const char *spec)
{
    iw_mode m;
    imagewriter_mode(spec, &m);
    int port = imagewriter_port(spec);
    int npages = m.quality == IW_DRAFT && job ? job->npages : n;
    if (npages <= 0 || port < 0)
        return npages <= 0;
    if (!serial_port_connected(port)) {
        LOGF(LOG_UNIMPL, "ImageWriter: the %s port connects to nothing; %d page(s) not printed\n",
             port ? "printer" : "modem", npages);
        return false;
    }
    bool was_open = serial_port_in_use(port);
    if (!was_open)
        serial_port_open(port);
    serial_port_setup(port, 9600, 8, 0, 1, 1);
    size_t total = 0;
    if (!m.hand) {
        size_t len = 0;
        uint8_t *b = imagewriter_bytes(pages, n, job, &m, &len);
        if (b)
            write_port(port, b, len);
        total = len;
        bb_free(b);
    } else {
        /* Hand Feed: a sheet put in before each page */
        obuf o = { NULL, 0, 0 };
        setup(&o, &m);
        write_port(port, o.b, o.len);
        total += o.len;
        bb_free(o.b);
        uint8_t *band = bb_malloc(8 * 160 + 8, BB_BYTES);
        int copies = job && job->copies > 0 ? job->copies : 1;
        for (int c = 0; c < copies && band; c++)
            for (int p = 0; p < npages; p++) {
                raster_hand_feed(p + 1);
                obuf q = { NULL, 0, 0 };
                page_bytes(&q, p < n ? &pages[p] : NULL, job && p < job->npages ? &job->pages[p] : NULL, &m,
                           job ? job->vres : 72, job ? job->hres : 72, band);
                write_port(port, q.b, q.len);
                total += q.len;
                bb_free(q.b);
            }
        bb_free(band);
    }
    if (!was_open)
        serial_port_close(port);
    LOGF(LOG_TRAPS, "  ImageWriter: %d page(s), %zu bytes to the %s port\n", npages, total, port ? "printer" : "modem");
    return true;
}
