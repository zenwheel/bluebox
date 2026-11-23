/*
 * The ImageWriter on a serial port: the Chooser's ImageWriter (ours, or
 * Apple's driver's Chooser entry) on the modem or printer port, its pages
 * sent through the Serial Driver to what that port connects to on the
 * host (serial.c: a device, a TCP connection, a file ...), as the
 * ImageWriter driver sent them in its Faster quality: each page's bitmap,
 * as QuickDraw drew it in the printing port at 72 dots an inch, in bands
 * of eight rows, each band a graphics command (ESC G and four digits of
 * the count, then a byte a column, its low bit the top dot), a return and
 * a line feed of 16/144 inch; a form feed ends the page.  The printer is
 * set up first: ESC n for 72 dots an inch across, ESC T16 for the line
 * feed, ESC > to print in one direction for straight edges.  The port is
 * 9600 baud, eight data bits, no parity, XON/XOFF, as the driver set it.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lw.h"
#include "tb_internal.h"

enum { ESC = 0x1B, MAX_DOTS = 576 /* 8 inches at 72 */ };

int imagewriter_port(const char *spec)
{
    if (!spec || strncmp(spec, "imagewriter:", 12))
        return -1;
    if (!strcmp(spec + 12, "modem"))
        return 0;
    if (!strcmp(spec + 12, "printer"))
        return 1;
    return -1;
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

uint8_t *imagewriter_bytes(const iw_page *pages, int n, int copies, size_t *len)
{
    obuf o = { NULL, 0, 0 };
    static const uint8_t setup[] = { ESC, 'n', ESC, 'T', '1', '6', ESC, '>' };
    put(&o, setup, sizeof setup);
    if (copies < 1)
        copies = 1;
    uint8_t *band = bb_malloc(MAX_DOTS, BB_BYTES);
    for (int c = 0; c < copies && band; c++)
        for (int p = 0; p < n; p++) {
            const iw_page *pg = &pages[p];
            int width = pg->width < MAX_DOTS ? pg->width : MAX_DOTS;
            for (int y = 0; y < pg->height; y += 8) {
                int last = -1;
                for (int x = 0; x < width; x++) {
                    uint8_t b = 0;
                    for (int k = 0; k < 8; k++)
                        if (dot(pg, x, y + k))
                            b |= (uint8_t)(1 << k);
                    band[x] = b;
                    if (b)
                        last = x;
                }
                if (last >= 0) {
                    char head[8];
                    snprintf(head, sizeof head, "%cG%04d", ESC, last + 1);
                    put_str(&o, head);
                    put(&o, band, (size_t)last + 1);
                }
                put_str(&o, "\r\n");
            }
            put_str(&o, "\f");
        }
    bb_free(band);
    *len = o.len;
    return o.b;
}

bool imagewriter_print(const iw_page *pages, int n, int copies, int port)
{
    if (n <= 0)
        return true;
    if (!serial_port_connected(port)) {
        LOGF(LOG_UNIMPL, "ImageWriter: the %s port connects to nothing; %d page(s) not printed\n",
             port ? "printer" : "modem", n);
        return false;
    }
    size_t len = 0;
    uint8_t *b = imagewriter_bytes(pages, n, copies, &len);
    if (!b)
        return false;
    bool was_open = serial_port_in_use(port);
    if (!was_open)
        serial_port_open(port);
    serial_port_setup(port, 9600, 8, 0, 1, 1);
    for (size_t off = 0; off < len;) {
        int k = len - off > 4096 ? 4096 : (int)(len - off);
        serial_port_write(port, b + off, k);
        off += (size_t)k;
    }
    if (!was_open)
        serial_port_close(port);
    LOGF(LOG_TRAPS, "  ImageWriter: %d page(s), %zu bytes to the %s port\n", n, len, port ? "printer" : "modem");
    bb_free(b);
    return true;
}
