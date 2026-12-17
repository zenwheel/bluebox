/*
 * QuickTime's video digitizers ('vdig'), ours: a test pattern, and the
 * host's camera when the user asked for it (machine_set_camera).
 *
 * Each is a basic digitizer (vdTypeBasic) of one composite NTSC input whose
 * picture is 640 by 480.  The test pattern is colour bars over a strip in
 * which a box moves and the frame's time code counts, 30 frames a second
 * of the machine's clock (so a headless run, whose clock is its
 * instruction count, digitizes the same frames each time).  The camera
 * digitizer shows the host camera's latest frame, scaled to the picture,
 * and black until one comes.  The picture controls (brightness, contrast,
 * saturation) change what both give.
 *
 * The picture is kept in a 32-bit world of its own (its pixels in the
 * system heap), drawn again when its frame's time has come; digitizing
 * copies its digitizer rectangle into the destination with CopyBits, which
 * scales, changes depth and masks:
 *   - play-through (VDSetPlayThruDestination, VDSetPlayThruGlobalRect,
 *     VDSetDestinationPort), continuously while it is on (from the sound
 *     pump: the hardware's DMA), or a frame at a time (VDGrabOneFrame);
 *   - asynchronous grabs into the buffers of VDSetupBuffers
 *     (VDGrabOneFrameAsync, done at once: VDDone);
 *   - compressed frames (VDSetCompression, VDCompressOneFrameAsync,
 *     VDCompressDone), through the Image Compression Manager.
 * Key colours, alpha and masks a basic digitizer hasn't answer
 * digiUnimpErr.  The sequence grabber (qt_seqgrab.c) uses these calls as it
 * would any digitizer's.
 */
#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "machine.h"
#include "qd_internal.h"
#include "qt_comp.h"
#include "tb_internal.h"

enum {
    digiUnimpErr = -2201, qtParamErr = -2202, badCallOrderErr = -2209, paramErrV = -50,
    SRC_W = 640, SRC_H = 480,
    MAX_BUFFERS = 16,
    STRIP = 360, /* where the test pattern's moving strip starts */
    srcCopyMode = 0, ditherCopyMode = 64,
};

/* DigitizerInfo's flags. */
enum {
    digiInDoesNTSC = 1 << 0, digiInDoesComposite = 1 << 8, digiInDoesColor = 1 << 12,
    digiInSignalLock = (int32_t)(1u << 31),
    digiOutDoes1 = 1 << 0, digiOutDoes2 = 1 << 1, digiOutDoes4 = 1 << 2, digiOutDoes8 = 1 << 3,
    digiOutDoes16 = 1 << 4, digiOutDoes32 = 1 << 5, digiOutDoesDither = 1 << 6, digiOutDoesStretch = 1 << 7,
    digiOutDoesShrink = 1 << 8, digiOutDoesDouble = 1 << 11, digiOutDoesQuad = 1 << 12,
    digiOutDoesQuarter = 1 << 13, digiOutDoesSixteenth = 1 << 14, digiOutDoesAsyncGrabs = 1 << 25,
    digiOutDoesCompress = 1 << 27, digiOutDoesPlayThruDuringCompress = 1 << 29,
};
#define IN_FLAGS (digiInDoesNTSC | digiInDoesComposite | digiInDoesColor)
#define OUT_FLAGS                                                                                              \
    (digiOutDoes1 | digiOutDoes2 | digiOutDoes4 | digiOutDoes8 | digiOutDoes16 | digiOutDoes32 |              \
     digiOutDoesDither | digiOutDoesStretch | digiOutDoesShrink | digiOutDoesDouble | digiOutDoesQuad |       \
     digiOutDoesQuarter | digiOutDoesSixteenth | digiOutDoesAsyncGrabs | digiOutDoesCompress |                \
     digiOutDoesPlayThruDuringCompress)

/* VDGetDMADepths: dmaDepth1 ... dmaDepth32, and the greys. */
#define DMA_DEPTHS (1 | 2 | 4 | 8 | 16 | 32 | 64 | 128 | 256)

typedef struct {
    bool camera;
    bool camera_on;       /* asked the host for frames */
    int16_t input, standard, field, pll, color_space, clip_state;
    qrect digitizer;      /* VDSetDigitizerRect: the part of the picture digitized */
    /* Play-through. */
    bool pt_on;
    gaddr pt_dest;        /* the PixMapHandle, or 0 */
    gaddr pt_port;        /* VDSetPlayThruGlobalRect's or VDSetDestinationPort's port, or 0 */
    qrect pt_rect;        /* in the destination's coordinates */
    gaddr pt_matrix;      /* a copy (36 bytes), or 0 */
    gaddr pt_mask;        /* the caller's region, or 0 */
    gaddr clip;           /* VDSetClipRgn's, a copy */
    int64_t pt_shown;     /* the frame last played through */
    /* Asynchronous grabs. */
    int nbuffers;
    struct {
        gaddr dest;       /* PixMapHandle */
        int16_t v, h;
        bool done;
    } buffers[MAX_BUFFERS];
    gaddr buf_matrix, buf_mask;
    bool safe_buffers;
    /* Picture controls. */
    uint16_t black, white, brightness, hue, saturation, contrast, sharpness;
    int32_t gamma[3];
    gaddr gamma_record;
    gaddr clut;
    /* Compression. */
    bool compressing, compress_ready, key_next;
    uint32_t ctype;
    int16_t cdepth;
    qrect cbounds;
    int32_t spatial, temporal, keyrate;
    int32_t cseq;
    gaddr cworld;         /* the frame at the compressed size */
    gaddr cpixels;        /* its pixels (system heap) */
    gaddr cdata;          /* the compressed frame (system heap), until released */
    uint32_t csize, cmax;
    uint8_t csimilarity;
    uint32_t ctime;       /* in 600ths */
    gaddr cdesc;          /* the sequence's image description */
    /* Timing and the rest. */
    int32_t frame_rate;   /* Fixed; 0 as fast as it can */
    gaddr time_base;
    int32_t data_rate, packet_size;
    int32_t pref_w, pref_h;
    gaddr int_proc;
    int32_t int_flags, int_refcon;
    /* The picture. */
    gaddr world;          /* SRC_W by SRC_H, 32 bits */
    gaddr pixels;
    uint32_t row_bytes;
    int64_t frame;        /* the one in the world (-1: none yet) */
    uint32_t drawn_controls; /* the controls it was drawn with */
    uint32_t camera_seq;  /* the host frame it holds */
} vdig;

