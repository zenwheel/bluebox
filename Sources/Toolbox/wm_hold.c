/*
 * Window drags shown without a half-drawn screen (present_hold.c shows
 * what this makes).
 *
 * On a Mac the screen kept no pixels for what a window hid: a window
 * dragged with the gray outline moved at the drop, and what it uncovered
 * was drawn again by each window's owner as it took its update event.
 * Shown live in rootless windows, the windows behind a dragged one show
 * the screen where it was, which still holds its pixels (a ghost of it
 * for the whole drag), and after the drop the parts it uncovered erased
 * until their programs (a desk accessory's through the program it runs
 * in) have drawn them again.
 *
 * So the Window Manager keeps what each window showed just before another
 * covered it (wmhold_will_cover, at the calls that bring one over another:
 * a window shown, brought to the front or moved), and a live drag starts
 * a hold: the screen with what was behind the window put back where it
 * was, and the window itself whole.  At the drop (or the outline drag's
 * drop with the whole screen in a window: the screen as it was) the hold
 * goes on until the windows the move left with updates to draw have drawn
 * them (EndUpdate), or for at most HOLD_TICKS, and in rootless windows
 * until the host has the windows where they went (display.c).
 *
 * Nothing the program sees changes: its screen, regions, events and the
 * order of its calls are as before; only the presenters look at the
 * copies.  Everything here is the host's and not saved.
 *
 * The one exception is a program's dialog the host shows as its own alert
 * (dialogs.c): from the moment it is shown the presenters keep showing the
 * screen as it was (the dialog left out of the windows the host places),
 * until ModalDialog has taken it or the program goes on without it (an
 * event call, a Delay, DIALOG_TICKS); taken, it is hidden and what the
 * windows and the desktop showed under it is put back on the screen, as
 * the Menu Manager's SaveBits and RestoreBits do for a menu, so a program
 * that draws only what it has to finds its window as it left it.  The
 * update events the hiding makes are the program's as ever.
 */
#include <stdlib.h>
#include <string.h>

#include "machine.h"
#include "present.h"
#include "qd_internal.h"
#include "tb_internal.h"

enum { NSTORES = 64, HOLD_TICKS = 20, NWATCH = 64, DIALOG_TICKS = 10 };

/* What a window showed, as raw pixels of the screen's depth, at its
 * structure's bounding box (it moves with the window); ok: which of them
 * were seen.  The desktop's (w 0) is the whole screen's. */
typedef struct {
    gaddr w;
    int bw, bh, depth;
    uint32_t *px;
    uint8_t *ok;
} store;
BB_HOST static store stores[NSTORES], desk;

/* The settling after a drop: the windows whose updates it waits for, and
 * when it began. */
BB_HOST static bool settling;
BB_HOST static gaddr watch[NWATCH];
BB_HOST static int nwatch;
BB_HOST static uint32_t settle_ticks;

/* A dialog held off the presenters (wmhold_dialog_begin): the dialog, the
 * hold's number and when it began. */
BB_HOST static gaddr held_dialog;
BB_HOST static uint64_t held_gen;
BB_HOST static uint32_t held_ticks;

static gaddr wlist(void) { return rd32(LM_WindowList); }
static bool wvisible(gaddr w) { return WindowRecord_visible(w) != 0; }

static pixdst screen_px(void)
{
    pixdst d = { qd_screen_display_base(), qd_screen_row_bytes(), { 0, 0, 0, 0 }, qd_screen_depth(), 0 };
    int w, h;
    machine_screen_size(&w, &h);
    d.bounds = (qrect){ 0, 0, (int16_t)h, (int16_t)w };
    return d;
}

static void store_free(store *s)
{
    bb_host_free(s->px);
    bb_host_free(s->ok);
    memset(s, 0, sizeof *s);
}

/* w's store at its structure's size now, emptied when that or the depth
 * changed; NULL if there is no room. */
