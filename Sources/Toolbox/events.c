/*
 * Event Manager.
 *
 * The host posts mouse and keyboard input (machine_post_*), possibly from
 * another thread; the guest takes it in priority order: activate events,
 * then queued input, then update events, then null events.
 */
#include <pthread.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "bbclock.h"
#include "carbon_events.h"
#include "machine.h"
#include "qd_internal.h"
#include "filemgr_internal.h"
#include "tb_internal.h"
#include "trap.h"

enum { nullEvent = 0, mouseDown, mouseUp, keyDown, keyUp, autoKey, updateEvt, diskEvt, activateEvt, osEvt = 15 };
enum { activeFlag = 1, btnState = 0x80, cmdKey = 0x100, shiftKey = 0x200, alphaLock = 0x400, optionKey = 0x800,
       controlKey = 0x1000 };

typedef struct {
    int16_t what;
    uint32_t message;
    uint32_t when;
    uint32_t where;
    uint16_t modifiers;
    bool menubar; /* a press in the menu bar for a host menu, not yet seen by Button */
    bool mounted; /* a disk-inserted event whose disk the File Manager was asked to mount */
    bool wheel;   /* a step of the host's scroll wheel (ev_post_wheel_click) */
} event;

#define QSIZE 64
static event queue[QSIZE];
static int qhead, qtail;
static uint32_t qversion; /* changes with the queue, for its low-memory copy */
static void mirror_queue(void);
BB_HOST static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
BB_HOST static pthread_cond_t arrived = PTHREAD_COND_INITIALIZER;
static int16_t mouse_h, mouse_v;
/* Moving the cursor themselves (games recentring it to read the mouse's
 * motion): the position last written to low memory, the program's moves
 * counted, and when it last moved it. */
static uint32_t written_pt;
/* Since boot: the first sync writes the mouse without looking for a move;
 * waiting, caught between a program's cursor writes and its CrsrNew. */
static bool synced, waiting;
static uint32_t warps;
static uint64_t last_warp_ns;
static double frac_h, frac_v; /* captured motion's fractions of a pixel */
/* The mouse's own motion not yet reported to an ADB service routine:
 * from the host, never from the program moving the cursor (a program
 * reading ADB packets and recentring the cursor, as Apeiron does, would
 * otherwise see each recentring as the mouse moving back). */
static int motion_h, motion_v;
/* All of the mouse's own motion since boot, for InputSprocket's deltas,
 * and when a program last read it (the host then captures the mouse). */
static int32_t total_h, total_v;
static bool relative_read;
static uint64_t last_relative_ns;
#define LM_CrsrNew 0x08CEu    /* Byte: nonzero when the cursor must be redrawn at RawMouse */
static bool button_down;
static uint32_t presses, key_presses; /* counted, so a quick click is never missed */
/* Where the button last went down, as a menu opened by that press asks:
 * the mouse may have moved on, and been let go of, before it opens. */
static uint32_t press_where, press_when;
static uint16_t key_mods;
static uint8_t keymap[16];
/* Keys pressed since the program last looked at the keyboard: a tap let
 * go of before it looks still shows once, as the key-down event it gets
 * for it says it should.  Kept apart for GetKeys and for the KeyMap in low
 * memory, written between slices: that write must not use up a tap that
 * a program polling GetKeys has yet to see (S.C.OUT's opening picture waits so). */
enum { TAP_GETKEYS, TAP_KEYMAP };
static uint8_t keys_tapped[2][16];
static bool keys_polled; /* the program has called GetKeys */
/* The host says which keys are down apart from its key events
 * (machine_post_key_state). */
BB_HOST static bool key_state_apart;
/* Button calls that kept the clock for an unseen tap since GetKeys was last
 * called: a program that polled the keyboard once and now waits on Button
 * alone (Fusion's About box) would otherwise stop the clock for good. */
static unsigned button_holds;
/* The host's secondary button (a right-click, a two-finger click) held:
 * a Control-click, as Mac OS 8's two-button mouse drivers gave it, so the
 * Control key reads as down with it (events, KeyMap, GetKeys). */
BB_HOST static bool secondary_down;
enum { kControlKeyCode = 0x3B };

/* The modifiers an event has now; the lock is held. */
static uint16_t mods_now(void)
{
    return (uint16_t)(key_mods | (secondary_down ? controlKey : 0) | (button_down ? 0 : btnState));
}

/* The keyboard as the program sees it through one of them: what is down,
 * and what was tapped since it last looked; then forget those taps.  The
 * lock is held. */
static void keys_seen(uint8_t out[16], int via)
{
    for (int i = 0; i < 16; i++) {
        out[i] = keymap[i] | keys_tapped[via][i];
        keys_tapped[via][i] = 0;
    }
    if (secondary_down)
        out[kControlKeyCode / 8] |= (uint8_t)(1u << (kControlKeyCode % 8));
}

static void keys_seen(uint8_t out[16], int via);
BB_HOST static bool host_attached;
/* For low memory: the last key down (key code and character) and whether
 * a key or the button changed since it was last written. */
static uint16_t key_last;
static bool key_new, button_new;
static bool elsewhere_new; /* the user typed or clicked in another host application */
static uint32_t queue_polls; /* calls asking the Event Manager for an event */

/* Keyboard and mouse globals missing from lowmem_gen.h. */
#define LM_MBTicks 0x016Eu    /* LONGINT: Ticks at the last button change */
#define LM_KeyLast 0x0184u    /* INTEGER: the last key's code and character */
#define LM_KeyTime 0x0186u    /* LONGINT: Ticks at the last key down */
#define LM_KeyRepTime 0x018Au /* LONGINT: Ticks at the last repeat */
#define LM_HiKeyLast 0x0216u  /* INTEGER: as KeyLast */

/* ---------------------------------------------------------------------- */
/* Host side */

static void enqueue(int16_t what, uint32_t message)
{
    int next = (qtail + 1) % QSIZE;
    if (next == qhead) /* full: drop the oldest */
        qhead = (qhead + 1) % QSIZE;
    queue[qtail] = (event){ .what = what, .message = message, .when = rd32(LM_Ticks), .where = make_pt(mouse_v, mouse_h),
                            .modifiers = mods_now() };
    qtail = next;
    qversion++;
    pthread_cond_broadcast(&arrived);
}

void events_start_stall_log(void);
void machine_attach_host(bool attached)
{
    /* A resumed machine's clock was rebased before any host attached (on
     * the instructions): it goes on from there on the wall clock. */
    bool was_wall = machine_wall_clock(), was_attached = host_attached;
    uint64_t now = hibernate_resumed() ? machine_time_ns() : 0;
    host_attached = attached;
    if (hibernate_resumed() && was_wall != machine_wall_clock())
        machine_clock_continue(now);
    /* and its host takes everything it shows afresh */
    if (hibernate_resumed() && attached && !was_attached) {
        display_host_attached_after_resume();
        cursor_after_resume();
    }
    if (attached)
        events_start_stall_log();
}

/* ---- Scripted input (headless runs) ----
 * Each step is due at an instruction count and is applied between
 * emulation slices or while the application waits for input, even inside
 * a Toolbox loop such as ModalDialog that runs no guest code. */

typedef struct {
    uint64_t at;
    int kind; /* 0 key, 1 mouse, 2 menu, 3 key down, 4 key up, 5 screenshot (a: its path's index),
               * 6 suspend or resume, 7 and 8 the scroll wheel, 9 the host's Suspend for a: ms,
               * 10 sync, 11 a save point (a: MACHINE_SAVEPOINT_*), 12 the programmer's switch,
               * 13 everything repainted (the redraw check), 14 the screen kept (a: its slot) */
    int a, b, c;
    uint32_t seq; /* the order the steps were queued in */
} script_step;

static script_step *script;
static int nscript, script_next;
static uint32_t script_seq;

void machine_script_add(uint64_t at, int kind, int a, int b, int c)
{
    script = bb_realloc(script, (size_t)(nscript + 1) * sizeof *script, BB_TAG(script_step));
    /* In order of time, after any step due at the same count (an at: step
     * may go back before steps already queued). */
    int i = nscript++;
    while (i > script_next && script[i - 1].at > at) {
        script[i] = script[i - 1];
        i--;
    }
    script[i] = (script_step){ at, kind, a, b, c, ++script_seq };
}

/* The redraw check (--redraw-check): screens kept at scripted counts, and
 * everything repainted as if uncovered, at the program's next call for an
 * event (GetNextEvent or WaitNextEvent, at whatever depth: in ModalDialog's
 * loop too), where on a Mac another program's window going away would
 * have given it its update events.  Done from the script, not after the
 * run, as a run stopped inside a Toolbox loop or a callback cannot go on. */
enum { REDRAW_GRABS = 4 };
BB_HOST static uint8_t *redraw_grab[REDRAW_GRABS];
BB_HOST static int redraw_grab_w[REDRAW_GRABS], redraw_grab_h[REDRAW_GRABS];
BB_HOST static bool redraw_due, redraw_done;

static void redraw_keep(int slot)
{
    if (slot < 0 || slot >= REDRAW_GRABS)
        return;
    int w = 0, h = 0;
    machine_screen_size(&w, &h);
    bb_host_free(redraw_grab[slot]);
    redraw_grab[slot] = bb_host_malloc((size_t)w * (size_t)h * 4);
    redraw_grab_w[slot] = w;
    redraw_grab_h[slot] = h;
    machine_screen_rgba(0, 0, w, h, redraw_grab[slot]);
}

static void events_redraw_point(void)
{
    if (!redraw_due)
        return;
    redraw_due = false;
    redraw_done = true;
    LOGF(LOG_TRAPS, "  redraw check: everything repainted\n");
    machine_redraw_all();
}

