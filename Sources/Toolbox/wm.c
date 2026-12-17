/*
 * Window Manager.
 *
 * Windows are kept front to back in WindowList.  Structure and content
 * regions are global; visRgn is recomputed for every window whenever the
 * arrangement changes.  Frames are drawn by the window's WDEF (ours are
 * native, reached through 68k stubs in the System file) into the Window
 * Manager port; exposed content is added to updateRgn for update events.
 */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "qd_internal.h"
#include "carbon_hi.h"
#include "hw68k.h"
#include "machine.h"
#include "present.h"
#include "tb_internal.h"
#include "thme.h"

enum { wDraw = 0, wHit, wCalcRgns, wNew, wDispose, wGrow, wDrawGIcon };
enum { wNoHit = 0, wInContent, wInDrag, wInGrow, wInGoAway, wInZoomIn, wInZoomOut, wInCollapseBox = 9 };
enum { inDesk = 0, inMenuBar, inSysWindow, inContent, inDrag, inGrow, inGoAway, inZoomIn, inZoomOut };
enum { userKind = 8, dialogKind = 2 };
enum { patCopy = 8, patXor = 10 };

#define IN_FRONT 0xFFFFFFFFu
#define TITLE_HEIGHT 18

/* Variation codes, keyed by window (32-bit mode keeps them out of the handle). */
static struct {
    gaddr w;
    int16_t var;
} varcodes[256];

static int16_t varcode(gaddr w)
{
    for (int i = 0; i < 256; i++)
        if (varcodes[i].w == w)
            return varcodes[i].var;
    return 0;
}

static void set_varcode(gaddr w, int16_t v)
{
    for (int i = 0; i < 256; i++)
        if (varcodes[i].w == w || varcodes[i].w == 0) {
            varcodes[i].w = w;
            varcodes[i].var = v;
            return;
        }
}

static void set_collapsed(gaddr w, bool on);
static void forget_properties(gaddr w);

static void forget_varcode(gaddr w)
{
    set_collapsed(w, false);
    forget_properties(w);
    carbonwm_forget(w);
    carbonwg_forget(w);
    for (int i = 0; i < 256; i++)
        if (varcodes[i].w == w)
            varcodes[i].w = 0;
}

static gaddr wlist(void) { return rd32(LM_WindowList); }
static gaddr wmgr_port(void) { return rd32(LM_WMgrPort); }
static bool wvisible(gaddr w) { return WindowRecord_visible(w) != 0; }
static bool reveal_for(gaddr w); /* the smooth-reveal hold for an ordinary window (below) */

/* Global offset of a window port: local = global + (dh, dv). */
/* Collapsed windows (WindowShade, Mac OS 8's collapse box): only their
 * title bar shows; the definition lays them out with no content. */
static gaddr collapsed[64];
static int ncollapsed;

static bool is_collapsed(gaddr w)
{
    for (int i = 0; i < ncollapsed; i++)
        if (collapsed[i] == w)
            return true;
    return false;
}

static void set_collapsed(gaddr w, bool on)
{
    for (int i = 0; i < ncollapsed; i++)
        if (collapsed[i] == w) {
            if (!on)
                collapsed[i] = collapsed[--ncollapsed];
            return;
        }
    if (on && ncollapsed < 64)
        collapsed[ncollapsed++] = w;
}

/* Floating windows hidden together by HideFloatingWindows. */
static bool floats_hidden;
static gaddr hidden_floats[32];
static int nhidden_floats;

void wdef0_native(cpu68k *c, uint16_t tw);
void wdef124_native(cpu68k *c, uint16_t tw);

/* Which of our definitions draws the window: 0, 124, or -1 for the
 * application's own (which knows nothing of collapsing). */
static int our_wdef(gaddr w)
{
    gaddr h = WindowRecord_windowDefProc(w);
    if (!h || !rd32(h) || rd16(rd32(h)) != CPU_NATIVE_OP)
        return -1;
    native_fn fn = native_fn_at(rd16(rd32(h) + 2));
    return fn == wdef0_native ? 0 : fn == wdef124_native ? 124 : -1;
}

static bool is_floating(gaddr w) { return our_wdef(w) == 124; }

/* A theme sound's kind for a window: 'w' a document's, 'u' a utility
 * (floating) window's, 'd' a dialog's, 'a' an alert's, then the event
 * ('opn', 'cls'; a dialog or alert closes with 'dlgc' and 'altc'). */
static const char *window_sound(gaddr w, const char *what)
{
    static char kind[5];
    int var = varcode(w), def = our_wdef(w);
    char c = def == 124 ? 'u' : def == 0 && var == 3 ? 'a' : def == 0 && (var == 1 || var == 5) ? 'd' : 'w';
    if (!strcmp(what, "cls") && (c == 'd' || c == 'a'))
        snprintf(kind, sizeof kind, "%s", c == 'd' ? "dlgc" : "altc");
    else
        snprintf(kind, sizeof kind, "%c%s", c, what);
    return kind;
}

/* After InitFloatingWindows (Mac OS 8.5), the Window Manager keeps the
 * floating windows (WDEF 124's) in front of the others, all of them
 * highlighted, and the front document window the active one. */
static bool float_layer;

/* Floating windows deactivated (WindowsLib's DeactivateFloatingWindows,
 * as the System did when the program went to the back): unhighlighted
 * until activated again. */
static bool floats_inactive;

static void port_offset(gaddr w, int *dh, int *dv)
{
    pixdst d = qd_port_pixels(w);
    *dh = d.bounds.left;
    *dv = d.bounds.top;
}

/* Content rectangle in global coordinates. */
static qrect global_content(gaddr w)
{
    qrect r = qrect_get(w + GrafPort_portRect_off);
    int dh, dv;
    port_offset(w, &dh, &dv);
    return (qrect){ (int16_t)(r.top - dv), (int16_t)(r.left - dh), (int16_t)(r.bottom - dv), (int16_t)(r.right - dh) };
}

/* For window groups (carbon_wgroup.c). */
qrect wm_global_content(gaddr w) { return global_content(w); }

/* ---------------------------------------------------------------------- */
/* Calling window definition procedures */

static int32_t call_wdef(gaddr w, int16_t msg, int32_t param)
{
    /* A nil window is none: its "defproc" would be low memory's bytes at
     * $8E, a ROM vector's halves.  In a 32-bit run those name nothing and
     * read as nil; in a 24-bit one they reach into the application zone,
     * and DrawGrowIcon(nil) ran its header as code (ScanPaint, MacroPaint
     * and Megalomania call it with no window open; QIF Convert, Shanghai
     * II and TypingHelper dispose of a nil dialog, Stratego moves one). */
    if (!w)
        return 0;
    gaddr h = WindowRecord_windowDefProc(w);
    if (!h || !rd32(h))
        return 0;
    cpu68k *c = g_cpu;
    gaddr sp0 = c->a[7];
    cpu_push32(c, 0);              /* result */
    cpu_push16(c, (uint16_t)varcode(w));
    cpu_push32(c, w);
    cpu_push16(c, (uint16_t)msg);
    cpu_push32(c, (uint32_t)param);
    tb_HLock(h);
    /* A WDEF written for black-and-white ports finds the window's place on
     * the screen in portBits.bounds; in a colour window those bytes are the
     * grafVars handle.  While it works out the regions they hold the
     * PixMap's bounds' top left instead, which made Total Distortion's
     * stage (Director 4, FinderHider WDEF) visible on a Power Mac and here
     * left its content region thirty thousand pixels off the screen. */
    gaddr gv_at = w + CGrafPort_grafVars_off;
    uint32_t grafvars = rd32(gv_at);
    gaddr pmh = rd32(w + CGrafPort_portPixMap_off);
    bool stand_in = msg == wCalcRgns && qd_port_is_color(w) && pmh && rd32(pmh);
    if (stand_in)
        wr32(gv_at, rd32(rd32(pmh) + PixMap_bounds_off));
    guest_call_defproc(rd32(h));
    if (stand_in)
        wr32(gv_at, grafvars);
    tb_HUnlock(h);
    return (int32_t)guest_result(sp0, 4);
}

/* Whether a window definition is one of ours (a stub that calls native
 * code) and not the program's. */
static bool is_native_wdef(gaddr h)
{
    return !h || !rd32(h) || rd16(rd32(h)) == 0x71FF;
}

/* ---------------------------------------------------------------------- */
/* The standard WDEF (document windows and dialog boxes) */

static void set_rect(gaddr r, int top, int left, int bottom, int right)
{
    qrect_put(r, (qrect){ (int16_t)top, (int16_t)left, (int16_t)bottom, (int16_t)right });
}

static bool is_dialog_variant(int var) { return var == 1 || var == 2 || var == 3; }
static bool has_zoom(int var) { return var == 8 || var == 12; }
static bool has_grow(int var) { return var == 0 || var == 8; }

/* Zoom states: as the standard WDEF did, a document window's dataHandle
 * holds a WStateData, userState then stdState (global content
 * rectangles), made at wNew; programs read and set them (Shards opens its
 * puzzle window at another window's userState), for a window without a
 * zoom box too (iPoker sets its no-grow game window's, through a pointer
 * it checks with a trap). */
static bool has_state(int var) { return (var & 3) == 0; }
static gaddr zoom_state(gaddr w)
{
    gaddr h = WindowRecord_dataHandle(w);
    return h && rd32(h) && tb_GetHandleSize(h) >= 16 ? h : 0;
}

/* The standard state: the screen below the menu bar, room left for the
 * title bar, inset a little. */
static qrect std_state(void)
{
    int16_t top = (int16_t)(rd16(LM_MBarHeight) + TITLE_HEIGHT + 4);
    return (qrect){ top, 4, (int16_t)(g_screen_height - 6), (int16_t)(g_screen_width - 6) };
}

static void wdef_new(gaddr w, int var)
{
    if (!has_state(var) || WindowRecord_dataHandle(w))
        return;
    gaddr h = tb_NewHandle(16, false, true);
    if (!h)
        return;
    qrect_put(rd32(h), global_content(w));
    qrect_put(rd32(h) + 8, std_state());
    WindowRecord_set_dataHandle(w, h);
}

static void wdef_dispose(gaddr w, int var)
{
    if (has_state(var) && WindowRecord_dataHandle(w)) {
        tb_DisposeHandle(WindowRecord_dataHandle(w));
        WindowRecord_set_dataHandle(w, 0);
    }
}

static bool rect_eq(qrect a, qrect b)
{
    return a.top == b.top && a.left == b.left && a.bottom == b.bottom && a.right == b.right;
}

/* The zoom box's part: zoom in from the standard state, out otherwise. */
static int zoom_hit(gaddr w)
{
    gaddr z = zoom_state(w);
    return z && rect_eq(global_content(w), qrect_get(rd32(z) + 8)) ? wInZoomIn : wInZoomOut;
}

/* The native appearance: document windows' frames are the host's, until
 * the Mac's whole screen is shown in one window (machine_drop_native_frames):
 * then the Window Manager draws them again. */
static bool frames_dropped;
static volatile bool drop_frames_asked;

static bool native_frame(int var)
{
    return g_appearance == MACHINE_APPEARANCE_NATIVE && !frames_dropped && (var == 0 || var == 4 || var == 8 || var == 12);
}

void ev_wake(void);

void machine_drop_native_frames(void)
{
    if (g_appearance != MACHINE_APPEARANCE_NATIVE || frames_dropped)
        return;
    drop_frames_asked = true;
    ev_wake();
}

/* ---- Actions from the host's window frames ---- */

BB_HOST static pthread_mutex_t action_lock = PTHREAD_MUTEX_INITIALIZER;
static struct {
    gaddr w;
    int action, a, b;
    bool waiting;  /* posted; the next FindWindow takes it */
    bool taken;    /* FindWindow reported it; the Track/Drag/Grow call completes it */
} pending;

/* Where the last action's click is (global), and how often a program has
 * asked FindWindow there again (take_action) or whether the button is
 * still down (wm_action_held) since it was posted. */
BB_HOST static uint32_t action_where;
BB_HOST static int action_finds, action_asks;

void ev_post_click_at(int x, int y);

void machine_window_action(uint32_t id, int action, int a, int b, int x, int y)
{
    pthread_mutex_lock(&action_lock);
    action_where = (uint32_t)make_pt((int16_t)y, (int16_t)x);
    action_finds = action_asks = 0;
    pending.w = id;
    pending.action = action;
    pending.a = a;
    pending.b = b;
    pending.waiting = true;
    pending.taken = false;
    pthread_mutex_unlock(&action_lock);
    if (getenv("BLUEBOX_DEBUG_HOST"))
        fprintf(stderr, "window action %d on %08X (%d, %d) click %d,%d\n", action, id, a, b, x, y);
    ev_post_click_at(x, y);
}

/* If a host action is pending for FindWindow, its part (else 0).  Asked
 * again at its click before the action is completed, the same part: a
 * program may call FindWindow more than once for a click (BBEdit Lite 4.6
 * three times, the last deciding), and the click is in the content of a
 * window the host frames. */
static int16_t take_action(gaddr wpp, uint32_t p)
{
    pthread_mutex_lock(&action_lock);
    int16_t part = 0;
    bool again = !pending.waiting && pending.taken && p == action_where && action_finds < 8;
    if (again)
        action_finds++;
    if (pending.waiting || again) {
        pending.waiting = false;
        pending.taken = true;
        wr32(wpp, pending.w);
        switch (pending.action) {
        case MACHINE_ACTION_CLOSE: part = 6; break;   /* inGoAway */
        case MACHINE_ACTION_ZOOM: part = zoom_hit(pending.w) == wInZoomIn ? 7 : 8; break; /* inZoomIn, inZoomOut */
        case MACHINE_ACTION_MOVE: part = 4; break;    /* inDrag */
        case MACHINE_ACTION_RESIZE: part = 5; break;  /* inGrow */
        default: pending.taken = false; break;
        }
        /* A desk accessory's window is the system's, whatever part: the
         * program passes the click to SystemClick, which asks
         * wm_window_hit for the part and closes, drags or passes it on. */
        if (part && pending.w && WindowRecord_windowKind(pending.w) < 0)
            part = inSysWindow;
    }
    pthread_mutex_unlock(&action_lock);
    return part;
}

/* The window part a host close or move taken by FindWindow stands for,
 * for SystemClick, whose TrackGoAway and DragWindow complete it (0 if
 * none is pending for this window).  A zoom or resize goes on to the desk
 * accessory as the click it is, for its own TrackBox or GrowWindow. */
static int32_t action_hit(gaddr w)
{
    pthread_mutex_lock(&action_lock);
    int32_t hit = 0;
    if (pending.taken && pending.w == w)
        hit = pending.action == MACHINE_ACTION_CLOSE ? wInGoAway : pending.action == MACHINE_ACTION_MOVE ? wInDrag : 0;
    pthread_mutex_unlock(&action_lock);
    return hit;
}

/* A host move or resize FindWindow took and the Drag or Grow call has not
 * yet completed: the click posted for it stands for a press held there, as
 * a person's drag is, so a program that asks WaitMouseUp or StillDown
 * before dragging drags (BBEdit Lite 4.6: a mere click selects); a few
 * times only, for one that never does. */
bool wm_action_held(void)
{
    pthread_mutex_lock(&action_lock);
    bool held = pending.taken && (pending.action == MACHINE_ACTION_MOVE || pending.action == MACHINE_ACTION_RESIZE) &&
                action_asks < 4;
    if (held)
        action_asks++;
    pthread_mutex_unlock(&action_lock);
    return held;
}

/* The pending action for this window and kind, consumed; false if none. */
static bool complete_action(gaddr w, int action, int *a, int *b)
{
    pthread_mutex_lock(&action_lock);
    bool ok = pending.taken && pending.w == w && pending.action == action;
    if (ok) {
        pending.taken = false;
        if (a)
            *a = pending.a;
        if (b)
            *b = pending.b;
    }
    pthread_mutex_unlock(&action_lock);
    return ok;
}

/* A window the program put where it is for good: one of our frames with
 * no title bar to drag it by (dBoxProc, plainDBox, altDBoxProc), not a
 * desk accessory's and not a dialog's modal frame (a modal dialog or an
 * alert, which goes away).  Several at once are a layout of the program's
 * (Brickles' field and score boxes), which a rootless host that cannot
 * place its windows (Wayland) shows on the whole screen instead
 * (machine_windows_together). */
static bool placed_window(gaddr w, int var)
{
    if (our_wdef(w) != 0 || var < 1 || var > 3)
        return false;
    int16_t kind = (int16_t)WindowRecord_windowKind(w);
    return kind >= 0 && !(kind == dialogKind && var != 2);
}

/* A modal dialog, an alert, a floating window (its class): kept in front
 * of the window behind it by a rootless host; MACHINE_WINDOW_MODAL too
 * for the modal ones. */
static uint8_t kept_in_front(gaddr w);

/* Snapshot flags for the host. */
uint8_t wm_window_flags(gaddr w)
{
    int var = varcode(w);
    if (!native_frame(var))
        return (placed_window(w, var) ? MACHINE_WINDOW_PLACED : 0) | kept_in_front(w);
    uint8_t f = MACHINE_WINDOW_NATIVE | kept_in_front(w);
    if (WindowRecord_goAwayFlag(w))
        f |= MACHINE_WINDOW_CLOSE;
    if (has_zoom(var))
        f |= MACHINE_WINDOW_ZOOM;
    if (has_grow(var))
        f |= MACHINE_WINDOW_GROW;
    return f;
}

/* The parts a window's frame has, whoever draws it (MACHINE_WINDOW_CLOSE,
 * _ZOOM and _GROW; none for a program's own definition, whose parts only
 * it knows): for a host that resizes a window from its own frame. */
uint8_t wm_window_parts(gaddr w)
{
    if (our_wdef(w) != 0)
        return 0;
    int var = varcode(w);
    uint8_t f = 0;
    if (WindowRecord_goAwayFlag(w))
        f |= MACHINE_WINDOW_CLOSE;
    if (has_zoom(var))
        f |= MACHINE_WINDOW_ZOOM;
    if (has_grow(var))
        f |= MACHINE_WINDOW_GROW;
    return f;
}

static void title_rect(qrect c, qrect *t) { *t = (qrect){ (int16_t)(c.top - TITLE_HEIGHT), c.left, (int16_t)(c.top - 1), c.right }; }

/* A collapsed document window: no content, the title bar's bottom edge
 * where the content's top was (the theme's samples take a zero height). */
static bool doc_variant(int var) { return var == 0 || var == 4 || var == 8 || var == 12; }

static bool collapse_content(gaddr w, int var, qrect *c, qrect *ct)
{
    *ct = *c;
    if (!is_collapsed(w) || !doc_variant(var) || native_frame(var))
        return false;
    c->bottom = (int16_t)(c->top - 1);
    ct->bottom = ct->top;
    return true;
}

static void wdef_calc(gaddr w, int var)
{
    qrect c = global_content(w), ct;
    bool coll = collapse_content(w, var, &c, &ct);
    hrgn s, k;
    hrgn_init(&s);
    hrgn_init(&k);
    if (!coll)
        hrgn_rect(&k, c);
    if (native_frame(var)) {
        hrgn_rect(&s, c); /* the host draws the frame */
    } else if (theme_window_region(w, coll ? var | 0x200 : var, ct, &s)) {
        /* the theme's frame shape */
    } else if (var == 1) { /* dBoxProc: 8-pixel border */
        hrgn_rect(&s, (qrect){ (int16_t)(c.top - 8), (int16_t)(c.left - 8), (int16_t)(c.bottom + 8), (int16_t)(c.right + 8) });
    } else if (var == 2) { /* plainDBox */
        hrgn_rect(&s, (qrect){ (int16_t)(c.top - 1), (int16_t)(c.left - 1), (int16_t)(c.bottom + 1), (int16_t)(c.right + 1) });
    } else if (var == 3) { /* altDBoxProc: frame plus 2-pixel shadow */
        hrgn_rect(&s, (qrect){ (int16_t)(c.top - 1), (int16_t)(c.left - 1), (int16_t)(c.bottom + 3), (int16_t)(c.right + 3) });
    } else { /* documents: frame, title bar, 1-pixel shadow */
        hrgn_rect(&s, (qrect){ (int16_t)(c.top - TITLE_HEIGHT - 1), (int16_t)(c.left - 1), (int16_t)(c.bottom + 2),
                               (int16_t)(c.right + 2) });
    }
    rgn_write(WindowRecord_strucRgn(w), &s);
    rgn_write(WindowRecord_contRgn(w), &k);
    hrgn_free(&s);
    hrgn_free(&k);
}

