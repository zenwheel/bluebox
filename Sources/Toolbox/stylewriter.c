/*
 * The StyleWriter on a serial port, both ends of the wire.
 *
 * The driver's end: the Chooser's StyleWriter on the modem or printer
 * port, when that port connects to something (otherwise its pages go
 * through the Mac's print panel, as before).  Each page's bitmap
 * (rasterprint.c: the page drawn again from its picture at 360 dots an
 * inch for Best, 180 for Faster, each of those dots printed as four) is
 * sent as the StyleWriters were sent pages, in the protocol Monroe
 * Williams worked out for lpstyl (its README.protocol and lpstyl.c, BSD
 * licence; Apple never published one):
 *
 *   '?'                  the printer answers its model: "IJ10\r" the
 *                        StyleWriter, "SW\r" the StyleWriter II, "SW3\r"
 *                        the 1200, "CS\r" the Color StyleWriters (then
 *                        FF FF FF 'p' tells which: 1 the 2400, 2 the
 *                        2200, 4 the 1500, 5 the 2500)
 *   FF FF FF c           a status byte back: 'B' the buffer (its own
 *                        value when empty: 0xF8 most, 0xA0 the
 *                        StyleWriter, 0x80 the 2500, 0xA3 the 2200, 0x9F
 *                        the 1500), '1' busy (1), '2' errors (4: out of
 *                        paper), 'H' the cartridge (0x80 set: colour);
 *                        nothing back for 'I', which resets the printer,
 *                        ejecting its page, and 'S', which goes on after
 *                        paper is put in (Apple's StyleWriter 7.2.3 reads
 *                        no answer to either)
 *   "nuA"                a page begins ('L' on the Color StyleWriters,
 *                        after "D" and "m0nZAH" or "m0sAB", normal or
 *                        high quality)
 *   'R' or 'c', a rect   a block of the page's rows: the rectangle in the
 *                        printable area's dots (left, top, right, bottom,
 *                        16 bits each, low byte first; right and bottom
 *                        inclusive), 'G', the data's length (16 bits, low
 *                        first), the data, a 0; 'c' has the four planes
 *                        of colour, C, M, Y and K, each row
 *   0x0C                 the page ends
 *
 * Each row is run-length coded, as lpstyl's encodescanline codes it
 * (Copyright (C) 1996-2000 Monroe Williams, BSD licence), and the same
 * bytes come out for the same row (a byte n below 0x40: n bytes as they are;
 * 0x80 + n: n white bytes; 0xC0 + n: n black; 0x80 alone, a blank row;
 * 0xC0 alone, the row above again, as Apple's StyleWriter driver sends it),
 * out to the printer's width, and after the first row of a block it is
 * the difference (exclusive or) from the row above, except on the first
 * StyleWriter.  The port runs at 57600 baud with no handshake: the
 * printer's buffer is asked about before each block (16K; 8K on the
 * StyleWriter, 32K on the colour ones), the driver waiting until it is
 * empty.  360 dots an inch both ways; 8 inches across (8.11 on the colour
 * ones), from a quarter inch in (a fifth on the colour ones) and a
 * quarter inch down.  When nothing answers (a file: port) the pages are
 * sent as to a StyleWriter II, without waiting.
 *
 * The printer's end: a serial port set to "stylewriter" (or
 * "stylewriter:MODEL", MODEL 1, 2, 1200, 1500, 2200, 2400 or 2500) is a
 * StyleWriter of that model (the II by default): it answers as above,
 * decodes the blocks into its page, and at the end of each job (the port
 * closed, or a few seconds without bytes after a page) hands the pages to
 * the host as the Mac's other pages are printed (the print panel, or a
 * headless run's --print-to file).  Whatever driver sends them, ours or
 * Apple's, the pages come out as the printer would have printed them.
 */
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lw.h"
#include "tb_internal.h"

enum { DOTS = 360, FF = 0xFF, MAX_RUN = 0x3E, MAX_BLOCK = 0x3E };

typedef struct {
    const char *key;  /* the port spec's MODEL */
    const char *name;
    const char *id;   /* its answer to '?' */
    int sub;          /* FF FF FF 'p' (the colour ones) */
    int empty;        /* FF FF FF 'B' when its buffer is empty */
    bool color, diff; /* colour cartridge and planes; rows differenced */
    int width, left;  /* the printable width and left margin, in dots */
    int buffer;       /* the most a block may hold */
} sw_model;