bool machine_redraw_check_grab(int slot, const uint8_t **rgba, int *w, int *h)
{
    if (slot < 0 || slot >= REDRAW_GRABS || !redraw_grab[slot])
        return false;
    *rgba = redraw_grab[slot];
    *w = redraw_grab_w[slot];
    *h = redraw_grab_h[slot];
    return true;
}

bool machine_redraw_check_repainted(void) { return redraw_done; }

static void redraw_check_reset(void)
{
    for (int i = 0; i < REDRAW_GRABS; i++) {
        bb_host_free(redraw_grab[i]);
        redraw_grab[i] = NULL;
    }
    redraw_due = redraw_done = false;
}

static char **snap_paths;
static int nsnap_paths;

void machine_script_add_snap(uint64_t at, const char *path)
{
    snap_paths = bb_realloc(snap_paths, (size_t)(nsnap_paths + 1) * sizeof *snap_paths, BB_TAG(char *));
    snap_paths[nsnap_paths] = bb_strdup(path);
    machine_script_add(at, 5, nsnap_paths++, 0, 0);
}

/* A resumed program (reattach.c): the input scripted for the run that
 * hibernated it is that run's; the resuming run queues its own. */
void machine_script_clear(void) { events_script_clear(); }

void events_script_clear(void)
{
    bb_free(script);
    script = NULL;
    nscript = script_next = 0;
    for (int i = 0; i < nsnap_paths; i++)
        bb_free(snap_paths[i]);
    bb_free(snap_paths);
    snap_paths = NULL;
    nsnap_paths = 0;
    redraw_check_reset();
}


BB_HOST static machine_savepoint_fn savepoint_fn;
BB_HOST static void *savepoint_ctx;
/* When the scripted step of the save point being made, and of the restore
 * being done, were due; the save point's own is kept in it (saved state),
 * so a restore step puts the steps after it as far after the save point's
 * step as they were after its own: a run going back and on then has its
 * input at the counts a run that never went on has it. */
BB_HOST static uint64_t save_step_due, restore_step_due;
static uint64_t savepoint_step_at;
/* And where in the script the save point's step was queued: the steps
 * queued before it led up to it, though some may be due after it. */
BB_HOST static uint32_t save_step_seq;
static uint32_t savepoint_step_seq;

void events_note_savepoint(void)
{
    savepoint_step_at = save_step_due;
    savepoint_step_seq = save_step_seq;
    save_step_due = 0;
    save_step_seq = 0;
}

void machine_set_savepoint_handler(machine_savepoint_fn fn, void *ctx)
{
    savepoint_fn = fn;
    savepoint_ctx = ctx;
}

/* A save point put back in this process (reattach.c): the steps still to
 * come are this run's, not the save point's (whose queue the snapshot
 * brought back, its restore step among them), so they are taken out first
 * and queued again after, as far apart as they were from the restore. */
typedef struct {
    script_step *steps;
    char **paths; /* a screenshot step's (kind 5) */
    int n;
} carried_script;

void *events_script_take(void)
{
    carried_script *c = bb_host_calloc(1, sizeof *c);
    /* A restore step's own: the steps due after it that came while the
     * machine ran on to its safe point are the timeline left behind, and
     * come again after it. */
    int from = script_next;
    while (restore_step_due && from > 0 && script[from - 1].at > restore_step_due)
        from--;
    int n = nscript - from;
    if (!c || n <= 0)
        return c;
    c->steps = bb_host_malloc((size_t)n * sizeof *c->steps);
    c->paths = bb_host_calloc((size_t)n, sizeof *c->paths);
    if (!c->steps || !c->paths)
        return c;
    for (int i = 0; i < n; i++) {
        c->steps[i] = script[from + i];
        if (c->steps[i].kind == 5) {
            const char *path = snap_paths[c->steps[i].a];
            size_t len = strlen(path) + 1;
            c->paths[i] = bb_host_malloc(len);
            if (c->paths[i])
                memcpy(c->paths[i], path, len);
        }
    }
    c->n = n;
    return c;
}

void events_script_give_back(void *taken, uint64_t from, uint64_t to)
{
    carried_script *c = taken;
    /* Steps between two scripted steps: those that come before the save
     * point was taken (it stops a little after its step) were in it. */
    uint64_t now = to;
    bool scripted = restore_step_due && savepoint_step_at;
    if (scripted) {
        from = restore_step_due;
        to = savepoint_step_at;
    }
    restore_step_due = 0;
    if (scripted) {
        /* The save point's own steps still to come that were queued before
         * its step (the input leading up to it, a mouse move due a little
         * after it, a key let go of) come again as they came after it; the
         * rest of its queue was the timeline the restore leaves. */
        int k = script_next;
        for (int i = script_next; i < nscript; i++)
            if (script[i].seq < savepoint_step_seq)
                script[k++] = script[i];
        nscript = k;
    } else {
        events_script_clear();
    }
    for (int i = 0; c && i < c->n; i++) {
        script_step st = c->steps[i];
        uint64_t at = st.at > from ? st.at - from + to : to;
        /* (One queued before the save point's step is the save point's
         * own, kept above.) */
        if (scripted && (at <= now || st.seq < savepoint_step_seq)) {
            bb_host_free(c->paths[i]);
            continue;
        }
        if (st.kind == 5) {
            if (c->paths[i])
                machine_script_add_snap(at, c->paths[i]);
            bb_host_free(c->paths[i]);
        } else {
            machine_script_add(at, st.kind, st.a, st.b, st.c);
        }
    }
    if (c) {
        bb_host_free(c->steps);
        bb_host_free(c->paths);
        bb_host_free(c);
    }
}

/* A save point put back with a host attached: the keys and button it had
 * down are the past's; the host's next change says what is down now.  A
 * headless run's keyboard is its script, which goes on from the save
 * point's step: what was down then is down. */
void events_after_savepoint_restore(void)
{
    if (!host_attached)
        return;
    pthread_mutex_lock(&lock);
    memset(keymap, 0, sizeof keymap);
    memset(keys_tapped, 0, sizeof keys_tapped);
    key_mods = 0;
    button_down = false;
    secondary_down = false;
    pthread_mutex_unlock(&lock);
}

/* The next input not yet applied: its instruction count, or 0.  A
 * screenshot is no input: the clock of a program asleep in WaitNextEvent
 * moves on to the next key or click, not to a snapshot, which would otherwise
 * be taken at the program's first wait however much it had yet to draw
 * (SmallTalk polls for events once before loading its Prelude).  A sync
 * step is no input either, but the clock stops at it: a program sleeping
 * as long as it can then goes on in steps, a title timed by Ticks has its
 * time before the next click comes.  A save point is no input either, and
 * none of the program's business: the clock goes past it as if it were not
 * there. */
uint64_t events_script_next_at(void)
{
    for (int i = script_next; i < nscript; i++)
        if (script[i].kind != 5 && script[i].kind != 11 && script[i].kind != 14)
            return script[i].at;
    return 0;
}

bool events_script_pending(void) { return script_next < nscript; }

void machine_choose_menu(int16_t menu_id, int16_t item);

void machine_advance_ticks(void);

void events_script_pump(uint64_t now)
{
    if (script_next < nscript && script[script_next].at <= now)
        machine_advance_ticks(); /* the events' time is now, not when Ticks last moved */
    while (script_next < nscript && script[script_next].at <= now) {
        script_step s = script[script_next++];
        switch (s.kind) {
        case 0: /* a: character, b: modifiers (low half), c: key code */
            machine_post_key(s.a, s.c, (uint16_t)s.b, 1, 0);
            machine_post_key(s.a, s.c, (uint16_t)s.b, 0, 0);
            pthread_mutex_lock(&lock);
            key_mods = (uint16_t)((uint32_t)s.b >> 16); /* lets go of Command (cmd-x), keeps those held */
            pthread_mutex_unlock(&lock);
            break;
        case 3: machine_post_key(s.a, s.c, (unsigned)s.b, 1, 0); break; /* held down */
        case 4: machine_post_key(s.a, s.c, (unsigned)s.b, 0, 0); break; /* released */
        case 1: machine_post_mouse(s.a, s.b, s.c); break;
        case 15: machine_post_mouse_secondary(s.a, s.b, s.c); break; /* the secondary button */
        case 2: machine_choose_menu((int16_t)s.a, (int16_t)s.b); break;
        case 5:
            /* wins:PREFIX: each window as a rootless host shows it. */
            if (!strncmp(snap_paths[s.a], "wins:", 5))
                machine_rootless_snap(snap_paths[s.a] + 5);
            else
                machine_screenshot(snap_paths[s.a]);
            break;
        case 6: machine_post_suspend_resume(s.a != 0, false); break; /* a: resume */
        case 7: machine_post_wheel(s.a, s.b, 0, s.c); break; /* the scroll wheel, c lines (up) */
        case 8: machine_post_wheel(s.a, s.b, s.c, 0); break; /* sideways, c columns (left) */
        case 9: machine_pause_for((uint32_t)s.a); break; /* held still from the next pause point */
        case 10: break; /* sync: no input, only a point the clock stops at */
        case 12: machine_debug_break(); break; /* the programmer's switch: into the debugger */
        case 13: redraw_due = true; break; /* done at the next call for an event */
        case 14: redraw_keep(s.a); break;
        case 11: /* a save point made or put back: by the host, at the next safe point */
            if (s.a == MACHINE_SAVEPOINT_SAVE) {
                save_step_due = s.at;
                save_step_seq = s.seq;
            } else
                restore_step_due = s.at;
            if (savepoint_fn)
                savepoint_fn(s.a, savepoint_ctx);
            break;
        }
    }
}

