/*
 * Frames shown a frame late: a 3D frame (an aglSwapBuffers, a QuickDraw
 * 3D view's or a RAVE context's end of frame) whose pixels go to the
 * screen is not waited for.  The GPU renders it and copies it back while
 * the program goes on, and it is put on the screen when the next 3D frame
 * ends, by which time the GPU has usually finished it: the emulator's
 * thread no longer stops for the GPU at every frame.  Meanwhile the
 * screen shows the frame before, as a display a frame behind would.  One
 * frame waits at most: the next frame's work is sent to the GPU, then the
 * one waiting is put up, then the new one waits.
 *
 * Only a frame for the screen waits so.  Pixels the program can read with
 * its own loads (an offscreen drawable, a GWorld, a pixel map draw
 * context, a RAVE memory device) are there when its call returns, as
 * before.  The frame waiting is put up at once when something wants the
 * screen as it is:
 *   - QuickDraw about to draw on the screen, or the program's first store
 *     into it (its own text or instruments over its 3D: the frame goes
 *     under them, as it did; display.c watches the screen meanwhile);
 *   - CopyBits (and CopyMask, CopyDeepMask) from the screen, GetPixel and
 *     GetCPixel there, a 3D frame begun from what its destination has;
 *   - a window or port closed, the screen's depth, size or page changed,
 *     the frame's drawable or context changed or gone (agl.c, q3_view.c,
 *     rave.c);
 *   - a snapshot (reattach.c), a screenshot taken on the machine's thread
 *     (a script's snap:, --screenshot, the walker's);
 *   - the program waiting: at an event poll once a tick has passed since
 *     the frame and the loop has polled twice (an idle program), or at
 *     any poll a few ticks on (one that renders once and spins on Button).
 * All of these come at points of the program's own instruction stream and
 * the machine's clock (the instruction clock headless), never of the
 * GPU's timing: a headless run does the same at the same instruction
 * counts whatever the GPU, and its screenshots hold the last frame.
 * BLUEBOX_LATE_FRAMES=0 waits for each frame as before.
 *
 * Where the screen's presenter can show a frame from the renderer's own
 * buffer (the GPU's, Metal's or GTK's OpenGL: r3d_end_shown), a frame for
 * the screen is shown so at once and not read back at all while the next
 * frame replaces it: it goes into the guest's memory for the same reasons
 * as above (all but the next frame and the idle program), or once
 * SHOWN_TICKS have passed since a frame was last shown so, so that the
 * memory has the last frame of a program that stopped drawing.
 */
#include <stdlib.h>

#include "hostgl.h"
#include "present.h"
#include "r3d.h"
#include "qd_internal.h"
#include "tb_internal.h"

enum {
    IDLE_POLLS = 2,  /* event polls since the frame that make the program idle */
    IDLE_TICKS = 1,  /* ... once this long has passed */
    STALE_TICKS = 4, /* any poll this long after the frame shows it */
    SHOWN_TICKS = 30, /* any poll this long after the last frame shown on the GPU puts it in memory */
};

BB_HOST static int enabled = -1;
BB_HOST static bool waiting;     /* a frame waits */
BB_HOST static bool queued;      /* ... one read back (else only those shown on the GPU) */
BB_HOST static uint64_t shown_since; /* the machine's time the last one shown on the GPU was */
BB_HOST static uint64_t since;   /* the machine's time it was queued at */
BB_HOST static int polls;        /* event polls since */
BB_HOST static bool finishing;   /* putting them up now: CopyBits from them reads no further */
BB_HOST static uint64_t queued_n, finished_n, idle_n;

bool late_frames_on(void)
{
    if (enabled < 0) {
        const char *e = getenv("BLUEBOX_LATE_FRAMES");
        enabled = !(e && e[0] == '0');
    }
    return enabled && !finishing;
}

/* A frame queued: the one before it was put up first (late_frame_next,
 * after the new one's GPU work was sent), so at most one ever waits. */
void late_frame_queued(void)
{
    waiting = queued = true;
    display_late_watch(); /* the program's own stores into the screen, after it */
    since = machine_time_ns();
    polls = 0;
    if (++queued_n % 1000 == 0 || queued_n == 1 || queued_n == 100)
        LOGF(LOG_IDLE, "late frames: %llu shown a frame late; %llu put up early, %llu of them at idle polls\n",
             (unsigned long long)queued_n, (unsigned long long)finished_n, (unsigned long long)idle_n);
}

void late_frame_shown(void)
{
    waiting = true;
    display_late_watch(); /* the program's own stores into the screen, after it */
    shown_since = machine_time_ns();
}

bool late_screen_dest(const pixdst *d)
{
    if (d->depth != 16 && d->depth != 32)
        return false;
    present_state st;
    present_screen_state(&st);
    return d->base == st.base && d->row_bytes == st.row_bytes && d->depth == st.depth;
}

static void finish(void)
{
    if (!waiting || finishing)
        return;
    finishing = true;
    agl_late_finish();
    q3_late_finish(NULL);
    finishing = false;
    waiting = queued = false;
    display_late_unwatch();
}

void late_frame_next(void) { finish(); }

void late_frames_finish(void)
{
    if (waiting && !finishing)
        finished_n++;
    finish();
}

void late_frames_poll(int rank)
{
    if (!waiting || finishing || !g_cpu || g_cpu->halted || idle_in_interrupt())
        return;
    if (rank >= PACE_EVENT)
        polls++;
    if (!queued) { /* only frames shown on the GPU: in memory once drawing stopped, or the presenter did */
        if ((machine_time_ns() - shown_since) * 60 / 1000000000u >= SHOWN_TICKS || !r3d_can_show())
            late_frames_finish();
        return;
    }
    uint64_t ticks = (machine_time_ns() - since) * 60 / 1000000000u;
    if ((rank >= PACE_EVENT && polls >= IDLE_POLLS && ticks >= IDLE_TICKS) || ticks >= STALE_TICKS) {
        idle_n++;
        late_frames_finish();
    }
}

void late_frames_reading(gaddr base)
{
    if (waiting && !finishing && qd_on_screen(base))
        late_frames_finish();
}

void late_frames_reset(void)
{
    q3_late_reset();
    agl_late_reset();
    waiting = queued = finishing = false;
}

void late_frames_port(gaddr port)
{
    if (waiting && !finishing && port && qd_on_screen(qd_port_pixels(port).base))
        late_frames_finish();
}

void late_frames_counts(uint64_t *queued, uint64_t *finished, uint64_t *idle)
{
    *queued = queued_n;
    *finished = finished_n;
    *idle = idle_n;
}