static store *store_for(gaddr w, int bw, int bh, int depth, bool make)
{
    store *s = NULL, *free_slot = NULL;
    if (!w)
        s = &desk;
    for (int i = 0; w && i < NSTORES && !s; i++) {
        if (stores[i].w == w)
            s = &stores[i];
        else if (!stores[i].w && !free_slot)
            free_slot = &stores[i];
    }
    if (!s) {
        if (!make || !free_slot)
            return NULL;
        s = free_slot;
    }
    if (s->bw != bw || s->bh != bh || s->depth != depth || !s->px) {
        if (!make)
            return NULL;
        store_free(s);
        size_t n = (size_t)bw * (size_t)bh;
        if (!n)
            return NULL;
        s->px = bb_host_malloc(n * sizeof *s->px);
        s->ok = bb_host_malloc(n);
        if (!s->px || !s->ok) {
            store_free(s);
            return NULL;
        }
        memset(s->ok, 0, n);
        s->bw = bw, s->bh = bh, s->depth = depth;
    }
    s->w = w;
    return s;
}

/* A save point about to be put back (reattach.c): what each window showed
 * is this timeline's, and the windows the snapshot has may be others at
 * the same addresses; a hold still settling shows the screen left behind. */
void wmhold_before_restore(void)
{
    for (int i = 0; i < NSTORES; i++)
        store_free(&stores[i]);
    store_free(&desk);
    settling = false;
    nwatch = 0;
    held_dialog = 0;
    present_hold_end();
}

/* What is kept, for the tests: the windows' stores and the desktop's. */
int wmhold_stores_kept(void)
{
    int n = desk.px != NULL;
    for (int i = 0; i < NSTORES; i++)
        n += stores[i].px != NULL;
    return n;
}

void wmhold_forget(gaddr w)
{
    for (int i = 0; i < NSTORES; i++)
        if (w && stores[i].w == w)
            store_free(&stores[i]);
    for (int i = 0; i < nwatch; i++)
        if (watch[i] == w)
            watch[i] = 0;
    if (w && w == held_dialog) { /* going: the screen shown again, the windows published after it has */
        held_dialog = 0;
        if (present_hold_gen() == held_gen)
            present_hold_end();
        display_windows_changed();
    }
}

/* The pixels of rgn (global) kept in s, whose (0, 0) is at (left, top). */
static void keep(store *s, const pixdst *d, const hrgn *rgn, int left, int top)
{
    qrect b = hrgn_bbox(rgn);
    for (int y = b.top; y < b.bottom; y++) {
        int n;
        const int16_t *xs = hrgn_row(rgn, y, &n);
        int ly = y - top;
        if (!xs || y < d->bounds.top || y >= d->bounds.bottom || ly < 0 || ly >= s->bh)
            continue;
        for (int k = 0; k < n; k += 2)
            for (int x = xs[k]; x < xs[k + 1]; x++) {
                int lx = x - left;
                if (x < d->bounds.left || x >= d->bounds.right || lx < 0 || lx >= s->bw)
                    continue;
                size_t i = (size_t)ly * (size_t)s->bw + (size_t)lx;
                s->px[i] = get_px(d, x, y);
                s->ok[i] = 1;
            }
    }
}

/* What each window (and the desktop) shows inside area (global) kept, as
 * it is about to be covered there; unshown: a window not on the screen
 * yet (being shown), which covers nothing so far. */
void wmhold_will_cover(const hrgn *area, gaddr unshown)
{
    if (hrgn_empty(area) || !rd32(LM_GrayRgn))
        return;
    pixdst d = screen_px();
    if (!d.depth)
        return;
    hrgn covered, vis, gray;
    hrgn_init(&covered);
    hrgn_init(&vis);
    hrgn_init(&gray);
    rgn_read(rd32(LM_GrayRgn), &gray);
    hrgn_op(&gray, &gray, area, RGN_SECT);
    for (gaddr w = wlist(); w; w = WindowRecord_nextWindow(w)) {
        if (!wvisible(w) || w == unshown)
            continue;
        hrgn s;
        hrgn_init(&s);
        rgn_read(WindowRecord_strucRgn(w), &s);
        qrect b = hrgn_bbox(&s);
        hrgn_op(&vis, &s, &gray, RGN_SECT);
        hrgn_op(&vis, &vis, &covered, RGN_DIFF);
        hrgn_op(&covered, &covered, &s, RGN_UNION);
        hrgn_free(&s);
        if (hrgn_empty(&vis))
            continue;
        store *st = store_for(w, b.right - b.left, b.bottom - b.top, d.depth, true);
        if (st)
            keep(st, &d, &vis, b.left, b.top);
    }
    hrgn_op(&vis, &gray, &covered, RGN_DIFF);
    store *st = hrgn_empty(&vis) ? NULL : store_for(0, d.bounds.right, d.bounds.bottom, d.depth, true);
    if (st)
        keep(st, &d, &vis, 0, 0);
    hrgn_free(&covered);
    hrgn_free(&vis);
    hrgn_free(&gray);
}