/* The low-memory copies of the mouse that applications read directly:
 * MBState (bit 7 set while the button is up), and the mouse location as
 * Mouse, RawMouse and MTemp.  Kept current between emulation slices. */
/* EventQueue in low memory: a copy of the queue as event records
 * (qLink, qType 4, evtQWhat, evtQMessage, evtQWhen, evtQWhere,
 * evtQModifiers), from a buffer of SysEvtCnt + 1 of them at SysEvtBuf,
 * for programs that look at it directly. */
#define LM_SysEvtBuf 0x0146u /* Ptr */
#define LM_SysEvtCnt 0x0154u /* INTEGER: the buffer's records less one */
enum { EVQEL = 22 };
static uint32_t mirrored = (uint32_t)-1;

static void mirror_queue(void)
{
    gaddr buf = rd32(LM_SysEvtBuf);
    if (!buf)
        return;
    pthread_mutex_lock(&lock);
    if (qversion == mirrored) {
        pthread_mutex_unlock(&lock);
        return;
    }
    mirrored = qversion;
    event copy[QSIZE];
    int n = 0;
    for (int i = qhead; i != qtail; i = (i + 1) % QSIZE)
        copy[n++] = queue[i];
    pthread_mutex_unlock(&lock);
    gaddr prev = 0;
    for (int i = 0; i < n; i++) {
        gaddr q = buf + (uint32_t)i * EVQEL;
        wr32(q, 0);
        wr16(q + 4, 4); /* evType */
        wr16(q + 6, (uint16_t)copy[i].what);
        wr32(q + 8, copy[i].message);
        wr32(q + 12, copy[i].when);
        wr32(q + 16, copy[i].where);
        wr16(q + 20, copy[i].modifiers);
        if (prev)
            wr32(prev, q);
        prev = q;
    }
    wr16(LM_EventQueue, 0); /* qFlags */
    wr32(LM_EventQueue + 2, n ? buf : 0);
    wr32(LM_EventQueue + 6, prev);
}

/* --log keys: what the host told of the keyboard and when the program
 * saw it, on the host's monotonic clock (milliseconds), with the keys
 * down where there are keys. */
void machine_log_keys(const char *what, int code, const uint8_t *keys)
{
    if (!(g_log_mask & LOG_KEYS))
        return;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    char down[400] = "";
    size_t n = 0;
    for (int i = 0; keys && i < 128 && n < sizeof down - 8; i++)
        if (keys[i / 8] & (1u << (i % 8)))
            n += (size_t)snprintf(down + n, sizeof down - n, " %d", i);
    log_printf("keys %lld.%03ld %s %d%s\n", (long long)ts.tv_sec, ts.tv_nsec / 1000000, what, code, down);
}

/* Logged when the keys a program can see change. */
BB_HOST static uint8_t logged_keymap[16], logged_getkeys[16];
static void log_keys_seen(const char *via, uint8_t last[16], const uint8_t now[16])
{
    if ((g_log_mask & LOG_KEYS) && memcmp(last, now, 16)) {
        memcpy(last, now, 16);
        machine_log_keys(via, -1, now);
    }
}

void events_sync_lowmem(void)
{
    mirror_queue();
    /* A program that moved the cursor: a new position in MTemp or
     * RawMouse, and CrsrNew set (as the cursor VBL task then drew it
     * there).  The mouse is there now, and the host's pointer follows. */
    uint32_t mtemp = rd32(LM_MTemp), raw = rd32(LM_MouseLocation);
    bool changed = synced && (mtemp != written_pt || raw != written_pt);
    synced = true;
    /* Caught between its writes and its CrsrNew: the mouse is left alone
     * until the next sync (once only, in case it never sets it); the keys
     * and the button are brought up to date all the same. */
    bool hold_mouse = changed && !rd8(LM_CrsrNew) && !waiting;
    waiting = hold_mouse;
    bool moved = changed && !hold_mouse;
    if (!hold_mouse && rd8(LM_CrsrNew))
        wr8(LM_CrsrNew, 0);
    pthread_mutex_lock(&lock);
    if (moved) {
        uint32_t to = raw != written_pt ? raw : mtemp;
        mouse_v = (int16_t)(to >> 16);
        mouse_h = (int16_t)to;
        frac_h = frac_v = 0;
        warps++;
        last_warp_ns = machine_time_ns();
        LOGF(LOG_TRAPS, "  the program moved the cursor to %d,%d\n", mouse_h, mouse_v);
    }
    uint32_t pt = make_pt(mouse_v, mouse_h);
    if (!hold_mouse)
        written_pt = pt;
    bool down = button_down;
    uint8_t keys[16];
    keys_seen(keys, TAP_KEYMAP);
    bool key_changed = key_new, button_changed = button_new, elsewhere = elsewhere_new;
    uint16_t last = key_last;
    key_new = button_new = elsewhere_new = false;
    pthread_mutex_unlock(&lock);
    if (elsewhere && !key_changed)
        wr32(LM_KeyTime, rd32(LM_Ticks));
    log_keys_seen("keymap", logged_keymap, keys);
    gput(LM_KeyMap, keys, sizeof keys); /* games read it in place of GetKeys */
    if (key_changed) {
        wr16(LM_KeyLast, last);
        wr16(LM_HiKeyLast, last);
        wr32(LM_KeyTime, rd32(LM_Ticks));
        wr32(LM_KeyRepTime, rd32(LM_Ticks));
    }
    if (button_changed)
        wr32(LM_MBTicks, rd32(LM_Ticks));
    wr8(LM_MBState, down ? 0x00 : 0x80);
    if (hold_mouse)
        return;
    wr32(LM_MTemp, pt);
    wr32(LM_MouseLocation, pt);
    wr32(LM_MouseLocation2, pt);
}
bool events_host_attached(void) { return host_attached; }

/* The user is at work in another host application (a program running in
 * the background, its windows over the host's desktop): as far as code
 * watching for the user to leave the Mac alone can tell (the Talking
 * Moose, screen savers: KeyTime, the time of the last key), they typed. */
void machine_note_user_activity(void)
{
    pthread_mutex_lock(&lock);
    elsewhere_new = true;
    pthread_mutex_unlock(&lock);
}

/* Suspend and resume (osEvt, suspendResumeMessage): the app moving to the
 * background and back; convert_clipboard says the scrap changed meanwhile. */
void machine_post_suspend_resume(bool resume, bool convert_clipboard)
{
    pthread_mutex_lock(&lock);
    enqueue(osEvt, 0x01000000u | (resume ? 1u : 0u) | (convert_clipboard ? 2u : 0u));
    pthread_mutex_unlock(&lock);
}

/* Wake an app sleeping in WaitNextEvent (e.g. an Apple Event arrived). */
/* WakeUpProcess on this process: its sleep in WaitNextEvent ends (the
 * Finder wakes itself so when it has work to do between events). */
static volatile bool woken;
void ev_wake(void);

void ev_wake_process(void)
{
    woken = true;
    ev_wake();
}

void ev_wake(void)
{
    pthread_mutex_lock(&lock);
    pthread_cond_broadcast(&arrived);
    pthread_mutex_unlock(&lock);
}

bool aem_next_event(uint32_t *cls, uint32_t *id, int32_t *modifiers, bool remove);

/* User input as it comes from the host: a count that moves with each key
 * pressed, click, and move of the mouse (a screen saver wakes on it). */
static volatile uint32_t input_serial;
uint32_t ev_input_serial(void) { return input_serial; }
/* ... and one that moves only with a key or a mouse button, down or up. */
BB_HOST static volatile uint32_t press_serial;
uint32_t ev_press_serial(void) { return press_serial; }
uint32_t ev_queue_polls(void) { return queue_polls; }

static void post_mouse(int x, int y, int button)
{
    if (x != mouse_h || y != mouse_v || (button >= 0 && (button != 0) != button_down))
        input_serial++;
    if (button >= 0 && (button != 0) != button_down)
        press_serial++;
    motion_h += x - mouse_h;
    motion_v += y - mouse_v;
    total_h += x - mouse_h;
    total_v += y - mouse_v;
    mouse_h = (int16_t)x;
    mouse_v = (int16_t)y;
    if (button >= 0 && (button != 0) != button_down) {
        button_down = button != 0;
        if (button_down) {
            presses++;
            press_where = make_pt(mouse_v, mouse_h);
            press_when = rd32(LM_Ticks);
        }
        button_new = true;
        enqueue(button_down ? mouseDown : mouseUp, 0);
    }
    pthread_cond_broadcast(&arrived);
}

void machine_post_mouse(int x, int y, int button)
{
    pthread_mutex_lock(&lock);
    post_mouse(x, y, button);
    pthread_mutex_unlock(&lock);
}

/* The host's secondary button: the press a Control-mouseDown (unless the
 * main button is down already), its release a mouseUp with Control still
 * in it, and then Control is up again unless the key itself is held. */
void machine_post_mouse_secondary(int x, int y, int button)
{
    pthread_mutex_lock(&lock);
    if (button > 0 && !button_down) {
        secondary_down = true;
        post_mouse(x, y, 1);
    } else if (button == 0 && secondary_down) {
        post_mouse(x, y, 0);
        secondary_down = false;
    } else {
        post_mouse(x, y, -1);
    }
    pthread_mutex_unlock(&lock);
}

/* Captured mouse motion, in Mac pixels: added to wherever the mouse is
 * now, the program's own moves included, and kept on the screen. */