/* ---- The host's camera ---- */

BB_HOST static bool camera_enabled;
BB_HOST static machine_video_input_fn camera_fn;
BB_HOST static void *camera_ctx;
BB_HOST static pthread_mutex_t camera_lock = PTHREAD_MUTEX_INITIALIZER;
BB_HOST static uint8_t *camera_frame; /* the latest, SRC_W by SRC_H xRGB, big-endian */
BB_HOST static uint32_t camera_seq;   /* frames the host has given */
static int camera_users;                /* digitizers taking frames */

void machine_set_camera(bool on) { camera_enabled = on; }

void machine_set_video_input_handler(machine_video_input_fn fn, void *ctx)
{
    camera_fn = fn;
    camera_ctx = ctx;
}

void machine_video_input(const uint8_t *bgra, int width, int height, int row_bytes)
{
    if (!bgra || width <= 0 || height <= 0 || row_bytes < width * 4)
        return;
    pthread_mutex_lock(&camera_lock);
    if (!camera_frame)
        camera_frame = bb_host_malloc((size_t)SRC_W * SRC_H * 4);
    if (camera_frame) {
        /* Scaled to fill the picture, the middle kept (a 16:9 camera loses
         * its sides). */
        double scale = fmax((double)SRC_W / width, (double)SRC_H / height);
        double x0 = (width - SRC_W / scale) / 2, y0 = (height - SRC_H / scale) / 2;
        for (int y = 0; y < SRC_H; y++) {
            int sy = (int)(y0 + (y + 0.5) / scale);
            sy = sy < 0 ? 0 : sy >= height ? height - 1 : sy;
            const uint8_t *row = bgra + (size_t)sy * (size_t)row_bytes;
            uint8_t *out = camera_frame + (size_t)y * SRC_W * 4;
            for (int x = 0; x < SRC_W; x++) {
                int sx = (int)(x0 + (x + 0.5) / scale);
                sx = sx < 0 ? 0 : sx >= width ? width - 1 : sx;
                const uint8_t *p = row + (size_t)sx * 4;
                out[0] = 0;
                out[1] = p[2];
                out[2] = p[1];
                out[3] = p[0];
                out += 4;
            }
        }
        camera_seq++;
    }
    pthread_mutex_unlock(&camera_lock);
}

static void camera_use(vdig *v, bool on)
{
    if (on == v->camera_on || !v->camera)
        return;
    v->camera_on = on;
    if (on && !camera_users++ && camera_fn)
        camera_fn(true, camera_ctx);
    else if (!on && camera_users && !--camera_users && camera_fn)
        camera_fn(false, camera_ctx);
}

/* ---- The picture ---- */

/* The time code's digits and colon, 5 by 7. */
static const uint8_t glyphs[11][7] = {
    { 0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E }, { 0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E },
    { 0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F }, { 0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E },
    { 0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02 }, { 0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E },
    { 0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E }, { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08 },
    { 0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E }, { 0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C },
    { 0x00, 0x0C, 0x0C, 0x00, 0x0C, 0x0C, 0x00 },
};

/* 75% bars, and the reversed strip under them. */
static const uint32_t bars[7] = { 0xBFBFBF, 0xBFBF00, 0x00BFBF, 0x00BF00, 0xBF00BF, 0xBF0000, 0x0000BF };
static const uint32_t under[7] = { 0x0000BF, 0x131313, 0xBF00BF, 0x131313, 0x00BFBF, 0x131313, 0xBFBFBF };

static int64_t frame_now(void) { return (int64_t)(machine_time_ns() / 33333333u); }

static uint32_t controls_stamp(const vdig *v)
{
    return (uint32_t)v->brightness ^ (uint32_t)v->contrast << 8 ^ (uint32_t)v->saturation << 16 ^
           (uint32_t)v->black << 4 ^ (uint32_t)v->white << 12;
}

static bool controls_neutral(const vdig *v)
{
    return v->brightness == 0x8000 && v->contrast == 0x8000 && v->saturation == 0x8000;
}

static uint8_t clamp8(int x) { return (uint8_t)(x < 0 ? 0 : x > 255 ? 255 : x); }

/* Brightness, contrast and saturation (each 0x8000 as it comes). */
static uint32_t adjust(const vdig *v, uint32_t rgb)
{
    int r = (int)(rgb >> 16 & 0xFF), g = (int)(rgb >> 8 & 0xFF), b = (int)(rgb & 0xFF);
    int lum = (r * 30 + g * 59 + b * 11) / 100;
    int sat = v->saturation, con = v->contrast, bri = ((int)v->brightness - 0x8000) / 256;
    r = lum + (r - lum) * sat / 0x8000;
    g = lum + (g - lum) * sat / 0x8000;
    b = lum + (b - lum) * sat / 0x8000;
    r = 128 + (r - 128) * con / 0x8000 + bri;
    g = 128 + (g - 128) * con / 0x8000 + bri;
    b = 128 + (b - 128) * con / 0x8000 + bri;
    return (uint32_t)clamp8(r) << 16 | (uint32_t)clamp8(g) << 8 | clamp8(b);
}

static void put_row(vdig *v, int y, const uint32_t *px, int x0, int n)
{
    uint8_t row[SRC_W * 4];
    bool neutral = controls_neutral(v);
    for (int i = 0; i < n; i++) {
        uint32_t c = neutral ? px[i] : adjust(v, px[i]);
        row[i * 4] = 0;
        row[i * 4 + 1] = (uint8_t)(c >> 16);
        row[i * 4 + 2] = (uint8_t)(c >> 8);
        row[i * 4 + 3] = (uint8_t)c;
    }
    gput(v->pixels + (uint32_t)y * v->row_bytes + (uint32_t)x0 * 4, row, (uint32_t)n * 4);
}

/* The test pattern's frame n: the bars (when the controls changed), then
 * the strip, its box and its time code. */
