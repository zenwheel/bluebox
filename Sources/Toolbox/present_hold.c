/*
 * A window move shown whole (present.h): while a window is dragged and
 * until what its move uncovered has been drawn again, the presenters show
 * a screen of their own rather than the one the program draws in.
 *
 * The Window Manager (wm_hold.c) makes it at the start of a live drag in
 * rootless windows: the screen with what was behind the dragged window
 * where the window was (so the windows behind show their own pixels, not
 * the dragged one's), and the dragged window's own pixels (whole, the
 * parts other windows hid put back), which the surface showing that
 * window draws from wherever the host has it, before the move and after.
 * With the whole screen in one window (the outline drag) it is the screen
 * as the drop found it.  The program's own screen is never touched: what
 * it draws and reads is as it was, and only the presenters look here.
 *
 * Ended when the move's updates are drawn (or after a short wait), and in
 * rootless windows only once the host has taken the windows as they are
 * after the move (display.c), so a window's surface never shows the place
 * it left.  Everything here is the host's: nothing is saved.
 */
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "bbmem.h"
#include "present.h"
#include "qd_internal.h"

BB_HOST static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
/* Under the lock: the screen shown and the window's pixels (the screen's
 * form, a page each), the window's rectangle as it was (x, y, w, h) and
 * how far it has moved since (dh, dv). */
BB_HOST static struct {
    bool on;
    uint8_t *page, *win;
    present_state form;
    int32_t x, y, w, h, dh, dv;
} hold;
/* Each hold, and its end, a new number; the last a presenter has drawn. */
BB_HOST static _Atomic uint64_t gen, taken;

static bool same_form(const present_state *a, const present_state *b)
{
    return a->width == b->width && a->height == b->height && a->depth == b->depth && a->row_bytes == b->row_bytes &&
           a->base == b->base;
}

void present_hold_begin(uint8_t *page, uint8_t *win, int x, int y, int w, int h)
{
    present_state st;
    present_screen_state(&st);
    pthread_mutex_lock(&lock);
    bb_host_free(hold.page);
    bb_host_free(hold.win);
    hold.on = page != NULL;
    hold.page = page;
    hold.win = win;
    hold.form = st;
    hold.x = x, hold.y = y, hold.w = win ? w : 0, hold.h = win ? h : 0;
    hold.dh = hold.dv = 0;
    atomic_fetch_add(&gen, 1);
    pthread_mutex_unlock(&lock);
    present_wake();
}

void present_hold_moved(int dh, int dv)
{
    pthread_mutex_lock(&lock);
    hold.dh = dh, hold.dv = dv;
    pthread_mutex_unlock(&lock);
}

void present_hold_end(void)
{
    pthread_mutex_lock(&lock);
    if (hold.on || hold.page) {
        bb_host_free(hold.page);
        bb_host_free(hold.win);
        hold.page = hold.win = NULL;
        hold.on = false;
        atomic_fetch_add(&gen, 1);
    }
    pthread_mutex_unlock(&lock);
    present_wake();
}

bool present_hold_on(void)
{
    pthread_mutex_lock(&lock);
    bool on = hold.on;
    pthread_mutex_unlock(&lock);
    return on;
}

uint64_t present_hold_gen(void) { return atomic_load(&gen); }

void present_hold_taken(uint64_t g)
{
    uint64_t t = atomic_load(&taken);
    while (t < g && !atomic_compare_exchange_weak(&taken, &t, g)) {
    }
}

bool present_hold_ready(void) { return atomic_load(&taken) >= atomic_load(&gen) || !present_live(); }

/* The page to show copied into rows (len bytes, the screen's form st):
 * false when there is no hold, or the screen has changed form since. */
static bool copy_page(const present_state *st, const uint8_t *src, uint8_t *rows, size_t len)
{
    if (!hold.on || !src || !same_form(st, &hold.form) || len < (size_t)st->row_bytes * (size_t)st->height)
        return false;
    memcpy(rows, src, (size_t)st->row_bytes * (size_t)st->height);
    return true;
}