void machine_post_mouse_delta(double dx, double dy)
{
    int w = 0, h = 0;
    machine_screen_size(&w, &h);
    pthread_mutex_lock(&lock);
    frac_h += dx;
    frac_v += dy;
    int ih = (int)frac_h, iv = (int)frac_v;
    frac_h -= ih;
    frac_v -= iv;
    if (ih || iv)
        input_serial++;
    motion_h += ih; /* all of it, at the screen's edge too, as a mouse reports */
    motion_v += iv;
    total_h += ih;
    total_v += iv;
    int nh = mouse_h + ih, nv = mouse_v + iv;
    nh = nh < 0 ? 0 : nh >= w ? w - 1 : nh;
    nv = nv < 0 ? 0 : nv >= h ? h - 1 : nv;
    mouse_h = (int16_t)nh;
    mouse_v = (int16_t)nv;
    pthread_cond_broadcast(&arrived);
    pthread_mutex_unlock(&lock);
}

/* Up to `limit` of the mouse's unreported motion each way (the rest stays
 * for the next packet); limit 0 takes it all.  False if there is none. */
bool ev_take_motion(int *dh, int *dv, int limit)
{
    pthread_mutex_lock(&lock);
    int h = motion_h, v = motion_v;
    if (limit) {
        h = h < -limit ? -limit : h > limit - 1 ? limit - 1 : h;
        v = v < -limit ? -limit : v > limit - 1 ? limit - 1 : v;
    }
    motion_h -= h;
    motion_v -= v;
    pthread_mutex_unlock(&lock);
    *dh = h;
    *dv = v;
    return h || v;
}

bool ev_motion_pending(void)
{
    pthread_mutex_lock(&lock);
    bool p = motion_h || motion_v;
    pthread_mutex_unlock(&lock);
    return p;
}

/* Where the mouse is, how many times the program has moved it, and
 * whether it is reading the mouse by moving it (it did in the last two
 * seconds): the host then gives it the mouse's motion. */
uint32_t machine_mouse_state(int *x, int *y, bool *relative)
{
    pthread_mutex_lock(&lock);
    *x = mouse_h;
    *y = mouse_v;
    uint32_t n = warps;
    uint64_t now = machine_time_ns();
    *relative = (warps && now - last_warp_ns < 2000000000ull) ||
                (relative_read && now - last_relative_ns < 2000000000ull);
    pthread_mutex_unlock(&lock);
    return n;
}

/* The mouse's own motion since boot and its button, read as a mouse
 * (InputSprocket): the cursor and low memory play no part.  A program
 * reading the motion (capture) has the host capture the mouse for a
 * while, so the motion never stops at the screen's edge. */
void ev_mouse_raw(int32_t *h, int32_t *v, bool *down, bool capture)
{
    if (!host_attached && g_cpu && !g_cpu->halted)
        events_script_pump(g_cpu->icount);
    pthread_mutex_lock(&lock);
    *h = total_h;
    *v = total_v;
    *down = button_down;
    if (capture)
        relative_read = true, last_relative_ns = machine_time_ns();
    pthread_mutex_unlock(&lock);
}

/* The host stopped seeing the keyboard (it went to the background): keys
 * held then are released, or the program sees them held from then on. */
void machine_release_keys(void)
{
    pthread_mutex_lock(&lock);
    memset(keymap, 0, sizeof keymap);
    key_mods = 0;
    pthread_mutex_unlock(&lock);
}

/* The keyboard as the host reads it apart from its key events: GTK's
 * events wait for its main thread, which a slow refresh (a desktop drawn
 * in software) keeps busy for a frame or more, so a tap's press and
 * release came to the program together and a held key late.  The host
 * reads the keyboard on a thread of its own (rawkeys.c) and says at once
 * which keys are down; its events then carry characters only. */
void machine_set_key_state_apart(bool on)
{
    pthread_mutex_lock(&lock);
    key_state_apart = on;
    pthread_mutex_unlock(&lock);
}

void machine_post_key_state(int keycode, int down)
{
    if (keycode < 0 || keycode >= 128)
        return;
    machine_log_keys(down ? "state-down" : "state-up", keycode, NULL);
    pthread_mutex_lock(&lock);
    if (key_state_apart) {
        uint8_t bit = (uint8_t)(1u << (keycode % 8));
        if (down) {
            keymap[keycode / 8] |= bit;
            for (int via = 0; via < 2; via++)
                keys_tapped[via][keycode / 8] |= bit;
            input_serial++;
        } else {
            keymap[keycode / 8] &= (uint8_t)~bit;
        }
        press_serial++; /* a program pacing itself, or asleep, looks again */
        pthread_cond_broadcast(&arrived);
    }
    pthread_mutex_unlock(&lock);
}

void machine_post_key(int charcode, int keycode, unsigned modifiers, int down, int repeat)
{
    machine_log_keys(down ? (repeat ? "event-repeat" : "event-down") : "event-up", keycode, NULL);
    pthread_mutex_lock(&lock);
    if (down && !repeat && charcode > 0)
        key_presses++;
    if (down)
        input_serial++;
    if (!repeat)
        press_serial++;
    if (down) {
        key_last = (uint16_t)((keycode & 0xFF) << 8 | (charcode & 0xFF));
        key_new = true;
    }
    key_mods = (uint16_t)modifiers;
    if (keycode >= 0 && keycode < 128 && !key_state_apart) {
        if (down) {
            keymap[keycode / 8] |= (uint8_t)(1u << (keycode % 8));
            for (int via = 0; via < 2; via++)
                keys_tapped[via][keycode / 8] |= (uint8_t)(1u << (keycode % 8));
        }
        else
            keymap[keycode / 8] &= (uint8_t)~(1u << (keycode % 8));
    }
    if (charcode >= 0)
        enqueue(down ? (repeat ? autoKey : keyDown) : keyUp, ((uint32_t)(keycode & 0xFF) << 8) | (uint8_t)charcode);
    else
        pthread_cond_broadcast(&arrived); /* a modifier alone: a program polling the keyboard waits for it */
    pthread_mutex_unlock(&lock);
}

/* ---------------------------------------------------------------------- */
/* Mouse state for tracking loops */

/* (Each a word the host's thread sets under the lock: read whole without
 * it, as a poll loop asks at every turn.) */
uint32_t ev_press_count(void) { return __atomic_load_n(&presses, __ATOMIC_ACQUIRE); }

uint32_t ev_key_count(void) { return __atomic_load_n(&key_presses, __ATOMIC_ACQUIRE); }

/* Where the last press was, and when (Ticks). */
uint32_t ev_press_where(uint32_t *when)
{
    pthread_mutex_lock(&lock);
    uint32_t p = press_where;
    *when = press_when;
    pthread_mutex_unlock(&lock);
    return p;
}

void machine_idle(void);
void machine_pass_tick(void);

/* The button itself, as Button reports it (MBState). */
/* While the machine drains to a safe point the button reads as let go,
 * and the mouse, if it was down, far outside everything: each tracking
 * loop (a control, a menu, a window's drag) ends as if released where it
 * does nothing. */
/* The program's own reading of the mouse at its own level (a game polling
 * the button held down to fire, or GetMouse for its paddle) is told the
 * truth: let go, a resumed game would see the press end and start again
 * at the snapshot, which a run that never stopped did not.  A loop of the
 * program's own that only ends on a release comes to the drain's slice
 * boundary instead (drain.c). */
static bool program_reads_mouse(void)
{
    if (!drain_program_level())
        return false;
    switch (trap_current_word() & 0xFBFF) { /* without the auto-pop bit */
    case 0xA972: /* GetMouse */
    case 0xA973: /* StillDown */
    case 0xA974: /* Button */
    case 0xA977: /* WaitMouseUp */
        return true;
    }
    int native = cfm_level_call();
    if (native < 0)
        return false;
    const char *name = cfm_native_name((uint32_t)native);
    return !strcmp(name, "GetMouse") || !strcmp(name, "StillDown") || !strcmp(name, "Button") ||
           !strcmp(name, "WaitMouseUp");
}

static bool drain_released(void) { return drain_wanted() && !program_reads_mouse(); }

static bool button_now(void)
{
    if (drain_released())
        return false;
    if (!host_attached && g_cpu) {
        if (g_cpu->halted)
            return false;
        events_script_pump(g_cpu->icount);
    }
    return __atomic_load_n(&button_down, __ATOMIC_ACQUIRE);
}

bool ev_still_down(void)
{
    if (drain_released())
        return false;
    if (!host_attached && g_cpu) {
        if (g_cpu->halted) /* the instruction limit ended the run mid-drag */
            return false;
        events_script_pump(g_cpu->icount); /* scripted input due by now */
    }
    /* The button is down and no mouse event waits: a press already let go
     * of and pressed again (a double click) ends the first one's tracking. */
    pthread_mutex_lock(&lock);
    bool d = button_down;
    for (int i = qhead; d && i != qtail; i = (i + 1) % QSIZE)
        if (queue[i].what == mouseDown || queue[i].what == mouseUp)
            d = false;
    pthread_mutex_unlock(&lock);
    return d;
}

/* The modifier keys and button now, as an event's modifiers field has them. */
uint16_t ev_modifiers(void)
{
    pthread_mutex_lock(&lock);
    uint16_t m = mods_now();
    pthread_mutex_unlock(&lock);
    return m;
}

uint32_t ev_mouse_global(void)
{
    pthread_mutex_lock(&lock);
    uint32_t p = make_pt(mouse_v, mouse_h);
    pthread_mutex_unlock(&lock);
    return p;
}

void machine_advance_ticks(void);
void display_sync(void);

/* A click in the menu bar, for a choice made in the host's menus. */
/* A click at a point (for actions from the host's window frames). */
void ev_post_click_at(int x, int y)
{
    pthread_mutex_lock(&lock);
    int16_t h = mouse_h, v = mouse_v;
    bool down = button_down;
    mouse_h = (int16_t)x;
    mouse_v = (int16_t)y;
    button_down = true;
    enqueue(mouseDown, 0);
    button_down = false;
    enqueue(mouseUp, 0);
    mouse_h = h;
    mouse_v = v;
    button_down = down;
    pthread_mutex_unlock(&lock);
}