static void draw_pattern(vdig *v, int64_t n, bool whole)
{
    uint32_t px[SRC_W];
    if (whole) {
        for (int y = 0; y < STRIP; y++) {
            const uint32_t *set = y < 320 ? bars : under;
            for (int x = 0; x < SRC_W; x++)
                px[x] = set[x * 7 / SRC_W];
            put_row(v, y, px, 0, SRC_W);
        }
    }
    char tc[16];
    int64_t s = n / 30;
    snprintf(tc, sizeof tc, "%02d:%02d:%02d:%02d", (int)(s / 3600 % 100), (int)(s / 60 % 60), (int)(s % 60),
             (int)(n % 30));
    int len = (int)strlen(tc), scale = 6, gw = 6 * scale;
    int tx = (SRC_W - len * gw) / 2, ty = 404;
    int box = (int)(n * 8 % (SRC_W - 48));
    for (int y = STRIP; y < SRC_H; y++) {
        for (int x = 0; x < SRC_W; x++)
            px[x] = 0x101010;
        if (y >= STRIP + 8 && y < STRIP + 32) /* the box, moving across */
            for (int x = box; x < box + 48; x++)
                px[x] = 0xFFFFFF;
        if (y >= ty && y < ty + 7 * scale) {
            int gy = (y - ty) / scale;
            for (int i = 0; i < len; i++) {
                int g = tc[i] == ':' ? 10 : tc[i] - '0';
                for (int gx = 0; gx < 5; gx++)
                    if (glyphs[g][gy] & (0x10 >> gx))
                        for (int k = 0; k < scale; k++)
                            px[tx + i * gw + gx * scale + k] = 0xFFFFFF;
            }
        }
        put_row(v, y, px, 0, SRC_W);
    }
}

/* The camera's latest frame (black until one comes). */
static void draw_camera(vdig *v, bool whole)
{
    pthread_mutex_lock(&camera_lock);
    uint32_t seq = camera_seq;
    if (seq == v->camera_seq && !whole) {
        pthread_mutex_unlock(&camera_lock);
        return;
    }
    v->camera_seq = seq;
    uint32_t px[SRC_W];
    for (int y = 0; y < SRC_H; y++) {
        if (camera_frame) {
            const uint8_t *p = camera_frame + (size_t)y * SRC_W * 4;
            for (int x = 0; x < SRC_W; x++)
                px[x] = (uint32_t)p[x * 4 + 1] << 16 | (uint32_t)p[x * 4 + 2] << 8 | p[x * 4 + 3];
        } else {
            memset(px, 0, sizeof px);
        }
        put_row(v, y, px, 0, SRC_W);
    }
    pthread_mutex_unlock(&camera_lock);
}

/* The world holding the picture, made when first needed. */
static bool make_world(vdig *v)
{
    if (v->world)
        return true;
    v->row_bytes = SRC_W * 4;
    v->pixels = tb_NewPtr((int32_t)(v->row_bytes * SRC_H), true, false);
    if (!v->pixels)
        v->pixels = tb_NewPtr((int32_t)(v->row_bytes * SRC_H), false, false);
    if (!v->pixels)
        return false;
    gaddr scratch = tb_NewPtr(16, false, true);
    if (!scratch)
        return false;
    qrect_put(scratch + 4, (qrect){ 0, 0, SRC_H, SRC_W });
    int16_t err = tb_QTNewGWorldFromPtr(scratch, 32, scratch + 4, 0, 0, 0, v->pixels, (int32_t)v->row_bytes);
    v->world = err ? 0 : rd32(scratch);
    tb_DisposePtr(scratch);
    if (!v->world) {
        tb_DisposePtr(v->pixels);
        v->pixels = 0;
        return false;
    }
    v->frame = -1;
    return true;
}

/* Bring the picture up to the frame now due; true if it changed. */
static bool update_picture(vdig *v)
{
    if (!make_world(v))
        return false;
    uint32_t stamp = controls_stamp(v);
    bool whole = v->frame < 0 || stamp != v->drawn_controls;
    v->drawn_controls = stamp;
    if (v->camera) {
        camera_use(v, true);
        uint32_t before = v->camera_seq;
        draw_camera(v, whole);
        bool changed = whole || before != v->camera_seq;
        if (changed)
            v->frame++;
        return changed;
    }
    int64_t n = frame_now();
    if (n == v->frame && !whole)
        return false;
    draw_pattern(v, n, whole);
    v->frame = n;
    return true;
}

/* The digitizer's rectangle mapped by a matrix (36 bytes), else placed at
 * (v, h) at its own size. */
static qrect dest_rect(const vdig *v, gaddr matrix, int16_t at_v, int16_t at_h)
{
    qrect r = v->digitizer;
    if (matrix) {
        gaddr m = tb_NewPtr(36 + 8, false, false);
        if (m) {
            gmemcpy(m, matrix, 36);
            qrect_put(m + 36, r);
            tb_TransformRect(m, m + 36, 0);
            r = qrect_get(m + 36);
            tb_DisposePtr(m);
        }
        return r;
    }
    int16_t w = (int16_t)(r.right - r.left), h = (int16_t)(r.bottom - r.top);
    return (qrect){ at_v, at_h, (int16_t)(at_v + h), (int16_t)(at_h + w) };
}

/* The depth of a BitMap, a PixMap, or a colour port's portBits. */
static int bits_depth(gaddr bits)
{
    uint16_t rb = rd16(bits + 4);
    if ((rb & 0xC000) == 0xC000) { /* a CGrafPort's portPixMap and portVersion */
        gaddr pm = rd32(bits) ? rd32(rd32(bits)) : 0;
        return pm ? rd16(pm + 32) : 8;
    }
    return rb & 0x8000 ? rd16(bits + 32) : 1;
}

/* The picture's digitizer rectangle into dst (a BitMap or PixMap) at r,
 * masked: QuickDraw scales it and changes its depth.  The port is the
 * picture's own (black on white, nothing clipped) unless one is given,
 * whose clipping then applies. */