bool present_hold_copy(const present_state *st, uint8_t *rows, size_t len)
{
    pthread_mutex_lock(&lock);
    bool ok = copy_page(st, hold.page, rows, len);
    pthread_mutex_unlock(&lock);
    return ok;
}

bool present_hold_window_copy(const present_state *st, uint8_t *rows, size_t len)
{
    pthread_mutex_lock(&lock);
    bool ok = copy_page(st, hold.win, rows, len);
    pthread_mutex_unlock(&lock);
    return ok;
}

/* Whether the rectangle (x, y, w, h) a surface shows is the moved
 * window's, where it was or where it went: then *ox, *oy are how far its
 * pixels in the window's page are from the rectangle (subtract them). */
static bool source_locked(double x, double y, double w, double h, int *ox, int *oy)
{
    if (!hold.on || !hold.win || w != hold.w || h != hold.h)
        return false;
    if (x == hold.x && y == hold.y) {
        *ox = *oy = 0;
        return true;
    }
    if ((hold.dh || hold.dv) && x == hold.x + hold.dh && y == hold.y + hold.dv) {
        *ox = hold.dh, *oy = hold.dv;
        return true;
    }
    return false;
}

bool present_hold_source(double x, double y, double w, double h, int *ox, int *oy)
{
    pthread_mutex_lock(&lock);
    bool ok = source_locked(x, y, w, h, ox, oy);
    pthread_mutex_unlock(&lock);
    return ok;
}

/* ---- The CPU's conversion of what is held ---- */

static uint32_t page_px(const uint8_t *page, const present_state *f, int x, int y)
{
    const uint8_t *row = page + (size_t)y * f->row_bytes;
    switch (f->depth) {
    case 32: return (uint32_t)row[x * 4 + 1] << 16 | (uint32_t)row[x * 4 + 2] << 8 | row[x * 4 + 3];
    case 16: return (uint32_t)row[x * 2] << 8 | row[x * 2 + 1];
    case 8: return row[x];
    default: {
        int bit = x * f->depth;
        return (uint32_t)(row[bit >> 3] >> (8 - f->depth - (bit & 7))) & ((1u << f->depth) - 1);
    }
    }
}

void present_px_rgba(const present_state *st, uint32_t v, uint8_t *o)
{
    if (st->depth == 32) {
        o[0] = (uint8_t)(v >> 16), o[1] = (uint8_t)(v >> 8), o[2] = (uint8_t)v;
    } else if (st->depth == 16) {
        uint8_t r5 = (v >> 10) & 31, g5 = (v >> 5) & 31, b5 = v & 31;
        o[0] = (uint8_t)(r5 << 3 | r5 >> 2), o[1] = (uint8_t)(g5 << 3 | g5 >> 2), o[2] = (uint8_t)(b5 << 3 | b5 >> 2);
    } else if (st->depth == 1) {
        o[0] = o[1] = o[2] = v ? 0 : 255;
    } else {
        o[0] = st->clut[v & 255][0], o[1] = st->clut[v & 255][1], o[2] = st->clut[v & 255][2];
    }
    o[3] = 255;
    if (st->lut_on)
        for (int k = 0; k < 3; k++)
            o[k] = st->lut[k][o[k]];
    if (st->brightness != 255)
        for (int k = 0; k < 3; k++)
            o[k] = (uint8_t)(o[k] * st->brightness / 255);
}

/* One row's run of n pixels from column sx of the page as RGBA, through
 * the output tables t (NULL: none; the video output's table and the
 * dimming in one, qd_output_tables), on the vector unit at 8, 16 and 32
 * bits (qd_simd.c) and through one table of whole pixels below 8. */