/* ---- The scroll wheel ----
 * Classic programs know no wheel.  As the mouse drivers of the time did
 * (USB Overdrive), a step of it is a click in an arrow of the front
 * window's scroll bar under the mouse (ctl_wheel_arrow), marked so that
 * tracking takes it as one step; one at a time, the next when the program
 * has taken the last. */
static int wheel_x, wheel_y, wheel_dx, wheel_dy; /* under lock: steps not yet clicked */
static bool wheel_click_now;
static uint32_t wheel_click_where; /* where that click is (global) */

void machine_post_wheel(int x, int y, int dx, int dy)
{
    pthread_mutex_lock(&lock);
    wheel_x = x;
    wheel_y = y;
    wheel_dx = wheel_dx + dx > 30 ? 30 : wheel_dx + dx < -30 ? -30 : wheel_dx + dx;
    wheel_dy = wheel_dy + dy > 30 ? 30 : wheel_dy + dy < -30 ? -30 : wheel_dy + dy;
    pthread_mutex_unlock(&lock);
    ev_wake();
}

bool ev_wheel_click(void) { return wheel_click_now; }

static void wheel_poll(void)
{
    pthread_mutex_lock(&lock);
    bool waiting = false;
    for (int i = qhead; i != qtail; i = (i + 1) % QSIZE)
        waiting |= queue[i].wheel;
    int x = wheel_x, y = wheel_y, dx = wheel_dx, dy = wheel_dy;
    pthread_mutex_unlock(&lock);
    if (waiting || (!dx && !dy))
        return;
    bool vertical = dy != 0;
    int step = vertical ? dy : dx;
    int ax, ay;
    bool to = ctl_wheel_arrow(x, y, vertical, step > 0, &ax, &ay);
    pthread_mutex_lock(&lock);
    /* Taken, or dropped when there is nothing there to scroll. */
    if (vertical)
        wheel_dy = to ? wheel_dy - (step > 0 ? 1 : -1) : 0;
    else
        wheel_dx = to ? wheel_dx - (step > 0 ? 1 : -1) : 0;
    if (to) {
        int16_t h = mouse_h, v = mouse_v;
        bool down = button_down;
        mouse_h = (int16_t)ax;
        mouse_v = (int16_t)ay;
        button_down = true;
        enqueue(mouseDown, 0);
        queue[(qtail + QSIZE - 1) % QSIZE].wheel = true;
        button_down = false;
        enqueue(mouseUp, 0);
        queue[(qtail + QSIZE - 1) % QSIZE].wheel = true;
        mouse_h = h;
        mouse_v = v;
        button_down = down;
    }
    pthread_mutex_unlock(&lock);
}

/* The menu bar clicks still waiting, taken back: the choice they were
 * posted for has been made.  A click posted again while the program was
 * on its way to MenuSelect was otherwise left in the queue, and a program
 * polling Button afterwards saw the button down: DOS-Namer's About box
 * ended its animation at once and disposed of a GWorld it never made. */
void ev_drop_menubar_clicks(void)
{
    pthread_mutex_lock(&lock);
    event keep[QSIZE];
    int n = 0;
    bool drop_up = false;
    for (int i = qhead; i != qtail; i = (i + 1) % QSIZE) {
        if (queue[i].what == mouseDown && queue[i].menubar) {
            drop_up = true;
            continue;
        }
        if (drop_up && queue[i].what == mouseUp) {
            drop_up = false;
            continue;
        }
        keep[n++] = queue[i];
    }
    if (n != (qtail - qhead + QSIZE) % QSIZE) {
        qhead = 0;
        qtail = n;
        memcpy(queue, keep, (size_t)n * sizeof *keep);
        qversion++;
    }
    pthread_mutex_unlock(&lock);
}

void ev_post_menubar_click(void)
{
    pthread_mutex_lock(&lock);
    int16_t h = mouse_h, v = mouse_v;
    bool down = button_down;
    mouse_h = 1;
    mouse_v = 1;
    button_down = true;
    enqueue(mouseDown, 0);
    queue[(qtail + QSIZE - 1) % QSIZE].menubar = true;
    button_down = false;
    enqueue(mouseUp, 0);
    mouse_h = h;
    mouse_v = v;
    button_down = down;
    pthread_mutex_unlock(&lock);
}

/* Let time pass while native code waits on the user. */
/* A tick in a Toolbox tracking loop (menus, controls, dragging): the
 * interrupt-time work that goes on under it on a Mac goes on here too,
 * sound refills among it (SoundTrecker plays on while a menu is down). */
void ev_wait_tick(void)
{
    machine_advance_ticks();
    appearance_drag_sound_tick();
    sound_pump();
    time_pump();
    if (!host_attached) {
        /* Headless, a tick of the instruction clock passes, so scripted
         * input arrives (and with --realtime, a tick of the host's). */
        machine_pass_tick();
        machine_realtime_wait(16000000);
        return;
    }
    pthread_mutex_lock(&lock);
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_nsec += 16000000;
    if (ts.tv_nsec >= 1000000000) {
        ts.tv_sec++;
        ts.tv_nsec -= 1000000000;
    }
    pthread_cond_timedwait(&arrived, &lock, &ts);
    pthread_mutex_unlock(&lock);
}

/* A program waiting by spinning (idle.c): the host thread sleeps up to ns,
 * or until input comes.  Events already queued don't end it: the program
 * just asked and didn't take them (its mask leaves them). */
void ev_idle_sleep(uint64_t ns)
{
    screen_dirty_publish(); /* what the program drew shown while it waits */
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_nsec += (long)ns;
    while (ts.tv_nsec >= 1000000000) {
        ts.tv_sec++;
        ts.tv_nsec -= 1000000000;
    }
    pthread_mutex_lock(&lock);
    pthread_cond_timedwait(&arrived, &lock, &ts);
    pthread_mutex_unlock(&lock);
}

/* ---------------------------------------------------------------------- */
/* Guest side */

static void write_event(gaddr evt, const event *e)
{
    EventRecord_set_what(evt, e->what);
    EventRecord_set_message(evt, (int32_t)e->message);
    EventRecord_set_when(evt, (int32_t)e->when);
    wr32(evt + EventRecord_where_off, e->where);
    EventRecord_set_modifiers(evt, (int16_t)e->modifiers);
}

static event null_event(void)
{
    event e = { .what = nullEvent, .when = rd32(LM_Ticks), .where = make_pt(mouse_v, mouse_h),
                .modifiers = mods_now() };
    return e;
}

/* Disk-inserted events (a driver's, posted for a disk it serves): the
 * disk is mounted before a program sees the event, the result in the
 * message's high word, the drive's number in its low word, as
 * GetNextEvent did; one the program doesn't ask for still mounts, as the
 * Finder would have mounted it. */
static void mount_inserted(void)
{
    static bool busy;
    if (busy)
        return;
    busy = true;
    for (;;) {
        pthread_mutex_lock(&lock);
        int found = -1;
        for (int i = qhead; i != qtail && found < 0; i = (i + 1) % QSIZE)
            if (queue[i].what == diskEvt && !queue[i].mounted) {
                queue[i].mounted = true;
                if (!(queue[i].message >> 16))
                    found = i;
            }
        int16_t drive = found >= 0 ? (int16_t)(queue[found].message & 0xFFFF) : 0;
        pthread_mutex_unlock(&lock);
        if (found < 0)
            break;
        int16_t err = drivevol_disk_inserted(drive);
        pthread_mutex_lock(&lock);
        for (int i = qhead; i != qtail; i = (i + 1) % QSIZE)
            if (queue[i].what == diskEvt && queue[i].message == (uint16_t)drive) {
                queue[i].message = (uint32_t)(uint16_t)err << 16 | (uint16_t)drive;
                qversion++;
                break;
            }
        pthread_mutex_unlock(&lock);
    }
    busy = false;
}

/* Take (or peek at) the next event matching mask. */
static void note_poll(void);

