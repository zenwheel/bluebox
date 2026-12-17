/*
 * QuickDraw 3D's and RAVE's frames to and from guest pixels: a rendered
 * frame (host 0xAARRGGBB) into a port, a pixel map or a RAVE memory
 * device at whatever depth it has, and the pixel formats their textures
 * and pixmaps come in.
 */
#include <stdlib.h>
#include <string.h>

#include "present.h"
#include "q3_internal.h"
#include "tb_internal.h"

static uint32_t to_depth(const pixdst *d, uint32_t argb)
{
    switch (d->depth) {
    case 32: return argb & 0xFFFFFF;
    case 16: return (argb >> 9 & 0x7C00) | (argb >> 6 & 0x03E0) | (argb >> 3 & 0x001F);
    default: {
        uint16_t rgb[3] = { (uint16_t)((argb >> 16 & 0xFF) * 0x101), (uint16_t)((argb >> 8 & 0xFF) * 0x101),
                            (uint16_t)((argb & 0xFF) * 0x101) };
        return qd_rgb_px(d->depth, d->ctab, rgb);
    }
    }
}

/* to_depth's at 32 and 16 bits for n pixels, as the guest's big-endian
 * words, eight at a time in the host's vector registers: every frame of a
 * 3D game passes through here. */
typedef uint32_t u32x8 __attribute__((ext_vector_type(8)));
typedef uint16_t u16x8 __attribute__((ext_vector_type(8)));

static void argb_to_32(const uint32_t *in, uint32_t *out, int n)
{
    int i = 0;
    for (; i + 8 <= n; i += 8) {
        u32x8 c;
        memcpy(&c, in + i, sizeof c);
        c = (c >> 8 & 0xFF00) | (c << 8 & 0xFF0000) | c << 24; /* xRGB to 0RGB's bytes, B G R 0 here */
        memcpy(out + i, &c, sizeof c);
    }
    for (; i < n; i++)
        out[i] = __builtin_bswap32(in[i] & 0xFFFFFF);
}

static void argb_to_16(const uint32_t *in, uint16_t *out, int n)
{
    int i = 0;
    for (; i + 8 <= n; i += 8) {
        u32x8 c;
        memcpy(&c, in + i, sizeof c);
        c = (c >> 9 & 0x7C00) | (c >> 6 & 0x03E0) | (c >> 3 & 0x001F);
        c = (c >> 8) | (c << 8 & 0xFF00);
        u16x8 h = __builtin_convertvector(c, u16x8);
        memcpy(out + i, &h, sizeof h);
    }
    for (; i < n; i++) {
        uint32_t c = in[i];
        out[i] = __builtin_bswap16((uint16_t)((c >> 9 & 0x7C00) | (c >> 6 & 0x03E0) | (c >> 3 & 0x001F)));
    }
}

void q3_put_pixels(const uint32_t *argb, int width, int height, const pixdst *d, int x, int y, const hrgn *clip)
{
    for (int row = 0; row < height; row++) {
        int ty = y + row;
        if (ty < d->bounds.top || ty >= d->bounds.bottom)
            continue;
        int n = 0;
        const int16_t *xs = NULL;
        if (clip) {
            xs = hrgn_row(clip, ty, &n);
            if (!xs)
                continue;
        }
        const uint32_t *src = argb + (size_t)row * (size_t)width;
        int x0 = x > d->bounds.left ? x : d->bounds.left;
        int x1 = x + width < d->bounds.right ? x + width : d->bounds.right;
        /* The clip's runs on this row, or the whole row. */
        for (int k = 0; k < (clip ? n : 2); k += 2) {
            int a = clip ? (xs[k] > x0 ? xs[k] : x0) : x0;
            int b = clip ? (xs[k + 1] < x1 ? xs[k + 1] : x1) : x1;
            if ((d->depth == 32 || d->depth == 16) && b > a) {
                /* A run at a time, as the guest's bytes, stored at once:
                 * RAVE shows each frame so (X-Plane's at 16 bits). */
                int bytes = d->depth / 8;
                uint32_t run32[512];
                uint8_t *run = (uint8_t *)run32;
                gaddr p = d->base + (uint32_t)(ty - d->bounds.top) * d->row_bytes +
                          (uint32_t)(a - d->bounds.left) * (uint32_t)bytes;
                if (g_qd_drawn_watch)
                    qd_drawn(d, a - d->bounds.left, ty - d->bounds.top, b - d->bounds.left, ty - d->bounds.top + 1);
                for (int t0 = a; t0 < b; t0 += 512) {
                    int t1 = t0 + 512 < b ? t0 + 512 : b, m = t1 - t0;
                    const uint32_t *in = src + (t0 - x);
                    /* to_depth's, a depth at a time, so it vectorises:
                     * every frame of a game passes through here. */
                    if (bytes == 4)
                        argb_to_32(in, (uint32_t *)(void *)run, m);
                    else
                        argb_to_16(in, (uint16_t *)(void *)run, m);
                    gput(p, run, (uint32_t)(m * bytes));
                    p += (uint32_t)(m * bytes);
                }
                continue;
            }
            for (int tx = a; tx < b; tx++)
                put_px(d, tx - d->bounds.left, ty - d->bounds.top, to_depth(d, src[tx - x]));
        }
    }
}