void wmhold_will_cover_window(gaddr w, int dh, int dv, bool shown)
{
    hrgn s;
    hrgn_init(&s);
    rgn_read(WindowRecord_strucRgn(w), &s);
    hrgn_offset(&s, dh, dv);
    wmhold_will_cover(&s, shown ? 0 : w);
    hrgn_free(&s);
}

/* The pixels of rgn (global) seen in s, whose (0, 0) is at (left, top),
 * put back on the screen. */
static void put(const store *s, const pixdst *d, const hrgn *rgn, int left, int top)
{
    qrect b = hrgn_bbox(rgn);
    for (int y = b.top; y < b.bottom; y++) {
        int n;
        const int16_t *xs = hrgn_row(rgn, y, &n);
        int ly = y - top;
        if (!xs || y < d->bounds.top || y >= d->bounds.bottom || ly < 0 || ly >= s->bh)
            continue;
        for (int k = 0; k < n; k += 2)
            for (int x = xs[k]; x < xs[k + 1]; x++) {
                int lx = x - left;
                if (x < d->bounds.left || x >= d->bounds.right || lx < 0 || lx >= s->bw)
                    continue;
                size_t i = (size_t)ly * (size_t)s->bw + (size_t)lx;
                if (s->ok[i])
                    put_px(d, x, y, s->px[i]);
            }
    }
}

/* What the windows and the desktop showed inside area (global), kept as
 * a window covered it there, put back on the screen where each shows now:
 * the screen as it was before that window, gone again, came (a dialog the
 * host showed instead).  Pixels never seen are left as they are. */
void wmhold_put_back(const hrgn *area)
{
    pixdst d = screen_px();
    if (!d.depth || hrgn_empty(area) || !rd32(LM_GrayRgn))
        return;
    hrgn left, part, s;
    hrgn_init(&left);
    hrgn_init(&part);
    hrgn_init(&s);
    rgn_read(rd32(LM_GrayRgn), &left);
    hrgn_op(&left, &left, area, RGN_SECT);
    bool was = g_qd_drawn_watch; /* not the program drawing */
    g_qd_drawn_watch = false;
    for (gaddr w = wlist(); w && !hrgn_empty(&left); w = WindowRecord_nextWindow(w)) {
        if (!wvisible(w))
            continue;
        rgn_read(WindowRecord_strucRgn(w), &s);
        qrect b = hrgn_bbox(&s);
        hrgn_op(&part, &left, &s, RGN_SECT);
        store *st = hrgn_empty(&part) ? NULL : store_for(w, b.right - b.left, b.bottom - b.top, d.depth, false);
        if (st)
            put(st, &d, &part, b.left, b.top);
        hrgn_op(&left, &left, &s, RGN_DIFF);
    }
    store *st = hrgn_empty(&left) ? NULL : store_for(0, d.bounds.right, d.bounds.bottom, d.depth, false);
    if (st)
        put(st, &d, &left, 0, 0);
    g_qd_drawn_watch = was;
    hrgn_free(&left);
    hrgn_free(&part);
    hrgn_free(&s);
}

/* ---- A page of the screen's form in host memory ---- */

static void page_put(uint8_t *page, uint32_t rb, int depth, int x, int y, uint32_t v)
{
    uint8_t *row = page + (size_t)y * rb;
    switch (depth) {
    case 32:
        row[x * 4] = 0, row[x * 4 + 1] = (uint8_t)(v >> 16), row[x * 4 + 2] = (uint8_t)(v >> 8), row[x * 4 + 3] = (uint8_t)v;
        break;
    case 16: row[x * 2] = (uint8_t)(v >> 8), row[x * 2 + 1] = (uint8_t)v; break;
    case 8: row[x] = (uint8_t)v; break;
    default: {
        int bit = x * depth, shift = 8 - depth - (bit & 7);
        uint8_t m = (uint8_t)(((1u << depth) - 1) << shift);
        row[bit >> 3] = (uint8_t)((row[bit >> 3] & ~m) | ((v << shift) & m));
    }
    }
}