static bool next_event(int16_t mask, gaddr evt, bool remove, bool os_only)
{
    /* A module asking whether After Dark is there (its message 'aYmm'):
     * After Dark answered in the record, no event taken. */
    if (afterdark_answer(evt))
        return false;
    note_poll();
    queue_polls++;
    wmhold_back_end(); /* an update left unended: what it drew where others cover it kept */
    if (!dialog_probing())
        wmhold_dialog_end(); /* a dialog held off the screen: the program goes on with it shown */
    wm_host_requests();
    if (!os_only) {
        machine_screen_request_poll(); /* the host's window or display resized */
        wheel_poll();
    }
    opentransport_poll(); /* network events to the programs' notifiers */
    mactcp_poll();
    serial_poll();
    ctb_poll();
    fm_flush_dirty();
    sharedheap_poll(); /* code a sibling run changed in the shared heap */
    process_memory_poll(); /* this run's memory, told to the others */
    as_idle();
    appletalk_poll();
    if (!os_only)
        drag_host_pump();
    scrap_pump(); /* a scrap the program changed, to the host */
    appearance_poll(); /* the host's highlight and accent colours */
    if (!os_only)
        mount_inserted();
    pthread_mutex_lock(&lock);
    event e = null_event();
    bool found = false;
    if (!os_only && (mask & (1 << activateEvt))) {
        gaddr w = rd32(LM_CurDeactive);
        if (w) {
            e.what = activateEvt;
            e.message = w;
            e.modifiers &= (uint16_t)~activeFlag;
            if (remove)
                wr32(LM_CurDeactive, 0);
            found = true;
        } else if ((w = rd32(LM_CurActivate))) {
            e.what = activateEvt;
            e.message = w;
            e.modifiers |= activeFlag;
            if (remove)
                wr32(LM_CurActivate, 0);
            found = true;
        }
    }
    if (!found) {
        for (int i = qhead; i != qtail; i = (i + 1) % QSIZE) {
            if (mask & (1 << queue[i].what)) {
                e = queue[i];
                found = true;
                if (remove) {
                    for (int j = i; j != qhead; j = (j - 1 + QSIZE) % QSIZE)
                        queue[j] = queue[(j - 1 + QSIZE) % QSIZE];
                    qhead = (qhead + 1) % QSIZE;
                    qversion++;
                }
                break;
            }
        }
    }
    /* A key event handed to the program: KeyMap shows that key now, not
     * at the next emulation slice (Maelstrom reads it to see which key a
     * key-down was for). */
    if (remove && !os_only) {
        wheel_click_now = found && e.what == mouseDown && e.wheel;
        wheel_click_where = e.where;
    }
    uint8_t keys[16];
    bool key_event = found && remove && (e.what == keyDown || e.what == autoKey || e.what == keyUp);
    if (key_event) {
        machine_log_keys(e.what == keyDown ? "taken-down" : e.what == autoKey ? "taken-repeat" : "taken-up",
                         (int)((e.message >> 8) & 0xFF), NULL);
        keys_seen(keys, TAP_KEYMAP);
        memset(keys_tapped[TAP_GETKEYS], 0, sizeof keys_tapped[TAP_GETKEYS]); /* it has its event */
    }
    pthread_mutex_unlock(&lock);
    if (key_event)
        gput(LM_KeyMap, keys, sizeof keys);
    mirror_queue();
    /* High-level events (Apple Events and others): message = class, where
     * = ID; a return receipt says in its modifiers whether it was accepted. */
    uint32_t cls, aeid;
    int32_t mods;
    if (!found && !os_only && (mask & 0x0400) && aem_next_event(&cls, &aeid, &mods, remove)) {
        e.what = 23;
        e.message = cls;
        e.where = aeid;
        if (mods >= 0)
            e.modifiers = (uint16_t)mods;
        found = true;
    }
    if (!found && !os_only && (mask & (1 << updateEvt))) {
        if (tb_CheckUpdate(evt)) {
            EventRecord_set_when(evt, (int32_t)rd32(LM_Ticks));
            wr32(evt + EventRecord_where_off, e.where);
            EventRecord_set_modifiers(evt, (int16_t)e.modifiers);
            return true;
        }
    }
    write_event(evt, &e);
    return found;
}

/* An update event the application never handles comes back forever, as on
 * a real Mac (input still gets through first).  Headless, that is the
 * application waiting for input too. */
static void note_repeated_update(gaddr evt)
{
    static uint32_t last_msg;
    static int repeats;
    if ((int16_t)rd16(evt) != updateEvt) {
        repeats = 0;
        return;
    }
    uint32_t msg = rd32(evt + EventRecord_message_off);
    repeats = msg == last_msg ? repeats + 1 : 0;
    last_msg = msg;
    if (repeats > 8 && !host_attached)
        machine_idle();
}

static bool gne_idled; /* GetNextEvent let time pass for a null event */

/* SystemEvent, as GetNextEvent and WaitNextEvent call it: an event a desk
 * accessory or driver took comes back to the program as a null event. */
static bool system_took(gaddr evt)
{
    if (!drv68k_system_event(evt, true))
        return false;
    EventRecord_set_what(evt, nullEvent);
    return true;
}

/* jGNEFilter: a routine an INIT or desk accessory put there sees every
 * event GetNextEvent returns, null events included, after SystemEvent
 * had its turn: A1 the event record, D0 the result, and the result word
 * at 4(SP), which it may change (to eat the event, or make one up).  It
 * chains to the filter it found there.  The Talking Moose speaks from its
 * filter when the user has left the Mac alone long enough. */
enum { LM_JGNEFilter = 0x029A };
static bool in_gne_filter;
/* The system's own filter, which only returns: on a Mac the slot always
 * held one (the Process Manager's), so programs that install a filter
 * chain to the one they found without looking (Web Archer's PowerPC
 * glue jumps to it); ours isn't called. */
static gaddr system_gne_filter;

static bool gne_filtered(gaddr evt, bool got)
{
    gaddr f = rd32(LM_JGNEFilter);
    cpu68k *c = g_cpu;
    if (!f || f == system_gne_filter || in_gne_filter || !c || c->halted)
        return got;
    uint32_t d[8], a[8];
    memcpy(d, c->d, sizeof d);
    memcpy(a, c->a, sizeof a);
    uint16_t sr = c->sr;
    cpu_push16(c, got ? 0x0100 : 0); /* a Pascal Boolean */
    c->a[1] = evt;
    c->d[0] = got ? 1 : 0;
    in_gne_filter = true;
    guest_call_regs(f);
    in_gne_filter = false;
    bool result = cpu_pop16(c) != 0;
    memcpy(c->d, d, sizeof d);
    memcpy(c->a, a, sizeof a);
    c->sr = sr;
    return result;
}

/* The event GetNextEvent's queue gives: SystemEvent's turn, then the filter's. */
static bool gne_take(int16_t em, gaddr evt)
{
    bool got = next_event(em, evt, true, false) && !system_took(evt);
    return gne_filtered(evt, got);
}

int8_t tb_GetNextEvent(int16_t em, gaddr evt)
{
    events_redraw_point();
    pace_poll(PACE_EVENT);
    sound_pump();
    speech_pump();
    time_pump();
    notify_pump();
    spool_idle(); /* Background Printing's step */
    alarm_pump();
    machine_advance_ticks();
    display_sync();
    drv68k_periodic();
    if (next_event(em, evt, true, false)) {
        if (system_took(evt)) /* a desk accessory's */
            return gne_filtered(evt, false);
        LOGF(LOG_TRAPS, "  event %d message %08X when %u where %08X modifiers %04X\n", (int16_t)rd16(evt), rd32(evt + 2), rd32(evt + 6), rd32(evt + 10), rd16(evt + 14));
        note_repeated_update(evt);
        idle_work();
        return gne_filtered(evt, true);
    }
    afterdark_idle();
    /* Apps that poll GetNextEvent would spin the host CPU; a null event
     * waits up to a tick for input, as time passed on a real Mac too. */
    if (host_attached) {
        ev_wait_tick();
        bool got = gne_take(em, evt);
        if (got)
            idle_work();
        return got;
    }
    bool got = gne_filtered(evt, false);
    if (!got) {
        machine_idle();
        /* --realtime: a tick, as with a window above. */
        uint64_t waited = machine_realtime_wait(16000000);
        if (waited)
            machine_pass_time(waited);
        gne_idled = true;
        idle_poll();
    } else {
        idle_work();
    }
    return got;
}

/* An empty poll of the queue by a program waiting for input in a loop of
 * its own: a menu walk takes its turn (nothing else changes, so scripted
 * runs keep their timing). */
static bool polled(bool got)
{
    if (!got && !host_attached && g_cpu)
        walker_idle(g_cpu->icount);
    if (got)
        idle_work();
    else
        idle_poll();
    return got;
}

/* A peek seeing the same event as the last one: the program leaves it in
 * the queue while it waits for others (Co-motion's start waits for a
 * click or a key with its 'oapp' Apple event pending), so the menu walk
 * takes its turn as at an empty poll. */
static bool peeked_again(bool got, gaddr evt)
{
    static uint32_t last[3];
    uint32_t now[3] = { got ? rd16(evt) + 1u : 0, got ? rd32(evt + 2) : 0, got ? rd32(evt + 6) : 0 };
    bool same = got && !memcmp(now, last, sizeof now);
    memcpy(last, now, sizeof now);
    return same;
}

int8_t tb_EventAvail(int16_t em, gaddr evt)
{
    pace_poll(PACE_EVENT);
    display_sync();
    bool got = next_event(em, evt, false, false);
    if (peeked_again(got, evt) && !host_attached && g_cpu)
        walker_idle(g_cpu->icount);
    return polled(got);
}

/* A program's patch on GetNextEvent, if it has one.  System 7's
 * WaitNextEvent took its events through GetNextEvent, so such a patch sees
 * them all: HyperCard 2.4's PowerPC code activates its card window there,
 * from CurActivate, and without it treats every click as one that brings
 * the window to the front. */
static bool in_gne_patch;

static gaddr gne_patch(void)
{
    gaddr a = rd32(TB_TRAP_TABLE + 0x170u * 4);
    return in_gne_patch || !a || native_index_for(a) >= 0 ? 0 : a;
}

/* The next event for WaitNextEvent: through the patch, or our own. */
static bool wne_event(int16_t mask, gaddr evp, bool *idled)
{
    gaddr patch = gne_patch();
    *idled = false;
    if (!patch)
        return gne_take(mask, evp);
    cpu68k *c = g_cpu;
    gaddr sp0 = c->a[7];
    cpu_push16(c, 0); /* the Boolean result */
    cpu_push16(c, (uint16_t)mask);
    cpu_push32(c, evp);
    gne_idled = false;
    in_gne_patch = true;
    guest_call(patch);
    in_gne_patch = false;
    bool got = (guest_result(sp0, 2) >> 8) != 0;
    *idled = gne_idled;
    return got;
}

/* WaitNextEvent's mouse-moved event: with no other event to give, an
 * osEvt whose message has mouseMovedMessage ($FA) in its high byte, while
 * the mouse is outside the mouseRgn the program passed (global; none, or
 * an empty one, asks for none).  Photoshop 6 passes a region of the one
 * pixel under the mouse and sets its cursor when it gets one. */