void q3_get_pixels(uint32_t *argb, int width, int height, const pixdst *d, int x, int y)
{
    late_frames_reading(d->base); /* a frame waiting for the screen, there first */
    for (int row = 0; row < height; row++) {
        int ty = y + row;
        uint32_t *out = argb + (size_t)row * (size_t)width;
        for (int col = 0; col < width; col++) {
            int tx = x + col;
            if (ty < d->bounds.top || ty >= d->bounds.bottom || tx < d->bounds.left || tx >= d->bounds.right) {
                out[col] = 0xFFFFFFFF;
                continue;
            }
            uint32_t v = get_px(d, tx - d->bounds.left, ty - d->bounds.top);
            if (d->depth == 32) {
                out[col] = 0xFF000000 | v;
            } else if (d->depth == 16) {
                uint32_t r = v >> 10 & 31, g = v >> 5 & 31, b = v & 31;
                out[col] = 0xFF000000 | (r << 3 | r >> 2) << 16 | (g << 3 | g >> 2) << 8 | (b << 3 | b >> 2);
            } else {
                uint16_t rgb[3];
                qd_px_rgb(d->depth, d->ctab, v, rgb);
                out[col] = 0xFF000000 | (uint32_t)(rgb[0] >> 8) << 16 | (uint32_t)(rgb[1] >> 8) << 8 | rgb[2] >> 8;
            }
        }
    }
}

/* Where a Macintosh draw context's frame may go in its port.  With no 2D
 * library (kQ3Mac2DLibraryNone, the default) the renderer draws into the
 * window directly, as RAVE's engines and AGL do, through its visible
 * region alone: the port's clipRgn is QuickDraw's, and a program may leave
 * it set to its size box between frames (Eyes^3: ClipRect for DrawGrowIcon
 * after each frame, its eyes then never drawn again).  With QuickDraw as
 * its library, the frame goes through QuickDraw, clipRgn and all. */
void q3_port_clip(gaddr port, bool quickdraw, hrgn *out)
{
    if (quickdraw) {
        qd_port_clip(port, out);
        return;
    }
    rgn_read(GrafPort_visRgn(port), out);
    hrgn bounds;
    hrgn_init(&bounds);
    hrgn_rect(&bounds, qd_port_pixels(port).bounds);
    hrgn_op(out, out, &bounds, RGN_SECT);
    hrgn_free(&bounds);
}

void q3_put_port(const uint32_t *argb, int width, int height, gaddr port, bool quickdraw, int x, int y)
{
    if (!port)
        return;
    pixdst d = qd_port_pixels(port);
    pace_dest(d.base);
    hrgn clip;
    hrgn_init(&clip);
    q3_port_clip(port, quickdraw, &clip);
    q3_put_pixels(argb, width, height, &d, x, y, &clip);
    hrgn_free(&clip);
}

/* ---- Frames shown late (lateframe.c) ---- */

typedef struct {
    r3d_frame *f;
    uint32_t *keep; /* the owner's copy of its last frame's pixels, or NULL */
    pixdst d;
    hrgn clip;
    int x, y;
} late_put;

/* The one waiting, and the next while the one before is put up. */
BB_HOST static late_put lates[2];

static bool shown_put(r3d_frame *f, uint32_t *keep, const pixdst *d, int x, int y, const hrgn *clip);

bool q3_late_put(r3d_frame *f, uint32_t *keep, const pixdst *d, int x, int y, const hrgn *clip)
{
    if (!f || !late_frames_on() || !qd_on_screen(d->base))
        return false;
    if (shown_put(f, keep, d, x, y, clip))
        return true;
    uint64_t t0 = present_stats_on() ? present_now_ns() : 0;
    int k = lates[0].f ? lates[1].f ? -1 : 1 : 0;
    if (k < 0) {
        q3_late_finish(NULL);
        k = 0;
    }
    if (!r3d_end_late(f))
        return false;
    late_frame_next(); /* the frame before, now the GPU has this one */
    lates[k].f = f;
    lates[k].keep = keep;
    lates[k].d = *d;
    lates[k].x = x;
    lates[k].y = y;
    hrgn_init(&lates[k].clip);
    hrgn_copy(&lates[k].clip, clip);
    late_frame_queued();
    if (t0)
        present_stats_3d(0, 1, present_now_ns() - t0);
    return true;
}

