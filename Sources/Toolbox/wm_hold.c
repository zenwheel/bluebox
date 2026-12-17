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
 * Rootless, the same stores are each window's own pixels where windows in
 * front cover it (the second half of this file): a host showing the
 * windows apart shows a window's covered parts from its store, and a
 * window's drawing reaches its covered parts too, into the store, with
 * the screen put back as it was after (wmhold_back_clip).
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
    /* Rootless: what of it was uncovered and is waiting for its update,
     * shown from px meanwhile (a byte a pixel, or NULL), and since when. */
    uint8_t *pend;
    uint32_t pend_at;
} store;
BB_HOST static store stores[NSTORES], desk;
BB_HOST static bool any_pend; /* a store may have a pend */

static bool back_drawing(void);
static uint32_t back_since(void);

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
    bb_host_free(s->pend);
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
static void back_forget(void);
static void upd_forget(void);
BB_HOST static int nopen;

/* Everything here forgotten: the stores, the settling, any hold.  At boot
 * (machine_boot) a fresh machine starts with none, as BB_HOST statics
 * outlive a boot in one process (the test harness reboots, as qd_text_reset
 * clears the outline strikes); and before a save point is put back (above). */
void wmhold_reset(void)
{
    back_forget();
    upd_forget();
    nopen = 0;
    for (int i = 0; i < NSTORES; i++)
        store_free(&stores[i]);
    store_free(&desk);
    settling = false;
    nwatch = 0;
    held_dialog = 0;
    present_hold_end();
}

void wmhold_before_restore(void) { wmhold_reset(); }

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
    wmhold_back_end_of(w);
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
    wmhold_back_end(); /* the screen as the program's */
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
    wmhold_back_end();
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
    wmhold_back_end();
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
    wmhold_back_end();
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
    wmhold_back_end();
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

/* A window about to be shown, hidden, closed or sized: the presenters hold
 * the screen as it is now (a static hold, as the outline drag's drop), so
 * the erase and the frame drawn under it are not seen half done; the
 * caller settles it after the repaint (wmhold_settle), which lets it go
 * once the window's update is drawn.  Left alone over a drag's or a
 * dialog's hold (a call nested in another keeps the outer hold).  Only when
 * the whole screen is shown: rootless hosts draw each window from its own
 * surface and its kept pixels (the back store below), where a newly shown
 * window whole-screen hold would have nothing of, so there the host's
 * per-window backing is what keeps the change from being seen half done. */
bool wmhold_reveal_begin(void)
{
    if (held_dialog || present_hold_on() || display_rootless())
        return false;
    settling = false;
    begin(0, false);
    return present_hold_on();
}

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
static void pend_poll(void);