static bool mouse_outside(int16_t mask, gaddr rgn)
{
    if (!(mask & 0x8000) || !rgn || !rd32(rgn))
        return false;
    hrgn r;
    hrgn_init(&r);
    rgn_read(rgn, &r);
    uint32_t m = ev_mouse_global();
    bool out = !hrgn_empty(&r) && !hrgn_contains(&r, pt_h(m), pt_v(m));
    hrgn_free(&r);
    return out;
}

/* WaitNextEvent's calls, and the mouse-moved events given in a row by
 * them (host-side: a count for the walk only, which starts again). */
enum { MOVED_SPIN = 50 }; /* mouse-moved events in a row that are a spin */
BB_HOST static uint64_t wne_calls, moved_at_call;
BB_HOST static unsigned moved_in_a_row;

static int8_t mouse_moved_event(gaddr evp)
{
    wr16(evp, osEvt);
    wr32(evp + 2, 0xFA000000u);
    wr32(evp + 6, rd32(LM_Ticks));
    wr32(evp + 10, ev_mouse_global());
    wr16(evp + 14, ev_modifiers());
    LOGF(LOG_TRAPS, "  event 15 mouse moved where %08X\n", rd32(evp + 10));
    /* No news: a program that leaves its region where it was gets these
     * as it would null events, and is as idle. */
    idle_poll();
    /* Only these, call after call: a program that never puts the mouse
     * back in its region (Control Commander's, the arrow's region only,
     * left as it was with the mouse over its text) gets nothing else, and
     * a menu walk, which takes its turns at null events, would wait for
     * ever; it takes them here too.  Not at one now and then, which the
     * program answers before its next null event (Black Night's, whose
     * walk goes as it did). */
    moved_in_a_row = moved_at_call + 1 == wne_calls ? moved_in_a_row + 1 : 1;
    moved_at_call = wne_calls;
    if (moved_in_a_row >= MOVED_SPIN && !host_attached && g_cpu)
        walker_idle(g_cpu->icount);
    return 1;
}

int8_t tb_WaitNextEvent(int16_t mask, gaddr evp, int32_t sleep, gaddr mousergn)
{
    wne_calls++;
    events_redraw_point();
    pace_poll(PACE_EVENT);
    sleep = carbon_event_loop_turn(sleep); /* Carbon timers, posted events, MP tasks */
    machine_advance_ticks();
    sound_pump();
    speech_pump();
    time_pump();
    notify_pump();
    spool_idle(); /* Background Printing's step */
    alarm_pump();
    display_sync();
    /* A 68k program's preemptive threads have the processor while it has
     * nothing to do, and it doesn't sleep while one is ready. */
    thread_preempt_point(true);
    if (thread_preemptive_ready())
        sleep = 0;
    bool idled;
    drv68k_periodic();
    if (wne_event(mask, evp, &idled)) {
        LOGF(LOG_TRAPS, "  event %d message %08X when %u where %08X modifiers %04X\n", (int16_t)rd16(evp), rd32(evp + 2), rd32(evp + 6), rd32(evp + 10), rd16(evp + 14));
        note_repeated_update(evp);
        idle_work();
        /* A null event a program's GetNextEvent patch says is one
         * (BeSpecific's, call after call): no input, a turn for the walk
         * as at no event. */
        if (rd16(evp) == nullEvent && !host_attached && g_cpu)
            walker_idle(g_cpu->icount);
        return 1;
    }
    if (mouse_outside(mask, mousergn))
        return mouse_moved_event(evp);
    /* Long enough without input: the screen saver, until input comes. */
    afterdark_idle();
    if (woken) { /* woken up: no sleep this time */
        woken = false;
        sleep = 0;
    }
    if (drain_wanted()) /* the machine runs on to a safe point: no sleep */
        sleep = 0;
    if (host_attached && sleep > 0) {
        /* Sleep until input arrives or the time is up.  Interrupt-time
         * work (sound refills, Time Manager and VBL tasks, speech
         * callbacks) goes on while
         * the program sleeps, as it did on a Mac: then the wait is cut into
         * slices with the work done between them. */
        uint64_t total_ns = (uint64_t)(sleep > 600 ? 600 : sleep) * 1000000000ULL / 60;
        uint64_t start = bb_clock_ns();
        for (;;) {
            uint64_t spent = bb_clock_ns() - start;
            if (spent >= total_ns)
                break;
            /* Woken only when the work is due: a Time Manager task's
             * time, the next tick for VBL tasks, every few ms while sound
             * plays (an open channel with nothing to play waits). */
            uint64_t ns = machine_work_due_in(total_ns - spent);
            bool busy = ns < total_ns - spent;
            screen_dirty_publish();
            uint32_t c0, i0;
            bool hle = (mask & 0x0400) && aem_next_event(&c0, &i0, NULL, false);
            pthread_mutex_lock(&lock);
            bool waiting = qhead == qtail && !hle;
            if (waiting) {
                struct timespec ts;
                clock_gettime(CLOCK_REALTIME, &ts);
                ts.tv_sec += (time_t)(ns / 1000000000ULL);
                ts.tv_nsec += (long)(ns % 1000000000ULL);
                if (ts.tv_nsec >= 1000000000) {
                    ts.tv_sec++;
                    ts.tv_nsec -= 1000000000;
                }
                pthread_cond_timedwait(&arrived, &lock, &ts);
                waiting = qhead == qtail;
            }
            pthread_mutex_unlock(&lock);
            if (!waiting || !busy || drain_wanted() || mouse_outside(mask, mousergn))
                break;
            machine_advance_ticks();
            sound_pump();
            time_pump();
            if (g_cpu->halted)
                return 0;
        }
        machine_advance_ticks();
        bool got = wne_event(mask, evp, &idled);
        if (got)
            idle_work();
        else if (mouse_outside(mask, mousergn))
            return mouse_moved_event(evp);
        return got;
    }
    if (!host_attached && !idled)
        machine_idle_for(sleep < 0 ? 0 : sleep);
    /* No sleep asked for (a game paused, waiting for a key): the host may
     * sleep all the same if the program only asks again.  (A patch on
     * GetNextEvent got here through ours, which counted the poll.) */
    if (!idled)
        idle_poll();
    return 0;
}

/* CheckEventQueueForUserCancel (carbon_events.c): whether a key-down of
 * Escape or Command-period waits; if so it goes, with the mouse and
 * keyboard events before it. */
bool ev_take_user_cancel(void)
{
    pthread_mutex_lock(&lock);
    int n = (qtail - qhead + QSIZE) % QSIZE, cancel = -1;
    for (int k = 0; k < n && cancel < 0; k++) {
        const event *e = &queue[(qhead + k) % QSIZE];
        uint8_t ch = (uint8_t)e->message;
        if (e->what == keyDown && (ch == 0x1B || ((e->modifiers & cmdKey) && ch == '.')))
            cancel = k;
    }
    if (cancel >= 0) {
        event keep[QSIZE];
        int m = 0;
        for (int k = 0; k < n; k++) {
            const event *e = &queue[(qhead + k) % QSIZE];
            bool input = e->what >= mouseDown && e->what <= autoKey;
            if (k > cancel || !input)
                keep[m++] = *e;
        }
        for (int k = 0; k < m; k++)
            queue[(qhead + k) % QSIZE] = keep[k];
        qtail = (qhead + m) % QSIZE;
        qversion++;
    }
    pthread_mutex_unlock(&lock);
    if (cancel >= 0)
        mirror_queue();
    return cancel >= 0;
}

bool tb_GetOSEvent(int16_t evmask, gaddr eventp)
{
    pace_poll(PACE_EVENT);
    return polled(next_event(evmask, eventp, true, true));
}
bool tb_OSEventAvail(int16_t evmask, gaddr eventp)
{
    pace_poll(PACE_EVENT);
    return polled(next_event(evmask, eventp, false, true));
}

void tb_FlushEvents(int16_t evmask, int16_t stopmask)
{
    pthread_mutex_lock(&lock);
    event keep[QSIZE];
    int n = 0;
    bool stop = false;
    for (int i = qhead; i != qtail; i = (i + 1) % QSIZE) {
        if (!stop && (stopmask & (1 << queue[i].what)))
            stop = true;
        if (stop || !(evmask & (1 << queue[i].what)))
            keep[n++] = queue[i];
    }
    qhead = 0;
    qtail = n;
    memcpy(queue, keep, (size_t)n * sizeof *keep);
    qversion++;
    pthread_mutex_unlock(&lock);
    mirror_queue();
}

int16_t tb_PostEvent(int16_t evcode, int32_t evmsg)
{
    pthread_mutex_lock(&lock);
    enqueue(evcode, (uint32_t)evmsg);
    pthread_mutex_unlock(&lock);
    mirror_queue();
    return noErr;
}

/* _PostEvent (A02F): A0 the event code, D0 the message, the result in D0;
 * with bit 8 of the trap word, PPostEvent, the queue element back in A0
 * (Glider 4 posts its own events). */
void raw_PostEvent(cpu68k *c, uint16_t tw)
{
    int16_t code = (int16_t)c->a[0];
    int32_t msg = (int32_t)c->d[0];
    int16_t err = tb_PostEvent(code, msg);
    if (tw & 0x0100)
        c->a[0] = rd32(LM_EventQueue + 6);
    c->d[0] = (uint32_t)(int32_t)err;
}

/* PPostEvent: the same, answering the queue element (the queue's last). */
int16_t tb_PPostEvent(int16_t evcode, int32_t evmsg, gaddr qelp)
{
    int16_t err = tb_PostEvent(evcode, evmsg);
    if (qelp)
        wr32(qelp, rd32(LM_EventQueue + 6));
    return err;
}