static void late_show(late_put *l)
{
    uint64_t t0 = present_stats_on() ? present_now_ns() : 0;
    int w = r3d_frame_width(l->f), h = r3d_frame_height(l->f);
    const uint32_t *px = r3d_collect(l->f);
    if (px) {
        if (l->keep)
            memcpy(l->keep, px, (size_t)w * (size_t)h * 4);
        q3_put_pixels(px, w, h, &l->d, l->x, l->y, &l->clip);
    }
    hrgn_free(&l->clip);
    l->f = NULL;
    if (t0)
        present_stats_3d(0, 0, present_now_ns() - t0);
}

/* ---- Frames shown on the GPU (r3d_end_shown: the GPU's presenter) ----
 *
 * A frame for the screen that the presenter can show from the renderer's
 * own buffer is not read back: it is shown over the screen's pixels where
 * q3_put_pixels would have put it (its mask), and put into the guest's
 * memory only when something wants it there (lateframe.c's reasons, as a
 * frame waiting is put up).  The next frame of the same frame replaces it
 * unread. */

typedef struct {
    r3d_frame *f;
    uint32_t *keep;
    pixdst d;
    hrgn clip;
    int x, y, ring, slot;
} shown_frame;

enum { MAX_SHOWN = 8 };
BB_HOST static shown_frame shown[MAX_SHOWN];
BB_HOST static uint32_t *shown_px;
BB_HOST static size_t shown_cap;

/* A frame's pixels, w x h, into shown_px (NULL if there's no memory). */
static uint32_t *shown_pixels(r3d_frame *f, int ring)
{
    size_t n = (size_t)r3d_frame_width(f) * (size_t)r3d_frame_height(f) * 4;
    if (n > shown_cap) {
        uint32_t *p = bb_host_realloc(shown_px, n);
        if (!p)
            return NULL;
        shown_px = p;
        shown_cap = n;
    }
    r3d_shown_read(f, ring, shown_px);
    return shown_px;
}

/* e's frame put into the guest's memory, then no longer shown over it. */
static void shown_write(shown_frame *e)
{
    uint64_t t0 = present_stats_on() ? present_now_ns() : 0;
    int w = r3d_frame_width(e->f), h = r3d_frame_height(e->f);
    const uint32_t *px = shown_pixels(e->f, e->ring);
    if (px) {
        if (e->keep)
            memcpy(e->keep, px, (size_t)w * (size_t)h * 4);
        q3_put_pixels(px, w, h, &e->d, e->x, e->y, &e->clip);
    }
    r3d_shown_hide(e->f);
    hrgn_free(&e->clip);
    memset(e, 0, sizeof *e);
    if (t0)
        present_stats_3d(0, 1, present_now_ns() - t0);
}

static bool shown_put(r3d_frame *f, uint32_t *keep, const pixdst *d, int x, int y, const hrgn *clip)
{
    if (!late_screen_dest(d) || !r3d_can_show())
        return false;
    uint64_t t0 = present_stats_on() ? present_now_ns() : 0;
    shown_frame *e = NULL;
    for (int i = 0; i < MAX_SHOWN && !e; i++)
        if (shown[i].f == f)
            e = &shown[i];
    for (int i = 0; i < MAX_SHOWN && !e; i++)
        if (!shown[i].f)
            e = &shown[i];
    int w = r3d_frame_width(f), h = r3d_frame_height(f);
    uint8_t *mask = e ? bb_host_calloc((size_t)w * (size_t)h, 1) : NULL;
    if (!mask)
        return false;
    /* Where q3_put_pixels puts its pixels: in the destination's bounds,
     * through the clip's runs. */
    for (int row = 0; row < h; row++) {
        int ty = y + row;
        if (ty < d->bounds.top || ty >= d->bounds.bottom)
            continue;
        int n = 0;
        const int16_t *xs = clip ? hrgn_row(clip, ty, &n) : NULL;
        if (clip && !xs)
            continue;
        int x0 = x > d->bounds.left ? x : d->bounds.left;
        int x1 = x + w < d->bounds.right ? x + w : d->bounds.right;
        for (int k = 0; k < (clip ? n : 2); k += 2) {
            int a = clip ? (xs[k] > x0 ? xs[k] : x0) : x0;
            int b = clip ? (xs[k + 1] < x1 ? xs[k + 1] : x1) : x1;
            if (b > a)
                memset(mask + (size_t)row * (size_t)w + (size_t)(a - x), 1, (size_t)(b - a));
        }
    }
    /* Its frame waiting to be put up the other way, first. */
    for (int k = 0; k < 2; k++)
        if (lates[k].f == f)
            late_show(&lates[k]);
    int ring = 0;
    present_3d_place place = { x - d->bounds.left, y - d->bounds.top, w, h, 0, 0, w, h };
    int r = r3d_end_shown(f, false, &place, mask, d->depth, &ring);
    bb_host_free(mask);
    if (r < 0)
        return false;
    if (e->f)
        hrgn_free(&e->clip); /* the frame before, never put in memory: this one replaces it */
    e->f = f;
    e->keep = keep;
    e->d = *d;
    e->x = x;
    e->y = y;
    e->ring = ring;
    e->slot = r3d_frame_slot(f);
    hrgn_init(&e->clip);
    hrgn_copy(&e->clip, clip);
    if (!r) { /* ended but the presenter can't show it: into memory now */
        shown_write(e);
        return true;
    }
    late_frame_shown();
    if (t0)
        present_stats_3d(1, 0, present_now_ns() - t0);
    return true;
}