void wmhold_poll(void)
{
    /* A window drawing where others cover it: done after a tick (the
     * presenters show its drawing), or for a drain (the screen saved as
     * the program's); meanwhile no hold ends (they show what it holds). */
    if (back_drawing() && (back_since() >= 1 || drain_wanted()))
        wmhold_back_end();
    if (back_drawing())
        return;
    pend_poll();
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

/* ---- Rootless: each window's own pixels where windows in front cover it ----
 *
 * A host showing each window by itself (rootless) shows all of it, also
 * what windows in front cover on the Mac's screen; on Linux the desktop
 * places the windows apart and those parts are seen.  On the Mac's one
 * screen those pixels are the front windows', and QuickDraw clips a
 * window's drawing to its visRgn, which leaves them out, so the window
 * behind never draws there: Greg's Browser's About box, up at launch over
 * its browser window, left that part of it white until it closed.
 *
 * As Quartz keeps each window's pixels apart, the stores above are each
 * window's own pixels where others cover it: what it showed before it was
 * covered (wmhold_will_cover), and what it draws there since.  QuickDraw
 * takes every port's clip from qd_port_clip; for a window others cover
 * (wmhold_back_clip) the clip also takes in the covered part of its
 * content (in an update, of what is to be updated, or all of it while the
 * store has never seen some), and the first such drawing swaps the
 * window's own pixels onto the screen there (wmhold_back_begin): the front
 * windows' kept aside, the presenters held on the screen as it was.  The
 * swap lasts until something else needs the screen as the program's: a
 * drawing through another port on the screen (the front window's, the
 * Window Manager's), an event call, the window list changing, an update
 * beginning or ending, a screenshot, a drain, or a tick at a safe point
 * (wmhold_back_end: what the window drew there into its store, the front
 * windows' pixels back, the presenters let go).  So while it draws,
 * ScrollRect and CopyBits in its port read its own pixels there; its
 * visRgn, update region and the regions the program reads are a Mac's,
 * and between swaps so is the screen.  The Window Manager draws the
 * covered part of a frame the same way (a window made inactive under a
 * dialog has its whole title bar inactive).
 *
 * The windows published (display.c) carry the stores' pixels where they
 * are covered (machine_window_kept); and a part uncovered again, which the
 * Window Manager erases and adds to the window's update region as on a
 * Mac, is shown from the store until the update is drawn (or PEND_TICKS),
 * not erased.  The program still gets its updates, as programs expect.
 *
 * Only while a rootless host shows the windows (display_rootless); with
 * the whole screen shown nothing here runs.  Everything is the host's and
 * not saved; a swap never outlives a safe point a drain stops at. */

enum { PEND_TICKS = 30 };

/* A window drawing where others cover it: the window, the area (global,
 * and a byte a pixel of its bounding box), the window's structure's box
 * then, the front windows' pixels there, the screen's form, the
 * presenters' hold begun for it and when. */
BB_HOST static struct {
    gaddr w;
    hrgn area;
    qrect box, wbox;
    uint8_t *in;
    uint32_t *saved;
    int depth;
    gaddr base;
    bool held;
    uint64_t gen;
    uint32_t ticks;
    bool frame;
} back;

/* The window in its update (BeginUpdate to EndUpdate) and what it was to
 * update (global); and which windows were seen uncovered, since the window
 * list last changed (a short cache: most drawing is into those). */
BB_HOST static gaddr upd_w;
BB_HOST static hrgn upd_rgn;
enum { NOPEN = 16 };
BB_HOST static gaddr open_w[NOPEN];

static bool back_drawing(void) { return back.w != 0; }
static uint32_t back_since(void) { return rd32(LM_Ticks) - back.ticks; }

static bool back_wanted(void)
{
    BB_HOST static int off = -1;
    if (off < 0) {
        const char *e = getenv("BLUEBOX_ROOTLESS_BACKING");
        off = e && e[0] == '0';
    }
    return !off && display_rootless();
}

static void back_forget(void)
{
    bb_host_free(back.in);
    bb_host_free(back.saved);
    hrgn_free(&back.area);
    memset(&back, 0, sizeof back);
}

static void upd_forget(void)
{
    hrgn_free(&upd_rgn);
    upd_w = 0;
}

static qrect struc_box(gaddr w)
{
    hrgn s;
    hrgn_init(&s);
    rgn_read(WindowRecord_strucRgn(w), &s);
    qrect b = hrgn_bbox(&s);
    hrgn_free(&s);
    return b;
}

/* Whether some pixel of area (global) is not in s (at left, top). */
static bool unseen_in(const store *s, const hrgn *area, int left, int top)
{
    if (!s)
        return true;
    qrect b = hrgn_bbox(area);
    for (int y = b.top; y < b.bottom; y++) {
        int n;
        const int16_t *xs = hrgn_row(area, y, &n);
        int ly = y - top;
        for (int k = 0; xs && k < n; k += 2)
            for (int x = xs[k]; x < xs[k + 1]; x++) {
                int lx = x - left;
                if (lx < 0 || ly < 0 || lx >= s->bw || ly >= s->bh || !s->ok[(size_t)ly * (size_t)s->bw + (size_t)lx])
                    return true;
            }
    }
    return false;
}

/* What of w's area (global) windows in front of it cover; false if
 * nothing (or w is not in the list, or not shown). */
static bool covered_part(gaddr w, const hrgn *area, hrgn *out)
{
    if (!wvisible(w) || !rd32(LM_GrayRgn))
        return false;
    hrgn front, s;
    hrgn_init(&front);
    hrgn_init(&s);
    bool listed = false;
    for (gaddr f = wlist(); f; f = WindowRecord_nextWindow(f)) {
        if (f == w) {
            listed = true;
            break;
        }
        if (!wvisible(f))
            continue;
        rgn_read(WindowRecord_strucRgn(f), &s);
        hrgn_op(&front, &front, &s, RGN_UNION);
    }
    bool any = listed && !hrgn_empty(&front);
    if (any) {
        rgn_read(rd32(LM_GrayRgn), &s);
        hrgn_op(out, area, &s, RGN_SECT);
        hrgn_op(out, out, &front, RGN_SECT);
        any = !hrgn_empty(out);
    }
    hrgn_free(&front);
    hrgn_free(&s);
    return any;
}

static store *store_of(gaddr w)
{
    pixdst d = screen_px();
    qrect b = struc_box(w);
    return d.depth ? store_for(w, b.right - b.left, b.bottom - b.top, d.depth, false) : NULL;
}

/* Whether port p's pixels are the screen's. */
static bool on_screen(gaddr p)
{
    pixdst d = qd_port_pixels(p);
    return mem_strip(d.base) == mem_strip(qd_screen_display_base());
}

static bool is_listed(gaddr p)
{
    for (gaddr w = wlist(); w; w = WindowRecord_nextWindow(w))
        if (w == p)
            return true;
    return false;
}

void wmhold_vis_changed(void)
{
    wmhold_back_end();
    nopen = 0;
}

bool wmhold_back_clip(gaddr port, hrgn *out)
{
    if (!port || !back_wanted())
        return false;
    /* The Window Manager drawing w's frame there (wmhold_back_frame_begin)
     * draws through its own port into the swap, not ending it. */
    bool wmgr = port == rd32(LM_WMgrPort) || port == rd32(LM_WMgrCPort);
    if (back.w == port || (back.w && back.frame && wmgr)) {
        hrgn_copy(out, &back.area);
        return true;
    }
    for (int i = 0; i < nopen; i++)
        if (open_w[i] == port) {
            if (back.w && on_screen(port))
                wmhold_back_end(); /* another port drawing on the screen */
            return false;
        }
    bool screen = on_screen(port);
    if (back.w && screen)
        wmhold_back_end();
    if (!screen || !is_listed(port))
        return false;
    hrgn c;
    hrgn_init(&c);
    rgn_read(WindowRecord_contRgn(port), &c);
    bool any = covered_part(port, &c, out);
    if (!any && nopen < NOPEN)
        open_w[nopen++] = port;
    if (any && port == upd_w) {
        /* In its update: what is to be updated, as where it shows; all of
         * it while it never drew some. */
        qrect b = struc_box(port);
        if (!unseen_in(store_of(port), out, b.left, b.top))
            hrgn_op(out, out, &upd_rgn, RGN_SECT);
        any = !hrgn_empty(out);
    }
    any = any && wmhold_back_begin(port, out);
    hrgn_free(&c);
    return any;
}

bool wmhold_update_begin(gaddr w, const hrgn *upd, hrgn *out)
{
    wmhold_back_end();
    upd_forget();
    if (!back_wanted() || !on_screen(w) || !is_listed(w))
        return false;
    upd_w = w;
    hrgn_init(&upd_rgn);
    hrgn_copy(&upd_rgn, upd);
    /* What its visRgn takes in for the update: a program that asks
     * RectInRgn of it before drawing a part draws the covered ones too. */
    hrgn c;
    hrgn_init(&c);
    rgn_read(WindowRecord_contRgn(w), &c);
    bool any = covered_part(w, &c, out);
    if (any) {
        qrect b = struc_box(w);
        if (!unseen_in(store_of(w), out, b.left, b.top))
            hrgn_op(out, out, &upd_rgn, RGN_SECT);
        any = !hrgn_empty(out);
    }
    hrgn_free(&c);
    return any;
}

bool wmhold_back_frame_area(gaddr w, const hrgn *area, bool unseen_only, hrgn *out)
{
    if (!back_wanted())
        return false;
    wmhold_back_end();
    hrgn f;
    hrgn_init(&f);
    rgn_read(WindowRecord_strucRgn(w), &f);
    hrgn_op(&f, &f, area, RGN_SECT);
    rgn_read(WindowRecord_contRgn(w), out);
    hrgn_op(&f, &f, out, RGN_DIFF);
    bool any = covered_part(w, &f, out);
    if (any && unseen_only) {
        qrect b = struc_box(w);
        any = unseen_in(store_of(w), out, b.left, b.top);
    }
    hrgn_free(&f);
    return any;
}

bool wmhold_back_content_area(gaddr w, const hrgn *area, hrgn *out)
{
    if (!back_wanted())
        return false;
    wmhold_back_end();
    hrgn c, part;
    hrgn_init(&c);
    hrgn_init(&part);
    rgn_read(WindowRecord_contRgn(w), &c);
    hrgn_op(&c, &c, area, RGN_SECT);
    bool any = covered_part(w, &c, &part);
    if (any) {
        /* Only what it never had: what it kept there is what it shows. */
        const store *s = store_of(w);
        qrect wb = struc_box(w), b = hrgn_bbox(&part);
        int16_t *runs = bb_host_malloc((size_t)(b.right - b.left + 2) * sizeof *runs);
        hrgn_rect(out, (qrect){ 0, 0, 0, 0 });
        for (int y = b.top; runs && y < b.bottom; y++) {
            int n, nr = 0;
            const int16_t *xs = hrgn_row(&part, y, &n);
            int ly = y - wb.top;
            bool in = false;
            for (int k = 0; xs && k < n; k += 2)
                for (int x = xs[k]; x <= xs[k + 1]; x++) {
                    int lx = x - wb.left;
                    bool seen = x == xs[k + 1] || (s && lx >= 0 && ly >= 0 && lx < s->bw && ly < s->bh &&
                                                   s->ok[(size_t)ly * (size_t)s->bw + (size_t)lx]);
                    if (in == seen) {
                        runs[nr++] = (int16_t)x;
                        in = !seen;
                    }
                }
            hrgn_add_runs(out, y, runs, nr);
        }
        bb_host_free(runs);
        any = !hrgn_empty(out);
    }
    hrgn_free(&c);
    hrgn_free(&part);
    return any;
}

bool wmhold_back_begin(gaddr w, const hrgn *area)
{
    wmhold_back_end();
    pixdst d = screen_px();
    if (!d.depth || !back_wanted())
        return false;
    hrgn a;
    hrgn_init(&a);
    hrgn_rect(&a, d.bounds);
    hrgn_op(&a, &a, area, RGN_SECT);
    qrect b = hrgn_bbox(&a), wb = struc_box(w);
    size_t bw = (size_t)(b.right - b.left), n = bw * (size_t)(b.bottom - b.top);
    if (hrgn_empty(&a) || !n) {
        hrgn_free(&a);
        return false;
    }
    back.in = bb_host_calloc(n, 1);
    back.saved = bb_host_malloc(n * sizeof *back.saved);
    if (!back.in || !back.saved) {
        hrgn_free(&a);
        back_forget();
        return false;
    }
    /* The presenters go on showing the screen as it is (or a hold's). */
    if (!present_hold_on()) {
        size_t len;
        uint8_t *page = screen_copy(&d, &len);
        if (page) {
            present_hold_begin(page, NULL, 0, 0, 0, 0);
            back.held = true;
            back.gen = present_hold_gen();
        }
    }
    store *st = store_for(w, wb.right - wb.left, wb.bottom - wb.top, d.depth, true);
    bool was = g_qd_drawn_watch; /* not the program drawing */
    g_qd_drawn_watch = false;
    for (int y = b.top; y < b.bottom; y++) {
        int nx;
        const int16_t *xs = hrgn_row(&a, y, &nx);
        for (int k = 0; xs && k < nx; k += 2)
            for (int x = xs[k]; x < xs[k + 1]; x++) {
                size_t i = (size_t)(y - b.top) * bw + (size_t)(x - b.left);
                back.in[i] = 1;
                back.saved[i] = get_px(&d, x, y);
                int lx = x - wb.left, ly = y - wb.top;
                size_t j = (size_t)ly * (size_t)(wb.right - wb.left) + (size_t)lx;
                bool seen = st && lx >= 0 && ly >= 0 && lx < st->bw && ly < st->bh && st->ok[j];
                put_px(&d, x, y, seen ? st->px[j] : white(d.depth));
            }
    }
    g_qd_drawn_watch = was;
    back.w = w;
    back.area = a; /* (its own now) */
    back.box = b;
    back.wbox = wb;
    back.depth = d.depth;
    back.base = d.base;
    back.ticks = rd32(LM_Ticks);
    return true;
}

bool wmhold_back_frame_begin(gaddr w, const hrgn *area)
{
    if (!wmhold_back_begin(w, area))
        return false;
    back.frame = true;
    return true;
}

void wmhold_back_end(void)
{
    if (!back.w)
        return;
    gaddr w = back.w;
    back.w = 0;
    pixdst d = screen_px();
    if (d.depth == back.depth && d.base == back.base) {
        int ww = back.wbox.right - back.wbox.left, wh = back.wbox.bottom - back.wbox.top;
        store *st = store_for(w, ww, wh, d.depth, false);
        size_t bw = (size_t)(back.box.right - back.box.left);
        bool was = g_qd_drawn_watch;
        g_qd_drawn_watch = false;
        for (int y = back.box.top; y < back.box.bottom; y++)
            for (int x = back.box.left; x < back.box.right; x++) {
                size_t i = (size_t)(y - back.box.top) * bw + (size_t)(x - back.box.left);
                if (!back.in[i] || x < d.bounds.left || y < d.bounds.top || x >= d.bounds.right || y >= d.bounds.bottom)
                    continue;
                int lx = x - back.wbox.left, ly = y - back.wbox.top;
                if (st && lx >= 0 && ly >= 0 && lx < st->bw && ly < st->bh) {
                    size_t j = (size_t)ly * (size_t)st->bw + (size_t)lx;
                    st->px[j] = get_px(&d, x, y);
                    st->ok[j] = 1;
                }
                put_px(&d, x, y, back.saved[i]);
            }
        g_qd_drawn_watch = was;
    }
    if (back.held && present_hold_gen() == back.gen)
        present_hold_end();
    back_forget();
    display_windows_changed(); /* its covered pixels published again */
}

void wmhold_back_end_of(gaddr w)
{
    if (w && back.w == w)
        wmhold_back_end();
    if (w && upd_w == w)
        upd_forget();
    for (int i = 0; i < nopen; i++)
        if (open_w[i] == w)
            open_w[i] = open_w[--nopen];
}

/* What of w was uncovered (area, global: erased and to be updated), shown
 * from its store until its update is drawn. */
void wmhold_exposed(gaddr w, const hrgn *area)
{
    pixdst d = screen_px();
    if (!back_wanted() || !d.depth || hrgn_empty(area))
        return;
    qrect wb = struc_box(w);
    store *st = store_for(w, wb.right - wb.left, wb.bottom - wb.top, d.depth, false);
    if (!st)
        return;
    if (!st->pend)
        st->pend = bb_host_calloc((size_t)st->bw * (size_t)st->bh, 1);
    if (!st->pend)
        return;
    any_pend = true;
    bool any = false;
    qrect b = hrgn_bbox(area);
    for (int y = b.top; y < b.bottom; y++) {
        int n;
        const int16_t *xs = hrgn_row(area, y, &n);
        int ly = y - wb.top;
        for (int k = 0; xs && k < n; k += 2)
            for (int x = xs[k]; x < xs[k + 1]; x++) {
                int lx = x - wb.left;
                size_t j = (size_t)ly * (size_t)st->bw + (size_t)lx;
                if (lx >= 0 && ly >= 0 && lx < st->bw && ly < st->bh && st->ok[j]) {
                    st->pend[j] = 1;
                    any = true;
                }
            }
    }
    if (any) {
        st->pend_at = rd32(LM_Ticks);
        display_windows_changed();
    }
}

static void pend_clear(store *s)
{
    if (s->pend) {
        bb_host_free(s->pend);
        s->pend = NULL;
        display_windows_changed();
    }
}

/* w's update drawn: what it uncovered shown as it is now. */
void wmhold_update_done(gaddr w)
{
    wmhold_back_end();
    if (w == upd_w)
        upd_forget();
    for (int i = 0; i < NSTORES; i++)
        if (w && stores[i].w == w)
            pend_clear(&stores[i]);
}

static void pend_poll(void)
{
    /* (At every SystemTask: the stores looked through only while one may
     * have what it uncovered waiting.) */
    if (!any_pend)
        return;
    uint32_t now = rd32(LM_Ticks);
    any_pend = false;
    for (int i = 0; i < NSTORES; i++) {
        if (stores[i].pend && now - stores[i].pend_at >= PEND_TICKS)
            pend_clear(&stores[i]);
        any_pend |= stores[i].pend != NULL;
    }
}

/* For display.c's windows: where the window w (its structure's box b, its
 * mask) is covered (2), or uncovered and waiting for its update (made 2),
 * its store's pixels as RGBA in rgba (b's size, 4 bytes a pixel; left as
 * they are where it has none).  Whether there were any. */
bool wmhold_kept_rgba(gaddr w, qrect b, uint8_t *mask, uint8_t *rgba)
{
    pixdst d = screen_px();
    int bw = b.right - b.left, bh = b.bottom - b.top;
    store *st = back_wanted() && d.depth ? store_for(w, bw, bh, d.depth, false) : NULL;
    if (!st)
        return false;
    present_state ps;
    present_screen_state(&ps);
    bool any = false;
    for (size_t i = 0, n = (size_t)bw * (size_t)bh; i < n; i++) {
        if (st->pend && st->pend[i] && mask[i] == 1)
            mask[i] = 2;
        if (mask[i] == 2 && st->ok[i]) {
            present_px_rgba(&ps, st->px[i], rgba + i * 4);
            any = true;
        }
    }
    return any;
}