static void page_run(const uint8_t *row, const present_state *f, int sx, int n, const uint8_t (*t)[256],
                     const uint32_t *tab, const uint8_t (*t5)[32], uint8_t *o)
{
    switch (f->depth) {
    case 32:
        /* (Dimmed alone, a multiply beats three lookups.) */
        if (f->lut_on) {
            qd_xrgb_lut_to_rgba(row + (size_t)sx * 4, o, (size_t)n, t);
        } else {
            qd_xrgb_to_rgba(row + (size_t)sx * 4, o, (size_t)n);
            if (f->brightness != 255)
                qd_rgba_dim(o, (size_t)n, f->brightness);
        }
        return;
    case 16: qd_x1555_to_rgba(row + (size_t)sx * 2, o, (size_t)n, t5); return;
    case 8: qd_index_to_rgba(row + sx, o, (size_t)n, tab); return;
    default:
        for (int c = 0; c < n; c++, o += 4) {
            int bit = (sx + c) * f->depth;
            memcpy(o, &tab[(row[bit >> 3] >> (8 - f->depth - (bit & 7))) & ((1u << f->depth) - 1)], 4);
        }
        return;
    }
}

bool present_hold_rgba(int x, int y, int w, int h, int r0, int r1, uint8_t *out)
{
    pthread_mutex_lock(&lock);
    present_state st;
    present_screen_state(&st);
    int ox = 0, oy = 0;
    const uint8_t *page = hold.page;
    if (source_locked(x, y, w, h, &ox, &oy))
        page = hold.win;
    if (!hold.on || !page || !same_form(&st, &hold.form)) {
        pthread_mutex_unlock(&lock);
        return false;
    }
    /* The C loops (BLUEBOX_QD_SIMD=c) keep the pixel at a time way, the
     * reference: converted, then the output table, then the dimming. */
    if (qd_simd_level() == QD_SIMD_C) {
        for (int r = r0; r < r1; r++) {
            uint8_t *o = out + (size_t)(r - y) * (size_t)w * 4;
            for (int c = 0; c < w; c++, o += 4) {
                int sx = x + c - ox, sy = r - oy;
                o[3] = 255;
                if (sx < 0 || sy < 0 || sx >= st.width || sy >= st.height) {
                    o[0] = o[1] = o[2] = 255;
                    continue;
                }
                present_px_rgba(&st, page_px(page, &st, sx, sy), o);
            }
        }
        pthread_mutex_unlock(&lock);
        return true;
    }
    /* Otherwise the output table and the dimming go into the tables the
     * rows are looked up in, as machine_screen_rgba's do, once a call. */
    uint8_t ot[3][256], t5[3][32];
    const uint8_t (*t)[256] = qd_output_tables(st.lut_on ? (const uint8_t(*)[256])st.lut : NULL, st.brightness, ot);
    uint32_t tab[256];
    if (st.depth == 16) {
        qd_x1555_tables(t, t5);
    } else if (st.depth == 1) {
        const uint8_t bw[256][3] = { { 255, 255, 255 } }; /* 0 white, 1 black */
        qd_index_rgba_table(bw, t, tab);
    } else if (st.depth < 16) {
        qd_index_rgba_table((const uint8_t(*)[3])st.clut, t, tab);
    }
    /* The columns on the page; off its edge white, as before (not dimmed). */
    int c0 = ox - x > 0 ? ox - x : 0, c1 = st.width + ox - x < w ? st.width + ox - x : w;
    for (int r = r0; r < r1; r++) {
        uint8_t *o = out + (size_t)(r - y) * (size_t)w * 4;
        int sy = r - oy;
        if (sy < 0 || sy >= st.height || c1 <= c0) {
            memset(o, 255, (size_t)w * 4);
            continue;
        }
        memset(o, 255, (size_t)c0 * 4);
        page_run(page + (size_t)sy * st.row_bytes, &st, x + c0 - ox, c1 - c0, t, tab, (const uint8_t(*)[32])t5,
                 o + (size_t)c0 * 4);
        memset(o + (size_t)c1 * 4, 255, (size_t)(w - c1) * 4);
    }
    pthread_mutex_unlock(&lock);
    return true;
}