static void copy_picture(vdig *v, gaddr dst_bits, qrect r, gaddr mask, gaddr port)
{
    if (!dst_bits || qrect_empty(r))
        return;
    gaddr save = tb_NewPtr(8 + 16 + 12, false, true);
    if (!save)
        return;
    tb_GetGWorld(save, save + 4);
    tb_SetGWorld(port ? port : v->world, 0);
    gaddr fg = save + 24, bg = save + 30;
    if (port) { /* black on white for the copy, whatever the port's colours */
        tb_GetForeColor(fg);
        tb_GetBackColor(bg);
        tb_ForeColor(33);
        tb_BackColor(30);
    }
    qrect_put(save + 8, v->digitizer);
    qrect_put(save + 16, r);
    tb_CopyBits(v->world + 2, dst_bits, save + 8, save + 16, bits_depth(dst_bits) > 8 ? srcCopyMode : ditherCopyMode,
                mask);
    if (port) {
        tb_RGBForeColor(fg);
        tb_RGBBackColor(bg);
    }
    tb_SetGWorld(rd32(save), rd32(save + 4));
    tb_DisposePtr(save);
}

/* The mask a copy goes through: the caller's and the clip region, both. */
static gaddr copy_mask(vdig *v, gaddr mask, bool *made)
{
    *made = false;
    if (!v->clip || !v->clip_state)
        return mask;
    if (!mask)
        return v->clip;
    gaddr both = tb_NewRgn();
    if (!both)
        return mask;
    tb_SectRgn(mask, v->clip, both);
    *made = true;
    return both;
}

/* One frame played through to the destination. */
static void play_through(vdig *v)
{
    bool made;
    gaddr mask = copy_mask(v, v->pt_mask, &made);
    if (v->pt_port) {
        copy_picture(v, v->pt_port + 2, v->pt_rect, mask, v->pt_port);
    } else if (v->pt_dest && rd32(v->pt_dest)) {
        qrect r = v->pt_matrix ? dest_rect(v, v->pt_matrix, 0, 0) : v->pt_rect;
        copy_picture(v, rd32(v->pt_dest), r, mask, 0);
    }
    if (made)
        tb_DisposeRgn(mask);
    v->pt_shown = v->frame;
}

/* Whether a digitizer had play-through on at the last pump (or may have:
 * a new process looks first), for the sound pump's wait. */
BB_HOST static bool pt_any = true, pt_seen;

static void each_pump(void *self, uint32_t ci)
{
    vdig *v = self;
    (void)ci;
    pt_seen |= v->pt_on;
    if (v->pt_on && (v->pt_dest || v->pt_port) && update_picture(v))
        play_through(v);
}

/* ---- Compression ---- */

static void compress_end(vdig *v)
{
    if (v->cseq)
        tb_CDSequenceEnd(v->cseq);
    v->cseq = 0;
    if (v->cworld)
        tb_DisposeGWorld(v->cworld);
    if (v->cpixels)
        tb_DisposePtr(v->cpixels);
    if (v->cdata)
        tb_DisposePtr(v->cdata);
    if (v->cdesc)
        tb_DisposeHandle(v->cdesc);
    v->cworld = v->cpixels = v->cdata = v->cdesc = 0;
    v->compressing = v->compress_ready = false;
}

static int16_t compress_begin(vdig *v)
{
    compress_end(v);
    int16_t w = (int16_t)(v->cbounds.right - v->cbounds.left), h = (int16_t)(v->cbounds.bottom - v->cbounds.top);
    if (w <= 0 || h <= 0)
        return qtParamErr;
    uint32_t rb = ((uint32_t)w * 4 + 15) & ~15u;
    v->cpixels = tb_NewPtr((int32_t)(rb * (uint32_t)h), true, false);
    if (!v->cpixels)
        v->cpixels = tb_NewPtr((int32_t)(rb * (uint32_t)h), false, false);
    gaddr scratch = tb_NewPtr(32, false, true);
    if (!v->cpixels || !scratch) {
        if (scratch)
            tb_DisposePtr(scratch);
        compress_end(v);
        return memFullErr;
    }
    qrect_put(scratch + 4, (qrect){ 0, 0, h, w });
    int16_t err = tb_QTNewGWorldFromPtr(scratch, 32, scratch + 4, 0, 0, 0, v->cpixels, (int32_t)rb);
    v->cworld = err ? 0 : rd32(scratch);
    v->cdesc = tb_NewHandle(0, false, true);
    if (!err && v->cworld && v->cdesc)
        err = tb_CompressSequenceBegin(scratch + 12, tb_GetGWorldPixMap(v->cworld), 0, scratch + 4, 0, v->cdepth,
                                       (int32_t)v->ctype, 0, v->spatial, v->temporal, v->keyrate, 0, 0,
                                       (int32_t)v->cdesc);
    else if (!err)
        err = memFullErr;
    v->cseq = err ? 0 : (int32_t)rd32(scratch + 12);
    if (!err)
        err = tb_GetCSequenceMaxCompressionSize(v->cseq, (int32_t)tb_GetGWorldPixMap(v->cworld), scratch + 16);
    v->cmax = err ? 0 : rd32(scratch + 16);
    tb_DisposePtr(scratch);
    if (err) {
        compress_end(v);
        return err;
    }
    v->compressing = true;
    v->key_next = true;
    return noErr;
}

/* The time now in 600ths: the time base's, else the machine's. */
static uint32_t time_600(const vdig *v)
{
    if (v->time_base)
        return (uint32_t)tb_GetTimeBaseTime((int32_t)v->time_base, 600, 0);
    return (uint32_t)(machine_time_ns() / 1666667u);
}

static int16_t compress_frame(vdig *v)
{
    if (!v->compressing)
        return badCallOrderErr;
    update_picture(v);
    if (v->pt_on && (v->pt_dest || v->pt_port))
        play_through(v);
    gaddr pm = tb_GetGWorldPixMap(v->cworld);
    qrect r = { 0, 0, (int16_t)(v->cbounds.bottom - v->cbounds.top), (int16_t)(v->cbounds.right - v->cbounds.left) };
    copy_picture(v, rd32(pm), r, 0, 0);
    if (!v->cdata) {
        v->cdata = tb_NewPtr((int32_t)v->cmax, true, false);
        if (!v->cdata)
            v->cdata = tb_NewPtr((int32_t)v->cmax, false, false);
        if (!v->cdata)
            return memFullErr;
    }
    gaddr scratch = tb_NewPtr(16, false, true);
    if (!scratch)
        return memFullErr;
    qrect_put(scratch, r);
    int16_t err = tb_CompressSequenceFrame(v->cseq, (int32_t)pm, scratch, v->key_next ? 1 << 7 : 0,
                                           (int32_t)v->cdata, scratch + 8, scratch + 12, 0);
    v->csize = rd32(scratch + 8);
    v->csimilarity = rd8(scratch + 12);
    tb_DisposePtr(scratch);
    if (err)
        return err;
    v->key_next = false;
    v->ctime = time_600(v);
    v->compress_ready = true;
    return noErr;
}