/* Draw the title text centred in the title bar of the current port. */
static void draw_title(gaddr w, qrect t, bool clear_behind, bool zoom)
{
    gaddr th = WindowRecord_titleHandle(w);
    if (!th || !rd32(th))
        return;
    gaddr port = qd_port();
    GrafPort_set_txFont(port, 0);
    GrafPort_set_txSize(port, 12);
    GrafPort_set_txFace(port, 0);
    GrafPort_set_txMode(port, 1);
    gaddr s = rd32(th);
    int n = rd8(s);
    if (n == 0)
        return; /* untitled: the stripes go all the way across */
    uint8_t buf[256];
    gget(buf, s + 1, (uint32_t)n);
    int tw = qd_text_width(port, buf, n);
    int avail = t.right - t.left - 64;
    int x = t.left + (t.right - t.left - tw) / 2;
    if (tw > avail) {
        /* too long to sit between the boxes (System 7.5's Calculator, 104
         * wide): moved clear of the close box, and if it still does not
         * fit, cut short with an ellipsis, so the stripes never cross it */
        int lo = t.left + 27, hi = t.right - (zoom ? 27 : 7);
        if (hi - lo < tw && hi > lo) {
            int ell = qd_text_width(port, (const uint8_t *)"\xC9", 1);
            while (n > 0 && qd_text_width(port, buf, n) + ell > hi - lo)
                n--;
            buf[n++] = 0xC9;
            tw = qd_text_width(port, buf, n);
        }
        if (x < lo)
            x = lo;
        if (x + tw > hi)
            x = hi - tw;
    }
    if (clear_behind) {
        gaddr r = mm_scratch_ptr(8, false);
        set_rect(r, t.top + 1, x - 6, t.bottom, x + tw + 6);
        tb_EraseRect(r);
        tb_DisposePtr(r);
    }
    gaddr text = mm_scratch_ptr((uint32_t)n, false);
    gput(text, buf, (uint32_t)n);
    tb_MoveTo((int16_t)x, (int16_t)(t.top + 13));
    tb_DrawText(text, 0, (int16_t)n);
    tb_DisposePtr(text);
}

static void wdef_draw(gaddr w, int var, int32_t param)
{
    if (!wvisible(w))
        return;
    qrect c = global_content(w), ct;
    bool coll = collapse_content(w, var, &c, &ct);
    bool hilited = WindowRecord_hilited(w) != 0;
    if (native_frame(var) ||
        theme_draw_window(w, coll ? var | 0x200 : var, ct, hilited, WindowRecord_goAwayFlag(w) != 0, has_zoom(var),
                          param))
        return;
    gaddr r = mm_scratch_ptr(8, false);
    tb_PenNormal();
    if (is_dialog_variant(var)) {
        if (var == 1) {
            set_rect(r, c.top - 8, c.left - 8, c.bottom + 8, c.right + 8);
            tb_FrameRect(r);
            /* The frame's inside, not the content (which is the window's,
             * in its own background: a theme dialog's grey). */
            set_rect(r, c.top - 7, c.left - 7, c.top, c.right + 7);
            tb_EraseRect(r);
            set_rect(r, c.bottom, c.left - 7, c.bottom + 7, c.right + 7);
            tb_EraseRect(r);
            set_rect(r, c.top, c.left - 7, c.bottom, c.left);
            tb_EraseRect(r);
            set_rect(r, c.top, c.right, c.bottom, c.right + 7);
            tb_EraseRect(r);
            set_rect(r, c.top - 4, c.left - 4, c.bottom + 4, c.right + 4);
            tb_PenSize(2, 2);
            tb_FrameRect(r);
            tb_PenNormal();
        } else {
            set_rect(r, c.top - 1, c.left - 1, c.bottom + 1, c.right + 1);
            tb_FrameRect(r);
            if (var == 3) {
                set_rect(r, c.bottom + 1, c.left + 1, c.bottom + 3, c.right + 3);
                tb_PaintRect(r);
                set_rect(r, c.top + 1, c.right + 1, c.bottom + 3, c.right + 3);
                tb_PaintRect(r);
            }
        }
        tb_DisposePtr(r);
        theme_decorate_window(w, var, c, hilited, false, false);
        return;
    }
    qrect t;
    title_rect(c, &t);
    if ((param == wInGoAway || param == wInZoomIn || param == wInZoomOut) &&
        theme_press_box(w, false, param == wInGoAway ? 1 : 2, param == wInGoAway ? c.left + 7 : c.right - 21,
                        c.top - TITLE_HEIGHT + 2)) {
        tb_DisposePtr(r); /* a Kaleidoscope scheme's pressed box */
        return;
    }
    if (param == wInGoAway || param == wInZoomIn || param == wInZoomOut) {
        /* Toggle a pressed box: System 7 draws a starburst inside it, here
         * in XOR so a second call restores the box. */
        int left = param == wInGoAway ? t.left + 9 : t.right - 19;
        int top = t.top + 4;
        tb_PenMode(patXor);
        static const int spokes[8][4] = {
            { 0, 0, 2, 2 }, { 4, 0, 4, 2 }, { 8, 0, 6, 2 }, { 0, 4, 2, 4 },
            { 8, 4, 6, 4 }, { 0, 8, 2, 6 }, { 4, 8, 4, 6 }, { 8, 8, 6, 6 },
        };
        for (int i = 0; i < 8; i++) {
            tb_MoveTo((int16_t)(left + spokes[i][0]), (int16_t)(top + spokes[i][1]));
            tb_LineTo((int16_t)(left + spokes[i][2]), (int16_t)(top + spokes[i][3]));
        }
        tb_PenNormal();
        tb_DisposePtr(r);
        return;
    }
    /* Frame, title bar separator and shadow. */
    set_rect(r, c.top - TITLE_HEIGHT - 1, c.left - 1, c.bottom + 1, c.right + 1);
    tb_FrameRect(r);
    set_rect(r, t.top, t.left, t.bottom, t.right);
    tb_EraseRect(r);
    tb_MoveTo(c.left, (int16_t)(c.top - 1));
    tb_LineTo((int16_t)(c.right - 1), (int16_t)(c.top - 1));
    tb_MoveTo((int16_t)(c.right + 1), (int16_t)(c.top - TITLE_HEIGHT));
    tb_LineTo((int16_t)(c.right + 1), (int16_t)(c.bottom + 1));
    tb_LineTo((int16_t)(c.left - TITLE_HEIGHT + TITLE_HEIGHT), (int16_t)(c.bottom + 1));
    if (hilited) {
        /* Racing stripes. */
        for (int y = t.top + 3; y <= t.top + 13; y += 2) {
            tb_MoveTo((int16_t)(t.left + 1), (int16_t)y);
            tb_LineTo((int16_t)(t.right - 2), (int16_t)y);
        }
        if (WindowRecord_goAwayFlag(w)) {
            set_rect(r, t.top + 2, t.left + 7, t.top + 15, t.left + 20);
            tb_EraseRect(r);
            set_rect(r, t.top + 3, t.left + 8, t.top + 14, t.left + 19);
            tb_FrameRect(r);
        }
        if (has_zoom(var)) {
            set_rect(r, t.top + 2, t.right - 21, t.top + 15, t.right - 8);
            tb_EraseRect(r);
            set_rect(r, t.top + 3, t.right - 20, t.top + 14, t.right - 9);
            tb_FrameRect(r);
            set_rect(r, t.top + 3, t.right - 20, t.top + 9, t.right - 13);
            tb_FrameRect(r);
        }
    }
    draw_title(w, t, hilited, has_zoom(var));
    tb_DisposePtr(r);
    theme_decorate_window(w, var, c, hilited, WindowRecord_goAwayFlag(w) != 0, has_zoom(var));
}

static int32_t wdef_hit(gaddr w, int var, uint32_t pt)
{
    qrect c = global_content(w), ct;
    bool coll = collapse_content(w, var, &c, &ct);
    int h = pt_h(pt), v = pt_v(pt);
    if (h >= c.left && h < c.right && v >= c.top && v < c.bottom) {
        if (has_grow(var) && WindowRecord_hilited(w) && h >= c.right - 15 && v >= c.bottom - 15)
            return wInGrow;
        return wInContent;
    }
    int part = theme_active() ? theme_window_hit(w, coll ? var | 0x200 : var, ct, h, v) : -1;
    if (part >= 0) {
        bool hil = WindowRecord_hilited(w) != 0;
        if (part == 1 && hil && WindowRecord_goAwayFlag(w))
            return wInGoAway;
        if (part == 2 && hil && has_zoom(var))
            return zoom_hit(w);
        if (part == 3 && doc_variant(var))
            return wInCollapseBox;
        if (part == 0)
            return wNoHit;
        return is_dialog_variant(var) ? wNoHit : wInDrag; /* the frame drags documents and movable dialogs */
    }
    if (is_dialog_variant(var))
        return wNoHit;
    qrect t;
    title_rect(c, &t);
    if (v >= t.top - 1 && v < c.top && h >= c.left - 1 && h <= c.right) {
        if (WindowRecord_hilited(w)) {
            if (WindowRecord_goAwayFlag(w) && h >= t.left + 8 && h < t.left + 19 && v >= t.top + 3 && v < t.top + 14)
                return wInGoAway;
            if (has_zoom(var) && h >= t.right - 20 && h < t.right - 9 && v >= t.top + 3 && v < t.top + 14)
                return zoom_hit(w);
        }
        return wInDrag;
    }
    return wNoHit;
}

static bool own_content_color(gaddr w, gaddr rgb);

/* Erase r in the window's content colour (white unless its colour table
 * has another), not the background the program left in the port. */
static void erase_in_content(gaddr w, qrect r)
{
    hrgn g;
    hrgn_init(&g);
    hrgn_rect(&g, r);
    if (qd_port_is_color(w)) {
        gaddr c = mm_scratch_ptr(12, false), saved = c + 6;
        if (!own_content_color(w, c))
            memset(gptr(c), 0xFF, 6);
        tb_GetBackColor(saved);
        tb_RGBBackColor(c);
        qd_fill_region(w, &g, qd_pat_white, patCopy);
        tb_RGBBackColor(saved);
        tb_DisposePtr(c);
    } else {
        int32_t saved = GrafPort_bkColor(w);
        GrafPort_set_bkColor(w, 30); /* whiteColor */
        qd_fill_region(w, &g, qd_pat_white, patCopy);
        GrafPort_set_bkColor(w, saved);
    }
    hrgn_free(&g);
}

static void wdef_grow_icon(gaddr w, int var, bool small)
{
    if (!has_grow(var) || !wvisible(w) || is_collapsed(w))
        return;
    qrect c = qrect_get(w + GrafPort_portRect_off);
    if (native_frame(var) || theme_draw_grow(c, WindowRecord_hilited(w) != 0, small))
        return;
    /* In black with a normal pen on the content colour, whatever the
     * program left the port's in, and those put back after, as the WDEF's
     * own drawing does (Greg's Browser calls DrawGrowIcon with its grey
     * theme pen still set; My Workspace and Stink! with a grey or blue
     * background). */
    gaddr r = mm_scratch_ptr(8 + PenState_SIZEOF + 6, false);
    gaddr pen = r + 8, fore = pen + PenState_SIZEOF;
    tb_GetPenState(pen);
    tb_GetForeColor(fore);
    tb_PenNormal();
    tb_ForeColor(33); /* blackColor */
    /* The lines 15 in from the right and the bottom, where the standard
     * scroll bars' edges are (right - 15 to right + 1, top - 1 to
     * bottom - 14): drawn one further in, the box's erasing took the last
     * row of a scroll bar drawn before it (INTERFAZED READ ME). */
    tb_MoveTo((int16_t)(c.right - 15), c.top);
    tb_LineTo((int16_t)(c.right - 15), (int16_t)(c.bottom - 1));
    tb_MoveTo(c.left, (int16_t)(c.bottom - 15));
    tb_LineTo((int16_t)(c.right - 1), (int16_t)(c.bottom - 15));
    erase_in_content(w, (qrect){ (int16_t)(c.bottom - 14), (int16_t)(c.right - 14), c.bottom, c.right });
    if (WindowRecord_hilited(w)) {
        set_rect(r, c.bottom - 12, c.right - 12, c.bottom - 3, c.right - 3);
        tb_FrameRect(r);
        erase_in_content(w, (qrect){ (int16_t)(c.bottom - 12), (int16_t)(c.right - 12), (int16_t)(c.bottom - 6),
                                     (int16_t)(c.right - 6) });
        set_rect(r, c.bottom - 12, c.right - 12, c.bottom - 6, c.right - 6);
        tb_FrameRect(r);
    }
    tb_RGBForeColor(fore);
    tb_SetPenState(pen);
    tb_DisposePtr(r);
}

/* WDEF 0: Pascal FUNCTION (varCode, theWindow, message, param): LONGINT. */
void wdef0_native(cpu68k *c, uint16_t tw)
{
    uint32_t ret = cpu_pop32(c);
    int32_t param = (int32_t)cpu_pop32(c);
    int16_t msg = (int16_t)cpu_pop16(c);
    gaddr w = cpu_pop32(c);
    int16_t var = (int16_t)cpu_pop16(c);
    int32_t result = 0;
    switch (msg) {
    case wDraw: wdef_draw(w, var, param); break;
    case wHit: result = wdef_hit(w, var, (uint32_t)param); break;
    case wCalcRgns: wdef_calc(w, var); break;
    case wNew: wdef_new(w, var); break;
    case wDispose: wdef_dispose(w, var); break;
    case wDrawGIcon: wdef_grow_icon(w, var, false); break;
    default: break;
    }
    wr32(c->a[7], (uint32_t)result);
    cpu_push32(c, ret);
}

/* ---------------------------------------------------------------------- */
/* WDEF 124: floating windows (procIDs 1985 to 1999), as in Mac OS 8: a
 * narrow title bar on top, or on the left (variant bit 8), with a close
 * box, and a zoom box (bit 4) and grow box (bit 2) when asked for.  The
 * theme's floating samples draw them when a scheme is in use (variant
 * 0x100 | var there). */

#define FLOAT_BAR 11

static bool float_side(int var) { return (var & 8) != 0; }
static bool float_zoom(int var) { return (var & 4) != 0; }
static bool float_grow(int var) { return (var & 2) != 0; }

/* The title bar, in global coordinates. */
static qrect float_bar(qrect c, int var)
{
    if (float_side(var))
        return (qrect){ (int16_t)(c.top - 1), (int16_t)(c.left - FLOAT_BAR - 1), (int16_t)(c.bottom + 1),
                        (int16_t)(c.left - 1) };
    return (qrect){ (int16_t)(c.top - FLOAT_BAR - 1), (int16_t)(c.left - 1), (int16_t)(c.top - 1),
                    (int16_t)(c.right + 1) };
}

/* The close (first) and zoom (second) boxes: 7 pixels square, at the start
 * and the end of the title bar. */
static qrect float_box(qrect bar, int var, bool zoom)
{
    if (float_side(var)) {
        int v = zoom ? bar.bottom - 10 : bar.top + 3;
        return (qrect){ (int16_t)v, (int16_t)(bar.left + 3), (int16_t)(v + 7), (int16_t)(bar.left + 10) };
    }
    int h = zoom ? bar.right - 10 : bar.left + 3;
    return (qrect){ (int16_t)(bar.top + 3), (int16_t)h, (int16_t)(bar.top + 10), (int16_t)(h + 7) };
}

/* A collapsed floating window keeps only its title bar: no content height,
 * or for a side title no content width. */
static int float_collapse(gaddr w, int var, qrect *c, qrect *ct)
{
    *ct = *c;
    if (!is_collapsed(w))
        return 0x100 | var;
    if (float_side(var)) {
        c->right = (int16_t)(c->left - 1);
        ct->right = ct->left;
    } else {
        c->bottom = (int16_t)(c->top - 1);
        ct->bottom = ct->top;
    }
    return 0x300 | var;
}

static void wdef124_calc(gaddr w, int var)
{
    qrect c = global_content(w), ct;
    int tvar = float_collapse(w, var, &c, &ct);
    hrgn s, k;
    hrgn_init(&s);
    hrgn_init(&k);
    if (!is_collapsed(w))
        hrgn_rect(&k, c);
    if (!theme_window_region(w, tvar, ct, &s)) {
        qrect b = float_bar(c, var);
        /* Frame and title bar, and a one-pixel shadow. */
        qrect f = { (int16_t)(float_side(var) ? c.top - 1 : b.top), (int16_t)(float_side(var) ? b.left : c.left - 1),
                    (int16_t)(c.bottom + 2), (int16_t)(c.right + 2) };
        hrgn_rect(&s, f);
    }
    rgn_write(WindowRecord_strucRgn(w), &s);
    rgn_write(WindowRecord_contRgn(w), &k);
    hrgn_free(&s);
    hrgn_free(&k);
}

static void float_title_text(gaddr w, qrect bar)
{
    gaddr th = WindowRecord_titleHandle(w);
    if (!th || !rd32(th) || !rd8(rd32(th)))
        return;
    gaddr port = qd_port();
    GrafPort_set_txFont(port, 3); /* Geneva 9, as Mac OS 8's floating windows */
    GrafPort_set_txSize(port, 9);
    GrafPort_set_txFace(port, 0);
    GrafPort_set_txMode(port, 1);
    gaddr s = rd32(th);
    int n = rd8(s);
    if (n == 0)
        return; /* untitled: the stripes go all the way across */
    uint8_t buf[256];
    gget(buf, s + 1, (uint32_t)n);
    int tw = qd_text_width(port, buf, n);
    int avail = bar.right - bar.left - 30;
    if (tw > avail)
        return;
    int x = bar.left + (bar.right - bar.left - tw) / 2;
    gaddr r = mm_scratch_ptr(8, false);
    set_rect(r, bar.top + 1, x - 4, bar.bottom, x + tw + 4);
    tb_EraseRect(r);
    tb_DisposePtr(r);
    tb_MoveTo((int16_t)x, (int16_t)(bar.top + 9));
    tb_DrawText(s + 1, 0, (int16_t)n);
}

static void wdef124_draw(gaddr w, int var, int32_t param)
{
    if (!wvisible(w))
        return;
    qrect c = global_content(w), ct;
    int tvar = float_collapse(w, var, &c, &ct);
    bool hilited = WindowRecord_hilited(w) != 0, goaway = WindowRecord_goAwayFlag(w) != 0;
    if (theme_draw_window(w, tvar, ct, hilited, goaway, float_zoom(var), param))
        return;
    qrect b = float_bar(c, var);
    gaddr r = mm_scratch_ptr(8, false);
    tb_PenNormal();
    if (param == wInGoAway || param == wInZoomIn || param == wInZoomOut) {
        int part = param == wInGoAway ? 1 : 2, px, py;
        theme_float_box_at(var, b, part, &px, &py);
        if (theme_press_box(w, true, part, px, py)) { /* a Kaleidoscope scheme's pressed box */
            tb_DisposePtr(r);
            return;
        }
        qrect x = float_box(b, var, param != wInGoAway);
        set_rect(r, x.top + 1, x.left + 1, x.bottom - 1, x.right - 1);
        tb_InvertRect(r);
        tb_DisposePtr(r);
        return;
    }
    /* Frame round title bar and content, the bar's edge, and the shadow. */
    qrect f = { (int16_t)(float_side(var) ? c.top - 1 : b.top), (int16_t)(float_side(var) ? b.left : c.left - 1),
                (int16_t)(c.bottom + 1), (int16_t)(c.right + 1) };
    set_rect(r, f.top, f.left, f.bottom, f.right);
    tb_FrameRect(r);
    tb_MoveTo((int16_t)(f.right), (int16_t)(f.top + 1));
    tb_LineTo((int16_t)(f.right), (int16_t)(f.bottom));
    tb_LineTo((int16_t)(f.left + 1), (int16_t)(f.bottom));
    set_rect(r, b.top + 1, b.left + 1, float_side(var) ? b.bottom - 1 : b.bottom, float_side(var) ? b.right : b.right - 1);
    tb_EraseRect(r);
    if (float_side(var)) {
        tb_MoveTo(b.right, b.top);
        tb_LineTo(b.right, (int16_t)(b.bottom - 1));
    } else {
        tb_MoveTo(b.left, b.bottom);
        tb_LineTo((int16_t)(b.right - 1), b.bottom);
    }
    if (hilited) {
        /* Stripes: every other row (column for a side bar), as in the
         * document windows' title bars. */
        if (float_side(var))
            for (int x = b.left + 2; x < b.right - 1; x += 2) {
                tb_MoveTo((int16_t)x, (int16_t)(b.top + 2));
                tb_LineTo((int16_t)x, (int16_t)(b.bottom - 3));
            }
        else
            for (int y = b.top + 2; y < b.bottom - 1; y += 2) {
                tb_MoveTo((int16_t)(b.left + 2), (int16_t)y);
                tb_LineTo((int16_t)(b.right - 3), (int16_t)y);
            }
        for (int k = 0; k < 2; k++) {
            if (k == 0 ? !goaway : !float_zoom(var))
                continue;
            qrect x = float_box(b, var, k == 1);
            set_rect(r, x.top - 1, x.left - 1, x.bottom + 1, x.right + 1);
            tb_EraseRect(r);
            set_rect(r, x.top, x.left, x.bottom, x.right);
            tb_FrameRect(r);
            if (k == 1) {
                set_rect(r, x.top, x.left, x.top + 4, x.left + 4);
                tb_FrameRect(r);
            }
        }
    }
    if (!float_side(var))
        float_title_text(w, b);
    tb_DisposePtr(r);
    theme_decorate_float(w, var, b, hilited, goaway, float_zoom(var));
}