/* White at a depth: index 0 in the standard tables, all ones direct. */
static uint32_t white(int depth) { return depth == 32 ? 0xFFFFFF : depth == 16 ? 0x7FFF : 0; }

/* rgn (global) of page filled from s (its (0, 0) at (left, top)), white
 * where it saw nothing (or left as it is, keep_unseen). */
static void fill(uint8_t *page, const pixdst *d, const hrgn *rgn, const store *s, int left, int top, bool keep_unseen)
{
    qrect b = hrgn_bbox(rgn);
    for (int y = b.top; y < b.bottom; y++) {
        int n;
        const int16_t *xs = hrgn_row(rgn, y, &n);
        if (!xs || y < d->bounds.top || y >= d->bounds.bottom)
            continue;
        for (int k = 0; k < n; k += 2)
            for (int x = xs[k]; x < xs[k + 1]; x++) {
                if (x < d->bounds.left || x >= d->bounds.right)
                    continue;
                int lx = x - left, ly = y - top;
                bool seen = s && lx >= 0 && ly >= 0 && lx < s->bw && ly < s->bh && s->ok[(size_t)ly * (size_t)s->bw + (size_t)lx];
                if (seen)
                    page_put(page, d->row_bytes, d->depth, x, y, s->px[(size_t)ly * (size_t)s->bw + (size_t)lx]);
                else if (!keep_unseen)
                    page_put(page, d->row_bytes, d->depth, x, y, white(d->depth));
            }
    }
}

static uint8_t *screen_copy(const pixdst *d, size_t *len)
{
    *len = (size_t)d->row_bytes * (size_t)d->bounds.bottom;
    uint8_t *p = *len ? bb_host_malloc(*len) : NULL;
    if (p)
        gget(p, qd_screen_display_base(), (uint32_t)*len);
    return p;
}

/* The hold for w's move: the screen with what w hid put back, and w
 * whole; or, not live (the outline's drop), the screen as it is. */
static void begin(gaddr w, bool live)
{
    pixdst d = screen_px();
    if (!d.depth)
        return;
    size_t len;
    uint8_t *page = screen_copy(&d, &len);
    if (!page)
        return;
    if (!live) {
        present_hold_begin(page, NULL, 0, 0, 0, 0);
        return;
    }
    uint8_t *win = bb_host_malloc(len);
    if (!win) {
        bb_host_free(page);
        return;
    }
    memcpy(win, page, len);
    hrgn s, vis, gray, part;
    hrgn_init(&s);
    hrgn_init(&vis);
    hrgn_init(&gray);
    hrgn_init(&part);
    rgn_read(WindowRecord_strucRgn(w), &s);
    qrect b = hrgn_bbox(&s);
    rgn_read(rd32(LM_GrayRgn), &gray);
    hrgn_op(&vis, &s, &gray, RGN_SECT);
    for (gaddr f = wlist(); f && f != w; f = WindowRecord_nextWindow(f)) {
        if (!wvisible(f))
            continue;
        rgn_read(WindowRecord_strucRgn(f), &part);
        hrgn_op(&vis, &vis, &part, RGN_DIFF);
    }
    /* The window whole: the parts others hide as it showed them last. */
    hrgn_op(&part, &s, &gray, RGN_SECT);
    hrgn_op(&part, &part, &vis, RGN_DIFF);
    fill(win, &d, &part, store_for(w, b.right - b.left, b.bottom - b.top, d.depth, false), b.left, b.top, false);
    /* Behind it, each window's own pixels, then the desktop's. */
    for (gaddr x = WindowRecord_nextWindow(w); x && !hrgn_empty(&vis); x = WindowRecord_nextWindow(x)) {
        if (!wvisible(x))
            continue;
        hrgn xs;
        hrgn_init(&xs);
        rgn_read(WindowRecord_strucRgn(x), &xs);
        qrect xb = hrgn_bbox(&xs);
        hrgn_op(&part, &vis, &xs, RGN_SECT);
        if (!hrgn_empty(&part))
            fill(page, &d, &part, store_for(x, xb.right - xb.left, xb.bottom - xb.top, d.depth, false), xb.left,
                 xb.top, false);
        hrgn_op(&vis, &vis, &xs, RGN_DIFF);
        hrgn_free(&xs);
    }
    if (!hrgn_empty(&vis))
        fill(page, &d, &vis, store_for(0, d.bounds.right, d.bounds.bottom, d.depth, false), 0, 0, true);
    hrgn_free(&s);
    hrgn_free(&vis);
    hrgn_free(&gray);
    hrgn_free(&part);
    present_hold_begin(page, win, b.left, b.top, b.right - b.left, b.bottom - b.top);
}