void q3_late_finish(r3d_frame *f)
{
    /* (Only one is ever there by now: q3_late_put fills the other after.) */
    for (int k = 0; k < 2; k++)
        if (lates[k].f && (!f || lates[k].f == f))
            late_show(&lates[k]);
    for (int i = 0; i < MAX_SHOWN; i++)
        if (shown[i].f && (!f || shown[i].f == f))
            shown_write(&shown[i]);
}

/* Guest memory gone (a new machine): the ones waiting let go of, unshown. */
void q3_late_reset(void)
{
    for (int k = 0; k < 2; k++) {
        if (lates[k].f)
            hrgn_free(&lates[k].clip);
        memset(&lates[k], 0, sizeof lates[k]);
    }
    for (int i = 0; i < MAX_SHOWN; i++) {
        if (shown[i].f) {
            r3dh_shown_hide(shown[i].slot); /* (the frame itself went with the memory) */
            hrgn_free(&shown[i].clip);
        }
        memset(&shown[i], 0, sizeof shown[i]);
    }
}

int q3_pixel_bytes(int format)
{
    switch (format) {
    case Q3PX_RGB32:
    case Q3PX_ARGB32: return 4;
    case Q3PX_RGB24: return 3;
    default: return 2;
    }
}

uint32_t q3_pixel_argb(int format, gaddr p)
{
    switch (format) {
    case Q3PX_RGB32: return 0xFF000000 | rd32(p);
    case Q3PX_ARGB32: return rd32(p);
    case Q3PX_RGB24: return 0xFF000000 | (uint32_t)rd8(p) << 16 | (uint32_t)rd8(p + 1) << 8 | rd8(p + 2);
    case Q3PX_RGB16_565: {
        uint32_t v = rd16(p), r = v >> 11 & 31, g = v >> 5 & 63, b = v & 31;
        return 0xFF000000 | (r << 3 | r >> 2) << 16 | (g << 2 | g >> 4) << 8 | (b << 3 | b >> 2);
    }
    case Q3PX_ARGB16_4444: {
        uint32_t v = rd16(p);
        return (v >> 12) * 0x11u << 24 | (v >> 8 & 15) * 0x11u << 16 | (v >> 4 & 15) * 0x11u << 8 | (v & 15) * 0x11u;
    }
    default: {
        uint32_t v = rd16(p), r = v >> 10 & 31, g = v >> 5 & 31, b = v & 31;
        uint32_t a = format == Q3PX_ARGB16 ? (v & 0x8000 ? 0xFF000000u : 0) : 0xFF000000u;
        return a | (r << 3 | r >> 2) << 16 | (g << 3 | g >> 2) << 8 | (b << 3 | b >> 2);
    }
    }
}

uint32_t *q3_image_argb(gaddr image, int width, int height, uint32_t row_bytes, int format, bool flip)
{
    if (width <= 0 || height <= 0 || !image)
        return NULL;
    uint32_t *px = bb_malloc((size_t)width * (size_t)height * 4, BB_BYTES);
    if (!px)
        return NULL;
    int bytes = q3_pixel_bytes(format);
    for (int y = 0; y < height; y++) {
        gaddr row = image + (uint32_t)(flip ? height - 1 - y : y) * row_bytes;
        for (int x = 0; x < width; x++)
            px[(size_t)y * (size_t)width + (size_t)x] = q3_pixel_argb(format, row + (uint32_t)(x * bytes));
    }
    return px;
}