static int32_t wdef124_hit(gaddr w, int var, uint32_t pt)
{
    qrect c = global_content(w), ct;
    int tvar = float_collapse(w, var, &c, &ct);
    int h = pt_h(pt), v = pt_v(pt);
    bool hil = WindowRecord_hilited(w) != 0;
    if (h >= c.left && h < c.right && v >= c.top && v < c.bottom) {
        if (float_grow(var) && hil && h >= c.right - 15 && v >= c.bottom - 15)
            return wInGrow;
        return wInContent;
    }
    int part = theme_active() ? theme_window_hit(w, tvar, ct, h, v) : -1;
    if (part >= 0) {
        if (part == 1 && hil && WindowRecord_goAwayFlag(w))
            return wInGoAway;
        if (part == 2 && hil && float_zoom(var))
            return wInZoomIn;
        if (part == 3)
            return wInCollapseBox;
        return part == 0 ? wNoHit : wInDrag;
    }
    qrect b = float_bar(c, var);
    if (h < b.left || h >= b.right || v < b.top || v >= b.bottom)
        return wNoHit;
    for (int k = 0; k < 2 && hil; k++) {
        if (k == 0 ? !WindowRecord_goAwayFlag(w) : !float_zoom(var))
            continue;
        qrect x = float_box(b, var, k == 1);
        if (h >= x.left && h < x.right && v >= x.top && v < x.bottom)
            return k == 0 ? wInGoAway : wInZoomIn;
    }
    return wInDrag;
}

void wdef124_native(cpu68k *c, uint16_t tw)
{
    uint32_t ret = cpu_pop32(c);
    int32_t param = (int32_t)cpu_pop32(c);
    int16_t msg = (int16_t)cpu_pop16(c);
    gaddr w = cpu_pop32(c);
    int16_t var = (int16_t)cpu_pop16(c);
    int32_t result = 0;
    switch (msg) {
    case wDraw: wdef124_draw(w, var, param); break;
    case wHit: result = wdef124_hit(w, var, (uint32_t)param); break;
    case wCalcRgns: wdef124_calc(w, var); break;
    /* Its zoom states in dataHandle too, as the document windows' (Idea
     * Keeper reads its floating Organizer window's with a trap on nil). */
    case wNew: wdef_new(w, 0); break;
    case wDispose: wdef_dispose(w, 0); break;
    case wDrawGIcon:
        if (float_grow(var) && !is_collapsed(w))
            wdef_grow_icon(w, 0, true); /* a floating window's grow box */
        break;
    default: break;
    }
    wr32(c->a[7], (uint32_t)result);
    cpu_push32(c, ret);
}

/* ---------------------------------------------------------------------- */
/* Visibility and painting */

static void gray_rgn(hrgn *out) { rgn_read(rd32(LM_GrayRgn), out); }

/* The desktop (GrayRgn): the screen below a menu bar this high, with
 * rounded corners; all of it with none. */
static void set_desk(int mbar)
{
    hrgn gray, bar;
    hrgn_init(&gray);
    hrgn_init(&bar);
    if (mbar) {
        qd_rrect_region(&gray, (qrect){ 0, 0, (int16_t)g_screen_height, (int16_t)g_screen_width }, 16, 16);
        hrgn_rect(&bar, (qrect){ 0, 0, (int16_t)mbar, (int16_t)g_screen_width });
        hrgn_op(&gray, &gray, &bar, RGN_DIFF);
    } else {
        hrgn_rect(&gray, (qrect){ 0, 0, (int16_t)g_screen_height, (int16_t)g_screen_width });
    }
    gaddr gh = rd32(LM_GrayRgn);
    if (!gh) {
        gh = tb_NewHandle(10, true, false);
        wr32(LM_GrayRgn, gh);
    }
    rgn_write(gh, &gray);
    hrgn_free(&gray);
    hrgn_free(&bar);
}

/* The menu bar hidden, as a full-screen game has it (MBarHeight 0, the
 * desk the whole screen), and shown again at the height it had. */
static int16_t saved_height;

void wm_hide_menu_bar(bool hide)
{
    if (hide) {
        if (!rd16(LM_MBarHeight))
            return;
        saved_height = (int16_t)rd16(LM_MBarHeight);
        wr16(LM_MBarHeight, 0);
        set_desk(0);
    } else {
        if (!saved_height || rd16(LM_MBarHeight))
            return;
        wr16(LM_MBarHeight, (uint16_t)saved_height);
        set_desk(saved_height);
        tb_DrawMenuBar();
    }
}

/* MenusLib's SetMenuBarHeight: the bar this high (the height it will
 * have when shown again, while it is hidden) and the desk below it. */
void wm_set_menu_bar_height(int16_t h)
{
    if (h < 0)
        return;
    if (!rd16(LM_MBarHeight) && saved_height) {
        saved_height = h;
        return;
    }
    wr16(LM_MBarHeight, (uint16_t)h);
    set_desk(h);
    if (h)
        tb_DrawMenuBar();
}

/* WindowsLib's RebuildDesktopRegion: the gray region made again from the
 * screen and the menu bar. */
void wm_rebuild_desk(void) { set_desk((int16_t)rd16(LM_MBarHeight)); }

/* The Finder's desktop window (M21): a window outside the window list that
 * is the desktop itself, so FindWindow still answers inDesk there.  Its
 * port covers the screen; what of the gray region no window covers is its
 * visRgn, and what of that is uncovered goes into its update region, so
 * the Finder draws its desktop icons in update events like a window's. */
static gaddr desk_window;
static void calc_all_vis(void);
static void repaint(const hrgn *clobbered);
static bool own_content_color(gaddr w, gaddr rgb);
static bool has_content_color(gaddr w);
static void forget_content_color(gaddr w);
void display_windows_changed(void);

static qrect rgn_bbox(gaddr rgn) { return qrect_get(rd32(rgn) + 2); }

/* Why the screen cannot change size under the program, or NULL: one whose
 * own code stores into the screen's memory may keep the screen's address,
 * row length and size in its own variables, and would draw across the
 * rows of a screen of another width.  One that only draws with QuickDraw
 * (however much of the screen it takes: a hidden menu bar, a window
 * covering it, another depth, DrawSprocket's blits) draws through the
 * ports, which change with the screen, as does one that handles the
 * Display Manager's Display Notice, sent when the screen changes. */
const char *wm_screen_fixed(void)
{
    bool display_program_stored_screen(void);
    /* (unless it takes the Display Manager's Display Notice: then it
     * knows to look at the screen again) */
    if (display_program_stored_screen() && !aem_handles_display_notice())
        return "it draws on the screen itself";
    return NULL;
}

/* Why the program has the whole screen, or NULL: it hides the menu bar,
 * covers the screen with a window, or wants it shown whole (display.c).
 * A snapshot made before builds watched for the program's own stores to
 * the screen (wm_screen_fixed) can't say whether such a one makes them. */
const char *machine_screen_whole(void)
{
    const char *why = machine_screen_mode_wanted();
    if (why)
        return why;
    int mbar = (int16_t)rd16(LM_MBarHeight);
    if (!mbar)
        return "it hides the menu bar";
    for (gaddr w = wlist(); w; w = WindowRecord_nextWindow(w)) {
        qrect s = rgn_bbox(WindowRecord_strucRgn(w));
        if (wvisible(w) && s.left <= 0 && s.top <= mbar && s.right >= g_screen_width && s.bottom >= g_screen_height)
            return "it has a window covering the screen";
    }
    return NULL;
}

/* The screen changed size (qd_screen_set_size): the Window Manager's ports
 * and the desk cover the new one, a window left off it is brought back (as
 * the Display Manager moved those of a program not aware of it), and
 * everything is redrawn, the program's windows by update events. */
void wm_screen_resized(int old_w, int old_h)
{
    qrect screen = { 0, 0, (int16_t)g_screen_height, (int16_t)g_screen_width };
    gaddr wports[2] = { rd32(LM_WMgrPort), rd32(LM_WMgrCPort) };
    for (int i = 0; i < 2; i++)
        if (wports[i]) {
            qrect_put(wports[i] + GrafPort_portRect_off, screen);
            tb_RectRgn(GrafPort_visRgn(wports[i]), wports[i] + GrafPort_portRect_off);
        }
    int mbar = (int16_t)rd16(LM_MBarHeight);
    set_desk(mbar);
    if (desk_window) {
        qrect_put(desk_window + GrafPort_portRect_off, screen);
        tb_CopyRgn(rd32(LM_GrayRgn), WindowRecord_strucRgn(desk_window));
        tb_CopyRgn(rd32(LM_GrayRgn), WindowRecord_contRgn(desk_window));
    }
    /* A window that covered the whole screen (a game's), or all of it
     * below the menu bar, covers the new one the same way. */
    gaddr covering[8];
    int ncovering = 0;
    for (gaddr w = wlist(); w; w = WindowRecord_nextWindow(w)) {
        qrect s = rgn_bbox(WindowRecord_strucRgn(w));
        if (!wvisible(w) || s.left > 0 || s.top > mbar || s.right < old_w || s.bottom < old_h)
            continue;
        if (ncovering < 8)
            covering[ncovering++] = w;
        qrect c = global_content(w);
        int grow_h = g_screen_width - old_w, grow_v = g_screen_height - old_h;
        /* Sized without SizeWindow's repaint: what it shows stays (a game
         * that painted its backdrop once), what is new is painted below. */
        gaddr saved = qd_port();
        tb_SetPort(w);
        tb_PortSize((int16_t)(c.right - c.left + grow_h), (int16_t)(c.bottom - c.top + grow_v));
        tb_SetPort(saved);
        call_wdef(w, wCalcRgns, 0);
    }
    /* A window over the screen's new edge is moved back by as much, if it
     * then fits (below the menu bar); one too big to fit stays where it is
     * while its top left is still on the screen to drag it by, and is
     * otherwise moved to the screen's top left. */
    for (gaddr w = wlist(); w; w = WindowRecord_nextWindow(w)) {
        qrect s = rgn_bbox(WindowRecord_strucRgn(w));
        int dh = 0, dv = 0;
        if (s.right > g_screen_width) {
            if (s.right - s.left <= g_screen_width)
                dh = g_screen_width - s.right;
            else if (s.left > g_screen_width - 64)
                dh = -s.left;
        }
        if (s.bottom > g_screen_height) {
            if (s.bottom - s.top <= g_screen_height - mbar)
                dv = g_screen_height - s.bottom;
            else if (s.top > g_screen_height - 24)
                dv = mbar - s.top;
        }
        if (!dh && !dv)
            continue;
        qrect c = global_content(w);
        tb_MoveWindow(w, (int16_t)(c.left + dh), (int16_t)(c.top + dv), 0);
    }
    /* Painted again: what the screen has that the old one had not, and
     * the old and new screens' rounded corners (what the screen showed
     * stays: a game that painted its backdrop once never paints it again). */
    hrgn fresh, part;
    hrgn_init(&fresh);
    hrgn_init(&part);
    hrgn_rect(&fresh, screen);
    hrgn_rect(&part, (qrect){ 0, 0, (int16_t)old_h, (int16_t)old_w });
    hrgn_op(&fresh, &fresh, &part, RGN_DIFF);
    int corners[2][2] = { { old_w, old_h }, { g_screen_width, g_screen_height } };
    for (int i = 0; i < 2; i++) {
        int cw = corners[i][0], ch = corners[i][1];
        qrect sq[4] = { { 0, 0, 16, 16 },
                        { 0, (int16_t)(cw - 16), 16, (int16_t)cw },
                        { (int16_t)(ch - 16), 0, (int16_t)ch, 16 },
                        { (int16_t)(ch - 16), (int16_t)(cw - 16), (int16_t)ch, (int16_t)cw } };
        for (int k = 0; k < 4; k++) {
            hrgn_rect(&part, sq[k]);
            hrgn_op(&fresh, &fresh, &part, RGN_UNION);
        }
    }
    hrgn_rect(&part, screen);
    hrgn_op(&fresh, &fresh, &part, RGN_SECT);
    /* The screen's corners outside the desk and the menu bar: black. */
    hrgn black, desk;
    hrgn_init(&black);
    hrgn_init(&desk);
    hrgn_rect(&black, screen);
    gray_rgn(&desk);
    hrgn_op(&black, &black, &desk, RGN_DIFF);
    hrgn_rect(&part, (qrect){ 0, 16, (int16_t)mbar, (int16_t)(g_screen_width - 16) });
    hrgn_op(&black, &black, &part, RGN_DIFF);
    hrgn_op(&black, &black, &fresh, RGN_SECT);
    if (rd32(LM_WMgrPort)) {
        gaddr saved = qd_port();
        tb_SetPort(rd32(LM_WMgrPort));
        qd_fill_region(rd32(LM_WMgrPort), &black, qd_pat_black, patCopy);
        tb_SetPort(saved);
    }
    hrgn_free(&black);
    hrgn_free(&desk);
    calc_all_vis();
    repaint(&fresh);
    /* A program with the whole screen (a game: it hides the menu bar, a
     * window of its covers the screen, it draws there itself) has what is
     * new painted the colour of the old screen's corner, not erased white
     * or the desk's gray: it painted its backdrop once and would leave
     * the strip it never knew of blank. */
    if (ncovering || !mbar || machine_screen_mode_wanted()) {
        /* made from the old screen's edge, not erased white or painted
         * the desk's gray: the game painted its backdrop once and would
         * leave the strips it never knew of blank */
        qd_screen_extend(old_w, old_h, mbar);
        /* and its covering windows have no update for it: one would be
         * erased white again, the game drawing only what it always did */
        for (int i = 0; i < ncovering; i++) {
            hrgn upd;
            hrgn_init(&upd);
            rgn_read(WindowRecord_updateRgn(covering[i]), &upd);
            hrgn_op(&upd, &upd, &fresh, RGN_DIFF);
            rgn_write(WindowRecord_updateRgn(covering[i]), &upd);
            hrgn_free(&upd);
        }
    }
    hrgn_free(&fresh);
    hrgn_free(&part);
    if (mbar)
        tb_DrawMenuBar();
    display_windows_changed();
}

/* Recompute every window's visRgn (local coordinates). */
static void calc_all_vis(void)
{
    wmhold_vis_changed(); /* a window drawing where others cover it: done, what covers what made again */
    display_windows_changed();
    hrgn covered, vis, tmp, gray;
    hrgn_init(&covered);
    hrgn_init(&vis);
    hrgn_init(&tmp);
    hrgn_init(&gray);
    gray_rgn(&gray);
    for (gaddr w = wlist(); w; w = WindowRecord_nextWindow(w)) {
        if (!wvisible(w)) {
            hrgn_rect(&vis, (qrect){ 0, 0, 0, 0 });
        } else {
            rgn_read(WindowRecord_contRgn(w), &vis);
            hrgn_op(&vis, &vis, &gray, RGN_SECT);
            hrgn_op(&vis, &vis, &covered, RGN_DIFF);
            rgn_read(WindowRecord_strucRgn(w), &tmp);
            hrgn_op(&covered, &covered, &tmp, RGN_UNION);
            int dh, dv;
            port_offset(w, &dh, &dv);
            hrgn_offset(&vis, dh, dv);
        }
        rgn_write(GrafPort_visRgn(w), &vis);
    }
    if (desk_window) {
        hrgn_op(&vis, &gray, &covered, RGN_DIFF);
        int dh, dv;
        port_offset(desk_window, &dh, &dv);
        hrgn_offset(&vis, dh, dv);
        rgn_write(GrafPort_visRgn(desk_window), &vis);
    }
    hrgn_free(&covered);
    hrgn_free(&vis);
    hrgn_free(&tmp);
    hrgn_free(&gray);
}

/* Draw a window's frame through its WDEF, clipped to `area` (global). */
static void draw_frame(gaddr w, const hrgn *area)
{
    gaddr saved = qd_port();
    gaddr wp = wmgr_port();
    tb_SetPort(wp);
    rgn_write(GrafPort_clipRgn(wp), area);
    call_wdef(w, wDraw, 0);
    tb_SetRectRgn(GrafPort_clipRgn(wp), -32767, -32767, 32767, 32767);
    tb_SetPort(saved);
}

/* Rootless: the part of w's frame within area (global) that windows in
 * front cover drawn too, into what it keeps (wm_hold.c), so a window shown
 * by itself shows its frame whole (its title bar under a dialog made
 * inactive with the rest); unseen_only: only if it has never had some of
 * it (a window shown behind another). */
static void draw_frame_covered(gaddr w, const hrgn *area, bool unseen_only)
{
    hrgn part;
    hrgn_init(&part);
    if (wmhold_back_frame_area(w, area, unseen_only, &part) && wmhold_back_frame_begin(w, &part)) {
        draw_frame(w, &part);
        wmhold_back_end();
    }
    hrgn_free(&part);
}

static void paint_desk(const hrgn *area)
{
    gaddr saved = qd_port();
    gaddr wp = wmgr_port();
    tb_SetPort(wp);
    hrgn r;
    hrgn_init(&r);
    hrgn_copy(&r, area);
    if (rd32(LM_DeskHook)) {
        /* The program paints the desktop itself: D0 zero, the area to paint
         * the WMgrPort's clipRgn. */
        hrgn clip;
        hrgn_init(&clip);
        rgn_read(GrafPort_clipRgn(wp), &clip);
        rgn_write(GrafPort_clipRgn(wp), &r);
        hook_call(rd32(LM_DeskHook), 0, 0, g_cpu->a[7]);
        tb_SetPort(wp);
        rgn_write(GrafPort_clipRgn(wp), &clip);
        hrgn_free(&clip);
    } else if (!(g_appearance == MACHINE_APPEARANCE_THEME && thme_paint_desk(&r))) {
        uint8_t pat[8];
        gget(pat, LM_DeskPattern, 8);
        qd_fill_region(wp, &r, pat, patCopy);
    }
    display_desk_painted(&r);
    hrgn_free(&r);
    tb_SetPort(saved);
}

/* DragHook: called on every pass of the Window Manager's mouse tracking
 * (DragWindow, DragGrayRgn, GrowWindow, TrackGoAway, TrackBox). */
static void drag_hook(void)
{
    if (rd32(LM_DragHook))
        hook_call(rd32(LM_DragHook), 0, 0, g_cpu->a[7]);
}

/* Repaint everything inside `clobbered` (global): frames, desk, and add
 * exposed content to update regions. */
/* Whether port w draws on the screen (its pixels the screen's). */
static bool port_on_screen(gaddr w)
{
    gaddr base;
    if (qd_port_is_color(w)) {
        gaddr pmh = rd32(w + CGrafPort_portPixMap_off);
        base = pmh && rd32(pmh) ? PixMap_baseAddr(rd32(pmh)) : 0;
    } else {
        base = rd32(w + GrafPort_portBits_off);
    }
    return mem_strip(base) == mem_strip(rd32(LM_ScrnBase));
}

/* Erase w's content within area (global), as PaintOne does. */
static void erase_content(gaddr w, const hrgn *area)
{
    if (!rd16(LM_PaintWhite) || !port_on_screen(w) || carbonwm_paint_content(w, area))
        return;
    hrgn cont;
    hrgn_init(&cont);
    hrgn_copy(&cont, area);
    gaddr saved = qd_port();
    tb_SetPort(w);
    int dh, dv;
    port_offset(w, &dh, &dv);
    hrgn_offset(&cont, dh, dv);
    uint8_t bk[8];
    qd_port_pattern(w, 1, bk);
    /* Erased in the window's content colour, as PaintOne did
     * (through the Window Manager's port, white but for the
     * colour): its colour table's (Shanghai II sets a lavender
     * one and leaves its board's background to the erasing), or
     * white, whatever background colour and pattern the program
     * last left in the window's own port (Lobster's green, its
     * board's labels drawn on white after each update).  A
     * content colour the program set for the window
     * (SetWindowContentColor, a theme background) is its
     * port's background, kept as it is. */
    gaddr rgb = mm_scratch_ptr(12, false), saved_bk = rgb + 6;
    bool own = !has_content_color(w);
    int32_t saved_old = 0;
    if (own) {
        bool colors = own_content_color(w, rgb);
        if (qd_port_is_color(w)) {
            if (!colors)
                memset(gptr(rgb), 0xFF, 6);
            tb_GetBackColor(saved_bk);
            tb_RGBBackColor(rgb);
        } else {
            saved_old = GrafPort_bkColor(w);
            if (colors)
                tb_RGBBackColor(rgb);
            else
                GrafPort_set_bkColor(w, 30); /* whiteColor */
        }
        memcpy(bk, qd_pat_white, 8);
    }
    /* The Window Manager erases what was uncovered whatever
     * clip the program has left set, which may leave some of
     * its window out; only the visRgn limits it. */
    hrgn clip, open;
    hrgn_init(&clip);
    hrgn_init(&open);
    rgn_read(GrafPort_clipRgn(w), &clip);
    hrgn_rect(&open, (qrect){ -32767, -32767, 32767, 32767 });
    rgn_write(GrafPort_clipRgn(w), &open);
    qd_fill_region(w, &cont, bk, patCopy);
    if (own && qd_port_is_color(w))
        tb_RGBBackColor(saved_bk);
    else if (own)
        GrafPort_set_bkColor(w, saved_old);
    tb_DisposePtr(rgb);
    rgn_write(GrafPort_clipRgn(w), &clip);
    hrgn_free(&clip);
    hrgn_free(&open);
    tb_SetPort(saved);
    hrgn_free(&cont);
}

/* Rootless: the part of w's content within area (global) that windows in
 * front cover and it never had erased too, into what it keeps (wm_hold.c),
 * as Quartz fills a window's backing: a window shown behind another (Greg's
 * Browser's, behind its About box at launch) is erased there in its own
 * colour, not left white where its program draws nothing. */