/* VDCompressionList: codec, type, typeName (Str63), name (Str63),
 * formatFlags, compressFlags, reserved: 148 bytes each. */
static int16_t compression_types(gaddr h)
{
    static const struct {
        uint32_t type;
        const char *name;
    } types[] = { { 0x72617720, "None" }, { 0x726C6520, "Animation" }, { 0x6A706567, "Photo - JPEG" } };
    int n = (int)(sizeof types / sizeof types[0]);
    if (!h)
        return paramErrV;
    tb_SetHandleSize(h, n * 148);
    if (tb_GetHandleSize(h) != n * 148)
        return memFullErr;
    gaddr p = rd32(h);
    gmemset(p, 0, (uint32_t)n * 148);
    for (int i = 0; i < n; i++, p += 148) {
        wr32(p, components_find_next(0, fourcc("imco"), types[i].type, 0));
        wr32(p + 4, types[i].type);
        uint32_t len = (uint32_t)strlen(types[i].name);
        wr8(p + 8, (uint8_t)len);
        gput(p + 9, types[i].name, len);
        wr8(p + 72, (uint8_t)len);
        gput(p + 73, types[i].name, len);
        wr32(p + 136, 1 << 5 | 1 << 3); /* codecInfoDepth32, codecInfoDepth24 ... */
    }
    return noErr;
}

/* ---- The calls ---- */

static void put_pstr(gaddr p, const char *s)
{
    size_t n = strlen(s);
    wr8(p, (uint8_t)n);
    gput(p + 1, s, (uint32_t)n);
}

static void set_rgn_copy(gaddr *keep, gaddr from)
{
    if (!from) {
        if (*keep)
            tb_DisposeRgn(*keep);
        *keep = 0;
        return;
    }
    if (!*keep)
        *keep = tb_NewRgn();
    if (*keep)
        tb_CopyRgn(from, *keep);
}

static void set_matrix_copy(gaddr *keep, gaddr from)
{
    if (!from) {
        if (*keep)
            tb_DisposePtr(*keep);
        *keep = 0;
        return;
    }
    if (!*keep)
        *keep = tb_NewPtr(36, true, false);
    if (*keep)
        gmemcpy(*keep, from, 36);
}

static void put_u16(gaddr p, uint16_t v)
{
    if (p)
        wr16(p, v);
}

static void put_u32(gaddr p, uint32_t v)
{
    if (p)
        wr32(p, v);
}

static int32_t vdig_open(qtc_call *k)
{
    vdig *v = k->self;
    uint32_t t = 0, sub = 0, m = 0;
    components_describe(components_component_of(k->ci), &t, &sub, &m);
    v->camera = sub == fourcc("bbcm");
    v->digitizer = (qrect){ 0, 0, SRC_H, SRC_W };
    v->black = 0, v->white = 0xFFFF;
    v->brightness = v->hue = v->saturation = v->contrast = 0x8000;
    v->sharpness = 0;
    v->gamma[0] = v->gamma[1] = v->gamma[2] = 0x10000;
    v->color_space = 1; /* vdDigitizerRGB */
    v->pref_w = SRC_W, v->pref_h = SRC_H;
    v->frame = -1;
    v->ctype = 0x72617720;
    v->cdepth = 32;
    v->spatial = 0x200; /* codecNormalQuality */
    return noErr;
}

static void vdig_close(vdig *v)
{
    compress_end(v);
    camera_use(v, false);
    if (v->world)
        tb_DisposeGWorld(v->world);
    if (v->pixels)
        tb_DisposePtr(v->pixels);
    set_rgn_copy(&v->clip, 0);
    set_matrix_copy(&v->pt_matrix, 0);
    set_matrix_copy(&v->buf_matrix, 0);
    if (v->gamma_record)
        tb_DisposePtr(v->gamma_record);
}