static const sw_model models[] = {
    { "2", "StyleWriter II", "SW", 0, 0xF8, false, true, 2880, 90, 0x4000 },
    { "1", "StyleWriter", "IJ10", 0, 0xA0, false, false, 2880, 90, 0x2000 },
    { "1200", "StyleWriter 1200", "SW3", 0, 0xF8, false, true, 2880, 90, 0x4000 },
    { "2400", "Color StyleWriter 2400", "CS", 1, 0xF8, true, true, 2920, 72, 0x8000 },
    { "2200", "Color StyleWriter 2200", "CS", 2, 0xA3, true, true, 2920, 72, 0x8000 },
    { "1500", "Color StyleWriter 1500", "CS", 4, 0x87, true, true, 2920, 72, 0x8000 },
    { "2500", "Color StyleWriter 2500", "CS", 5, 0x80, true, true, 2920, 72, 0x8000 },
};
enum { NMODELS = sizeof models / sizeof models[0], TOP = 90 /* a quarter inch */ };

static const sw_model *model_by_key(const char *key)
{
    for (int i = 0; i < NMODELS; i++)
        if (!strcmp(key, models[i].key))
            return &models[i];
    return NULL;
}

/* The model answering ID (and 'p'), or NULL. */
static const sw_model *model_by_id(const char *id, int sub)
{
    for (int i = 0; i < NMODELS; i++)
        if (!strcmp(id, models[i].id) && (!models[i].color || models[i].sub == sub))
            return &models[i];
    return !strcmp(id, "CS") ? model_by_key("2400") : NULL;
}

/* ---------------------------------------------------------------------- */
/* The rows' coding */

/* A row of len bytes coded into dst (room for 2 * pad + 2), out to pad
 * bytes with white: as lpstyl's encodescanline, byte for byte. */
size_t stylewriter_encode_row(const uint8_t *src, int len, int pad, uint8_t *dst)
{
    int i;
    for (i = 0; i < len && src[i] == 0; i++)
        ;
    if (i == len) {
        dst[0] = 0x80;
        return 1;
    }
    int s = 0, d = 0;
    while (s < len) {
        int run_start = 0, run_len = 0, run = -1; /* -1: not in a run of white or black */
        for (i = s; i < len; i++) {
            if (run >= 0) {
                if (src[i] != run || i - run_start >= MAX_RUN)
                    break;
            } else if (src[i] == 0 || src[i] == FF) {
                run = src[i];
                run_start = i;
            } else if (i - s >= MAX_BLOCK) {
                break;
            }
        }
        if (run >= 0)
            run_len = i - run_start;
        else
            run_start = i;
        if (run_start != s) {
            dst[d++] = (uint8_t)(run_start - s);
            while (s < run_start)
                dst[d++] = src[s++];
        }
        if (run_len > 0) {
            if (run == FF) {
                dst[d++] = (uint8_t)(0xC0 + run_len);
            } else if (s + run_len < len) {
                dst[d++] = (uint8_t)(0x80 + run_len);
            } else {
                break; /* (the white to the end is the padding's) */
            }
            s += run_len;
        }
    }
    while (s < pad) {
        int n = pad - s > MAX_RUN ? MAX_RUN : pad - s;
        dst[d++] = (uint8_t)(0x80 + n);
        s += n;
    }
    return (size_t)d;
}

/* A row decoded from b[*at...] into out (rowbytes); false if the data
 * ran out. */
static bool decode_row(const uint8_t *b, size_t n, size_t *at, uint8_t *out, int rowbytes)
{
    int x = 0;
    while (x < rowbytes) {
        if (*at >= n)
            return false;
        uint8_t c = b[(*at)++];
        if (c == 0x80) { /* a blank row */
            memset(out + x, 0, (size_t)(rowbytes - x));
            return true;
        }
        int k = c & 0x80 ? c & 0x3F : c;
        if (k > rowbytes - x)
            k = rowbytes - x;
        if ((c & 0xC0) == 0xC0) {
            memset(out + x, 0xFF, (size_t)k);
        } else if (c & 0x80) {
            memset(out + x, 0, (size_t)k);
        } else {
            if (*at + (size_t)c > n)
                return false;
            memcpy(out + x, b + *at, (size_t)k);
            *at += c;
        }
        x += k;
    }
    return true;
}

/* ---------------------------------------------------------------------- */
/* The driver's end */

typedef struct {
    uint8_t *b;
    size_t len, cap;
} obuf;