static void erase_content_covered(gaddr w, const hrgn *area)
{
    hrgn part;
    hrgn_init(&part);
    if (rd16(LM_PaintWhite) && port_on_screen(w) && wmhold_back_content_area(w, area, &part) &&
        wmhold_back_begin(w, &part)) {
        erase_content(w, &part);
        wmhold_back_end();
    }
    hrgn_free(&part);
}

static void repaint(const hrgn *clobbered)
{
    calc_all_vis();
    hrgn covered, area, tmp, gray;
    hrgn_init(&covered);
    hrgn_init(&area);
    hrgn_init(&tmp);
    hrgn_init(&gray);
    gray_rgn(&gray);
    for (gaddr w = wlist(); w; w = WindowRecord_nextWindow(w)) {
        if (!wvisible(w))
            continue;
        rgn_read(WindowRecord_strucRgn(w), &tmp);
        if (!hrgn_empty(&covered)) {
            draw_frame_covered(w, clobbered, true);
            erase_content_covered(w, clobbered);
        }
        hrgn_op(&area, clobbered, &tmp, RGN_SECT);
        hrgn_op(&area, &area, &covered, RGN_DIFF);
        hrgn_op(&area, &area, &gray, RGN_SECT);
        if (!hrgn_empty(&area)) {
            /* Content: erase and queue an update (unless the program
             * cleared PaintWhite or SaveUpdate to ask for neither). */
            hrgn cont;
            hrgn_init(&cont);
            rgn_read(WindowRecord_contRgn(w), &cont);
            hrgn_op(&cont, &cont, &area, RGN_SECT);
            /* Rootless: shown as it kept it until its update. */
            if (!hrgn_empty(&cont) && rd16(LM_SaveUpdate))
                wmhold_exposed(w, &cont);
            if (!hrgn_empty(&cont) && rd16(LM_SaveUpdate)) {
                hrgn upd;
                hrgn_init(&upd);
                rgn_read(WindowRecord_updateRgn(w), &upd);
                hrgn_op(&upd, &upd, &cont, RGN_UNION);
                rgn_write(WindowRecord_updateRgn(w), &upd);
                hrgn_free(&upd);
            }
            /* (or the program paints it: CarbonLib's InstallWindowContentPaintProc).
             * The Window Manager erased on the screen, through its own
             * port: a window whose port the program has pointed at pixels
             * of its own (an offscreen buffer the window's size, or less)
             * is left to its update.  MacCheck's and 3D Molecules' were,
             * and erasing it in screen coordinates went past their buffers
             * into the heap. */
            if (!hrgn_empty(&cont))
                erase_content(w, &cont);
            hrgn_free(&cont);
            draw_frame(w, &area);
        }
        hrgn_op(&covered, &covered, &tmp, RGN_UNION);
    }
    hrgn_op(&area, clobbered, &gray, RGN_SECT);
    hrgn_op(&area, &area, &covered, RGN_DIFF);
    if (!hrgn_empty(&area)) {
        paint_desk(&area);
        if (desk_window) { /* the Finder draws its icons there */
            hrgn upd;
            hrgn_init(&upd);
            rgn_read(WindowRecord_updateRgn(desk_window), &upd);
            hrgn_op(&upd, &upd, &area, RGN_UNION);
            rgn_write(WindowRecord_updateRgn(desk_window), &upd);
            hrgn_free(&upd);
        }
    }
    hrgn_free(&covered);
    hrgn_free(&area);
    hrgn_free(&tmp);
    hrgn_free(&gray);
}

static void repaint_rgn_of(gaddr w)
{
    hrgn s;
    hrgn_init(&s);
    rgn_read(WindowRecord_strucRgn(w), &s);
    repaint(&s);
    hrgn_free(&s);
}

static void repaint_all(void)
{
    hrgn all;
    hrgn_init(&all);
    gray_rgn(&all);
    repaint(&all);
    hrgn_free(&all);
}


/* Repaint the whole screen as if everything had been uncovered: desktop and
 * frames drawn, and every window's content erased and queued for update
 * (the redraw check: what the program then draws should match what was
 * there). */
void machine_redraw_all(void) { repaint_all(); }

/* ---------------------------------------------------------------------- */
/* Activation */

static gaddr first_visible(void)
{
    /* GhostWindow (a floating window) is never the front one. */
    gaddr ghost = rd32(LM_GhostWindow);
    for (gaddr w = wlist(); w; w = WindowRecord_nextWindow(w))
        if (wvisible(w) && w != ghost && !tsm_is_service_window(w))
            return w;
    return 0;
}

/* The window to make active: with floating windows layered, the front one
 * of the others. */
static gaddr front_active(void)
{
    gaddr ghost = rd32(LM_GhostWindow);
    for (gaddr w = wlist(); w; w = WindowRecord_nextWindow(w))
        if (wvisible(w) && w != ghost && !(float_layer && is_floating(w)) && !tsm_is_service_window(w))
            return w;
    return 0;
}

static void set_hilite(gaddr w, bool on)
{
    if (!w || (WindowRecord_hilited(w) != 0) == on)
        return;
    WindowRecord_set_hilited(w, on ? 1 : 0);
    display_windows_changed();
    if (wvisible(w)) {
        hrgn s, c;
        hrgn_init(&s);
        hrgn_init(&c);
        rgn_read(WindowRecord_strucRgn(w), &s);
        rgn_read(WindowRecord_contRgn(w), &c);
        hrgn_op(&s, &s, &c, RGN_DIFF);
        /* Only the parts not covered by windows in front. */
        for (gaddr f = wlist(); f && f != w; f = WindowRecord_nextWindow(f)) {
            if (!wvisible(f))
                continue;
            rgn_read(WindowRecord_strucRgn(f), &c);
            hrgn_op(&s, &s, &c, RGN_DIFF);
        }
        draw_frame(w, &s);
        rgn_read(WindowRecord_strucRgn(w), &s);
        draw_frame_covered(w, &s, false);
        hrgn_free(&s);
        hrgn_free(&c);
    }
}

/* The window that was made active last.  The front window gets its
 * activate event when it becomes the active one, whether or not it was
 * highlighted already: HyperCard 2.4's message box (a palette it highlights
 * itself) shown in front of the card, which HyperCard's GetNextEvent patch
 * answers by highlighting the card again. */
static gaddr active_window;

/* The window SaveOld saved the regions of, and those regions. */
static gaddr old_window;
static hrgn old_struc, old_cont;

/* ShowHide and BringToFront: a program managing its windows itself (with
 * HiliteWindow) gets no activate events from them, as on a Mac, so the
 * window in front afterwards is taken as the active one.  Otherwise the
 * next window made would bring an activate for it (Squirt Derby! shows
 * its window that way, then rebuilt its buffers on the activate and
 * crashed disposing them). */
/* A new window in front takes its palette's colours (the application's
 * default palette, or the system's, when it has none of its own): the
 * Window Manager calls ActivatePalette as it activates a window.  Ultimate
 * Pool gives its windows its colours with SetPalette((WindowPtr)-1, ...)
 * and copies its worlds' indices to the screen as they are. */
static void front_palette(gaddr was)
{
    gaddr front = front_active();
    if (front && front != was)
        tb_ActivatePalette(front);
}

static void took_front(void)
{
    gaddr was = active_window;
    active_window = front_active();
    front_palette(was);
}

/* Make the frontmost visible window the active one, queuing activate events. */
static void update_active(void)
{
    gaddr front = front_active();
    for (gaddr w = wlist(); w; w = WindowRecord_nextWindow(w)) {
        if (float_layer && is_floating(w)) {
            set_hilite(w, wvisible(w) != 0 && !floats_inactive);
            continue;
        }
        if (w != front && WindowRecord_hilited(w)) {
            set_hilite(w, false);
            wr32(LM_CurDeactive, w);
        }
    }
    if (front && (!WindowRecord_hilited(front) || front != active_window)) {
        set_hilite(front, true);
        wr32(LM_CurActivate, front);
    }
    gaddr was = active_window;
    active_window = front;
    front_palette(was);
}

/* ---------------------------------------------------------------------- */
/* List management */

/* The same window?  In 24-bit mode the top byte of the pointer is not
 * part of it: FileMaker Pro makes its Open dialog in a locked handle's
 * block, with the master pointer's flags in the pointer, and closes it by
 * the pointer stripped. */
static bool same_window(gaddr a, gaddr b) { return mem_strip(a) == mem_strip(b); }

static void unlink_window(gaddr w)
{
    gaddr prev = 0;
    for (gaddr x = wlist(); x; prev = x, x = WindowRecord_nextWindow(x)) {
        if (same_window(x, w)) {
            w = x;
            if (prev)
                WindowRecord_set_nextWindow(prev, WindowRecord_nextWindow(w));
            else
                wr32(LM_WindowList, WindowRecord_nextWindow(w));
            WindowRecord_set_nextWindow(w, 0);
            return;
        }
    }
}

static void link_behind(gaddr w, gaddr behind)
{
    if (behind == IN_FRONT && !tsm_is_service_window(w)) {
        /* In front of the others: behind the text services' windows, then
         * (a document window) behind the floating windows. */
        gaddr last = 0, x = wlist();
        for (; x && tsm_is_service_window(x); x = WindowRecord_nextWindow(x))
            last = x;
        if (float_layer && !is_floating(w))
            for (; x && is_floating(x); x = WindowRecord_nextWindow(x))
                last = x;
        if (last)
            behind = last;
    }
    if (behind == IN_FRONT || !wlist()) {
        WindowRecord_set_nextWindow(w, wlist());
        wr32(LM_WindowList, w);
        return;
    }
    if (behind == 0) { /* at the back */
        gaddr x = wlist();
        while (WindowRecord_nextWindow(x))
            x = WindowRecord_nextWindow(x);
        WindowRecord_set_nextWindow(x, w);
        WindowRecord_set_nextWindow(w, 0);
        return;
    }
    WindowRecord_set_nextWindow(w, WindowRecord_nextWindow(behind));
    WindowRecord_set_nextWindow(behind, w);
}

/* ---------------------------------------------------------------------- */
/* Creating and disposing */

static gaddr new_string_handle(gaddr pstr)
{
    uint32_t n = pstr ? (uint32_t)rd8(pstr) + 1 : 1;
    gaddr h = tb_NewHandle((int32_t)n, false, false);
    if (pstr)
        gmemcpy(rd32(h), pstr, n);
    else
        wr8(rd32(h), 0);
    return h;
}

/* Mac OS 8's window definitions (WDEFs 64 to 67: document windows,
 * dialog boxes, floating windows with the title on top or at the side), as
 * the procIDs of ours that draw the same kinds; their variation codes are
 * bits: grow box, vertical and horizontal zoom. */
int16_t wm_appearance_proc(int16_t procid)
{
    int v = procid & 15;
    bool grow, zoom;
    switch (procid >> 4) {
    case 64: /* kWindowDocumentProc 1024 and its kin */
        grow = v & 1;
        zoom = v & 6;
        return (int16_t)(zoom ? (grow ? 8 : 12) : (grow ? 0 : 4));
    case 65: { /* plain, shadow, modal, movable modal, alert, movable alert, movable modal grow */
        static const int16_t dialog[] = { 2, 3, 1, 5, 1, 5, 5 };
        return v < 7 ? dialog[v] : 1;
    }
    case 66:
    case 67: /* kWindowFloatProc 1057, kWindowFloatSideProc 1073 */
        grow = v & 2;
        zoom = v & 12;
        return (int16_t)(124 * 16 + 1 + (grow ? 2 : 0) + (zoom ? 4 : 0) + ((procid >> 4) == 67 ? 8 : 0));
    default:
        return procid;
    }
}

static gaddr new_window(gaddr storage, qrect bounds, gaddr title, bool vis, int16_t procid, gaddr behind, bool goaway,
                        int32_t refcon, bool color)
{
    LOGF(LOG_TRAPS, "  new window %d,%d,%d,%d proc %d vis %d\n", bounds.top, bounds.left, bounds.bottom, bounds.right,
         procid, vis);
    if ((procid >> 4) >= 64 && (procid >> 4) <= 67 && !carbonwm_registered_def((int16_t)(procid >> 4)) &&
        !tb_GetResource((int32_t)fourcc("WDEF"), (int16_t)(procid >> 4)))
        procid = wm_appearance_proc(procid); /* Mac OS 8's, as ours */
    gaddr saved = qd_port();
    gaddr w = storage ? storage : tb_NewPtr(WindowRecord_SIZEOF, false, true);
    if (!w)
        return 0;
    /* Storage that is a window still in the list (never closed) is taken
     * out of it first: linked in front again, the list went round in a
     * circle and the Window Manager with it.  Unite 2.1's Change Player
     * makes its window again in the same record when the walk chose it
     * with the one from the start still open. */
    bool listed = false;
    for (gaddr x = storage ? wlist() : 0; x && !listed; x = WindowRecord_nextWindow(x))
        listed = same_window(x, w);
    hrgn was;
    hrgn_init(&was);
    if (listed) {
        if (wvisible(w))
            rgn_read(WindowRecord_strucRgn(w), &was);
        unlink_window(w);
    }
    /* (CarbonLib's NewWindow made colour windows as NewCWindow does; a
     * Carbon program's storage, if any, is a CWindowRecord's size) */
    if (cfm_imports_carbonlib())
        color = true;
    if (color)
        qd_open_screen_cport(w);
    else
        tb_OpenPort(w);
    tb_SetPort(w);
    tb_PortSize((int16_t)(bounds.right - bounds.left), (int16_t)(bounds.bottom - bounds.top));
    tb_MovePortTo(bounds.left, bounds.top);
    WindowRecord_set_windowKind(w, userKind);
    WindowRecord_set_visible(w, vis ? 1 : 0);
    WindowRecord_set_hilited(w, 0);
    WindowRecord_set_goAwayFlag(w, goaway ? 1 : 0);
    WindowRecord_set_spareFlag(w, (procid & 8) ? 1 : 0);
    WindowRecord_set_strucRgn(w, tb_NewRgn());
    WindowRecord_set_contRgn(w, tb_NewRgn());
    WindowRecord_set_updateRgn(w, tb_NewRgn());
    /* (a definition CarbonLib's RegisterWindowDefinition registered first) */
    gaddr wdef = carbonwm_registered_def((int16_t)(procid >> 4));
    if (!wdef)
        wdef = tb_GetResource((int32_t)fourcc("WDEF"), (int16_t)(procid >> 4));
    if (!wdef)
        wdef = tb_GetResource((int32_t)fourcc("WDEF"), 0);
    WindowRecord_set_windowDefProc(w, wdef);
    set_varcode(w, (int16_t)(procid & 15));
    WindowRecord_set_dataHandle(w, 0);
    WindowRecord_set_titleHandle(w, new_string_handle(title));
    WindowRecord_set_titleWidth(w, title ? tb_StringWidth(title) : 0);
    WindowRecord_set_controlList(w, 0);
    WindowRecord_set_windowPic(w, 0);
    WindowRecord_set_refCon(w, refcon);
    link_behind(w, behind);
    call_wdef(w, wNew, 0);
    /* A program's own definition on a window that isn't shown yet works out
     * its regions when it is shown: CanOpener's WDEF calls routines the
     * program gives it after NewCWindow returns, and crashed asked for the
     * regions before. */
    if (vis || is_native_wdef(wdef))
        call_wdef(w, wCalcRgns, 0);
    tb_SetPort(saved);
    if (vis) {
        wmhold_will_cover_window(w, 0, 0, false);
        update_active();
        repaint_rgn_of(w);
    } else {
        calc_all_vis();
    }
    if (!hrgn_empty(&was))
        repaint(&was);
    hrgn_free(&was);
    return w;
}

gaddr tb_NewWindow(gaddr wst, gaddr r, gaddr title, int8_t vis, int16_t procid, gaddr behind, int8_t gaflag, int32_t rc)
{
    return new_window(wst, qrect_get(r), title, vis != 0, procid, behind, gaflag != 0, rc, false);
}

gaddr tb_NewCWindow(gaddr storage, gaddr r, gaddr title, int8_t vis, int16_t procid, gaddr behind, int8_t gaflag,
                    int32_t rc)
{
    return new_window(storage, qrect_get(r), title, vis != 0, procid, behind, gaflag != 0, rc, true);
}

static void remove_aux(gaddr w);

/* WIND: bounds(8), procID(2), visible(2), goAway(2), refCon(4), title, and
 * from System 7 a word after it (even) for where the window goes: placed
 * so before it is shown (Starry Night's registration window, at 0, 0 in
 * its WIND, is centred where alerts go on the main screen, not under the
 * menu bar). */
static gaddr get_new_window(int16_t id, gaddr storage, gaddr behind, bool color)
{
    gaddr h = tb_GetResource((int32_t)fourcc("WIND"), id);
    if (!h || !rd32(h))
        return 0;
    tb_HLock(h);
    gaddr p = rd32(h);
    uint32_t at = (19 + (uint32_t)rd8(p + 18) + 1) & ~1u;
    uint16_t pos = (uint32_t)tb_GetHandleSize(h) >= at + 2 ? rd16(p + at) : 0;
    int method = (pos >> 11) & 3;
    bool placed = (pos & 0xFF) == 0x0A && (method == 1 || method == 2);
    bool vis = rd16(p + 10) != 0;
    gaddr w = new_window(storage, qrect_get(p), p + 18, vis && !placed, (int16_t)rd16(p + 8), behind,
                         rd16(p + 12) != 0, (int32_t)rd32(p + 14), color);
    tb_HUnlock(h);
    if (w && placed) {
        wm_auto_position(w, pos);
        if (vis)
            tb_ShowWindow(w);
    }
    gaddr ctab = color && w ? tb_GetResource((int32_t)fourcc("wctb"), id) : 0;
    if (ctab && rd32(ctab))
        tb_SetWinColor(w, ctab); /* its colour table, by the WIND's ID */
    return w;
}

gaddr tb_GetNewWindow(int16_t wid, gaddr wst, gaddr behind) { return get_new_window(wid, wst, behind, false); }
/* GetNewCWindow: a colour window, given the 'pltt' palette of its own ID if
 * there is one, as the Palette Manager does (Graphing Calculator's colours
 * are entries of its pltt 128). */
gaddr tb_GetNewCWindow(int16_t wid, gaddr wst, gaddr behind)
{
    gaddr w = get_new_window(wid, wst, behind, true);
    if (w) {
        gaddr pal = tb_GetNewPalette(wid);
        if (pal)
            tb_SetPalette(w, pal, true);
    }
    return w;
}

/* What CloseWindow frees: the regions, the title and the port. */
static void free_window_parts(gaddr w)
{
    tb_DisposeRgn(WindowRecord_strucRgn(w));
    tb_DisposeRgn(WindowRecord_contRgn(w));
    tb_DisposeRgn(WindowRecord_updateRgn(w));
    tb_DisposeHandle(WindowRecord_titleHandle(w));
    if (qd_port_is_color(w))
        tb_CloseCPort(w);
    else
        tb_ClosePort(w);
}

static void close_window(gaddr w, bool keep_parts)
{
    late_frames_finish(); /* a 3D frame waiting for it, shown while it is there */
    bool was_visible = wvisible(w);
    wmhold_forget(w);
    forget_content_color(w);
    /* Only the front window closing makes the one behind it active: one
     * further back changes no highlighting.  Photoshop 6 makes a window at
     * the back and disposes of it as it zooms, and keeps its document
     * highlighted itself behind its palettes. */
    bool was_front = was_visible && same_window(front_active(), w);
    if (was_visible)
        appearance_sound(fourcc(window_sound(w, "cls")));
    hrgn s;
    hrgn_init(&s);
    rgn_read(WindowRecord_strucRgn(w), &s);
    call_wdef(w, wDispose, 0);
    unlink_window(w);
    remove_aux(w);
    wm_set_self_drawn(w, NULL);
    if (same_window(active_window, w))
        active_window = 0;
    if (same_window(old_window, w))
        old_window = 0;
    controls_forget_window(w);
    WindowRecord_set_visible(w, 0);
    if (same_window(rd32(LM_CurActivate), w))
        wr32(LM_CurActivate, 0);
    if (same_window(rd32(LM_CurDeactive), w))
        wr32(LM_CurDeactive, 0);
    if (same_window(qd_port(), w))
        tb_SetPort(wmgr_port());
    if (!keep_parts)
        free_window_parts(w);
    forget_varcode(w);
    /* What the closed window uncovers shows whole, no flash of the erased
     * area before the windows behind draw their updates. */
    bool held = was_visible ? reveal_for(w) : false;
    if (was_visible) {
        if (was_front)
            update_active();
        repaint(&s);
    }
    hrgn_free(&s);
    if (held)
        wmhold_settle();
}

void tb_CloseWindow(gaddr w)
{
    if (w)
        close_window(w, false);
}

/* A modal window the host stood in for (an alert, a file panel, the colour
 * picker) has closed.  The real one, closing, made the window in front
 * active again, with an activate event: Bolo stops reading the keyboard
 * when it puts up an alert (its tutorial's) and starts again only on that
 * event. */
void wm_modal_closed(void)
{
    gaddr front = front_active();
    if (!front)
        return;
    if (same_window(rd32(LM_CurDeactive), front))
        wr32(LM_CurDeactive, 0);
    set_hilite(front, true);
    wr32(LM_CurActivate, front);
    active_window = front;
}