/* A dialog the host may show as its own alert about to be shown: the
 * presenters go on showing the screen as it is now, and the host's
 * windows leave it out, until wmhold_dialog_end.  Not over another hold. */
void wmhold_dialog_begin(gaddr w)
{
    if (held_dialog || present_hold_on())
        return;
    pixdst d = screen_px();
    if (!d.depth)
        return;
    size_t len;
    uint8_t *page = screen_copy(&d, &len);
    if (!page)
        return;
    present_hold_begin(page, NULL, 0, 0, 0, 0);
    held_dialog = w;
    held_gen = present_hold_gen();
    held_ticks = rd32(LM_Ticks);
    display_windows_changed();
}

/* Whether w is a dialog held off the presenters (display.c leaves it out). */
bool wmhold_dialog_held(gaddr w) { return w && w == held_dialog && present_hold_gen() == held_gen; }

/* The presenters show the screen as it is again, the dialog published
 * with the windows if it is still shown. */
void wmhold_dialog_end(void)
{
    if (!held_dialog)
        return;
    held_dialog = 0;
    if (present_hold_gen() == held_gen)
        present_hold_end();
    display_windows_changed();
    display_trap_done();
}

void wmhold_drag_begin(gaddr w)
{
    wmhold_dialog_end();
    settling = false;
    begin(w, true);
}

void wmhold_drop(gaddr w)
{
    wmhold_dialog_end();
    settling = false;
    if (!present_hold_on())
        begin(w, false);
}

void wmhold_moved(int dh, int dv) { present_hold_moved(dh, dv); }

/* After the move: wait for the windows it left with updates to draw. */
void wmhold_settle(void)
{
    if (!present_hold_on())
        return;
    nwatch = 0;
    for (gaddr w = wlist(); w && nwatch < NWATCH; w = WindowRecord_nextWindow(w))
        if (wvisible(w) && !tb_EmptyRgn(WindowRecord_updateRgn(w)))
            watch[nwatch++] = w;
    gaddr dw = wm_desk_window();
    if (dw && nwatch < NWATCH && !tb_EmptyRgn(WindowRecord_updateRgn(dw)))
        watch[nwatch++] = dw;
    settling = true;
    settle_ticks = rd32(LM_Ticks);
    wmhold_poll();
}

static bool listed(gaddr w)
{
    if (w == wm_desk_window())
        return true;
    for (gaddr x = wlist(); x; x = WindowRecord_nextWindow(x))
        if (x == w)
            return true;
    return false;
}

/* At the machine's safe points and after each EndUpdate: the hold let go
 * once the updates are drawn, or it has waited long enough. */
void wmhold_poll(void)
{
    /* A dialog held for longer, or its hold replaced: shown after all. */
    if (held_dialog && (present_hold_gen() != held_gen || rd32(LM_Ticks) - held_ticks >= DIALOG_TICKS))
        wmhold_dialog_end();
    if (!settling)
        return;
    if (!present_hold_on()) {
        settling = false;
        return;
    }
    bool done = rd32(LM_Ticks) - settle_ticks >= HOLD_TICKS;
    if (!done && !wm_in_update()) {
        done = true;
        for (int i = 0; i < nwatch && done; i++)
            if (watch[i] && listed(watch[i]) && wvisible(watch[i]) && !tb_EmptyRgn(WindowRecord_updateRgn(watch[i])))
                done = false;
    }
    if (!done)
        return;
    settling = false;
    display_trap_done(); /* the windows as they are now, published first */
    display_hold_release();
}