/* A wait for the printer: on the port's descriptor when it has one. */
static void nap(int port, int ms)
{
    struct pollfd pf = { serial_port_fd(port), POLLIN, 0 };
    poll(&pf, pf.fd >= 0 ? 1 : 0, ms);
}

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

typedef struct {
    int port;
    bool answers;    /* the printer answers (else the bytes just go) */
    const sw_model *m;
    obuf out;        /* bytes not yet sent */
} conn;

static void flush_out(conn *c)
{
    for (size_t off = 0; off < c->out.len;) {
        int k = c->out.len - off > 4096 ? 4096 : (int)(c->out.len - off);
        serial_port_write(c->port, c->out.b + off, k);
        off += (size_t)k;
    }
    c->out.len = 0;
}

/* A byte from the printer, waiting up to ms for it (-1: none came). */
static int get_byte(conn *c, int ms)
{
    uint64_t until = host_clock_ms() + (uint64_t)ms;
    for (;;) {
        uint8_t b;
        if (serial_port_read(c->port, &b, 1) == 1)
            return b;
        if (host_clock_ms() >= until)
            return -1;
        nap(c->port, 5);
    }
}

static int status(conn *c, uint8_t which)
{
    uint8_t q[4] = { FF, FF, FF, which };
    put(&c->out, q, 4);
    flush_out(c);
    return get_byte(c, 2000);
}

/* Waits for the printer's buffer to empty (a minute at most). */
static void wait_empty(conn *c)
{
    if (!c->answers)
        return;
    uint64_t until = host_clock_ms() + 60000;
    while (host_clock_ms() < until) {
        int b = status(c, 'B');
        if (b < 0 || b == c->m->empty)
            return;
        nap(c->port, 50);
    }
}

/* What the printer is: its answer to '?' (and 'p'). */
static void identify(conn *c)
{
    c->m = model_by_key("2");
    c->answers = false;
    if (!serial_port_answers(c->port))
        return;
    uint8_t junk[64];
    while (serial_port_read(c->port, junk, sizeof junk) > 0)
        ;
    put(&c->out, "?", 1);
    flush_out(c);
    char id[16];
    int n = 0, b;
    while ((b = get_byte(c, n ? 500 : 1500)) >= 0 && b != '\r' && n < (int)sizeof id - 1)
        id[n++] = (char)b;
    id[n] = 0;
    if (!n) {
        LOGF(LOG_UNIMPL, "StyleWriter: no answer from the %s port; sending the pages anyway\n",
             c->port ? "printer" : "modem");
        return;
    }
    c->answers = true;
    const sw_model *m = model_by_id(id, !strcmp(id, "CS") ? status(c, 'p') : 0);
    if (m)
        c->m = m;
    else
        LOGF(LOG_UNIMPL, "StyleWriter: a printer answering \"%s\", printed to as a StyleWriter II\n", id);
}

/* The page's dot at the printer's x, y (the bitmap scaled up by f and
 * moved by ox, oy). */
static void printer_row(const iw_page *pg, int f, int ox, int oy, int y, uint8_t *row, int rowbytes)
{
    memset(row, 0, (size_t)rowbytes);
    int py = (y - oy) / f;
    if (y < oy || py >= pg->height)
        return;
    const uint8_t *src = pg->bits + (size_t)py * (size_t)pg->rowbytes;
    int w = pg->width * f;
    if (f == 1 && ox >= 0 && !(ox & 7)) {
        int n = (w + 7) / 8 < rowbytes - ox / 8 ? (w + 7) / 8 : rowbytes - ox / 8;
        if (n > 0)
            memcpy(row + ox / 8, src, (size_t)n);
        if (w & 7 && n == (w + 7) / 8) /* (the bitmap's own padding is no ink) */
            row[ox / 8 + n - 1] &= (uint8_t)(0xFF << (8 - (w & 7)));
        return;
    }
    for (int x = 0; x < w; x++) {
        int px = x + ox;
        if (px < 0 || px >= rowbytes * 8)
            continue;
        int sx = x / f;
        if ((src[sx >> 3] >> (7 - (sx & 7))) & 1)
            row[px >> 3] |= (uint8_t)(0x80 >> (px & 7));
    }
}