/* Windows that DisposeWindow frees stay whole (record, regions, port) until
 * a few more have been disposed, as freed memory on a Mac stays as it was
 * until something else takes it.  Programs go on using a window they have
 * just disposed: Star Chaos keeps its CPU speed test's window as its main
 * one, then moves, sizes, shows and selects it and plays in it.  A window
 * brought back into the window list that way is never freed. */
enum { DISPOSED_KEPT = 4 };
static gaddr disposed[DISPOSED_KEPT];
static int ndisposed;

static bool in_window_list(gaddr w)
{
    for (gaddr x = wlist(); x; x = WindowRecord_nextWindow(x))
        if (same_window(x, w))
            return true;
    return false;
}

void tb_DisposeWindow(gaddr w)
{
    if (!w)
        return;
    for (int i = 0; i < ndisposed; i++)
        if (disposed[i] == w) { /* disposed again: it was in use after all */
            disposed[i] = disposed[--ndisposed];
            break;
        }
    close_window(w, true);
    if (ndisposed == DISPOSED_KEPT) {
        gaddr old = disposed[0];
        memmove(disposed, disposed + 1, (DISPOSED_KEPT - 1) * sizeof *disposed);
        ndisposed--;
        if (!in_window_list(old)) {
            free_window_parts(old);
            tb_DisposePtr(old);
        }
    }
    disposed[ndisposed++] = w;
}

/* ---------------------------------------------------------------------- */
/* Showing, hiding, ordering */

/* The smooth-reveal hold (wmhold_reveal_begin) for an ordinary window
 * shown, hidden, closed or sized on the whole screen; not for a dialog,
 * which has its own hold (the host's native alert) and modal timing, so
 * showing a plain dialog starts no hold. */
static bool reveal_for(gaddr w)
{
    return WindowRecord_windowKind(w) != dialogKind ? wmhold_reveal_begin() : false;
}

void tb_ShowWindow(gaddr w)
{
    if (!w)
        return;
    if (wvisible(w))
        return;
    if (WindowRecord_windowKind(w) == dialogKind)
        dialog_will_show(w); /* one the host may show as its own alert held off the screen */
    bool held = reveal_for(w); /* the window shows whole, no flash of the erased content */
    WindowRecord_set_visible(w, 1);
    call_wdef(w, wCalcRgns, 0);
    wmhold_will_cover_window(w, 0, 0, false);
    update_active();
    repaint_rgn_of(w);
    appearance_sound(fourcc(window_sound(w, "opn")));
    if (held)
        wmhold_settle();
}

void tb_HideWindow(gaddr w)
{
    if (!w)
        return;
    if (!wvisible(w))
        return;
    hrgn s;
    hrgn_init(&s);
    rgn_read(WindowRecord_strucRgn(w), &s);
    bool held = reveal_for(w); /* what it uncovers shows whole, no flash */
    /* The front window hidden gets its deactivate event, unless one is
     * waiting already, as in the ROM; DisposeWindow takes it back. */
    bool was_front = same_window(front_active(), w);
    WindowRecord_set_visible(w, 0);
    set_hilite(w, false);
    if (was_front && !rd32(LM_CurDeactive))
        wr32(LM_CurDeactive, w);
    if (was_front) /* one further back changes no other highlighting */
        update_active();
    repaint(&s);
    hrgn_free(&s);
    if (held)
        wmhold_settle();
}

void tb_ShowHide(gaddr w, int8_t flag)
{
    if (!w)
        return;
    /* Like Show/HideWindow but without changing the highlighting. */
    if ((wvisible(w) != 0) == (flag != 0))
        return;
    bool held = reveal_for(w); /* shown or hidden whole, no flash */
    hrgn s;
    hrgn_init(&s);
    WindowRecord_set_visible(w, flag ? 1 : 0);
    call_wdef(w, wCalcRgns, 0);
    if (flag)
        wmhold_will_cover_window(w, 0, 0, false);
    rgn_read(WindowRecord_strucRgn(w), &s);
    repaint(&s);
    hrgn_free(&s);
    took_front();
    if (held)
        wmhold_settle();
}

void tb_HiliteWindow(gaddr w, int8_t flag)
{
    if (w)
        set_hilite(w, flag != 0);
}

static void bring_to_front(gaddr w)
{
    if (same_window(wlist(), w))
        return;
    if (wvisible(w))
        wmhold_will_cover_window(w, 0, 0, true);
    unlink_window(w);
    link_behind(w, IN_FRONT);
    repaint_rgn_of(w);
}

void tb_BringToFront(gaddr w)
{
    if (!w)
        return;
    bring_to_front(w);
    carbonwg_brought_front(w); /* its window group's level and layering */
    took_front();
}

void tb_SelectWindow(gaddr w)
{
    if (!w)
        return;
    /* The active window already: nothing happens, its highlighting left
     * as it is and no activate event made.  (Monitor unhighlights its
     * window and selects it again on every activate event; each made
     * another, for ever.) */
    if (active_window && same_window(w, active_window) && same_window(w, front_active()))
        return;
    bring_to_front(w);
    carbonwg_brought_front(w);
    update_active();
}

void tb_SendBehind(gaddr w, gaddr behind)
{
    /* No window, or one to go behind that isn't in the list (Snoop, whose
     * only window was hidden, sent FrontWindow's nil behind a pointer that
     * was no window): nothing to move, and nothing written through them. */
    if (!w)
        return;
    if (behind && behind != IN_FRONT) {
        gaddr x = wlist();
        while (x && x != behind)
            x = WindowRecord_nextWindow(x);
        if (!x || behind == w)
            return;
    }
    hrgn s;
    hrgn_init(&s);
    rgn_read(WindowRecord_strucRgn(w), &s);
    if (wvisible(w))
        wmhold_will_cover(&s, 0);
    unlink_window(w);
    link_behind(w, behind);
    update_active();
    if (wvisible(w))
        repaint(&s);
    hrgn_free(&s);
}

gaddr tb_FrontWindow(void) { return first_visible(); }

void tb_DrawGrowIcon(gaddr w)
{
    if (!w)
        return;
    gaddr saved = qd_port();
    tb_SetPort(w);
    call_wdef(w, wDrawGIcon, 0);
    tb_SetPort(saved);
}

/* ---------------------------------------------------------------------- */
/* Titles and reference constants */

void tb_SetWTitle(gaddr w, gaddr t)
{
    if (!w)
        return;
    gaddr h = WindowRecord_titleHandle(w);
    uint32_t n = (uint32_t)rd8(t) + 1;
    tb_SetHandleSize(h, (int32_t)n);
    if (tb_GetHandleSize(h) < (int32_t)n)
        return; /* a locked title that can't grow keeps the old one */
    gmemcpy(rd32(h), t, n);
    WindowRecord_set_titleWidth(w, tb_StringWidth(t));
    if (wvisible(w)) {
        hrgn s, c;
        hrgn_init(&s);
        hrgn_init(&c);
        rgn_read(WindowRecord_strucRgn(w), &s);
        rgn_read(WindowRecord_contRgn(w), &c);
        hrgn_op(&s, &s, &c, RGN_DIFF);
        draw_frame(w, &s);
        hrgn_free(&s);
        hrgn_free(&c);
    }
}

void tb_GetWTitle(gaddr w, gaddr t)
{
    if (!w)
        return;
    gaddr h = WindowRecord_titleHandle(w);
    gmemcpy(t, rd32(h), (uint32_t)rd8(rd32(h)) + 1);
}

void tb_SetWRefCon(gaddr w, int32_t data)
{
    if (w)
        WindowRecord_set_refCon(w, data);
}
int32_t tb_GetWRefCon(gaddr w) { return w ? WindowRecord_refCon(w) : 0; }
void tb_SetWindowPic(gaddr w, gaddr p)
{
    if (w)
        WindowRecord_set_windowPic(w, p);
}
gaddr tb_GetWindowPic(gaddr w) { return w ? WindowRecord_windowPic(w) : 0; }

/* ---------------------------------------------------------------------- */
/* Finding windows */

/* Collapse or expand a window of ours: the frame is laid out again, what
 * it uncovered repainted, and expanded content updated. */
static void toggle_collapse(gaddr w)
{
    if (our_wdef(w) < 0)
        return;
    appearance_sound(fourcc(is_collapsed(w) ? "wexp" : "wcol"));
    hrgn old;
    hrgn_init(&old);
    rgn_read(WindowRecord_strucRgn(w), &old);
    bool on = !is_collapsed(w);
    set_collapsed(w, on);
    carbonwg_collapsed(w, on); /* a window group that hides on collapse */
    call_wdef(w, wCalcRgns, 0);
    hrgn now;
    hrgn_init(&now);
    rgn_read(WindowRecord_strucRgn(w), &now);
    hrgn_op(&old, &old, &now, RGN_UNION);
    repaint(&old);
    if (!on) {
        gaddr saved = qd_port();
        tb_SetPort(w);
        tb_InvalRect(w + GrafPort_portRect_off);
        tb_SetPort(saved);
    }
    hrgn_free(&old);
    hrgn_free(&now);
}

/* Window Manager 2.0's collapsing (CollapseWindow, IsWindowCollapsed):
 * only windows our definitions draw can collapse. */
bool wm_is_collapsed(gaddr w) { return is_collapsed(w); }

bool wm_set_collapsed(gaddr w, bool on)
{
    if (our_wdef(w) < 0)
        return false;
    if (is_collapsed(w) != on)
        toggle_collapse(w);
    return true;
}

static void system_features(gaddr w, uint32_t *f);

/* GetWindowFeatures' bits: kWindowCanGrow 1, CanZoom 2, CanCollapse 4,
 * IsModal 8, CanGetWindowRegion 16, HasTitleBar 64. */
uint32_t wm_window_features(gaddr w)
{
    int var = varcode(w), def = our_wdef(w);
    uint32_t f = 16;
    if (def == 0) {
        if (has_grow(var))
            f |= 1;
        if (has_zoom(var))
            f |= 2;
        if (doc_variant(var))
            f |= 4;
        if (is_dialog_variant(var) || var == 5)
            f |= 8;
        if (!is_dialog_variant(var))
            f |= 64;
    } else if (def == 124) {
        f |= 4 | 64;
    }
    system_features(w, &f); /* what the System set for it */
    return f;
}

uint32_t ev_press_count(void);
bool ev_still_down(void);
void ev_wait_tick(void);

/* The visible window whose structure holds the global point, or nil. */
gaddr wm_window_at(uint32_t p)
{
    for (gaddr w = wlist(); w; w = WindowRecord_nextWindow(w)) {
        if (!wvisible(w))
            continue;
        hrgn s;
        hrgn_init(&s);
        rgn_read(WindowRecord_strucRgn(w), &s);
        bool in = hrgn_contains(&s, pt_h(p), pt_v(p));
        hrgn_free(&s);
        if (in)
            return w;
    }
    return 0;
}

/* FindWindow with the text services' windows found too (FindServiceWindow);
 * a flag, not an argument, so the body below stays FindWindow's (its
 * static is saved by that name). */
BB_HOST static bool find_services;

int16_t wm_find_window(uint32_t p, gaddr wpp, bool services)
{
    bool was = find_services;
    find_services = services;
    int16_t part = tb_FindWindow(p, wpp);
    find_services = was;
    return part;
}

int16_t tb_FindWindow(uint32_t p, gaddr wpp)
{
    wr32(wpp, 0);
    idle_wrote(wpp, 4); /* written again below: the answer is in place when idle.c looks */
    int16_t action_part = take_action(wpp, p);
    if (action_part)
        return action_part;
    if (pt_v(p) < (int16_t)rd16(LM_MBarHeight) && pt_v(p) >= 0)
        return inMenuBar;
    for (gaddr w = wlist(); w; w = WindowRecord_nextWindow(w)) {
        if (!wvisible(w))
            continue;
        hrgn s;
        hrgn_init(&s);
        rgn_read(WindowRecord_strucRgn(w), &s);
        bool in = hrgn_contains(&s, pt_h(p), pt_v(p));
        hrgn_free(&s);
        if (!in)
            continue;
        /* A text service's window is in a layer of its own: not one of the
         * program's, so the desktop to it (FindServiceWindow finds it). */
        if (!find_services && tsm_is_service_window(w))
            return inDesk;
        int32_t hit = call_wdef(w, wHit, (int32_t)p);
        if (hit == wNoHit)
            continue;
        wr32(wpp, w);
        if (WindowRecord_windowKind(w) < 0)
            return inSysWindow;
        if (hit == wInCollapseBox) {
            /* Handled here, once per press (programs also call FindWindow
             * to set the cursor): a click in the collapse box. */
            static uint32_t last_press;
            uint32_t press = ev_press_count();
            if (ev_still_down() && press != last_press) {
                last_press = press;
                toggle_collapse(w);
            }
            wr32(wpp, 0);
            return inDesk;
        }
        switch (hit) {
        case wInContent: return inContent;
        case wInDrag: return inDrag;
        case wInGrow: return inGrow;
        case wInGoAway: return inGoAway;
        case wInZoomIn: return inZoomIn;
        default: return inZoomOut;
        }
    }
    /* A desk hook takes clicks on the desktop, through SystemClick. */
    return rd32(LM_DeskHook) ? inSysWindow : inDesk;
}

/* Where in a window a point is (wInContent ... ), for SystemClick. */
int32_t wm_window_hit(gaddr w, uint32_t pt)
{
    int32_t hit = action_hit(w); /* the host frame's close button and the rest */
    return hit ? hit : call_wdef(w, wHit, (int32_t)pt);
}

/* ---------------------------------------------------------------------- */
/* Update regions */

/* Whether a port is a window (in the window list). */
static bool is_window(gaddr p)
{
    if (p && desk_window && same_window(p, desk_window))
        return true;
    for (gaddr w = wlist(); w; w = WindowRecord_nextWindow(w))
        if (same_window(w, p))
            return true;
    return false;
}

static void port_window_update(gaddr r_local_rgn_or_rect, bool is_rect, bool add)
{
    gaddr w = qd_port();
    /* A port that is not a window has no update region (the Window
     * Manager's own port, an offscreen one): nothing to do. */
    if (!w || !is_window(w))
        return;
    hrgn a, u;
    hrgn_init(&a);
    hrgn_init(&u);
    if (is_rect)
        hrgn_rect(&a, qrect_get(r_local_rgn_or_rect));
    else
        rgn_read(r_local_rgn_or_rect, &a);
    int dh, dv;
    port_offset(w, &dh, &dv);
    hrgn_offset(&a, -dh, -dv);
    rgn_read(WindowRecord_updateRgn(w), &u);
    hrgn_op(&u, &u, &a, add ? RGN_UNION : RGN_DIFF);
    rgn_write(WindowRecord_updateRgn(w), &u);
    hrgn_free(&a);
    hrgn_free(&u);
}

void tb_InvalRect(gaddr r) { port_window_update(r, true, true); }
void tb_InvalRgn(gaddr r) { port_window_update(r, false, true); }
void tb_ValidRect(gaddr r) { port_window_update(r, true, false); }
void tb_ValidRgn(gaddr r) { port_window_update(r, false, false); }

static gaddr update_window; /* the window between BeginUpdate and EndUpdate */
static int update_dh, update_dv; /* and its port's origin then */

void tb_BeginUpdate(gaddr w)
{
    if (!w)
        return;
    /* visRgn := visRgn ∩ updateRgn (local); the old visRgn is saved. */
    gaddr save = rd32(LM_SaveVisRgn);
    if (!save) {
        save = tb_NewRgn();
        wr32(LM_SaveVisRgn, save);
    }
    tb_CopyRgn(GrafPort_visRgn(w), save);
    update_window = w;
    port_offset(w, &update_dh, &update_dv);
    hrgn v, u;
    hrgn_init(&v);
    hrgn_init(&u);
    rgn_read(GrafPort_visRgn(w), &v);
    rgn_read(WindowRecord_updateRgn(w), &u);
    int dh, dv;
    port_offset(w, &dh, &dv);
    hrgn_offset(&u, dh, dv);
    hrgn_op(&v, &v, &u, RGN_SECT);
    /* Rootless: what windows in front cover of what it updates is drawn
     * too, into what it keeps there (wm_hold.c's wmhold_back_clip); its
     * visRgn takes it in until EndUpdate. */
    hrgn_offset(&u, -dh, -dv);
    hrgn back;
    hrgn_init(&back);
    if (wmhold_update_begin(w, &u, &back)) {
        hrgn_offset(&back, dh, dv);
        hrgn_op(&v, &v, &back, RGN_UNION);
    }
    hrgn_free(&back);
    rgn_write(GrafPort_visRgn(w), &v);
    tb_SetEmptyRgn(WindowRecord_updateRgn(w));
    hrgn_free(&v);
    hrgn_free(&u);
}

/* The visRgn as it was, in the coordinates the port has now: programs
 * that scroll with SetOrigin may end the update at another origin
 * (Netscape Navigator). */
void tb_EndUpdate(gaddr w)
{
    if (!w)
        return;
    wmhold_update_done(w); /* what it drew where others cover it kept, the screen put back */
    gaddr save = rd32(LM_SaveVisRgn);
    if (!save)
        return;
    tb_CopyRgn(save, GrafPort_visRgn(w));
    int dh, dv;
    port_offset(w, &dh, &dv);
    if (w == update_window && (dh != update_dh || dv != update_dv))
        tb_OffsetRgn(GrafPort_visRgn(w), (int16_t)(dh - update_dh), (int16_t)(dv - update_dv));
    update_window = 0;
    wmhold_poll(); /* a move's hold may be over */
}

bool wm_in_update(void) { return update_window != 0; }

/* Windows Blue Box puts up as a screen (AGL's and DrawSprocket's full
 * screen): on a Mac the program drew on the display itself, with no window
 * to update, so it handles no update event for them.  Their makers redraw
 * them. */
enum { NSELF_DRAWN = 8 };
static struct {
    gaddr w;
    void (*redraw)(gaddr w);
} self_drawn[NSELF_DRAWN];

void wm_set_self_drawn(gaddr w, void (*redraw)(gaddr w))
{
    int free_slot = -1;
    for (int i = 0; i < NSELF_DRAWN; i++) {
        if (self_drawn[i].w == w) {
            self_drawn[i].redraw = redraw;
            if (!redraw)
                self_drawn[i].w = 0;
            return;
        }
        if (!self_drawn[i].w && free_slot < 0)
            free_slot = i;
    }
    if (redraw && free_slot >= 0) {
        self_drawn[free_slot].w = w;
        self_drawn[free_slot].redraw = redraw;
    }
}

static void (*self_drawn_redraw(gaddr w))(gaddr)
{
    for (int i = 0; i < NSELF_DRAWN; i++)
        if (w && self_drawn[i].w == w)
            return self_drawn[i].redraw;
    return NULL;
}

int8_t tb_CheckUpdate(gaddr ev)
{
    for (gaddr w = wlist(); w; w = WindowRecord_nextWindow(w)) {
        if (!wvisible(w))
            continue;
        if (tb_EmptyRgn(WindowRecord_updateRgn(w)))
            continue;
        void (*redraw)(gaddr) = self_drawn_redraw(w);
        if (redraw) {
            gaddr saved = qd_port();
            tb_SetPort(w);
            tb_BeginUpdate(w);
            redraw(w);
            tb_EndUpdate(w);
            tb_SetPort(saved);
            continue;
        }
        /* A window with a picture is the Window Manager's to draw, with no
         * update event (ACE!'s splash, waiting for its updates to end). */
        gaddr pic = WindowRecord_windowPic(w);
        if (pic) {
            gaddr saved = qd_port();
            tb_SetPort(w);
            tb_BeginUpdate(w);
            tb_DrawPicture(pic, w + GrafPort_portRect_off);
            tb_EndUpdate(w);
            tb_SetPort(saved);
            continue;
        }
        wr16(ev, 6); /* updateEvt */
        wr32(ev + 2, w);
        idle_work(); /* an update to draw; none is a query answered */
        return 1;
    }
    if (desk_window && !tb_EmptyRgn(WindowRecord_updateRgn(desk_window))) { /* behind them all */
        wr16(ev, 6);
        wr32(ev + 2, desk_window);
        idle_work();
        return 1;
    }
    return 0;
}

/* The Finder's desktop window: made once, in the current zone (the
 * Finder asks with the system heap current), its port the whole screen,
 * its regions the gray region and all of it to be drawn. */
gaddr wm_new_desk_window(void)
{
    if (desk_window)
        return desk_window;
    gaddr saved = qd_port();
    gaddr w = tb_NewPtr(WindowRecord_SIZEOF, false, true);
    if (!w)
        return 0;
    tb_OpenCPort(w);
    WindowRecord_set_windowKind(w, userKind);
    WindowRecord_set_visible(w, 1);
    WindowRecord_set_strucRgn(w, tb_NewRgn());
    WindowRecord_set_contRgn(w, tb_NewRgn());
    WindowRecord_set_updateRgn(w, tb_NewRgn());
    tb_CopyRgn(rd32(LM_GrayRgn), WindowRecord_strucRgn(w));
    tb_CopyRgn(rd32(LM_GrayRgn), WindowRecord_contRgn(w));
    WindowRecord_set_nextWindow(w, 0);
    tb_SetPort(saved);
    desk_window = w;
    calc_all_vis();
    hrgn gray, covered;
    hrgn_init(&gray);
    hrgn_init(&covered);
    gray_rgn(&gray);
    rgn_read(GrafPort_visRgn(w), &covered);
    rgn_write(WindowRecord_updateRgn(w), &covered);
    hrgn_free(&gray);
    hrgn_free(&covered);
    return w;
}