void tb_SetEventMask(int16_t evmask) { wr16(LM_SysEvtMask, (uint16_t)evmask); }

int8_t tb_Button(void)
{
    pace_poll(PACE_INPUT);
    /* Polling a released button is waiting for input, like a null event.
     * The button as it is, mouse events waiting or not (a program polling
     * Button never takes them from the queue). */
    bool down = button_now();
    /* A press in the menu bar for a host menu is over at once, but a
     * program polling Button sees it, as it would the user's press there:
     * MacMan's game ends on a press, so that the menus can be used. */
    if (!down && __atomic_load_n(&qhead, __ATOMIC_ACQUIRE) != __atomic_load_n(&qtail, __ATOMIC_ACQUIRE)) {
        /* (the lock taken only with events queued) */
        pthread_mutex_lock(&lock);
        for (int i = qhead; !down && i != qtail; i = (i + 1) % QSIZE)
            if (queue[i].what == mouseDown && queue[i].menubar) {
                queue[i].menubar = false;
                down = true;
            }
        pthread_mutex_unlock(&lock);
    }
    /* Headless, a key pressed since a program polling the keyboard last
     * looked is its to see before the clock moves on to the key's release:
     * S.C.OUT waits for a key by calling Button and GetKeys in turn. */
    bool key_unseen = false;
    if (!down && !host_attached && keys_polled) {
        pthread_mutex_lock(&lock);
        for (int i = 0; i < 16 && !key_unseen; i++)
            key_unseen = keys_tapped[TAP_GETKEYS][i] != 0;
        if (key_unseen && ++button_holds > 8) {
            memset(keys_tapped[TAP_GETKEYS], 0, sizeof keys_tapped[TAP_GETKEYS]);
            key_unseen = false;
        }
        pthread_mutex_unlock(&lock);
    }
    if (!down && !host_attached && !key_unseen)
        machine_idle();
    if (down)
        idle_work();
    else if (idle_poll())
        down = button_now();
    return down;
}
int8_t tb_StillDown(void)
{
    pace_poll(PACE_INPUT);
    /* True if the button is down and no new mouse event is waiting. */
    return ev_still_down() || wm_action_held();
}

int8_t tb_WaitMouseUp(void)
{
    pace_poll(PACE_INPUT);
    bool d = ev_still_down() || wm_action_held();
    if (!d) {
        pthread_mutex_lock(&lock);
        for (int i = qhead; i != qtail; i = (i + 1) % QSIZE)
            if (queue[i].what == mouseUp) {
                for (int j = i; j != qhead; j = (j - 1 + QSIZE) % QSIZE)
                    queue[j] = queue[(j - 1 + QSIZE) % QSIZE];
                qhead = (qhead + 1) % QSIZE;
                qversion++;
                break;
            }
        pthread_mutex_unlock(&lock);
    }
    return d;
}

void tb_GetMouse(gaddr p)
{
    pace_poll(PACE_INPUT);
    /* While a wheel's click is handled the mouse is where it clicked: a
     * program tracking the arrow itself (Internet Explorer: GetMouse and
     * TestControl until StillDown is false) sees it there, as it would a
     * hand's click. */
    pthread_mutex_lock(&lock);
    uint32_t g = wheel_click_now ? wheel_click_where : make_pt(mouse_v, mouse_h);
    bool down = button_down;
    pthread_mutex_unlock(&lock);
    /* Only a press being tracked is let go of far away: a mouse left up
     * stays where it is, or a screen saver watching it for a move
     * (Coca-Cola Animations) takes the drain for the user and quits. */
    if (down && drain_released())
        g = make_pt(-32000, -32000);
    static uint32_t last;
    bool moved = g != last;
    if (moved) { /* the mouse moved: what the program does with it is news */
        last = g;
        idle_work();
    }
    int16_t h = pt_h(g), v = pt_v(g);
    gaddr port = qd_port();
    if (port) {
        pixdst d = qd_port_pixels(port);
        h = (int16_t)(h + d.bounds.left);
        v = (int16_t)(v + d.bounds.top);
    }
    wr16(p, (uint16_t)v);
    wr16(p + 2, (uint16_t)h);
    /* Still where it was: a loop watching the mouse for a move (Interiors',
     * between its picks) is a poll loop like one asking for the button. */
    idle_wrote(p, 4);
    if (!moved)
        idle_poll();
    /* The mouse still and up, asked for again and again: a program waiting
     * for a click on a screen of its own, which never asks the Event
     * Manager (NGL's Button Sample, reading the button from MBState). */
    if (!moved && !down && !host_attached && g_cpu)
        walker_idle(g_cpu->icount);
}

/* ---------------------------------------------------------------------- */
/* Stall log (BLUEBOX_STALL_LOG=file, with a host): when the program has not
 * asked for events or the keyboard for half a second, what the emulator is
 * doing is written every quarter second until it does again (the PC, the
 * trap running, whether in an interrupt task, the instruction count). */

BB_HOST static volatile uint64_t last_poll_ns;
BB_HOST static FILE *stall_log;

static uint64_t mono_ns(void)
{
    return bb_clock_ns();
}

static void note_poll(void)
{
    if (stall_log) /* only the stall log's watch reads it */
        last_poll_ns = mono_ns();
}

bool time_in_interrupt(void);
const char *trap_name(uint16_t tw);

static void *stall_watch(void *arg)
{
    bool stalled = false;
    uint64_t since = 0;
    for (;;) {
        usleep(250000);
        uint64_t now = mono_ns(), last = last_poll_ns;
        if (!last || !g_cpu)
            continue;
        if (now - last > 500000000u) {
            if (!stalled) {
                stalled = true;
                since = last;
                fprintf(stall_log, "stall: no event or key poll for 0.5 s\n");
            }
            uint16_t tw = trap_current_word();
            fprintf(stall_log, "  +%.2fs pc %08X trap %s%s icount %llu\n", (double)(now - since) / 1e9, g_cpu->pc,
                    tw ? trap_name(tw) : "-", time_in_interrupt() ? " (in an interrupt task)" : "",
                    (unsigned long long)g_cpu->icount);
            fflush(stall_log);
        } else if (stalled) {
            stalled = false;
            fprintf(stall_log, "stall over after %.2fs\n", (double)(last - since) / 1e9);
            fflush(stall_log);
        }
    }
    return arg;
}

void events_start_stall_log(void)
{
    const char *path = getenv("BLUEBOX_STALL_LOG");
    if (!path || stall_log || !(stall_log = fopen(path, "w")))
        return;
    pthread_t t;
    pthread_create(&t, NULL, stall_watch, NULL);
    pthread_detach(t);
}

void tb_GetKeys(gaddr keys)
{
    pace_poll(PACE_INPUT);
    note_poll();
    keys_polled = true;
    button_holds = 0;
    uint8_t now[16];
    pthread_mutex_lock(&lock);
    keys_seen(now, TAP_GETKEYS);
    pthread_mutex_unlock(&lock);
    gput(keys, now, 16);
    /* A program waiting for a key by polling (Diamonds' title, which never
     * calls the Event Manager) is waiting for input too. */
    static const uint8_t none[16];
    if (!host_attached && g_cpu && !memcmp(now, none, sizeof now))
        walker_idle(g_cpu->icount);
    /* For idle.c, a key held (Caps Lock, pausing Apeiron) is no news;
     * a change is. */
    log_keys_seen("getkeys", logged_getkeys, now);
    static uint8_t last[16];
    if (memcmp(now, last, sizeof now)) {
        memcpy(last, now, sizeof last);
        idle_work();
    } else {
        idle_poll();
    }
}

int32_t tb_GetDblTime(void) { return (int32_t)rd32(LM_DoubleTime); }
int32_t tb_GetCaretTime(void) { return (int32_t)rd32(LM_CaretTime); }

void tb_SystemTask(void)
{
    machine_advance_ticks();
    sound_pump();
    time_pump();
    drv68k_periodic();
    aslm_task_time(); /* the Shared Library Manager's task schedulers */
}
void tb_SystemClick(gaddr evp, gaddr wp)
{
    if (wp && WindowRecord_windowKind(wp) < 0) { /* a desk accessory's or driver's window */
        drv68k_system_click(evp, wp);
        return;
    }
    /* A click on the desktop goes to the desk hook: D0 -1, A0 the event. */
    if (!wp && rd32(LM_DeskHook))
        hook_call(rd32(LM_DeskHook), 0xFFFFFFFFu, evp, g_cpu->a[7]);
}
int8_t tb_SystemEvent(gaddr evp) { return drv68k_system_event(evp, false); }

void events_reset(void)
{
    gaddr buf = mm_new_ptr_in(rd32(LM_SysZone), QSIZE * EVQEL, true);
    wr32(LM_SysEvtBuf, buf);
    system_gne_filter = mm_new_ptr_in(rd32(LM_SysZone), 2, true);
    if (system_gne_filter)
        wr16(system_gne_filter, 0x4E75); /* RTS */
    wr32(LM_JGNEFilter, system_gne_filter);
    wr16(LM_SysEvtCnt, QSIZE - 1);
    mirrored = (uint32_t)-1;
    synced = waiting = false;
    pthread_mutex_lock(&lock);
    qhead = qtail = 0;
    qversion++;
    button_down = false;
    secondary_down = false;
    relative_read = false;
    key_mods = 0;
    memset(keymap, 0, sizeof keymap);
    memset(keys_tapped, 0, sizeof keys_tapped);
    keys_polled = false;
    button_holds = 0;
    key_last = 0;
    key_new = button_new = false;
    mouse_h = 100;
    mouse_v = 100;
    pthread_mutex_unlock(&lock);
}