static void put16(uint8_t *p, int v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void send_block(conn *c, int top, int bottom, int width, const uint8_t *data, size_t len)
{
    wait_empty(c);
    uint8_t h[12] = { 'R' };
    put16(h + 1, 0);
    put16(h + 3, top);
    put16(h + 5, width - 1);
    put16(h + 7, bottom);
    h[9] = 'G';
    put16(h + 10, (int)len);
    put(&c->out, h, sizeof h);
    put(&c->out, data, len);
    put(&c->out, "", 1);
    flush_out(c);
}

/* One page, from "nuA" to the form feed; false if the printer stopped
 * (out of paper and not put back). */
static bool send_page(conn *c, const iw_page *pg, int res)
{
    const sw_model *m = c->m;
    int f = res > 0 && DOTS % res == 0 ? DOTS / res : 1;
    /* the page's top left: a quarter inch in, half an inch down (the
     * record's margins), from the printable area's */
    int ox = 90 - m->left, oy = 180 - TOP;
    int rowbytes = (m->width + 7) / 8;
    int rows = oy + pg->height * f;
    int most = 17 * DOTS - 2 * TOP; /* (legal paper's and then some) */
    if (rows > most)
        rows = most;
    put(&c->out, m->color ? "L" : "nuA", m->color ? 1 : 3);
    uint8_t *row = bb_malloc((size_t)rowbytes * 2, BB_BYTES);
    uint8_t *code = bb_malloc((size_t)rowbytes * 2 + 4, BB_BYTES);
    uint8_t *data = bb_malloc((size_t)m->buffer + (size_t)rowbytes * 2 + 4, BB_BYTES);
    if (!row || !code || !data) {
        bb_free(row);
        bb_free(code);
        bb_free(data);
        return false;
    }
    uint8_t *prev = row + rowbytes;
    size_t len = 0;
    int first = 0;
    bool first_block = true, ok = true;
    for (int y = 0; y <= rows; y++) {
        size_t n = 0;
        if (y < rows) {
            printer_row(pg, f, ox, oy, y, row, rowbytes);
            if (m->diff && y > first)
                for (int i = 0; i < rowbytes; i++)
                    prev[i] ^= row[i]; /* prev: the difference now */
            n = stylewriter_encode_row(m->diff && y > first ? prev : row, rowbytes, rowbytes, code);
            memcpy(prev, row, (size_t)rowbytes);
        }
        if (y == rows || len + n > (size_t)m->buffer) {
            if (len) {
                send_block(c, first, y - 1, m->width, data, len);
                if (first_block && c->answers && status(c, '2') == 4) {
                    /* out of paper: asked for, then on */
                    kit_message("The StyleWriter is out of paper. Put paper in it, then click OK.");
                    uint8_t go[4] = { FF, FF, FF, 'S' };
                    put(&c->out, go, 4);
                    flush_out(c);
                    if (status(c, '2') == 4) {
                        ok = false;
                        break;
                    }
                }
                first_block = false;
            }
            if (y == rows)
                break;
            /* the row begins the next block, not differenced */
            first = y;
            len = 0;
            n = stylewriter_encode_row(row, rowbytes, rowbytes, code);
        }
        memcpy(data + len, code, n);
        len += n;
    }
    bb_free(row);
    bb_free(code);
    bb_free(data);
    if (!ok) {
        uint8_t reset[4] = { FF, FF, FF, 'I' };
        put(&c->out, reset, 4);
        flush_out(c);
        return false;
    }
    put(&c->out, "\f", 1);
    flush_out(c);
    if (c->answers && strcmp(m->key, "1")) {
        /* printing: busy until the sheet is out */
        uint64_t until = host_clock_ms() + 60000;
        while (status(c, '1') == 1 && host_clock_ms() < until)
            nap(c->port, 50);
    }
    wait_empty(c);
    return true;
}

int stylewriter_res(int quality) { return quality == IW_BEST ? DOTS : DOTS / 2; }

bool stylewriter_on_port(const char *spec)
{
    int port = imagewriter_port(spec);
    return imagewriter_model(spec) == 2 && port >= 0 && serial_port_connected(port);
}

bool stylewriter_print(const iw_page *pages, int n, const machine_print_job *job, const char *spec)
{
    iw_mode mode;
    imagewriter_mode(spec, &mode);
    int port = imagewriter_port(spec);
    if (n <= 0 || port < 0)
        return n <= 0;
    if (!serial_port_connected(port)) {
        LOGF(LOG_UNIMPL, "StyleWriter: the %s port connects to nothing; %d page(s) not printed\n",
             port ? "printer" : "modem", n);
        return false;
    }
    bool was_open = serial_port_in_use(port);
    if (!was_open)
        serial_port_open(port);
    serial_port_setup(port, 57600, 8, 0, 1, 0);
    conn c = { port, false, NULL, { NULL, 0, 0 } };
    identify(&c);
    if (c.m->color) {
        /* the colour ones' setup: normal or high quality */
        const char *q = mode.quality == IW_BEST ? "Dm0sAB" : "Dm0nZAH";
        put(&c.out, q, strlen(q));
        if (mode.quality == IW_BEST && c.answers)
            status(&c, 'R');
    }
    int copies = job && job->copies > 0 ? job->copies : 1;
    bool ok = true;
    for (int k = 0; k < copies && ok; k++)
        for (int p = 0; p < n && ok; p++) {
            if (mode.hand)
                raster_hand_feed(p + 1);
            ok = send_page(&c, &pages[p], stylewriter_res(mode.quality));
        }
    flush_out(&c);
    bb_free(c.out.b);
    if (!was_open)
        serial_port_close(port);
    LOGF(LOG_TRAPS, "  StyleWriter: %d page(s) to the %s on the %s port%s\n", n * copies, c.m->name,
         port ? "printer" : "modem", ok ? "" : " (stopped: out of paper)");
    return ok;
}

/* ---------------------------------------------------------------------- */
/* The printer's end */

enum { S_CMD, S_RECT, S_G, S_SIZE, S_DATA, S_END, S_MORE };
enum { MAX_ROWS = 17 * DOTS, IDLE_MS = 3000 };

/* A page as the printer put it on paper: its planes (K, or C, M, Y and
 * K), 1 bit a dot, from the printable area's top left. */
typedef struct {
    int rows, cap;
    bool color;
    uint8_t *plane[4];
} sw_sheet;

static struct {
    const sw_model *m;
    int state;
    uint8_t hdr[10];
    int nhdr;
    uint8_t *data;
    size_t want, have, cap;
    int ff;                      /* FF bytes in a row */
    uint8_t reply[64];
    int nreply;
    sw_sheet sheet;              /* the page on the drum */
    bool inked;
    sw_sheet *done;              /* the job's pages so far */
    int ndone;
    uint64_t last;               /* when the last bytes came */
} dev;
/* The rectangle's rows so far: a rectangle's rows may come in several
 * blocks (Apple's StyleWriter driver sends the first StyleWriter each row
 * in a 'G' block of its own), the next one's row where the last left off
 * and, on the models that difference them, from the row above it. */
static int rect_next;
static uint8_t size_lo; /* a block's length's low byte */
static uint8_t rect_prev[4][(2920 + 7) / 8 * 2];

bool stylewriter_device_spec(const char *spec)
{
    if (strncmp(spec, "stylewriter", 11))
        return false;
    return !spec[11] || (spec[11] == ':' && model_by_key(spec + 12));
}

static void answer(const void *b, int n)
{
    if (n > (int)sizeof dev.reply - dev.nreply)
        n = (int)sizeof dev.reply - dev.nreply;
    memcpy(dev.reply + dev.nreply, b, (size_t)n);
    dev.nreply += n;
}

static void sheet_free(sw_sheet *s)
{
    for (int i = 0; i < 4; i++)
        bb_free(s->plane[i]);
    memset(s, 0, sizeof *s);
}

static int dev_rowbytes(void) { return (dev.m->width + 7) / 8; }

static bool sheet_grow(sw_sheet *s, int rows)
{
    if (rows <= s->cap)
        return true;
    if (rows > MAX_ROWS)
        return false;
    int cap = rows + DOTS > MAX_ROWS ? MAX_ROWS : rows + DOTS;
    size_t rb = (size_t)dev_rowbytes();
    for (int i = 0; i < 4; i++) {
        uint8_t *g = bb_realloc(s->plane[i], rb * (size_t)cap, BB_BYTES);
        if (!g)
            return false;
        memset(g + rb * (size_t)s->cap, 0, rb * (size_t)(cap - s->cap));
        s->plane[i] = g;
    }
    s->cap = cap;
    return true;
}

/* The page out of the printer, kept for the job. */
static void eject(void)
{
    if (dev.inked) {
        sw_sheet *g = bb_realloc(dev.done, sizeof *g * (size_t)(dev.ndone + 1), BB_BYTES);
        if (g) {
            dev.done = g;
            dev.done[dev.ndone++] = dev.sheet;
            memset(&dev.sheet, 0, sizeof dev.sheet);
        }
    }
    sheet_free(&dev.sheet);
    dev.inked = false;
}

static int rd16le(const uint8_t *p) { return p[0] | p[1] << 8; }

/* A block's rows onto the sheet: the rectangle's, from the row the last
 * block left off at; false when the rectangle has more to come. */
static bool block(void)
{
    bool color = dev.hdr[0] == 'c';
    int left = rd16le(dev.hdr + 1), top = rd16le(dev.hdr + 3), right = rd16le(dev.hdr + 5),
        bottom = rd16le(dev.hdr + 7);
    if (right < left || bottom < top || top >= MAX_ROWS)
        return true;
    int rb = (right - left + 1 + 7) / 8, page_rb = dev_rowbytes();
    if (rb > (int)sizeof rect_prev[0] / 2)
        rb = (int)sizeof rect_prev[0] / 2;
    int planes = color ? 4 : 1;
    if (!sheet_grow(&dev.sheet, bottom + 1 > MAX_ROWS ? MAX_ROWS : bottom + 1))
        return true;
    if (color)
        dev.sheet.color = true;
    size_t at = 0;
    int y = rect_next > top ? rect_next : top;
    for (; y <= bottom && y < MAX_ROWS && at < dev.have; y++) {
        for (int p = 0; p < planes; p++) {
            uint8_t *cur = rect_prev[p], *prev = cur + rb;
            if (at < dev.have && dev.data[at] == 0xC0) { /* the row above again (Apple's driver's) */
                at++;
                memcpy(cur, prev, (size_t)rb);
            } else {
                if (!decode_row(dev.data, dev.have, &at, cur, rb))
                    goto out;
                if (dev.m->diff && y > top)
                    for (int i = 0; i < rb; i++)
                        cur[i] ^= prev[i];
            }
            memcpy(prev, cur, (size_t)rb);
            /* C, M, Y, K for colour; K alone */
            uint8_t *dst = dev.sheet.plane[color ? p : 3] + (size_t)y * (size_t)page_rb;
            for (int x = 0; x < rb * 8; x++) {
                int px = left + x;
                if (px >= page_rb * 8)
                    break;
                if ((cur[x >> 3] >> (7 - (x & 7))) & 1) {
                    dst[px >> 3] |= (uint8_t)(0x80 >> (px & 7));
                    dev.inked = true;
                }
            }
        }
        if (y + 1 > dev.sheet.rows)
            dev.sheet.rows = y + 1;
    }
out:
    rect_next = y;
    return y > bottom || y >= MAX_ROWS;
}

static void type1(uint8_t code)
{
    const sw_model *m = dev.m;
    uint8_t r = 0;
    switch (code) {
    case 'B': r = (uint8_t)m->empty; break;
    case '1': r = m->key[0] == '1' && !m->key[1] ? 1 : 0; break; /* (the StyleWriter's "ready") */
    case 'p': r = (uint8_t)m->sub; break;
    case 'H': r = m->color ? 0x81 : 0x01; break;
    case 'I': /* reset: the page out, as it is */
        eject();
        dev.state = S_CMD;
        return;
    case 'S': return; /* go on (after paper is put in) */
    default: break; /* '2' nothing wrong, 'R' */
    }
    answer(&r, 1);
}

static void dev_byte(uint8_t b)
{
    /* FF FF FF and a code, between the blocks or in one */
    if (dev.ff >= 3) {
        dev.ff = 0;
        type1(b);
        return;
    }
    if (b == FF && dev.state != S_RECT && dev.state != S_SIZE) {
        dev.ff++;
        return;
    }
    while (dev.ff > 0 && dev.state == S_DATA && dev.have < dev.want) { /* (data's own FFs) */
        dev.data[dev.have++] = FF;
        dev.ff--;
        if (dev.have == dev.want)
            dev.state = S_END;
    }
    dev.ff = 0;
    switch (dev.state) {
    case S_CMD:
        if (b == '?') {
            char id[8];
            int n = snprintf(id, sizeof id, "%s\r", dev.m->id);
            answer(id, n);
        } else if (b == '\f') {
            eject();
        } else if (b == 'R' || b == 'c') {
            dev.hdr[0] = b;
            dev.nhdr = 1;
            dev.state = S_RECT;
        } /* else "nuA", "L", "D", "N", "m0nZAH", "m0sAB": setting up, a page begun */
        break;
    case S_RECT:
        dev.hdr[dev.nhdr++] = b;
        if (dev.nhdr == 9) {
            dev.state = S_G;
            rect_next = 0;
            memset(rect_prev, 0, sizeof rect_prev);
        }
        break;
    case S_G:
        dev.state = b == 'G' ? S_SIZE : S_CMD; /* (not a block: the printer resets) */
        dev.nhdr = 0;
        break;
    case S_SIZE: /* (its low byte kept apart: hdr[8] is the bottom's high byte) */
        if (++dev.nhdr == 2) {
            dev.want = (size_t)(size_lo | b << 8);
            dev.have = 0;
            if (dev.want > dev.cap) {
                uint8_t *g = bb_realloc(dev.data, dev.want, BB_BYTES);
                if (!g) {
                    dev.state = S_CMD;
                    break;
                }
                dev.data = g;
                dev.cap = dev.want;
            }
            dev.state = dev.want ? S_DATA : S_END;
        } else {
            size_lo = b;
        }
        break;
    case S_DATA:
        dev.data[dev.have++] = b;
        if (dev.have == dev.want)
            dev.state = S_END;
        break;
    case S_END: /* the 0 after the data */
        dev.state = block() ? S_CMD : S_MORE;
        if (b != 0)
            dev_byte(b);
        break;
    case S_MORE: /* the rectangle's next block, or a command */
        if (b == 'G') {
            dev.state = S_SIZE;
            dev.nhdr = 0;
        } else {
            dev.state = S_CMD;
            dev_byte(b);
        }
        break;
    default: dev.state = S_CMD; break;
    }
}

void stylewriter_device_open(const char *spec)
{
    stylewriter_device_close();
    dev.m = spec && spec[11] == ':' ? model_by_key(spec + 12) : NULL;
    if (!dev.m)
        dev.m = model_by_key("2");
    dev.state = S_CMD;
}

void stylewriter_device_write(const uint8_t *b, size_t n)
{
    if (!dev.m)
        stylewriter_device_open(NULL);
    for (size_t i = 0; i < n; i++)
        dev_byte(b[i]);
    dev.last = host_clock_ms();
}

int stylewriter_device_reply(uint8_t *b, int max)
{
    int n = dev.nreply < max ? dev.nreply : max;
    memcpy(b, dev.reply, (size_t)n);
    memmove(dev.reply, dev.reply + n, (size_t)(dev.nreply - n));
    dev.nreply -= n;
    return n;
}

/* A sheet's band of rows as an image operation, in the printable area's
 * dots (the job's 360 an inch); false if the band has no ink. */
static bool band_op(const sw_sheet *s, int top, int rows, int rb, machine_print_op *op, mprect *clip)
{
    int x0 = rb * 8, x1 = 0;
    for (int y = top; y < top + rows; y++)
        for (int p = 0; p < 4; p++) {
            const uint8_t *r = s->plane[p] + (size_t)y * (size_t)rb;
            for (int i = 0; i < rb; i++)
                if (r[i]) {
                    if (i * 8 < x0)
                        x0 = i * 8;
                    if (i * 8 + 8 > x1)
                        x1 = i * 8 + 8;
                }
        }
    if (x1 <= x0)
        return false;
    int w = x1 - x0;
    memset(op, 0, sizeof *op);
    op->kind = MACHINE_PRINT_IMAGE;
    op->r = (mprect){ (int16_t)top, (int16_t)x0, (int16_t)(top + rows), (int16_t)x1 };
    op->image_w = w;
    op->image_h = rows;
    op->image = bb_calloc((size_t)w * (size_t)rows * 4, 1, BB_BYTES);
    op->mode = 0; /* srcCopy */
    op->fg_black = true;
    op->nclip = 1;
    op->clip = clip;
    if (!op->image)
        return false;
    for (int y = 0; y < rows; y++)
        for (int x = 0; x < w; x++) {
            int px = x0 + x;
            size_t at = (size_t)(top + y) * (size_t)rb + (size_t)(px >> 3);
            uint8_t bit = (uint8_t)(0x80 >> (px & 7));
            bool c = s->plane[0][at] & bit, m = s->plane[1][at] & bit, ye = s->plane[2][at] & bit,
                 k = s->plane[3][at] & bit;
            if (!(c || m || ye || k))
                continue;
            uint8_t *o = op->image + ((size_t)y * (size_t)w + (size_t)x) * 4;
            o[0] = c || k ? 0 : 255;
            o[1] = m || k ? 0 : 255;
            o[2] = ye || k ? 0 : 255;
            o[3] = 255;
        }
    return true;
}

/* The job's pages to the host, as the Mac's pages are printed. */
static void print_job(void)
{
    eject();
    if (!dev.ndone)
        return;
    enum { BAND = 120 };
    int rb = dev_rowbytes(), n = dev.ndone;
    machine_print_page *pages = bb_calloc((size_t)n, sizeof *pages, BB_BYTES);
    int most = 0;
    for (int i = 0; i < n; i++)
        if (dev.done[i].rows > most)
            most = dev.done[i].rows;
    /* Letter paper, or longer for longer pages */
    int paper_w = 3060, paper_h = most + 2 * TOP > 3960 ? most + 2 * TOP : 3960;
    mprect clip = { 0, 0, (int16_t)(paper_h - 2 * TOP), (int16_t)dev.m->width };
    for (int i = 0; pages && i < n; i++) {
        sw_sheet *s = &dev.done[i];
        int nb = (s->rows + BAND - 1) / BAND, k = 0;
        pages[i].ops = bb_calloc((size_t)(nb ? nb : 1), sizeof *pages[i].ops, BB_BYTES);
        for (int b = 0; pages[i].ops && b < nb; b++) {
            int top = b * BAND, rows = s->rows - top < BAND ? s->rows - top : BAND;
            if (band_op(s, top, rows, rb, &pages[i].ops[k], &clip))
                k++;
            else
                bb_free(pages[i].ops[k].image);
        }
        pages[i].nops = k;
    }
    machine_print_job job;
    memset(&job, 0, sizeof job);
    job.npages = pages ? n : 0;
    job.pages = pages;
    job.page = clip;
    job.paper = (mprect){ (int16_t)-TOP, (int16_t)-dev.m->left, (int16_t)(paper_h - TOP),
                          (int16_t)(paper_w - dev.m->left) };
    job.copies = 1;
    job.vres = job.hres = DOTS;
    snprintf(job.title, sizeof job.title, "%s", dev.m->name);
    LOGF(LOG_TRAPS, "  the %s printed %d page(s)\n", dev.m->name, n);
    if (pages)
        print_dispatch(&job, "panel", NULL, NULL, 0);
    for (int i = 0; pages && i < n; i++) {
        for (int k = 0; k < pages[i].nops; k++)
            bb_free(pages[i].ops[k].image);
        bb_free(pages[i].ops);
    }
    bb_free(pages);
    for (int i = 0; i < n; i++)
        sheet_free(&dev.done[i]);
    bb_free(dev.done);
    dev.done = NULL;
    dev.ndone = 0;
}

/* A new run: what the last one left is forgotten (its blocks went with it). */
void stylewriter_reset(void) { memset(&dev, 0, sizeof dev); }

/* The port closed: the job is over. */
void stylewriter_device_close(void)
{
    if (dev.m)
        print_job();
    bb_free(dev.data);
    sheet_free(&dev.sheet);
    memset(&dev, 0, sizeof dev);
}

/* A while without bytes after a page: the job is over (a driver that
 * keeps the port open). */
void stylewriter_device_idle(void)
{
    if (dev.ndone && dev.state == S_CMD && !dev.inked && host_clock_ms() - dev.last > IDLE_MS)
        print_job();
}

/* The first page of what a StyleWriter of the model would print from
 * bytes, 1 bit a dot (black: any ink), from the printable area's top
 * left; NULL if none.  The tests' look at the bytes. */
uint8_t *stylewriter_decode(const uint8_t *b, size_t n, const char *model, int *width, int *rows, int *rowbytes)
{
    char spec[32];
    snprintf(spec, sizeof spec, "stylewriter:%s", model ? model : "2");
    stylewriter_device_close();
    stylewriter_device_open(spec);
    for (size_t i = 0; i < n; i++)
        dev_byte(b[i]);
    eject();
    uint8_t *out = NULL;
    if (dev.ndone) {
        sw_sheet *s = &dev.done[0];
        int rb = dev_rowbytes();
        out = bb_calloc((size_t)rb * (size_t)(s->rows ? s->rows : 1), 1, BB_BYTES);
        for (size_t i = 0; out && i < (size_t)rb * (size_t)s->rows; i++)
            out[i] = s->plane[0][i] | s->plane[1][i] | s->plane[2][i] | s->plane[3][i];
        *width = dev.m->width;
        *rows = s->rows;
        *rowbytes = rb;
    }
    for (int i = 0; i < dev.ndone; i++)
        sheet_free(&dev.done[i]);
    bb_free(dev.done);
    bb_free(dev.data);
    memset(&dev, 0, sizeof dev);
    return out;
}