gaddr wm_desk_window(void) { return desk_window; }

/* Exposed so other managers can repaint after drawing over windows. */
void wm_repaint_all(void) { repaint_all(); }

/* A window the program drags itself, as the floating-window libraries
 * did to keep palettes in front (Apple's DragReferencedWindow, PowerPlant's
 * DragDeskWindow): DragGrayRgn with a copy of its structure region, from a
 * point in it, then MoveWindow by what that returns (BBEdit Lite 4.6's
 * documents).  It is a window drag as DragWindow's is: live, so a rootless
 * host shows the window moving, or moves it itself (the GTK host on
 * Wayland, where only the compositor can, and the window would otherwise
 * stay where it was), and a move from the host's desktop is taken without
 * tracking.  Its end waits for the program's MoveWindow of it, or its next
 * event call (wm_host_requests).  Not saved: it never outlasts an event call. */
BB_HOST static gaddr own_drag_w;

static void own_drag_end(void)
{
    own_drag_w = 0;
    display_window_drag_done();
    wmhold_settle();
}

/* At the next event: a drag of its own the program moved nothing after,
 * ended; the frames the host stopped drawing, drawn here. */
void wm_host_requests(void)
{
    if (own_drag_w) /* not moved after all */
        own_drag_end();
    if (!drop_frames_asked)
        return;
    drop_frames_asked = false;
    frames_dropped = true;
    gaddr saved = qd_port();
    for (gaddr w = wlist(); w; w = WindowRecord_nextWindow(w))
        call_wdef(w, wCalcRgns, 0);
    tb_SetPort(saved);
    calc_all_vis();
    repaint_all();
}

/* The appearance changed under a running program (a resumed one, to the
 * appearance its settings now choose; a theme file already loaded): the
 * frames measured again by the new look, and everything redrawn. */
void machine_change_appearance(int appearance)
{
    g_appearance = appearance;
    frames_dropped = false;
    drop_frames_asked = false;
    gaddr saved = qd_port();
    for (gaddr w = wlist(); w; w = WindowRecord_nextWindow(w))
        call_wdef(w, wCalcRgns, 0);
    tb_SetPort(saved);
    calc_all_vis();
    repaint_all();
    if (rd16(LM_MBarHeight))
        tb_DrawMenuBar();
    display_windows_changed();
}

/* ---------------------------------------------------------------------- */
/* Moving and sizing */

/* The part of a window's structure that shows: within the desktop and
 * not under a visible window in front of it. */
static void visible_struct(gaddr w, hrgn *out)
{
    hrgn tmp;
    hrgn_init(&tmp);
    rgn_read(WindowRecord_strucRgn(w), out);
    gray_rgn(&tmp);
    hrgn_op(out, out, &tmp, RGN_SECT);
    for (gaddr f = wlist(); f && f != w; f = WindowRecord_nextWindow(f)) {
        if (!wvisible(f))
            continue;
        rgn_read(WindowRecord_strucRgn(f), &tmp);
        hrgn_op(out, out, &tmp, RGN_DIFF);
    }
    hrgn_free(&tmp);
}

/* Copy the screen's pixels in rgn - (dh, dv) to rgn. */
static void copy_screen(const hrgn *rgn, int dh, int dv)
{
    pixdst d = qd_port_pixels(wmgr_port());
    qrect box = hrgn_bbox(rgn);
    int bw = box.right - box.left, bh = box.bottom - box.top;
    if (bw <= 0 || bh <= 0)
        return;
    uint32_t *buf = bb_malloc((size_t)bw * (size_t)bh * sizeof *buf, BB_BYTES);
    if (!buf)
        return;
    /* Read everything first: source and destination overlap. */
    for (int pass = 0; pass < 2; pass++)
        for (int y = box.top; y < box.bottom; y++) {
            int n;
            const int16_t *xs = hrgn_row(rgn, y, &n);
            int sy = y - dv;
            if (!xs || y < d.bounds.top || y >= d.bounds.bottom || sy < d.bounds.top || sy >= d.bounds.bottom)
                continue;
            for (int k = 0; k < n; k += 2)
                for (int x = xs[k]; x < xs[k + 1]; x++) {
                    int sx = x - dh;
                    if (x < d.bounds.left || x >= d.bounds.right || sx < d.bounds.left || sx >= d.bounds.right)
                        continue;
                    uint32_t *p = &buf[(size_t)(y - box.top) * (size_t)bw + (size_t)(x - box.left)];
                    if (pass == 0)
                        *p = get_px(&d, sx - d.bounds.left, sy - d.bounds.top);
                    else
                        put_px(&d, x - d.bounds.left, y - d.bounds.top, *p);
                }
        }
    bb_free(buf);
}

void tb_MoveWindow(gaddr w, int16_t h, int16_t v, int8_t front)
{
    if (!w)
        return;
    /* As the Window Manager did: what showed of the window moves with it as
     * pixels, its pending update moves too, and only what that leaves
     * uncovered (where it was, and the parts of it that were hidden) is
     * repainted. Programs need not redraw a window that only moved. */
    /* The move a drag of its own asked for (DragGrayRgn), ended after it. */
    bool own = w == own_drag_w;
    if (own)
        own_drag_w = 0;
    hrgn old, shown, now;
    hrgn_init(&old);
    hrgn_init(&shown);
    hrgn_init(&now);
    rgn_read(WindowRecord_strucRgn(w), &old);
    bool vis = wvisible(w);
    qrect before = global_content(w);
    if (vis) {
        wmhold_will_cover_window(w, h - before.left, v - before.top, true);
        visible_struct(w, &shown);
    }
    gaddr saved = qd_port();
    tb_SetPort(w);
    tb_MovePortTo(h, v);
    tb_SetPort(saved);
    call_wdef(w, wCalcRgns, 0);
    qrect after = global_content(w);
    int dh = after.left - before.left, dv = after.top - before.top;
    hrgn upd;
    hrgn_init(&upd);
    rgn_read(WindowRecord_updateRgn(w), &upd);
    hrgn_offset(&upd, dh, dv);
    rgn_write(WindowRecord_updateRgn(w), &upd);
    hrgn_free(&upd);
    if (vis) {
        hrgn_offset(&shown, dh, dv);
        visible_struct(w, &now);
        hrgn_op(&shown, &shown, &now, RGN_SECT);
        copy_screen(&shown, dh, dv);
        rgn_read(WindowRecord_strucRgn(w), &now);
        hrgn_op(&old, &old, &now, RGN_UNION);
        hrgn_op(&old, &old, &shown, RGN_DIFF);
        repaint(&old);
    } else {
        calc_all_vis();
    }
    if (front)
        tb_SelectWindow(w);
    hrgn_free(&old);
    hrgn_free(&shown);
    hrgn_free(&now);
    carbonwg_moved(w, dh, dv); /* a window group that moves together */
    if (own) {
        wmhold_moved(dh, dv);
        own_drag_end();
    }
}

void tb_SizeWindow(gaddr w, int16_t width, int16_t height, int8_t flag)
{
    if (!w)
        return;
    /* The grown or shrunk window shows whole: the presenters hold the
     * screen as it was until the frame and new content have drawn again,
     * so GrowWindow's resize shows no flash between the erase and the
     * update. */
    bool held = wvisible(w) ? reveal_for(w) : false;
    hrgn old, old_cont, pending;
    hrgn_init(&old);
    hrgn_init(&old_cont);
    hrgn_init(&pending);
    rgn_read(WindowRecord_strucRgn(w), &old);
    rgn_read(WindowRecord_contRgn(w), &old_cont);
    rgn_read(WindowRecord_updateRgn(w), &pending);
    /* Not yet drawn: all of the window that shows still waits for its
     * first update. */
    bool unseen = false;
    if (!flag && wvisible(w) && !hrgn_empty(&pending)) {
        hrgn shown;
        hrgn_init(&shown);
        visible_struct(w, &shown);
        hrgn_op(&shown, &shown, &old_cont, RGN_SECT);
        hrgn_op(&shown, &shown, &pending, RGN_DIFF);
        unseen = hrgn_empty(&shown);
        hrgn_free(&shown);
    }
    gaddr saved = qd_port();
    tb_SetPort(w);
    tb_PortSize(width, height);
    tb_SetPort(saved);
    call_wdef(w, wCalcRgns, 0);
    hrgn now, cont, tmp;
    hrgn_init(&now);
    hrgn_init(&cont);
    hrgn_init(&tmp);
    rgn_read(WindowRecord_strucRgn(w), &now);
    rgn_read(WindowRecord_contRgn(w), &cont);
    /* What changed, as the ROM's SizeWindow had it: what the window no
     * longer covers, its frame drawn again, and the content that is new;
     * what it had and still has stays drawn and valid.  (The whole window
     * erased and invalidated, MolView, sizing its palette to the same size
     * while it drew it, was sent its update again and again.) */
    hrgn_op(&old, &old, &now, RGN_DIFF);
    hrgn_op(&tmp, &now, &cont, RGN_DIFF);
    hrgn_op(&old, &old, &tmp, RGN_UNION);
    hrgn_op(&tmp, &cont, &old_cont, RGN_DIFF);
    hrgn_op(&old, &old, &tmp, RGN_UNION);
    if (wvisible(w)) /* a hidden window changes nothing on the screen */
        repaint(&old);
    hrgn_free(&old_cont);
    hrgn_free(&cont);
    hrgn_free(&tmp);
    if (!flag) {
        /* The caller handles updating the new content itself: sizing adds
         * nothing to the update region, but what was already pending stays
         * (Glypha III sizes its new window and waits for its first update
         * to draw the playfield).  A window sized before it was ever drawn
         * has its first update over all of its new content: Pararena 1.3
         * opens its window the Plus's screen's size, sizes it to the
         * screen and centres its origin, then paints the margins black on
         * that update; left to the old size, they stayed white but for a
         * black box the old window's size in the corner. */
        rgn_read(WindowRecord_contRgn(w), &now);
        if (unseen)
            hrgn_copy(&pending, &now);
        hrgn_op(&pending, &pending, &now, RGN_SECT);
        rgn_write(WindowRecord_updateRgn(w), &pending);
    }
    hrgn_free(&old);
    hrgn_free(&pending);
    hrgn_free(&now);
    if (held)
        wmhold_settle();
}

int32_t tb_PinRect(gaddr r, uint32_t p)
{
    qrect q = qrect_get(r);
    int16_t h = pt_h(p), v = pt_v(p);
    if (h < q.left)
        h = q.left;
    if (h >= q.right)
        h = (int16_t)(q.right - 1);
    if (v < q.top)
        v = q.top;
    if (v >= q.bottom)
        v = (int16_t)(q.bottom - 1);
    return (int32_t)make_pt(v, h);
}

/* Mouse tracking comes from the Event Manager. */
bool ev_still_down(void);
uint32_t ev_mouse_global(void);
void ev_wait_tick(void);

/* Track the mouse until release, the gray outline drawn with XOR; or, for
 * a window a live drag host shows moving (live), no outline: the host is
 * told how far it has gone instead.  The region, the point and the
 * rectangles are in the coordinates whose (0, 0) is (oh, ov) on the
 * screen.  With a slop rectangle the outline follows the mouse pinned in
 * the limit rectangle, goes away while the mouse is outside the slop, and
 * a mouse let go there moves nothing (0x80008000), as DragGrayRgn did;
 * without one (a window's drag) the outline waits while the mouse is
 * outside the limit. */
static int32_t drag_track(gaddr rgn, uint32_t startp, gaddr limit, gaddr slop, int16_t axis, gaddr proc, gaddr live,
                          int oh, int ov)
{
    hrgn shape, moved;
    hrgn_init(&shape);
    hrgn_init(&moved);
    rgn_read(rgn, &shape);
    hrgn_inset(&shape, 0, 0);
    hrgn inner;
    hrgn_init(&inner);
    hrgn_copy(&inner, &shape);
    hrgn_inset(&inner, 1, 1);
    hrgn_op(&shape, &shape, &inner, RGN_DIFF);
    hrgn_offset(&shape, oh, ov);
    gaddr saved = qd_port();
    tb_SetPort(wmgr_port());
    int dh = 0, dv = 0;
    bool shown = false, outside = false;
    qrect lim = qrect_get(limit);
    qrect sl = slop ? qrect_get(slop) : lim;
    uint8_t pat[8];
    gget(pat, LM_DragPattern, 8);
    while (ev_still_down()) {
        drag_hook();
        if (proc) { /* the caller's action procedure, on every pass */
            gaddr sp0 = g_cpu->a[7];
            guest_call(proc);
            guest_result(sp0, 0);
        }
        uint32_t g = ev_mouse_global();
        int mh = pt_h(g) - oh, mv = pt_v(g) - ov;
        /* A live drag is shown pinned in the limit rectangle where the
         * outline would wait or go away (a mouse let go outside the slop
         * still moves nothing): the host has to see the drag to move its
         * window, and on Wayland, where the pointer's Mac place is from the
         * window it is in, a window near the Mac screen's edge is soon
         * dragged past it (BBEdit Lite 4.6's, to the left). */
        bool beyond = mh < lim.left || mh >= lim.right || mv < lim.top || mv >= lim.bottom;
        if (slop) {
            outside = mh < sl.left || mh >= sl.right || mv < sl.top || mv >= sl.bottom;
            if (outside && !live) {
                if (shown)
                    qd_fill_region(wmgr_port(), &moved, pat, patXor);
                shown = false;
                ev_wait_tick();
                continue;
            }
        } else if (beyond && !live) {
            ev_wait_tick();
            continue;
        }
        if (beyond) {
            mh = mh < lim.left ? lim.left : mh >= lim.right ? lim.right - 1 : mh;
            mv = mv < lim.top ? lim.top : mv >= lim.bottom ? lim.bottom - 1 : mv;
        }
        int ndh = mh - pt_h(startp), ndv = mv - pt_v(startp);
        if (axis == 1)
            ndv = 0;
        if (axis == 2)
            ndh = 0;
        if (live) {
            dh = ndh;
            dv = ndv;
            /* Moved on the host once the presenters show what was behind
             * it (wm_hold.c). */
            if (present_hold_ready())
                display_window_drag(live, dh, dv);
        } else if (ndh != dh || ndv != dv || !shown) {
            if (shown)
                qd_fill_region(wmgr_port(), &moved, pat, patXor);
            hrgn_copy(&moved, &shape);
            hrgn_offset(&moved, ndh, ndv);
            qd_fill_region(wmgr_port(), &moved, pat, patXor);
            shown = true;
            dh = ndh;
            dv = ndv;
        }
        ev_wait_tick();
    }
    if (shown)
        qd_fill_region(wmgr_port(), &moved, pat, patXor);
    tb_SetPort(saved);
    hrgn_free(&shape);
    hrgn_free(&moved);
    hrgn_free(&inner);
    if (outside)
        return (int32_t)0x80008000u;
    return (int32_t)make_pt((int16_t)dv, (int16_t)dh);
}

/* The frontmost window the point is in, when the region (in the port
 * whose (0, 0) is (oh, ov) on the screen) is its structure's shape. */
static gaddr own_dragged_window(gaddr rgn, uint32_t startp, int oh, int ov)
{
    if (!rgn || !rd32(rgn))
        return 0;
    qrect r = rgn_bbox(rgn);
    int h = pt_h(startp) + oh, v = pt_v(startp) + ov;
    for (gaddr w = wlist(); w; w = WindowRecord_nextWindow(w)) {
        if (!wvisible(w))
            continue;
        qrect s = rgn_bbox(WindowRecord_strucRgn(w));
        if (h < s.left || h >= s.right || v < s.top || v >= s.bottom)
            continue;
        bool same = r.left + oh == s.left && r.top + ov == s.top && r.right + oh == s.right &&
                    r.bottom + ov == s.bottom;
        return same ? w : 0;
    }
    return 0;
}

/* DragGrayRgn: the region, the point and the rectangles in the current
 * port's coordinates, as a program's window gives them (Jigsaw Puzzle's
 * pieces, DragControl's); the mouse and the outline are the screen's. */
int32_t tb_DragGrayRgn(gaddr rgn, uint32_t startp, gaddr limit, gaddr slop, int16_t axis, gaddr proc)
{
    pixdst d = qd_port_pixels(qd_port());
    int oh = -d.bounds.left, ov = -d.bounds.top;
    gaddr w = display_live_window_drag() ? own_dragged_window(rgn, startp, oh, ov) : 0;
    if (!w)
        return drag_track(rgn, startp, limit, slop, axis, proc, 0, oh, ov);
    if (own_drag_w)
        own_drag_end();
    wmhold_drag_begin(w);
    int nx, ny;
    int32_t moved;
    if (complete_action(w, MACHINE_ACTION_MOVE, &nx, &ny)) {
        /* The host moved its window already: as far, without tracking. */
        qrect c = global_content(w);
        moved = (int32_t)make_pt((int16_t)(ny - c.top), (int16_t)(nx - c.left));
    } else {
        moved = drag_track(rgn, startp, limit, slop, axis, proc, w, oh, ov);
    }
    own_drag_w = w;
    if (moved == 0 || moved == (int32_t)0x80008000u)
        own_drag_end(); /* nowhere: the program won't move it */
    return moved;
}

void tb_DragWindow(gaddr wp, uint32_t p, gaddr rp)
{
    if (!wp)
        return;
    int nx, ny;
    if (complete_action(wp, MACHINE_ACTION_MOVE, &nx, &ny)) {
        /* The host moved its window already: shown whole meanwhile. */
        bool held = display_live_window_drag() && wvisible(wp);
        qrect b0 = rgn_bbox(WindowRecord_strucRgn(wp));
        if (held)
            wmhold_drag_begin(wp);
        tb_MoveWindow(wp, (int16_t)nx, (int16_t)ny, 0);
        if (held) {
            qrect b1 = rgn_bbox(WindowRecord_strucRgn(wp));
            wmhold_moved(b1.left - b0.left, b1.top - b0.top);
        }
        tb_SelectWindow(wp);
        if (held)
            wmhold_settle();
        return;
    }
    /* A second click in the title bar without moving it collapses or
     * expands the window (WindowShade). */
    static gaddr last_w;
    static uint32_t last_ticks, last_p;
    uint32_t now = rd32(LM_Ticks);
    if (wp == last_w && now - last_ticks <= rd32(LM_DoubleTime) && abs(pt_h(p) - pt_h(last_p)) <= 4 &&
        abs(pt_v(p) - pt_v(last_p)) <= 4 && our_wdef(wp) >= 0) {
        last_w = 0;
        while (ev_still_down())
            ev_wait_tick();
        toggle_collapse(wp);
        tb_SelectWindow(wp);
        return;
    }
    gaddr live = display_live_window_drag() && wvisible(wp) ? wp : 0;
    /* Shown whole: the windows behind it with their own pixels while it
     * moves, and the screen as it was until the updates the move leaves
     * are drawn (wm_hold.c). */
    if (live)
        wmhold_drag_begin(wp);
    int32_t d = drag_track(WindowRecord_strucRgn(wp), p, rp, 0, 0, 0, live, 0, 0);
    int16_t dh = pt_h((uint32_t)d), dv = pt_v((uint32_t)d);
    last_w = dh || dv ? 0 : wp;
    last_ticks = now;
    last_p = p;
    if (dh || dv) {
        if (!live)
            wmhold_drop(wp);
        qrect c = global_content(wp), b0 = rgn_bbox(WindowRecord_strucRgn(wp));
        tb_MoveWindow(wp, (int16_t)(c.left + dh), (int16_t)(c.top + dv), 0);
        qrect b1 = rgn_bbox(WindowRecord_strucRgn(wp));
        wmhold_moved(b1.left - b0.left, b1.top - b0.top);
    }
    if (live) /* the window where the host showed it last, its pixels moved there */
        display_window_drag_done();
    tb_SelectWindow(wp);
    wmhold_settle();
}

