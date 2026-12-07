/*
 * QuickDraw 3D's and RAVE's frames to and from guest pixels: a rendered
 * frame (host 0xAARRGGBB) into a port, a pixel map or a RAVE memory
 * device at whatever depth it has, and the pixel formats their textures
 * and pixmaps come in.
 */
#include <stdlib.h>
#include <string.h>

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

bool q3_late_put(r3d_frame *f, uint32_t *keep, const pixdst *d, int x, int y, const hrgn *clip)
{
    if (!f || !late_frames_on() || !qd_on_screen(d->base))
        return false;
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
    return true;
}

static void late_show(late_put *l)
{
    int w = r3d_frame_width(l->f), h = r3d_frame_height(l->f);
    const uint32_t *px = r3d_collect(l->f);
    if (px) {
        if (l->keep)
            memcpy(l->keep, px, (size_t)w * (size_t)h * 4);
        q3_put_pixels(px, w, h, &l->d, l->x, l->y, &l->clip);
    }
    hrgn_free(&l->clip);
    l->f = NULL;
}

void q3_late_finish(r3d_frame *f)
{
    /* (Only one is ever there by now: q3_late_put fills the other after.) */
    for (int k = 0; k < 2; k++)
        if (lates[k].f && (!f || lates[k].f == f))
            late_show(&lates[k]);
}

/* Guest memory gone (a new machine): the ones waiting let go of, unshown. */
void q3_late_reset(void)
{
    for (int k = 0; k < 2; k++) {
        if (lates[k].f)
            hrgn_free(&lates[k].clip);
        memset(&lates[k], 0, sizeof lates[k]);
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
