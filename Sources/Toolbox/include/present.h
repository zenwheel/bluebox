/*
 * The screen on the host's display: the classic framebuffer decoded and
 * scaled by the GPU in the presentation layer.  A host (a window, a
 * rootless window, the screen saver's full screen) has a surface: a layer
 * the presenter draws a rectangle of the Mac screen into, at the layer's
 * size, with the window's shape and the desktop left out as it asks.  The
 * presenter keeps one copy of the screen for every surface, finds the rows
 * that changed and draws only the surfaces they touch, once a refresh of
 * the display (present_vsync).  Everything here is host-neutral: macOS
 * implements it with Metal (present_metal.m), Linux with OpenGL
 * (present_gl.c, in the GTK host's context).  A host without it (no GPU,
 * BLUEBOX_METAL=0, BLUEBOX_PRESENT_GL=0) converts on the CPU
 * (machine_screen_rgba_bands).
 *
 * Frame pacing (pace.c) takes its refreshes from here while a surface is
 * shown and the display's refreshes come (present_live): a program that
 * finished a frame and waits for the next refresh is let go once that
 * refresh's read of the screen is done, so what is shown is a whole frame.
 */
#ifndef PRESENT_H
#define PRESENT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The screen as it is shown: its page, its form and the colours it is
 * shown through (the video hardware's table, the gamma and fades, After
 * Dark's brightness). */
typedef struct {
    int32_t width, height, depth, brightness;
    uint32_t row_bytes, base; /* base: the guest address of the page shown */
    uint8_t clut[256][3];
    uint8_t lut[3][256];
    bool lut_on;
} present_state;
void present_screen_state(present_state *s);
/* The page's rows compared with a copy of them (row_bytes a row, height
 * rows) and the copy brought up to date: the changed rows as bands
 * [y0, y1) in bands (pairs, at most max, the last widened past that).
 * The number of bands, or -1 if s is no longer the screen's form. */
int present_scan_rows(const present_state *s, uint8_t *rows, int32_t *bands, int max);
/* ... only the rows in the n bands in (the rows written). */
int present_scan_bands(const present_state *s, uint8_t *rows, const int32_t *in, int n, int32_t *bands, int max);

/* The rows [y0, y1) of the page shown written since *seen (dirty.c), as
 * bands (pairs, at most max, the last widened past that); *seen brought
 * up to date (0 at first).  The number of bands, PRESENT_DIRTY_ALL when
 * everything is to be taken as changed, PRESENT_DIRTY_UNKNOWN when writes
 * aren't tracked (BLUEBOX_DIRTY=0, or not yet): compare instead. */
enum { PRESENT_DIRTY_ALL = -1, PRESENT_DIRTY_UNKNOWN = -2 };
int present_dirty_rows(uint64_t *seen, int y0, int y1, int32_t *bands, int max);
/* Rows [y0, y1) added to bands as above (n of them so far). */
void present_add_band(int32_t *bands, int *n, int max, int y0, int y1);

/* ---- The presenter (a host's GPU) ---- */

/* Started (once): false when there is none (no device, BLUEBOX_METAL=0,
 * BLUEBOX_PRESENT_GL=0), and the host converts on the CPU. */
bool present_start(void);
/* How the screen reaches the GPU: "zero-copy" (the GPU reads guest memory
 * in place), "shared" (the changed rows copied into memory the GPU
 * shares), "managed" (copied and uploaded: a GPU with its own memory),
 * "gl" (OpenGL: the changed rows compared, copied and uploaded), or "cpu"
 * (no presenter). */
const char *present_path(void);
/* Tests: the path to use from the next frame ("zero-copy", "shared",
 * "managed"); false if the device can't. */
bool present_force_path(const char *path);

typedef struct present_surface present_surface;
/* A surface drawing into layer (a CAMetalLayer on macOS, a
 * present_gl_layer on Linux; NULL there for one drawn only offscreen). */
present_surface *present_surface_new(void *layer);
void present_surface_free(present_surface *s);
/* The Mac screen's rectangle it shows (in pixels, x y its top left),
 * stretched over the layer's pixels (w x h). */
void present_surface_set(present_surface *s, double x, double y, double w, double h, int pixels_w, int pixels_h);
/* Clear outside the shape: w*h bytes, 0 outside, at the rectangle's top
 * left (NULL: none). */
void present_surface_set_shape(present_surface *s, const uint8_t *mask, int w, int h);
/* Rootless: where the shape is 2 (under a window in front, or uncovered
 * and waiting for its update: machine_window_mask), the window's own
 * pixels instead of the screen's: rgba (w*h*4, the shape's size) as
 * machine_window_kept fills it (a pixel 0 where it has none: white there,
 * as the CPU path shows it).  Only the rect that changed since the last
 * goes up to the GPU.  NULL: none (white wherever the shape is 2). */
void present_surface_set_kept(present_surface *s, const uint8_t *rgba, int w, int h);
/* Clear where the program's desktop shows (machine_desktop_mask). */
void present_surface_set_desktop(present_surface *s, bool leave_out);
/* Shown on the display (an occluded or minimized window isn't drawn). */
void present_surface_set_visible(present_surface *s, bool visible);
/* Drawn now on the calling thread: its window was just moved or resized. */
void present_surface_draw_now(present_surface *s);

/* A refresh of the display, from the host's display link: hz its rate.
 * (OpenGL: handled there and then, on the host's thread, in its context.) */
void present_vsync(double hz);
/* A wake-up at the next refresh asked for (the host's own work changed
 * something, as a drag). */
void present_wake(void);
/* The refreshes come from a display link of the presenter's own (macOS 13:
 * CVDisplayLink on that display); false if there is none. */
bool present_own_display_link(uint32_t display_id);
void present_stop_display_link(void);
/* The refreshes that link has told so far (the host's stand-in for a
 * quiet link goes by them). */
uint64_t present_own_link_vsyncs(void);

/* Tests and benchmarks: the rectangle drawn into an offscreen target of
 * out_w x out_h, read back as RGBA (premultiplied, as the layer has it). */
bool present_offscreen(double x, double y, double w, double h, int out_w, int out_h, const uint8_t *shape, bool desktop,
                       uint8_t *rgba);
/* ... and a surface as it is (its shape, kept pixels, desktop), drawn
 * the same way: uploaded gets the kept pixels' rect that went up to the
 * GPU for it (x, y, w, h; all 0 for none). */
bool present_surface_offscreen(present_surface *s, int out_w, int out_h, uint8_t *rgba, int32_t uploaded[4]);
/* The rect of a w x h picture (bytes a pixel) that changed from copy to
 * now: r (left, top, right, bottom; empty when right <= left) widened
 * over it, and the copy brought up to date.  Whether anything changed. */
bool present_rect_update(uint8_t *copy, const uint8_t *now, int w, int h, int bytes, int32_t r[4]);

/* ---- OpenGL (Linux: present_gl.c) ---- */

/* The host's context to draw in (GTK's, sharing its textures with the
 * toolkit's renderer), made current on the calling thread by make_current
 * (false: it can't be); es: OpenGL ES 3 rather than OpenGL 3.2 core.
 * Before present_start; without it the presenter makes its own (EGL with
 * no display: tests, benchmarks).  False if it can't be made current. */
bool present_gl_use_context(bool (*make_current)(void *), void *ctx, bool es);
/* What draws (GL_RENDERER; empty before a context), and whether it is the
 * processor (llvmpipe, softpipe ...): a host may rather convert on the CPU. */
const char *present_gl_renderer(void);
bool present_gl_software(void);
/* A surface's layer on OpenGL: told each picture drawn, on the thread that
 * refreshed, in the context: the surface's texture (w x h, RGBA with
 * premultiplied alpha, the top row first; the same texture each time,
 * drawn again only where the screen changed), rect (x, y, w, h) the part
 * of it drawn this time, sync a GLsync fence after the drawing, which the
 * host hands back to present_gl_release_sync when it is done with it. */
typedef struct present_gl_layer {
    void (*drawn)(void *ctx, unsigned texture, int w, int h, const int32_t rect[4], void *sync);
    void *ctx;
} present_gl_layer;
void present_gl_release_sync(void *sync);
/* The host's checks of what the toolkit shows (the GTK host's self-test):
 * each refresh waited for until the GPU has done it, a pixel read back
 * (on: for a driver that passes drawing between contexts only then); a
 * surface's texture as the presenter's own context reads it (w x h, its
 * size, RGBA premultiplied, the top row first; false if it has no such
 * texture); and the presenter given up (the host converts on the CPU
 * from then on: its surfaces freed first, present_path "cpu"). */
void present_gl_set_finish(bool on);
bool present_surface_read(present_surface *s, int w, int h, uint8_t *rgba);
void present_gl_stop(void);
/* The screen shader has two forms, each exact: "float" (the default:
 * float arithmetic only, the least for a driver to translate) and "int"
 * (unsigned ints, shifts and masks).  Which is in use ("none" before a
 * start), and the other one taken instead, if it hasn't been tried in this
 * run and builds (the surfaces then drawn again whole): whether it was. */
const char *present_gl_shader_name(void);
bool present_gl_other_shader(void);
/* BLUEBOX_PRESENT_GL_PROBE=1: a ladder of small drawings in the
 * presenter's context, each read back and checked, a line each on stderr
 * (run by present_gl_use_context in the host's; this runs it in ours, or
 * the host's if given).  The number that failed; -1 with no context. */
int present_gl_probe(void);

/* ---- Frame pacing on the display's refreshes ---- */

/* Refreshes are coming and a surface is shown. */
bool present_live(void);
/* Refreshes begun, and whether refresh seq's read of the screen is done. */
uint64_t present_vsync_seq(void);
bool present_read_done(uint64_t seq);
/* The CPU path's own refreshes, on the host's thread: one begun (its
 * number; a look for the statistics), and the screen read: a program
 * waiting for it goes on.  shown: whether any of the screen is seen. */
uint64_t present_cpu_refresh_begin(void);
void present_cpu_refresh_done(uint64_t seq, bool shown);
/* How long the emulator waited for a refresh, for the statistics. */
void present_note_hold(uint64_t ns);

/* ---- A window move shown whole (present_hold.c) ---- */

/* The machine's thread: from now on the presenters show page (a copy of
 * the screen in its form, bb_host_malloc'd, taken over) instead of the
 * screen, and a surface showing the rectangle (x, y, w, h), or that
 * rectangle moved as present_hold_moved says, shows win (a page the same
 * form holding that window's pixels at the rectangle; NULL: none) there.
 * Ended by present_hold_end, from any thread. */
void present_hold_begin(uint8_t *page, uint8_t *win, int x, int y, int w, int h);
void present_hold_moved(int dh, int dv);
void present_hold_end(void);
bool present_hold_on(void);
/* A number that changes when a hold begins or ends; the presenters say
 * which they have drawn (present_hold_taken), and present_hold_ready
 * says whether they have drawn the last (or none is shown). */
uint64_t present_hold_gen(void);
void present_hold_taken(uint64_t gen);
bool present_hold_ready(void);
/* The presenters: the held page, or the window's, copied into rows (the
 * screen's form st, len bytes); false if no hold or another form. */
bool present_hold_copy(const present_state *st, uint8_t *rows, size_t len);
bool present_hold_window_copy(const present_state *st, uint8_t *rows, size_t len);
/* Whether a surface showing (x, y, w, h) shows the moved window: its
 * pixels are in the window's page at (x - *ox, y - *oy). */
bool present_hold_source(double x, double y, double w, double h, int *ox, int *oy);
/* A pixel of the screen's form st as RGBA (o[3] 255), as the CPU's
 * conversion shows it. */
void present_px_rgba(const present_state *st, uint32_t v, uint8_t *o);
/* The CPU path: rows [r0, r1) of the rectangle (x, y, w, h) as RGBA from
 * what is held (out is the whole rectangle's); false if nothing is. */
bool present_hold_rgba(int x, int y, int w, int h, int r0, int r1, uint8_t *out);

/* ---- Guest memory moving under the presenter ---- */

/* The host pages [lo, lo + len) are about to be unmapped or mapped again
 * (mem.c), or the screen's page moved (qd_screen.c): the GPU's view of
 * them is dropped, its reads finished first. */
void present_memory_changing(void *lo, size_t len);

/* ---- Statistics: BLUEBOX_PRESENT_STATS=1, once a second ---- */

bool present_stats_on(void);
/* Main-thread time spent presenting a frame (any path). */
void present_stats_main(uint64_t ns);
/* A frame converted on the CPU: rows converted. */
void present_stats_cpu_frame(int rows, int width);
/* Logged when a second has passed (call from the host's tick). */
void present_stats_tick(void);
/* A look at the screen for the guest's own frames (written since the
 * last look): the GPU presenter's refreshes call present_stats_look, the
 * host's tick present_stats_host_look (which counts only on the CPU
 * path).  A headless run (present_stats_headless) looks 60 times a
 * second at the machine's publications (present_stats_published). */
void present_stats_look(void);
void present_stats_host_look(void);
void present_stats_headless(void);
void present_stats_published(void);
uint64_t present_now_ns(void);
/* Benchmarks: the presenter thread's processor time so far. */
uint64_t present_cpu_ns(void);

#endif