int32_t tb_GrowWindow(gaddr w, uint32_t startp, gaddr rp)
{
    if (!w)
        return 0;
    int nw, nh;
    if (complete_action(w, MACHINE_ACTION_RESIZE, &nw, &nh)) {
        qrect lim = qrect_get(rp);
        if (nw < lim.left) nw = lim.left;
        if (nh < lim.top) nh = lim.top;
        if (nw > lim.right) nw = lim.right;
        if (nh > lim.bottom) nh = lim.bottom;
        return (int32_t)make_pt((int16_t)nh, (int16_t)nw);
    }
    qrect c = global_content(w);
    qrect lim = qrect_get(rp); /* min and max sizes */
    hrgn outline, inner;
    hrgn_init(&outline);
    hrgn_init(&inner);
    gaddr saved = qd_port();
    tb_SetPort(wmgr_port());
    int last_w = -1, last_h = -1;
    bool shown = false;
    while (ev_still_down()) {
        uint32_t m = ev_mouse_global();
        int nw = c.right - c.left + pt_h(m) - pt_h(startp), nh = c.bottom - c.top + pt_v(m) - pt_v(startp);
        if (nw < lim.left) nw = lim.left;
        if (nh < lim.top) nh = lim.top;
        if (nw > lim.right) nw = lim.right;
        if (nh > lim.bottom) nh = lim.bottom;
        if (nw != last_w || nh != last_h) {
            if (shown)
                qd_fill_region(wmgr_port(), &outline, qd_pat_gray, patXor);
            hrgn_rect(&outline, (qrect){ (int16_t)(c.top - TITLE_HEIGHT - 1), (int16_t)(c.left - 1),
                                         (int16_t)(c.top + nh + 1), (int16_t)(c.left + nw + 1) });
            hrgn_copy(&inner, &outline);
            hrgn_inset(&inner, 1, 1);
            hrgn_op(&outline, &outline, &inner, RGN_DIFF);
            qd_fill_region(wmgr_port(), &outline, qd_pat_gray, patXor);
            shown = true;
            last_w = nw;
            last_h = nh;
        }
        drag_hook();
        ev_wait_tick();
    }
    if (shown)
        qd_fill_region(wmgr_port(), &outline, qd_pat_gray, patXor);
    tb_SetPort(saved);
    hrgn_free(&outline);
    hrgn_free(&inner);
    if (last_w < 0 || (last_w == c.right - c.left && last_h == c.bottom - c.top))
        return 0;
    return (int32_t)make_pt((int16_t)last_h, (int16_t)last_w);
}

/* Ask the WDEF to toggle a box's pressed look, clipped to the window. */
static void toggle_box(gaddr w, int part)
{
    gaddr saved = qd_port();
    gaddr wp = wmgr_port();
    tb_SetPort(wp);
    tb_CopyRgn(WindowRecord_strucRgn(w), GrafPort_clipRgn(wp));
    call_wdef(w, wDraw, part);
    tb_SetRectRgn(GrafPort_clipRgn(wp), -32767, -32767, 32767, 32767);
    tb_SetPort(saved);
}

static int8_t track_box(gaddr w, uint32_t p, int part)
{
    /* Pressed while the mouse is in the box; true if released inside.
     * The theme sounds: 'wclp' pressed, 'wclx' left, 'wcle' entered again,
     * 'wclr' released in it (the zoom box's 'wzm.'). */
    bool inside = true, shown = true;
    const char *snd = part == wInGoAway ? "wcl" : "wzm";
    char kind[5] = { snd[0], snd[1], snd[2], 'p', 0 };
    appearance_sound(fourcc(kind));
    toggle_box(w, part);
    while (ev_still_down()) {
        uint32_t m = ev_mouse_global();
        inside = call_wdef(w, wHit, (int32_t)m) == part;
        if (inside != shown) {
            toggle_box(w, part);
            shown = inside;
            kind[3] = inside ? 'e' : 'x';
            appearance_sound(fourcc(kind));
        }
        drag_hook();
        ev_wait_tick();
    }
    if (shown)
        toggle_box(w, part);
    if (inside) {
        kind[3] = 'r';
        appearance_sound(fourcc(kind));
    }
    return inside;
}

int8_t tb_TrackGoAway(gaddr w, uint32_t p)
{
    if (!w)
        return 0;
    if (complete_action(w, MACHINE_ACTION_CLOSE, NULL, NULL))
        return 1;
    return track_box(w, p, wInGoAway);
}

int8_t tb_TrackBox(gaddr wp, uint32_t pt, int16_t part)
{
    if (!wp)
        return 0;
    if (complete_action(wp, MACHINE_ACTION_ZOOM, NULL, NULL))
        return 1;
    return track_box(wp, pt, part == inZoomIn ? wInZoomIn : wInZoomOut);
}

void tb_ZoomWindow(gaddr wp, int16_t part, int8_t front)
{
    if (!wp)
        return;
    appearance_sound(fourcc(part == inZoomOut ? "wzmo" : "wzmi"));
    /* The whole zoom (the move, the resize and the content erased for its
     * update) shows whole: one hold over all of it, so the inner MoveWindow
     * and SizeWindow do not each flash.  (SizeWindow's own reveal leaves
     * this outer hold be.) */
    bool held = wvisible(wp) ? reveal_for(wp) : false;
    /* As the Window Manager did, with the WStateData in the dataHandle:
     * zooming out keeps the current place as the user state and goes to
     * the standard state; zooming in goes back to the user state. */
    qrect c = global_content(wp), to;
    gaddr z = zoom_state(wp);
    if (z) {
        if (part == inZoomOut) {
            qrect_put(rd32(z), c);
            to = qrect_get(rd32(z) + 8);
        } else {
            to = qrect_get(rd32(z));
        }
    } else {
        /* No states (a definition of the program's own that keeps none):
         * toggle between the current size and the screen. */
        to = std_state();
        if (rect_eq(c, to)) {
            int16_t top = (int16_t)(to.top + 20);
            to = (qrect){ top, 40, (int16_t)(top + g_screen_height / 2), (int16_t)(40 + g_screen_width / 2) };
        }
    }
    tb_MoveWindow(wp, to.left, to.top, front);
    tb_SizeWindow(wp, (int16_t)(to.right - to.left), (int16_t)(to.bottom - to.top), 1);
    /* Then the whole content erased and to be updated, as the ROM's
     * ZoomWindow did: a program draws its zoomed window again from its
     * update (Finder 8.1's and 9.1's icon views kept their old picture
     * where the window had been, a band left white). */
    if (wvisible(wp)) {
        hrgn cont;
        hrgn_init(&cont);
        rgn_read(WindowRecord_contRgn(wp), &cont);
        repaint(&cont);
        hrgn_free(&cont);
    }
    if (held)
        wmhold_settle();
}

/* ---------------------------------------------------------------------- */
/* Lower-level calls used by custom WDEFs and some apps */

void tb_CalcVis(gaddr w) { calc_all_vis(); }
void tb_CalcVisBehind(gaddr w, gaddr clobbered) { calc_all_vis(); }
/* The desktop's pattern drawn where a region (global) meets the uncovered
 * desktop, and nothing more: the Display Manager's DMDrawDesktopRegion.
 * The Finder calls it while it draws its own desktop icons; an update for
 * its desktop window there too (as for desktop a window uncovers) asked
 * it to draw them again, for ever, and Mac OS 9's never got a null event. */
void wm_draw_desktop(gaddr global_rgn)
{
    /* Nothing here recomputes the windows' visRgns: the Finder calls this
     * between BeginUpdate and EndUpdate, and a visRgn made whole again let
     * the rest of its drawing out of the update (Mac OS 9.1's selected disk
     * label repainted black without its name). */
    hrgn area, gray, s;
    hrgn_init(&area);
    hrgn_init(&gray);
    hrgn_init(&s);
    rgn_read(global_rgn, &area);
    gray_rgn(&gray);
    hrgn_op(&area, &area, &gray, RGN_SECT);
    /* Not under the windows in front: in front of the caller's own when it
     * draws in a window (Mac OS 9's Finder draws its desktop in a window
     * of the screen's size at the back), else in front of the desktop. */
    gaddr own = qd_port();
    for (gaddr w = wlist(); w && !same_window(w, own); w = WindowRecord_nextWindow(w)) {
        if (!wvisible(w))
            continue;
        rgn_read(WindowRecord_strucRgn(w), &s);
        hrgn_op(&area, &area, &s, RGN_DIFF);
    }
    if (!hrgn_empty(&area))
        paint_desk(&area);
    hrgn_free(&area);
    hrgn_free(&gray);
    hrgn_free(&s);
}

void tb_PaintOne(gaddr w, gaddr clobbered)
{
    hrgn c;
    hrgn_init(&c);
    rgn_read(clobbered, &c);
    repaint(&c);
    hrgn_free(&c);
}
void tb_PaintBehind(gaddr w, gaddr clobbered) { tb_PaintOne(w, clobbered); }
void tb_ClipAbove(gaddr w)
{
    gaddr wp = wmgr_port();
    hrgn clip, s;
    hrgn_init(&clip);
    hrgn_init(&s);
    gray_rgn(&clip);
    for (gaddr f = wlist(); f && f != w; f = WindowRecord_nextWindow(f)) {
        if (!wvisible(f))
            continue;
        rgn_read(WindowRecord_strucRgn(f), &s);
        hrgn_op(&clip, &clip, &s, RGN_DIFF);
    }
    rgn_write(GrafPort_clipRgn(wp), &clip);
    hrgn_free(&clip);
    hrgn_free(&s);
}
/* SaveOld and DrawNew, for a program that moves or resizes a window by
 * changing its regions itself (HyperCard 2.4 going to a smaller stack):
 * what the window covered before and no longer covers, and what changed
 * between its old and new content, is repainted. */
void tb_SaveOld(gaddr w)
{
    if (!w)
        return;
    rgn_read(WindowRecord_strucRgn(w), &old_struc);
    rgn_read(WindowRecord_contRgn(w), &old_cont);
    old_window = w;
}

void tb_DrawNew(gaddr w, int8_t flag)
{
    if (!w)
        return;
    (void)flag;
    if (w != old_window) {
        repaint_rgn_of(w);
        return;
    }
    old_window = 0;
    hrgn area, now;
    hrgn_init(&area);
    hrgn_init(&now);
    rgn_read(WindowRecord_strucRgn(w), &now);
    hrgn_op(&area, &old_struc, &now, RGN_XOR);
    rgn_read(WindowRecord_contRgn(w), &now);
    hrgn_op(&now, &old_cont, &now, RGN_XOR);
    hrgn_op(&area, &area, &now, RGN_UNION);
    repaint(&area);
    hrgn_free(&area);
    hrgn_free(&now);
}
/* ---------------------------------------------------------------------- */
/* Auxiliary window records (AuxWinHead): handles of awNext, awOwner,
 * awCTable, dialogCItem, awFlags, awReserved, awRefCon, one for each window
 * with colours of its own, and last the default one (no owner) with the
 * default window colour table. */
enum { AUX_SIZE = 28, AW_NEXT = 0, AW_OWNER = 4, AW_CTABLE = 8 };

static gaddr aux_of(gaddr w)
{
    for (gaddr h = rd32(LM_AuxWinHead); h && rd32(h); h = rd32(rd32(h) + AW_NEXT))
        if (rd32(rd32(h) + AW_OWNER) == w)
            return h;
    return 0;
}

/* A window's own content colour (wContentColor in the colour table that
 * SetWinColor or its 'wctb' gave it), as RGB, into rgb; false for one with
 * the default table. */
static bool own_content_color(gaddr w, gaddr rgb)
{
    gaddr h = w ? aux_of(w) : 0;
    gaddr ct = h ? rd32(rd32(h) + AW_CTABLE) : 0;
    if (!ct || !rd32(ct))
        return false;
    gaddr t = rd32(ct);
    int n = (int16_t)rd16(t + 6) + 1;
    for (int i = 0; i < n && i < 256; i++) {
        gaddr e = t + 8 + (uint32_t)i * 8;
        if (rd16(e) == 0) { /* wContentColor */
            gmemcpy(rgb, e + 2, 6);
            return true;
        }
    }
    return false;
}

/* The default: content white, frame, text and highlight black, title bar
 * white (wContentColor .. wTitleBarColor). */
static void make_default_aux(void)
{
    if (aux_of(0))
        return;
    static const uint16_t rgb[5][3] = { { 0xFFFF, 0xFFFF, 0xFFFF }, { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 },
                                        { 0xFFFF, 0xFFFF, 0xFFFF } };
    gaddr ct = tb_NewHandle(8 + 5 * 8, true, true);
    gaddr t = rd32(ct);
    wr16(t + 6, 4); /* ctSize */
    for (int i = 0; i < 5; i++) {
        wr16(t + 8 + (uint32_t)i * 8, (uint16_t)i);
        for (int k = 0; k < 3; k++)
            wr16(t + 8 + (uint32_t)i * 8 + 2 + (uint32_t)k * 2, rgb[i][k]);
    }
    gaddr h = tb_NewHandle(AUX_SIZE, true, true);
    wr32(rd32(h) + AW_CTABLE, ct);
    wr32(LM_AuxWinHead, h);
}

int8_t tb_GetAuxWin(gaddr w, gaddr hp)
{
    gaddr h = w ? aux_of(w) : 0;
    wr32(hp, h ? h : aux_of(0));
    return h != 0;
}

void tb_SetWinColor(gaddr w, gaddr ctab)
{
    if (!w)
        return;
    gaddr h = aux_of(w);
    if (!h) {
        h = tb_NewHandle(AUX_SIZE, false, true);
        if (!h)
            return;
        wr32(rd32(h) + AW_OWNER, w);
        wr32(rd32(h) + AW_NEXT, rd32(LM_AuxWinHead));
        wr32(LM_AuxWinHead, h);
    }
    wr32(rd32(h) + AW_CTABLE, ctab);
    if (w && wvisible(w))
        repaint_rgn_of(w);
}

static void remove_aux(gaddr w)
{
    gaddr prev = 0;
    for (gaddr h = rd32(LM_AuxWinHead); h && rd32(h); prev = h, h = rd32(rd32(h) + AW_NEXT)) {
        if (rd32(rd32(h) + AW_OWNER) != w)
            continue;
        gaddr next = rd32(rd32(h) + AW_NEXT);
        if (prev)
            wr32(rd32(prev) + AW_NEXT, next);
        else
            wr32(LM_AuxWinHead, next);
        tb_DisposeHandle(h);
        return;
    }
}
void tb_SetDeskCPat(gaddr p) {}

/* ---------------------------------------------------------------------- */
/* Initialisation */

/* The Window Manager's ports, covering the screen.  On a Mac they were the
 * system's, there before a program ran, so one may ask for them before its
 * InitGraf (Alley 19 sizes its window from the port's rectangle first
 * thing): their bits and rectangles are the screen's own, not taken from
 * QuickDraw globals the program may not have set up yet. */
void wm_make_ports(void)
{
    if (rd32(LM_WMgrPort))
        return;
    gaddr wp = tb_NewPtr(GrafPort_SIZEOF, true, true);
    gaddr cp = tb_NewPtr(GrafPort_SIZEOF, true, true);
    if (!wp || !cp)
        return;
    wr32(LM_WMgrPort, wp);
    wr32(LM_WMgrCPort, cp);
    gaddr saved = qd_port();
    tb_OpenCPort(cp);
    tb_OpenPort(wp);
    tb_SetPort(saved);
    qrect screen = { 0, 0, (int16_t)g_screen_height, (int16_t)g_screen_width };
    BitMap_set_baseAddr(wp + GrafPort_portBits_off, rd32(LM_ScrnBase));
    BitMap_set_rowBytes(wp + GrafPort_portBits_off, (int16_t)qd_screen_row_bytes());
    qrect_put(wp + GrafPort_portBits_off + BitMap_bounds_off, screen);
    gaddr ports[2] = { wp, cp };
    for (int i = 0; i < 2; i++) {
        qrect_put(ports[i] + GrafPort_portRect_off, screen);
        tb_RectRgn(GrafPort_visRgn(ports[i]), ports[i] + GrafPort_portRect_off);
    }
}

void tb_InitWindows(void)
{
    wm_make_ports();
    gaddr wp = rd32(LM_WMgrPort);
    if (rd32(LM_WindowList)) {
        /* Called again with windows open (Installer 4's licence viewer does
           this after making its dialog, and goes on drawing in it): the
           windows, the screen and the current port stay. */
        return;
    }
    wr32(LM_WindowList, 0);
    active_window = 0;
    old_window = 0;
    floats_hidden = false;
    desk_window = 0;
    memset(self_drawn, 0, sizeof self_drawn);
    float_layer = false;
    floats_inactive = false;
    nhidden_floats = 0;
    ndisposed = 0;
    wr32(LM_CurActivate, 0);
    wr32(LM_CurDeactive, 0);
    gput(LM_DeskPattern, qd_pat_gray, 8);
    gput(LM_DragPattern, qd_pat_gray, 8);
    make_default_aux();
    wr32(LM_DeskHook, 0);
    wr32(LM_DragHook, 0);
    int mbar = (int16_t)rd16(LM_MBarHeight) ? (int16_t)rd16(LM_MBarHeight) : machine_menu_bar_height();
    wr16(LM_MBarHeight, (uint16_t)mbar);

    set_desk(mbar);
    hrgn gray, bar;
    hrgn_init(&gray);
    hrgn_init(&bar);
    gray_rgn(&gray);
    hrgn_rect(&bar, (qrect){ 0, 0, (int16_t)mbar, (int16_t)g_screen_width });

    /* Paint: black screen corners, white menu bar, gray desk. */
    gaddr saved = qd_port();
    tb_SetPort(wp);
    hrgn all;
    hrgn_init(&all);
    hrgn_rect(&all, (qrect){ 0, 0, (int16_t)g_screen_height, (int16_t)g_screen_width });
    qd_fill_region(wp, &all, qd_pat_black, patCopy);
    hrgn rounded;
    hrgn_init(&rounded);
    qd_rrect_region(&rounded, (qrect){ 0, 0, (int16_t)g_screen_height, (int16_t)g_screen_width }, 16, 16);
    hrgn_op(&bar, &bar, &rounded, RGN_SECT);
    qd_fill_region(wp, &bar, qd_pat_white, patCopy);
    tb_SetPort(saved);
    paint_desk(&gray);
    hrgn_free(&all);
    hrgn_free(&rounded);
    hrgn_free(&gray);
    hrgn_free(&bar);
    wr8(LM_WWExist, 0);
    /* As in the ROM, the Window Manager port is left current: with Color
       QuickDraw the colour one, whose pixel map programs read the screen's
       depth from (Sokoban 3D: GetGWorld, GetGWorldPixMap); without it, on a
       Plus or an SE, the one port there was, whose portBits programs point
       at buffers of their own (Down Hill Racer draws its pictures there). */
    tb_SetPort(hw_machine()->color_qd ? rd32(LM_WMgrCPort) : wp);
}

int16_t tb_GetWVariant(gaddr w) { return w ? varcode(w) : 0; }

/* ---------------------------------------------------------------------- */
/* Mac OS 8's additions (WindowsLib): classes, features and regions of
 * the windows our definitions draw, collapsing, floating windows (those
 * WDEF 124 draws), content colours, properties, and proxies (none). */

enum {
    kAlertWindowClass = 1, kMovableAlertWindowClass, kModalWindowClass, kMovableModalWindowClass,
    kFloatingWindowClass, kDocumentWindowClass, kUtilityWindowClass = 8, kHelpWindowClass = 10, kSheetWindowClass,
    kToolbarWindowClass, kPlainWindowClass, kSheetAlertWindowClass = 15, kAltPlainWindowClass,
};
enum {
    kWindowCloseBoxAttribute = 1 << 0, kWindowHorizontalZoomAttribute = 1 << 1, kWindowVerticalZoomAttribute = 1 << 2,
    kWindowCollapseBoxAttribute = 1 << 3, kWindowResizableAttribute = 1 << 4, kWindowSideTitlebarAttribute = 1 << 5,
};
enum {
    kWindowCanGrow = 1 << 0, kWindowCanZoom = 1 << 1, kWindowCanCollapse = 1 << 2, kWindowIsModal = 1 << 3,
    kWindowCanGetWindowRegion = 1 << 4, kWindowIsAlert = 1 << 5, kWindowHasTitleBar = 1 << 6,
};
enum {
    kWindowTitleBarRgn = 0, kWindowTitleTextRgn, kWindowCloseBoxRgn, kWindowZoomBoxRgn, kWindowDragRgn = 5,
    kWindowGrowRgn, kWindowCollapseBoxRgn, kWindowStructureRgn = 32, kWindowContentRgn, kWindowUpdateRgn,
    kWindowGlobalPortRgn = 40,
};
enum {
    errInvalidWindowPtr = -5600, errUnsupportedWindowAttributesForClass = -5601, errWindowDoesNotHaveProxy = -5602,
    errWindowPropertyNotFound = -5604, errUnrecognizedWindowClass = -5605,
};


gaddr tb_FrontNonFloatingWindow(void)
{
    gaddr ghost = rd32(LM_GhostWindow);
    for (gaddr w = wlist(); w; w = WindowRecord_nextWindow(w))
        if (wvisible(w) && w != ghost && !is_floating(w) && !tsm_is_service_window(w))
            return w;
    return 0;
}

int8_t tb_IsValidWindowPtr(gaddr w) { return w && is_window(w); }

static uint32_t class_of(gaddr w)
{
    int var = varcode(w), def = our_wdef(w);
    uint32_t cls = carbonwm_class(w);
    if (cls)
        return cls;
    cls = kDocumentWindowClass;
    if (def == 124)
        cls = kFloatingWindowClass;
    else if (def == 0 && (var == 1 || var == 3))
        cls = WindowRecord_windowKind(w) == dialogKind ? kModalWindowClass : kPlainWindowClass;
    else if (def == 0 && var == 2)
        cls = kPlainWindowClass;
    else if (def == 0 && var == 5)
        cls = kMovableModalWindowClass;
    return cls;
}

static uint8_t kept_in_front(gaddr w)
{
    switch (class_of(w)) {
    case kAlertWindowClass:
    case kMovableAlertWindowClass:
    case kModalWindowClass:
    case kMovableModalWindowClass:
    case kSheetWindowClass:
    case kSheetAlertWindowClass: return MACHINE_WINDOW_IN_FRONT | MACHINE_WINDOW_MODAL;
    case kFloatingWindowClass:
    case kUtilityWindowClass:
    case kToolbarWindowClass: return MACHINE_WINDOW_IN_FRONT;
    default: return 0;
    }
}