static int32_t vdig_call(qtc_call *k)
{
    vdig *v = k->self;
    const uint32_t *a = k->a;
    if (!k->call) {
        if (k->what == kQTCOpen)
            return vdig_open(k);
        if (k->what == kQTCClose) {
            vdig_close(v);
            return noErr;
        }
        if (k->what == kQTCVersion)
            return 0x00020001;
        return qtcBadSelector;
    }
    switch ((uint16_t)k->what) {
    case 0x01: /* VDGetMaxSrcRect(inputStd, Rect *) */
    case 0x02: /* VDGetActiveSrcRect */
        if (!a[1])
            return qtParamErr;
        qrect_put(a[1], (qrect){ 0, 0, SRC_H, SRC_W });
        return noErr;
    case 0x03: { /* VDSetDigitizerRect(Rect *) */
        if (!a[0])
            return qtParamErr;
        qrect r = qrect_get(a[0]);
        if (r.top < 0 || r.left < 0 || r.bottom > SRC_H || r.right > SRC_W || qrect_empty(r))
            return qtParamErr;
        v->digitizer = r;
        return noErr;
    }
    case 0x04: /* VDGetDigitizerRect */
        if (!a[0])
            return qtParamErr;
        qrect_put(a[0], v->digitizer);
        return noErr;
    case 0x05: /* VDGetVBlankRect(inputStd, Rect *): the lines above the picture */
        if (!a[1])
            return qtParamErr;
        qrect_put(a[1], (qrect){ -22, 0, 0, SRC_W });
        return noErr;
    case 0x06: /* VDGetMaskPixMap */
    case 0x17: /* VDGetMaxAuxBuffer */
    case 0x1B: case 0x1C: case 0x1D: case 0x1E: case 0x1F: case 0x20: /* key colours */
    case 0x2B: /* VDGetMaskandValue */
    case 0x2C: /* VDSetMasterBlendLevel */
    case 0x36: /* VDGetInputGammaRecord */
    case 0x4F: /* VDGetSoundInputDriver: no sound of its own */
    case 0x55: /* VDGetTimeCode */
        return digiUnimpErr;
    case 0x08: /* VDGetPlayThruDestination(PixMapHandle *, Rect *, MatrixRecord *, RgnHandle *) */
        put_u32(a[0], v->pt_dest);
        if (a[1])
            qrect_put(a[1], v->pt_rect);
        if (a[2]) {
            if (v->pt_matrix)
                gmemcpy(a[2], v->pt_matrix, 36);
            else
                tb_SetIdentityMatrix(a[2]);
        }
        put_u32(a[3], v->pt_mask);
        return noErr;
    case 0x09: /* VDUseThisCLUT */
        v->clut = a[0];
        return noErr;
    case 0x0A: /* VDSetInputGammaValue(Fixed, Fixed, Fixed) */
        v->gamma[0] = (int32_t)a[0], v->gamma[1] = (int32_t)a[1], v->gamma[2] = (int32_t)a[2];
        return noErr;
    case 0x0B:
        put_u32(a[0], (uint32_t)v->gamma[0]);
        put_u32(a[1], (uint32_t)v->gamma[1]);
        put_u32(a[2], (uint32_t)v->gamma[2]);
        return noErr;
    /* The picture controls: set (the value pointed to, which a setter
     * gives back as the value taken) and get. */
    case 0x0C: case 0x0E: case 0x0F: case 0x10: case 0x11: case 0x37: case 0x39: {
        uint16_t *f = k->what == 0x0C ? &v->brightness : k->what == 0x0E ? &v->contrast : k->what == 0x0F ? &v->hue
                    : k->what == 0x10 ? &v->sharpness : k->what == 0x11 ? &v->saturation : k->what == 0x37 ? &v->black
                                                                                                         : &v->white;
        if (!a[0])
            return qtParamErr;
        *f = (uint16_t)rd16(a[0]);
        return noErr;
    }
    case 0x0D: case 0x12: case 0x13: case 0x14: case 0x15: case 0x38: case 0x3A: {
        uint16_t f = k->what == 0x0D ? v->brightness : k->what == 0x12 ? v->contrast : k->what == 0x13 ? v->hue
                   : k->what == 0x14 ? v->sharpness : k->what == 0x15 ? v->saturation : k->what == 0x38 ? v->black
                                                                                                        : v->white;
        if (!a[0])
            return qtParamErr;
        wr16(a[0], f);
        return noErr;
    }
    case 0x3B: /* VDGetVideoDefaults(black, white, brightness, hue, saturation, contrast, sharpness) */
        put_u16(a[0], 0);
        put_u16(a[1], 0xFFFF);
        put_u16(a[2], 0x8000);
        put_u16(a[3], 0x8000);
        put_u16(a[4], 0x8000);
        put_u16(a[5], 0x8000);
        put_u16(a[6], 0);
        return noErr;
    case 0x16: /* VDGrabOneFrame: one frame to the play-through destination */
        if (!v->pt_dest && !v->pt_port)
            return badCallOrderErr;
        update_picture(v);
        play_through(v);
        return noErr;
    case 0x19: { /* VDGetDigitizerInfo(DigitizerInfo *): 42 bytes */
        gaddr p = a[0];
        if (!p)
            return qtParamErr;
        gmemset(p, 0, 42);
        wr16(p, 0); /* vdTypeBasic */
        wr32(p + 2, IN_FLAGS);
        wr32(p + 6, OUT_FLAGS);
        wr32(p + 10, IN_FLAGS | (uint32_t)digiInSignalLock);
        wr32(p + 14, OUT_FLAGS);
        wr16(p + 18, 0);      /* slot */
        wr32(p + 20, rd32(LM_MainDevice));
        wr16(p + 28, 1);      /* minDestHeight */
        wr16(p + 30, 1);      /* minDestWidth */
        wr16(p + 32, SRC_H);  /* maxDestHeight */
        wr16(p + 34, SRC_W);  /* maxDestWidth */
        return noErr;
    }
    case 0x1A: /* VDGetCurrentFlags(long *input, long *output) */
        put_u32(a[0], IN_FLAGS | (uint32_t)digiInSignalLock);
        put_u32(a[1], OUT_FLAGS);
        return noErr;
    case 0x21: /* VDSetDigitizerUserInterrupt(flags, proc, refcon) */
        v->int_flags = (int32_t)a[0], v->int_proc = a[1], v->int_refcon = (int32_t)a[2];
        return noErr;
    case 0x22: /* VDSetInputColorSpaceMode */
        v->color_space = (int16_t)a[0];
        return noErr;
    case 0x23:
        put_u16(a[0], (uint16_t)v->color_space);
        return noErr;
    case 0x24: /* VDSetClipState */
        v->clip_state = (int16_t)a[0];
        return noErr;
    case 0x25:
        put_u16(a[0], (uint16_t)v->clip_state);
        return noErr;
    case 0x26: /* VDSetClipRgn */
        set_rgn_copy(&v->clip, a[0]);
        return noErr;
    case 0x27: /* VDClearClipRgn(RgnHandle): taken out of the clip region */
        if (v->clip && a[0])
            tb_DiffRgn(v->clip, a[0], v->clip);
        return noErr;
    case 0x28: /* VDGetCLUTInUse(CTabHandle *): a direct device's has none */
        put_u32(a[0], v->clut);
        return v->clut ? noErr : digiUnimpErr;
    case 0x29: /* VDSetPLLFilterType */
        v->pll = (int16_t)a[0];
        return noErr;
    case 0x2A:
        put_u16(a[0], (uint16_t)v->pll);
        return noErr;
    case 0x2D: { /* VDSetPlayThruDestination(PixMapHandle, Rect *, MatrixRecord *, RgnHandle) */
        v->pt_dest = a[0];
        v->pt_port = 0;
        v->pt_rect = a[1] ? qrect_get(a[1]) : dest_rect(v, 0, 0, 0);
        set_matrix_copy(&v->pt_matrix, a[2]);
        v->pt_mask = a[3];
        return noErr;
    }
    case 0x2E: /* VDSetPlayThruOnOff(short) */
        v->pt_on = (int16_t)a[0] != 0;
        if (v->pt_on) {
            pt_any = true;
            sound_pump_wake();
        }
        if (v->pt_on && (v->pt_dest || v->pt_port)) {
            update_picture(v);
            play_through(v);
        }
        return noErr;
    case 0x2F: /* VDSetFieldPreference */
        v->field = (int16_t)a[0];
        return noErr;
    case 0x30:
        put_u16(a[0], (uint16_t)v->field);
        return noErr;
    case 0x32: /* VDPreflightDestination(Rect *digitizerRect, PixMap **dest, Rect *destRect, MatrixRecord *): all fit */
        if (a[0]) {
            qrect r = qrect_get(a[0]);
            if (r.top < 0 || r.left < 0 || r.bottom > SRC_H || r.right > SRC_W)
                qrect_put(a[0], (qrect){ 0, 0, SRC_H, SRC_W });
        }
        return noErr;
    case 0x33: /* VDPreflightGlobalRect(GrafPtr, Rect *) */
        return noErr;
    case 0x34: { /* VDSetPlayThruGlobalRect(GrafPtr, Rect *globalRect) */
        if (!a[0] || !a[1])
            return qtParamErr;
        gaddr save = tb_NewPtr(16, false, true);
        if (!save)
            return memFullErr;
        tb_GetPort(save);
        tb_SetPort(a[0]);
        qrect g = qrect_get(a[1]);
        wr16(save + 4, (uint16_t)g.top), wr16(save + 6, (uint16_t)g.left);
        wr16(save + 8, (uint16_t)g.bottom), wr16(save + 10, (uint16_t)g.right);
        tb_GlobalToLocal(save + 4);
        tb_GlobalToLocal(save + 8);
        tb_SetPort(rd32(save));
        v->pt_rect = (qrect){ (int16_t)rd16(save + 4), (int16_t)rd16(save + 6), (int16_t)rd16(save + 8),
                              (int16_t)rd16(save + 10) };
        tb_DisposePtr(save);
        v->pt_port = a[0];
        v->pt_dest = 0;
        set_matrix_copy(&v->pt_matrix, 0);
        v->pt_mask = 0;
        return noErr;
    }
    case 0x35: /* VDSetInputGammaRecord */
        return digiUnimpErr;
    case 0x3C: /* VDGetNumberOfInputs(short *): counted from 0 */
        put_u16(a[0], 0);
        return noErr;
    case 0x3D: /* VDGetInputFormat(input, short *format): compositeIn */
        if ((int16_t)a[0] != 0)
            return qtParamErr;
        put_u16(a[1], 0);
        return noErr;
    case 0x3E: /* VDSetInput */
        if ((int16_t)a[0] != 0)
            return qtParamErr;
        v->input = 0;
        return noErr;
    case 0x3F:
        put_u16(a[0], (uint16_t)v->input);
        return noErr;
    case 0x40: /* VDSetInputStandard: ntscIn only (and currentIn) */
        if ((int16_t)a[0] != 0 && (int16_t)a[0] != 3)
            return paramErrV;
        v->standard = (int16_t)a[0];
        return noErr;
    case 0x41: { /* VDSetupBuffers(VdigBufferRecListHandle): count, matrix, mask, then 12-byte records */
        gaddr p = a[0] ? rd32(a[0]) : 0;
        if (!p)
            return qtParamErr;
        int n = (int16_t)rd16(p);
        if (n < 1 || n > MAX_BUFFERS)
            return qtParamErr;
        v->nbuffers = n;
        set_matrix_copy(&v->buf_matrix, rd32(p + 2));
        v->buf_mask = rd32(p + 6);
        for (int i = 0; i < n; i++) {
            gaddr e = p + 10 + (gaddr)i * 12;
            v->buffers[i].dest = rd32(e);
            v->buffers[i].v = (int16_t)rd16(e + 4);
            v->buffers[i].h = (int16_t)rd16(e + 6);
            v->buffers[i].done = false;
        }
        return noErr;
    }
    case 0x42: { /* VDGrabOneFrameAsync(short buffer): done at once */
        int b = (int16_t)a[0];
        if (b < 0 || b >= v->nbuffers)
            return qtParamErr;
        gaddr dest = v->buffers[b].dest;
        if (!dest || !rd32(dest))
            return qtParamErr;
        update_picture(v);
        bool made;
        gaddr mask = copy_mask(v, v->buf_mask, &made);
        qrect r = dest_rect(v, v->buf_matrix, v->buffers[b].v, v->buffers[b].h);
        if (v->buf_matrix)
            r = (qrect){ (int16_t)(r.top + v->buffers[b].v), (int16_t)(r.left + v->buffers[b].h),
                         (int16_t)(r.bottom + v->buffers[b].v), (int16_t)(r.right + v->buffers[b].h) };
        copy_picture(v, rd32(dest), r, mask, 0);
        if (made)
            tb_DisposeRgn(mask);
        v->buffers[b].done = true;
        if (v->pt_on && (v->pt_dest || v->pt_port) && v->pt_shown != v->frame)
            play_through(v);
        return noErr;
    }
    case 0x43: { /* VDDone(short buffer): nonzero when that grab is done */
        int b = (int16_t)a[0];
        return b >= 0 && b < v->nbuffers && v->buffers[b].done;
    }
    case 0x44: { /* VDSetCompression(type, depth, Rect *bounds, spatial, temporal, keyFrameRate) */
        v->ctype = a[0] ? a[0] : 0x72617720;
        v->cdepth = (int16_t)a[1] ? (int16_t)a[1] : 32;
        v->cbounds = a[2] ? qrect_get(a[2]) : (qrect){ 0, 0, (int16_t)(v->digitizer.bottom - v->digitizer.top),
                                                       (int16_t)(v->digitizer.right - v->digitizer.left) };
        v->spatial = (int32_t)a[3], v->temporal = (int32_t)a[4], v->keyrate = (int32_t)a[5];
        return compress_begin(v);
    }
    case 0x45: /* VDCompressOneFrameAsync */
        return compress_frame(v);
    case 0x46: { /* VDCompressDone(Boolean *done, Ptr *data, long *size, UInt8 *similarity, TimeRecord *t) */
        bool ready = v->compress_ready;
        if (a[0])
            wr8(a[0], ready ? 1 : 0);
        if (!ready)
            return noErr;
        put_u32(a[1], v->cdata);
        put_u32(a[2], v->csize);
        if (a[3])
            wr8(a[3], v->csimilarity);
        if (a[4]) { /* value (wide), scale, base */
            wr32(a[4], 0);
            wr32(a[4] + 4, v->ctime);
            wr32(a[4] + 8, 600);
            wr32(a[4] + 12, v->time_base);
        }
        v->compress_ready = false;
        v->cdata = 0; /* the caller's until VDReleaseCompressBuffer */
        return noErr;
    }
    case 0x47: /* VDReleaseCompressBuffer(Ptr) */
        if (a[0])
            tb_DisposePtr(a[0]);
        return noErr;
    case 0x48: /* VDGetImageDescription(ImageDescriptionHandle) */
        if (!a[0])
            return qtParamErr;
        if (!v->cdesc || !rd32(v->cdesc))
            return badCallOrderErr;
        tb_SetHandleSize(a[0], tb_GetHandleSize(v->cdesc));
        if (tb_GetHandleSize(a[0]) != tb_GetHandleSize(v->cdesc))
            return memFullErr;
        gmemcpy(rd32(a[0]), rd32(v->cdesc), (uint32_t)tb_GetHandleSize(v->cdesc));
        return noErr;
    case 0x49: /* VDResetCompressSequence */
        v->key_next = true;
        return noErr;
    case 0x4A: /* VDSetCompressionOnOff(Boolean) */
        if (a[0] & 0xFF)
            return v->compressing ? noErr : compress_begin(v);
        compress_end(v);
        return noErr;
    case 0x4B: /* VDGetCompressionTypes(VDCompressionListHandle) */
        return compression_types(a[0]);
    case 0x4C: /* VDSetTimeBase */
        v->time_base = a[0];
        return noErr;
    case 0x4D: /* VDSetFrameRate(Fixed) */
        v->frame_rate = (int32_t)a[0];
        return noErr;
    case 0x4E: { /* VDGetDataRate(long *msPerFrame, Fixed *fps, long *bytesPerSecond) */
        int32_t fps = v->frame_rate > 0 && v->frame_rate < (30 << 16) ? v->frame_rate : 30 << 16;
        put_u32(a[0], (uint32_t)(1000 * 65536 / fps));
        put_u32(a[1], (uint32_t)fps);
        put_u32(a[2], (uint32_t)((int64_t)v->csize * fps >> 16));
        return noErr;
    }
    case 0x50: /* VDGetDMADepths(long *depths, long *preferred) */
        put_u32(a[0], DMA_DEPTHS);
        put_u32(a[1], 32);
        return noErr;
    case 0x51: /* VDGetPreferredTimeScale */
        put_u32(a[0], 600);
        return noErr;
    case 0x52: /* VDReleaseAsyncBuffers */
        v->nbuffers = 0;
        set_matrix_copy(&v->buf_matrix, 0);
        v->buf_mask = 0;
        return noErr;
    case 0x54: /* VDSetDataRate */
        v->data_rate = (int32_t)a[0];
        return noErr;
    case 0x56: /* VDUseSafeBuffers */
        v->safe_buffers = (a[0] & 0xFF) != 0;
        return noErr;
    case 0x57: /* VDGetSoundInputSource(videoInput, long *soundInput) */
        put_u32(a[1], 0);
        return digiUnimpErr;
    case 0x58: /* VDGetCompressionTime(type, depth, Rect *, CodecQ *spatial, CodecQ *temporal, unsigned long *time) */
        return tb_GetCompressionTime(0, a[2], (int16_t)a[1], (int32_t)a[0], 0, a[3], a[4], a[5]);
    case 0x59: /* VDSetPreferredPacketSize */
        v->packet_size = (int32_t)a[0];
        return noErr;
    case 0x5A: /* VDSetPreferredImageDimensions(width, height) */
        v->pref_w = (int32_t)a[0], v->pref_h = (int32_t)a[1];
        return noErr;
    case 0x5B:
        put_u32(a[0], (uint32_t)v->pref_w);
        put_u32(a[1], (uint32_t)v->pref_h);
        return noErr;
    case 0x5C: /* VDGetInputName(videoInput, Str255) */
        if ((int32_t)a[0] != 0)
            return qtParamErr;
        if (a[1])
            put_pstr(a[1], v->camera ? "Camera" : "Test Pattern");
        return noErr;
    case 0x5D: { /* VDSetDestinationPort(CGrafPtr): play-through into the port */
        v->pt_port = a[0];
        v->pt_dest = 0;
        if (a[0]) {
            gaddr pm = rd32(a[0] + 2) && (rd16(a[0] + 6) & 0xC000) ? rd32(rd32(a[0] + 2)) : 0;
            v->pt_rect = pm ? qrect_get(pm + 6) : qrect_get(a[0] + 8);
        }
        return noErr;
    }
    }
    return qtcBadSelector;
}