int16_t tb_GetWindowClass(gaddr w, gaddr outClass)
{
    if (!is_window(w))
        return errInvalidWindowPtr;
    if (outClass)
        wr32(outClass, class_of(w));
    return noErr;
}

static uint32_t attributes_of(gaddr w)
{
    int var = varcode(w), def = our_wdef(w);
    uint32_t a = WindowRecord_goAwayFlag(w) ? kWindowCloseBoxAttribute : 0;
    if (def == 0 && doc_variant(var)) {
        a |= kWindowCollapseBoxAttribute;
        if (has_zoom(var))
            a |= kWindowHorizontalZoomAttribute | kWindowVerticalZoomAttribute;
        if (has_grow(var))
            a |= kWindowResizableAttribute;
    } else if (def == 124) {
        a |= kWindowCollapseBoxAttribute;
        if (float_zoom(var))
            a |= kWindowHorizontalZoomAttribute | kWindowVerticalZoomAttribute;
        if (float_grow(var))
            a |= kWindowResizableAttribute;
        if (float_side(var))
            a |= kWindowSideTitlebarAttribute;
    }
    return a;
}

int16_t tb_GetWindowAttributes(gaddr w, gaddr outAttributes)
{
    if (!is_window(w))
        return errInvalidWindowPtr;
    if (outAttributes)
        wr32(outAttributes, attributes_of(w) | carbonwm_attributes(w));
    return noErr;
}

/* GetWindowFeatures(w, &features): what its definition does; nothing
 * for the program's own definitions. */
int16_t tb_GetWindowFeatures(gaddr w, gaddr outFeatures)
{
    if (!is_window(w))
        return errInvalidWindowPtr;
    int var = varcode(w), def = our_wdef(w);
    uint32_t a = attributes_of(w), f = 0;
    if (def >= 0) {
        f = kWindowCanGetWindowRegion;
        if (a & kWindowResizableAttribute)
            f |= kWindowCanGrow;
        if (a & kWindowHorizontalZoomAttribute)
            f |= kWindowCanZoom;
        if (a & kWindowCollapseBoxAttribute)
            f |= kWindowCanCollapse;
        if (def == 124 || doc_variant(var) || var == 5)
            f |= kWindowHasTitleBar;
        if (def == 0 && (var == 1 || var == 5))
            f |= kWindowIsModal;
    }
    system_features(w, &f); /* what the System set for it */
    if (outFeatures)
        wr32(outFeatures, f);
    return noErr;
}

/* The bounding box of the points in the title bar where the definition
 * reports a part (its hit test, the window taken as active). */
static qrect part_box(gaddr w, qrect bar, int part)
{
    qrect box = { 0, 0, 0, 0 };
    bool any = false;
    uint8_t hil = WindowRecord_hilited(w);
    WindowRecord_set_hilited(w, 1);
    for (int v = bar.top; v < bar.bottom; v++)
        for (int h = bar.left; h < bar.right; h++) {
            if (call_wdef(w, wHit, (int32_t)((uint32_t)(uint16_t)v << 16 | (uint16_t)h)) != part)
                continue;
            if (!any)
                box = (qrect){ (int16_t)v, (int16_t)h, (int16_t)(v + 1), (int16_t)(h + 1) };
            box.top = (int16_t)(v < box.top ? v : box.top);
            box.left = (int16_t)(h < box.left ? h : box.left);
            box.bottom = (int16_t)(v + 1 > box.bottom ? v + 1 : box.bottom);
            box.right = (int16_t)(h + 1 > box.right ? h + 1 : box.right);
            any = true;
        }
    WindowRecord_set_hilited(w, hil);
    return box;
}

/* GetWindowRegion(w, code, rgn): global coordinates. */
int16_t tb_GetWindowRegion(gaddr w, uint16_t code, gaddr rgn)
{
    if (!is_window(w) || !rgn)
        return errInvalidWindowPtr;
    hrgn r, s, c;
    hrgn_init(&r);
    hrgn_init(&s);
    hrgn_init(&c);
    rgn_read(WindowRecord_strucRgn(w), &s);
    rgn_read(WindowRecord_contRgn(w), &c);
    qrect sb = hrgn_bbox(&s), cb = hrgn_bbox(&c);
    /* the title bar: the frame above the content, or beside it */
    qrect bar = cb.top > sb.top ? (qrect){ sb.top, sb.left, cb.top, sb.right }
              : cb.left > sb.left ? (qrect){ sb.top, sb.left, sb.bottom, cb.left }
                                  : (qrect){ 0, 0, 0, 0 };
    if (is_collapsed(w))
        bar = sb;
    int16_t e = noErr;
    switch (code) {
    case kWindowStructureRgn: hrgn_op(&r, &s, &s, RGN_UNION); break;
    case kWindowContentRgn: hrgn_op(&r, &c, &c, RGN_UNION); break;
    case kWindowUpdateRgn: rgn_read(WindowRecord_updateRgn(w), &r); break;
    case kWindowGlobalPortRgn: hrgn_rect(&r, global_content(w)); break;
    case kWindowTitleBarRgn:
    case kWindowDragRgn:
    case kWindowTitleTextRgn:
        if (our_wdef(w) >= 0 && bar.bottom > bar.top)
            hrgn_rect(&r, bar);
        break;
    case kWindowCloseBoxRgn:
    case kWindowZoomBoxRgn:
    case kWindowCollapseBoxRgn:
        if (our_wdef(w) >= 0 && bar.bottom > bar.top)
            hrgn_rect(&r, part_box(w, bar, code == kWindowCloseBoxRgn ? wInGoAway
                                          : code == kWindowZoomBoxRgn  ? wInZoomIn
                                                                       : wInCollapseBox));
        break;
    case kWindowGrowRgn:
        if (attributes_of(w) & kWindowResizableAttribute && !is_collapsed(w))
            hrgn_rect(&r, (qrect){ (int16_t)(cb.bottom - 15), (int16_t)(cb.right - 15), cb.bottom, cb.right });
        break;
    default: e = paramErr; break;
    }
    rgn_write(rgn, &r);
    hrgn_free(&r);
    hrgn_free(&s);
    hrgn_free(&c);
    return e;
}

int8_t tb_IsWindowCollapsable(gaddr w) { return is_window(w) && (attributes_of(w) & kWindowCollapseBoxAttribute); }
int8_t tb_IsWindowCollapsed(gaddr w) { return is_window(w) && is_collapsed(w); }

int16_t tb_CollapseWindow(gaddr w, int8_t collapse)
{
    if (!is_window(w))
        return errInvalidWindowPtr;
    if (!tb_IsWindowCollapsable(w))
        return errUnsupportedWindowAttributesForClass;
    if (is_collapsed(w) != (collapse != 0))
        toggle_collapse(w);
    return noErr;
}

int16_t tb_CollapseAllWindows(int8_t collapse)
{
    for (gaddr w = wlist(); w; w = WindowRecord_nextWindow(w))
        if (wvisible(w) && tb_IsWindowCollapsable(w) && is_collapsed(w) != (collapse != 0))
            toggle_collapse(w);
    return noErr;
}

/* The procID a class and attributes call for, or -1. */
int16_t wm_class_proc(uint32_t windowClass, uint32_t attributes)
{
    bool zoom = attributes & (kWindowHorizontalZoomAttribute | kWindowVerticalZoomAttribute);
    bool grow = attributes & kWindowResizableAttribute;
    switch (windowClass) {
    case kDocumentWindowClass: return (int16_t)(zoom ? (grow ? 8 : 12) : (grow ? 0 : 4));
    /* (CarbonLib's utility windows float) */
    case kFloatingWindowClass:
    case kUtilityWindowClass:
        return (int16_t)(124 * 16 + (grow ? 2 : 0) + (zoom ? 4 : 0) + (attributes & kWindowSideTitlebarAttribute ? 8 : 0));
    /* (sheets, which CarbonLib shows app-modal, are modal dialog boxes) */
    case kAlertWindowClass:
    case kModalWindowClass:
    case kSheetWindowClass:
    case kSheetAlertWindowClass: return 1;
    case kMovableAlertWindowClass:
    case kMovableModalWindowClass: return 5;
    /* (help tags, toolbars and the other plain windows: plain boxes) */
    case kPlainWindowClass:
    case kHelpWindowClass:
    case kToolbarWindowClass:
    case kAltPlainWindowClass: return 2;
    default: return -1;
    }
}

/* CreateNewWindow(class, attributes, contentBounds, &window): a colour
 * window of the definition the class and attributes call for, hidden. */
int16_t tb_CreateNewWindow(uint32_t windowClass, uint32_t attributes, gaddr bounds, gaddr outWindow)
{
    if (!bounds || !outWindow)
        return paramErr;
    int16_t proc = wm_class_proc(windowClass, attributes);
    if (proc < 0)
        return errUnrecognizedWindowClass;
    gaddr title = mm_scratch_ptr(2, true);
    gaddr w = new_window(0, qrect_get(bounds), title, false, proc, IN_FRONT, (attributes & kWindowCloseBoxAttribute) != 0,
                         0, true);
    tb_DisposePtr(title);
    if (w && windowClass != kDocumentWindowClass && windowClass != kFloatingWindowClass &&
        windowClass != kUtilityWindowClass)
        WindowRecord_set_windowKind(w, dialogKind);
    if (w)
        carbonwm_set_class(w, windowClass, attributes);
    wr32(outWindow, w);
    return w ? noErr : memFullErr;
}

/* Floating windows hidden together (those that were showing), and shown
 * again. */
int16_t tb_InitFloatingWindows(void)
{
    float_layer = true;
    /* Floating windows already made come to the front, in their order. */
    gaddr floats[64];
    int n = 0;
    for (gaddr w = wlist(); w && n < 64; w = WindowRecord_nextWindow(w))
        if (is_floating(w))
            floats[n++] = w;
    for (int i = n - 1; i >= 0; i--) {
        unlink_window(floats[i]);
        link_behind(floats[i], IN_FRONT);
    }
    if (n)
        repaint_all();
    update_active();
    return noErr;
}
int8_t tb_AreFloatingWindowsVisible(void) { return !floats_hidden; }

void wm_set_floats_active(bool on)
{
    floats_inactive = !on;
    update_active();
}
bool wm_floats_active(void) { return !floats_inactive; }

static int16_t show_floats(bool show)
{
    if (floats_hidden == !show)
        return noErr;
    floats_hidden = !show;
    if (show) {
        for (int i = 0; i < nhidden_floats; i++)
            if (is_window(hidden_floats[i]))
                tb_ShowHide(hidden_floats[i], true);
        nhidden_floats = 0;
        return noErr;
    }
    for (gaddr w = wlist(); w; w = WindowRecord_nextWindow(w))
        if (is_floating(w) && wvisible(w) && nhidden_floats < 32)
            hidden_floats[nhidden_floats++] = w;
    for (int i = 0; i < nhidden_floats; i++)
        tb_ShowHide(hidden_floats[i], false);
    return noErr;
}

int16_t tb_ShowFloatingWindows(void) { return show_floats(true); }
int16_t tb_HideFloatingWindows(void) { return show_floats(false); }

/* Content colours: the window port's background, and what Get answers. */
static struct {
    gaddr w;
    uint16_t rgb[3];
} content_colors[32];

/* A content colour set for the window (SetWindowContentColor, or the
 * Appearance Manager's SetThemeWindowBackground): the window is erased in
 * its port's background from then on, not its colour table's. */
void wm_note_content_color(gaddr w, const uint16_t rgb[3])
{
    int slot = -1;
    for (int i = 0; i < 32; i++)
        if (content_colors[i].w == w) {
            slot = i;
            break;
        }
    for (int i = 0; i < 32 && slot < 0; i++)
        if (!content_colors[i].w || !is_window(content_colors[i].w))
            slot = i;
    if (slot >= 0) {
        content_colors[slot].w = w;
        for (int k = 0; k < 3; k++)
            content_colors[slot].rgb[k] = rgb[k];
    }
}

static void forget_content_color(gaddr w)
{
    for (int i = 0; i < 32; i++)
        if (content_colors[i].w == w)
            content_colors[i].w = 0;
}

static bool has_content_color(gaddr w)
{
    for (int i = 0; i < 32; i++)
        if (content_colors[i].w == w)
            return true;
    return false;
}

int16_t tb_SetWindowContentColor(gaddr w, gaddr color)
{
    if (!is_window(w) || !color)
        return errInvalidWindowPtr;
    uint16_t rgb[3] = { rd16(color), rd16(color + 2), rd16(color + 4) };
    wm_note_content_color(w, rgb);
    gaddr saved = qd_port();
    tb_SetPort(w);
    tb_RGBBackColor(color);
    tb_SetPort(saved);
    return noErr;
}

int16_t tb_GetWindowContentColor(gaddr w, gaddr color)
{
    if (!is_window(w) || !color)
        return errInvalidWindowPtr;
    for (int i = 0; i < 32; i++)
        if (content_colors[i].w == w) {
            for (int k = 0; k < 3; k++)
                wr16(color + (uint32_t)k * 2, content_colors[i].rgb[k]);
            return noErr;
        }
    /* the window's colour table's content colour, or white */
    gaddr h = aux_of(w) ? aux_of(w) : aux_of(0);
    gaddr ct = h ? rd32(rd32(h) + AW_CTABLE) : 0;
    for (int k = 0; k < 3; k++)
        wr16(color + (uint32_t)k * 2, ct && rd32(ct) ? rd16(rd32(ct) + 8 + 2 + (uint32_t)k * 2) : 0xFFFF);
    return noErr;
}

/* Properties: a program's data kept with a window, by creator and tag. */
typedef struct {
    gaddr w;
    uint32_t creator, tag, size;
    uint8_t *data;
} window_property;
static window_property *props;
static int nprops, maxprops;

static window_property *find_property(gaddr w, uint32_t creator, uint32_t tag)
{
    for (int i = 0; i < nprops; i++)
        if (props[i].w == w && props[i].creator == creator && props[i].tag == tag)
            return &props[i];
    return NULL;
}

/* The features WindowsLib's SetWindowFeatures gave a window: a property
 * of the System's ('macs' 'feat'). */
static void system_features(gaddr w, uint32_t *f)
{
    window_property *p = find_property(w, 0x6D616373, 0x66656174);
    if (p && p->size == 4)
        *f = (uint32_t)p->data[0] << 24 | (uint32_t)p->data[1] << 16 | (uint32_t)p->data[2] << 8 | p->data[3];
}

int16_t tb_SetWindowProperty(gaddr w, uint32_t creator, uint32_t tag, uint32_t size, gaddr buffer)
{
    if (!is_window(w))
        return errInvalidWindowPtr;
    window_property *p = find_property(w, creator, tag);
    if (!p) {
        if (nprops == maxprops) {
            int n = maxprops ? maxprops * 2 : 16;
            window_property *more = bb_realloc(props, sizeof *props * (size_t)n, BB_TAG(window_property));
            if (!more)
                return memFullErr;
            props = more;
            maxprops = n;
        }
        p = &props[nprops++];
        *p = (window_property){ w, creator, tag, 0, NULL };
    }
    uint8_t *d = bb_malloc(size ? size : 1, BB_BYTES);
    if (!d)
        return memFullErr;
    if (size && buffer)
        gget(d, buffer, size);
    bb_free(p->data);
    p->data = d;
    p->size = size;
    return noErr;
}

int16_t tb_GetWindowProperty(gaddr w, uint32_t creator, uint32_t tag, uint32_t bufferSize, gaddr actualSize,
                             gaddr buffer)
{
    window_property *p = find_property(w, creator, tag);
    if (!p)
        return errWindowPropertyNotFound;
    uint32_t n = p->size < bufferSize ? p->size : bufferSize;
    if (buffer && n) {
        gput(buffer, p->data, n);
        idle_wrote(buffer, n);
    }
    if (actualSize) {
        wr32(actualSize, n);
        idle_wrote(actualSize, 4);
    }
    return noErr;
}

int16_t tb_GetWindowPropertySize(gaddr w, uint32_t creator, uint32_t tag, gaddr size)
{
    window_property *p = find_property(w, creator, tag);
    if (!p)
        return errWindowPropertyNotFound;
    if (size)
        wr32(size, p->size);
    return noErr;
}

int16_t tb_RemoveWindowProperty(gaddr w, uint32_t creator, uint32_t tag)
{
    window_property *p = find_property(w, creator, tag);
    if (!p)
        return errWindowPropertyNotFound;
    bb_free(p->data);
    *p = props[--nprops];
    return noErr;
}

/* A window's properties go with it. */
static void forget_properties(gaddr w)
{
    for (int i = 0; i < nprops;)
        if (props[i].w == w) {
            bb_free(props[i].data);
            props[i] = props[--nprops];
        } else {
            i++;
        }
}

/* Proxies (the title bar's document icon) are not shown: there is none
 * to get, and setting one is taken. */
int16_t tb_SetWindowProxyFSSpec(gaddr w, gaddr spec) { return is_window(w) ? noErr : errInvalidWindowPtr; }
int16_t tb_GetWindowProxyFSSpec(gaddr w, gaddr spec) { return errWindowDoesNotHaveProxy; }
int16_t tb_SetWindowProxyAlias(gaddr w, gaddr alias) { return is_window(w) ? noErr : errInvalidWindowPtr; }
int16_t tb_GetWindowProxyAlias(gaddr w, gaddr alias) { return errWindowDoesNotHaveProxy; }
int16_t tb_SetWindowProxyCreatorAndType(gaddr w, uint32_t creator, uint32_t type, int16_t vref)
{
    return is_window(w) ? noErr : errInvalidWindowPtr;
}
int16_t tb_RemoveWindowProxy(gaddr w) { return is_window(w) ? noErr : errInvalidWindowPtr; }
int16_t tb_SetWindowProxyIcon(gaddr w, gaddr icon) { return is_window(w) ? noErr : errInvalidWindowPtr; }
int16_t tb_GetWindowProxyIcon(gaddr w, gaddr icon) { return errWindowDoesNotHaveProxy; }

/* The modified flag (shown by nothing here). */
static gaddr modified[32];

int16_t tb_SetWindowModified(gaddr w, int8_t on)
{
    if (!is_window(w))
        return errInvalidWindowPtr;
    int at = -1, free_slot = -1;
    for (int i = 0; i < 32; i++) {
        if (modified[i] == w)
            at = i;
        else if (free_slot < 0 && (!modified[i] || !is_window(modified[i])))
            free_slot = i;
    }
    if (!on && at >= 0)
        modified[at] = 0;
    else if (on && at < 0 && free_slot >= 0)
        modified[free_slot] = w;
    return noErr;
}

int8_t tb_IsWindowModified(gaddr w)
{
    for (int i = 0; i < 32; i++)
        if (w && modified[i] == w)
            return 1;
    return 0;
}

/* ---------------------------------------------------------------------- */
/* For CarbonLib's Window Manager calls (carbon_wm.c) */

bool wm_is_window(gaddr w) { return w && is_window(w); }

/* The FindWindow part code a global point has in a window (inDesk when
 * the window's definition says it's not in it). */
int16_t wm_hit_part(gaddr w, uint32_t p)
{
    if (!wvisible(w))
        return inDesk;
    hrgn s;
    hrgn_init(&s);
    rgn_read(WindowRecord_strucRgn(w), &s);
    bool in = hrgn_contains(&s, pt_h(p), pt_v(p));
    hrgn_free(&s);
    int32_t hit = in ? call_wdef(w, wHit, (int32_t)p) : wNoHit;
    switch (hit) {
    case wNoHit: return inDesk;
    case wInContent: return inContent;
    case wInDrag: return inDrag;
    case wInGrow: return inGrow;
    case wInGoAway: return inGoAway;
    case wInZoomIn: return inZoomIn;
    case wInZoomOut: return inZoomOut;
    case wInCollapseBox: return 11; /* inCollapseBox */
    default: return inDrag;
    }
}

/* A window's zoom states (its WStateData handle), or 0; the standard
 * state a window zooms to. */
gaddr wm_zoom_state(gaddr w) { return zoom_state(w); }
qrect wm_std_state(void) { return std_state(); }

/* A window given another definition (when defproc isn't 0, the old one
 * told it's disposed of and the new one that it's new) or variation (when
 * var isn't -1): its regions worked out again and the screen redrawn. */
void wm_redefine(gaddr w, gaddr defproc, int16_t var)
{
    hrgn old;
    hrgn_init(&old);
    rgn_read(WindowRecord_strucRgn(w), &old);
    gaddr saved = qd_port();
    if (defproc) {
        call_wdef(w, wDispose, 0);
        WindowRecord_set_windowDefProc(w, defproc);
    }
    if (var >= 0)
        set_varcode(w, var);
    if (defproc)
        call_wdef(w, wNew, 0);
    call_wdef(w, wCalcRgns, 0);
    tb_SetPort(saved);
    if (wvisible(w)) {
        hrgn now;
        hrgn_init(&now);
        rgn_read(WindowRecord_strucRgn(w), &now);
        hrgn_op(&old, &old, &now, RGN_UNION);
        repaint(&old);
        hrgn_free(&now);
    } else {
        calc_all_vis();
    }
    hrgn_free(&old);
}