static qtc_class pattern_class = {
    0x76646967 /* 'vdig' */, 0x62627470 /* 'bbtp' */, 0x42426F78 /* 'BBox' */, 0, "Test Pattern",
    "Colour bars and a time code, 640 by 480", 0x00020001, { "VD" }, sizeof(vdig), vdig_call, 0,
};

static qtc_class camera_class = {
    0x76646967 /* 'vdig' */, 0x6262636D /* 'bbcm' */, 0x42426F78 /* 'BBox' */, 0, "Camera",
    "The host's camera", 0x00020001, { "VD" }, sizeof(vdig), vdig_call, 0,
};

/* Registered each run: the camera's only when the user asked for it. */
void qt_vdig_register(void)
{
    if (camera_enabled)
        qtc_register(&camera_class);
    else
        camera_class.component = 0;
    qtc_register(&pattern_class);
    camera_users = 0;
}

/* The default digitizer: the camera's when there is one, else the test
 * pattern's. */
uint32_t qt_vdig_default(void)
{
    return camera_class.component ? camera_class.component : pattern_class.component;
}

bool qt_vdig_playing_through(void) { return pt_any; }

/* Play-through goes on as the hardware's did: a frame whenever one is due. */
void qt_vdig_pump(void)
{
    pt_seen = false;
    qtc_each(&pattern_class, each_pump);
    if (camera_class.component)
        qtc_each(&camera_class, each_pump);
    pt_any = pt_seen;
}
