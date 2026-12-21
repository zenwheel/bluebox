/*
 * Sorenson Video 1 and 3 ('SVQ1', 'SVQ3') and QDesign Music 1 and 2
 * ('QDMC', 'QDM2'): FFmpeg's decoders in the FFDecoders target (LGPL, used
 * only through ff_decoders.h), made into our video codecs and our sound
 * formats.
 *
 * Sorenson Video 1's pictures are YUV 4:1:0 (a chroma sample for each 4x4
 * block), its chroma interpolated and turned into RGB with BT.601's
 * studio-range matrix.  The decoder's state is plain bytes in a tracked
 * block, so a snapshot carries the reference picture with it.
 *
 * Sorenson Video 3's (H.264's forerunner) are YUV 4:2:0 at full range,
 * turned into RGB with JPEG's matrix.  Its decoder is the host's memory
 * (three pictures, motion vectors, tables), so like the host's decoders
 * it is closed before a save point is put back and made again at the
 * next sample (qt_codec.c's host_decs); a frame then predicting from a
 * picture the new decoder hasn't got predicts from the frame shown last,
 * turned back into YUV, until the next key frame puts things right.
 *
 * QDesign's decoders keep state from one packet to the next (the
 * synthesis filters' history, QDesign Music 1's noise generator), so a
 * track's sound is decoded through a run (qt_adec_run) that goes on from
 * chunk to chunk while they come in order, and starts afresh a couple of
 * packets before a chunk reached otherwise.  The decoder itself is the
 * host's memory: a snapshot drops it and the run starts afresh.
 */
#include <stdlib.h>
#include <string.h>

#include "ff_decoders.h"
#include "qt_codec.h"
#include "tb_internal.h"

/* ---- Sorenson Video 1 ---- */

typedef struct {
    uint8_t *state; /* svq1_state_size bytes, 16-aligned */
    size_t size;
} svq1_codec;

static bool svq1_supports(int depth) { return depth > 0; }

static bool svq1_make(svq1_codec *c, int width, int height)
{
    size_t size = svq1_state_size(width, height);
    uint8_t *state = size ? bb_malloc(size, BB_BYTES) : NULL;
    if (!state || ((uintptr_t)state & 15)) {
        bb_free(state);
        return false;
    }
    svq1_state_init(state, size, width, height);
    bb_free(c->state);
    c->state = state;
    c->size = size;
    return true;
}

static void *svq1_open(const qt_video_format *f)
{
    svq1_codec *c = bb_calloc(1, sizeof *c, BB_TAG(svq1_codec));
    if (c && !svq1_make(c, f->width, f->height)) {
        bb_free(c);
        c = NULL;
    }
    return c;
}

static void svq1_close(void *s)
{
    svq1_codec *c = s;
    if (c)
        bb_free(c->state);
    bb_free(c);
}

static uint8_t clip8(int v) { return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)v; }

/* Chroma at a pixel: the samples' centres are at 4i + 1.5, interpolated
 * between in eighths each way (rows and columns past the picture repeat
 * its last). */
static int chroma_at(const uint8_t *plane, int stride, int cw, int ch, int x, int y)
{
    int fx = 2 * x - 3, fy = 2 * y - 3; /* in eighths of a sample, from the first's centre */
    int ix = fx < 0 ? 0 : fx >> 3, iy = fy < 0 ? 0 : fy >> 3;
    int wx = fx < 0 ? 0 : fx & 7, wy = fy < 0 ? 0 : fy & 7;
    int ix1 = ix + 1 < cw ? ix + 1 : cw - 1, iy1 = iy + 1 < ch ? iy + 1 : ch - 1;
    const uint8_t *r0 = plane + (size_t)iy * (size_t)stride, *r1 = plane + (size_t)iy1 * (size_t)stride;
    int top = r0[ix] * (8 - wx) + r0[ix1] * wx, bottom = r1[ix] * (8 - wx) + r1[ix1] * wx;
    return (top * (8 - wy) + bottom * wy + 32) >> 6;
}

/* YUV 4:1:0 into the frame's RGBA, the picture's top left corner. */
static void svq1_to_rgba(const svq1_picture *pic, int width, int height, uint8_t *frame)
{
    int w = pic->width < width ? pic->width : width, h = pic->height < height ? pic->height : height;
    int cw = (pic->width + 3) / 4, ch = (pic->height + 3) / 4;
    for (int y = 0; y < h; y++) {
        const uint8_t *py = pic->plane[0] + (size_t)y * (size_t)pic->stride[0];
        uint8_t *o = frame + (size_t)y * (size_t)width * 4;
        for (int x = 0; x < w; x++, o += 4) {
            /* 16.16 fixed point: 255/219 for Y, the chroma terms scaled by 255/224 */
            int l = (py[x] - 16) * 76309;
            int u = chroma_at(pic->plane[1], pic->stride[1], cw, ch, x, y) - 128;
            int v = chroma_at(pic->plane[2], pic->stride[2], cw, ch, x, y) - 128;
            o[0] = clip8((l + 104597 * v + 32768) >> 16);
            o[1] = clip8((l - 25675 * u - 53279 * v + 32768) >> 16);
            o[2] = clip8((l + 132201 * u + 32768) >> 16);
            o[3] = 255;
        }
    }
}

static bool svq1_decode_frame(void *s, const qt_video_format *f, const uint32_t *palette, const uint8_t *data,
                              size_t len, uint8_t *frame)
{
    (void)palette;
    svq1_codec *c = s;
    svq1_picture pic;
    int r = svq1_decode(c->state, data, len, &pic);
    if (r == SVQ1_TOO_BIG && svq1_make(c, pic.width, pic.height)) /* a key frame larger than the description */
        r = svq1_decode(c->state, data, len, &pic);
    if (r != SVQ1_OK)
        return false;
    svq1_to_rgba(&pic, f->width, f->height, frame);
    return true;
}

const qt_video_codec qt_codec_svq1 = { 0x53565131, svq1_supports, svq1_open, svq1_decode_frame, svq1_close };

/* ---- Sorenson Video 3 ---- */

static void *svq3_open_codec(const qt_video_format *f)
{
    /* The whole description: the decoder finds its 'SMI ' atom's header. */
    return svq3_open(f->desc, f->desc ? f->desc_len : 0, f->width, f->height);
}

static void svq3_close_codec(void *s) { svq3_close(s); }

/* Chroma at a pixel, 4:2:0: the samples' centres are at 2i + 0.5,
 * interpolated between in quarters each way (past the edge, the last). */
static int chroma420_at(const uint8_t *plane, int stride, int cw, int ch, int x, int y)
{
    int fx = 2 * x - 1, fy = 2 * y - 1; /* in quarters of a sample, from the first's centre */
    int ix = fx < 0 ? 0 : fx >> 2, iy = fy < 0 ? 0 : fy >> 2;
    int wx = fx < 0 ? 0 : fx & 3, wy = fy < 0 ? 0 : fy & 3;
    int ix1 = ix + 1 < cw ? ix + 1 : cw - 1, iy1 = iy + 1 < ch ? iy + 1 : ch - 1;
    const uint8_t *r0 = plane + (size_t)iy * (size_t)stride, *r1 = plane + (size_t)iy1 * (size_t)stride;
    int top = r0[ix] * (4 - wx) + r0[ix1] * wx, bottom = r1[ix] * (4 - wx) + r1[ix1] * wx;
    return (top * (4 - wy) + bottom * wy + 8) >> 4;
}

/* Full-range YUV 4:2:0 into the frame's RGBA, the picture's top left corner. */
static void svq3_to_rgba(const svq3_picture *pic, int width, int height, uint8_t *frame)
{
    int w = pic->width < width ? pic->width : width, h = pic->height < height ? pic->height : height;
    int cw = (pic->width + 1) / 2, ch = (pic->height + 1) / 2;
    for (int y = 0; y < h; y++) {
        const uint8_t *py = pic->plane[0] + (size_t)y * (size_t)pic->stride[0];
        uint8_t *o = frame + (size_t)y * (size_t)width * 4;
        for (int x = 0; x < w; x++, o += 4) {
            /* 16.16 fixed point: R = Y + 1.402 V, G = Y - 0.344 U - 0.714 V, B = Y + 1.772 U */
            int l = py[x] << 16;
            int u = chroma420_at(pic->plane[1], pic->stride[1], cw, ch, x, y) - 128;
            int v = chroma420_at(pic->plane[2], pic->stride[2], cw, ch, x, y) - 128;
            o[0] = clip8((l + 91881 * v + 32768) >> 16);
            o[1] = clip8((l - 22554 * u - 46802 * v + 32768) >> 16);
            o[2] = clip8((l + 116130 * u + 32768) >> 16);
            o[3] = 255;
        }
    }
}

typedef struct {
    const uint8_t *frame; /* RGBA, width by height */
    int width, height;
} svq3_shown;

/* A reference picture the decoder hasn't got (it was made again after a
 * restore or a resume): the frame shown last, back into full-range YUV
 * (the inverse of the matrix above), its chroma from the mean of each 2x2. */
static void svq3_fill_from_frame(void *ctx, uint8_t *const plane[3], const int stride[3], int width, int height)
{
    const svq3_shown *sh = ctx;
    if (sh->width <= 0 || sh->height <= 0)
        return;
    for (int y = 0; y < height; y++) {
        const uint8_t *row = sh->frame + (size_t)(y < sh->height ? y : sh->height - 1) * (size_t)sh->width * 4;
        uint8_t *o = plane[0] + (size_t)y * (size_t)stride[0];
        for (int x = 0; x < width; x++) {
            const uint8_t *c = row + (size_t)(x < sh->width ? x : sh->width - 1) * 4;
            o[x] = clip8((19595 * c[0] + 38470 * c[1] + 7471 * c[2] + 32768) >> 16);
        }
    }
    for (int y = 0; y < (height + 1) / 2; y++)
        for (int x = 0; x < (width + 1) / 2; x++) {
            int r = 0, g = 0, b = 0;
            for (int k = 0; k < 4; k++) {
                int px = 2 * x + (k & 1), py = 2 * y + (k >> 1);
                const uint8_t *c = sh->frame + ((size_t)(py < sh->height ? py : sh->height - 1) * (size_t)sh->width +
                                                (size_t)(px < sh->width ? px : sh->width - 1)) * 4;
                r += c[0], g += c[1], b += c[2];
            }
            /* U = -0.169 R - 0.331 G + 0.5 B, V = 0.5 R - 0.419 G - 0.081 B, each + 128 */
            plane[1][(size_t)y * (size_t)stride[1] + (size_t)x] =
                clip8((-11059 * r - 21709 * g + 32768 * b + (128 << 18) + (1 << 17)) >> 18);
            plane[2][(size_t)y * (size_t)stride[2] + (size_t)x] =
                clip8((32768 * r - 27439 * g - 5329 * b + (128 << 18) + (1 << 17)) >> 18);
        }
}

static bool svq3_decode_frame(void *s, const qt_video_format *f, const uint32_t *palette, const uint8_t *data,
                              size_t len, uint8_t *frame)
{
    (void)palette;
    svq3_shown shown = { frame, f->width, f->height };
    svq3_picture pic;
    if (svq3_decode(s, data, len, svq3_fill_from_frame, &shown, &pic) != SVQ3_OK)
        return false;
    svq3_to_rgba(&pic, f->width, f->height, frame);
    return true;
}

/* End of stream: the picture held back for B-frame reordering (none for a
 * low-delay stream, which is the usual QuickTime case). */
static bool svq3_drain_frame(void *s, const qt_video_format *f, uint8_t *frame)
{
    svq3_picture pic;
    if (svq3_drain(s, &pic) != SVQ3_OK)
        return false;
    svq3_to_rgba(&pic, f->width, f->height, frame);
    return true;
}

const qt_video_codec qt_codec_svq3 = { 0x53565133, svq1_supports, svq3_open_codec, svq3_decode_frame,
                                       svq3_close_codec, svq3_drain_frame };

/* ---- QDesign Music 1 and 2 ---- */

bool qt_qdesign_format(uint32_t format) { return format == 0x51444D43 || format == 0x51444D32; }

bool qt_qdesign_params(const uint8_t *wave, size_t len, int *channels, int *rate, uint32_t *frames_per_packet,
                       uint32_t *bytes_per_packet)
{
    qdesign_info info;
    qdesign_decoder *d = qdesign_open(wave, len, &info);
    if (!d)
        return false;
    qdesign_close(d);
    *channels = info.channels;
    *rate = info.rate;
    *frames_per_packet = (uint32_t)info.frames_per_packet;
    *bytes_per_packet = (uint32_t)info.bytes_per_packet;
    return true;
}

/* Packets through one decoder: of bytes_per_packet each, or of the sizes
 * given; into out (frames_per_packet frames each). */
static uint32_t qdesign_packets(qdesign_decoder *d, const qt_sound_format *f, const uint8_t *data, size_t len,
                                const uint32_t *sizes, int npackets, int16_t *out, uint32_t room)
{
    uint32_t frames = 0, fpp = f->frames_per_packet;
    size_t at = 0;
    for (int i = 0; sizes ? i < npackets : at + f->bytes_per_packet <= len; i++) {
        size_t n = sizes ? sizes[i] : f->bytes_per_packet;
        if (at + n > len || frames + fpp > room)
            break;
        qdesign_decode(d, data + at, n, out + (size_t)frames * (size_t)f->channels);
        frames += fpp;
        at += n;
    }
    return frames;
}

static uint32_t packets_in(const qt_sound_format *f, size_t len, const uint32_t *sizes, int npackets)
{
    return sizes ? (uint32_t)npackets : f->bytes_per_packet ? (uint32_t)(len / f->bytes_per_packet) : 0;
}

uint32_t qt_qdesign_decode(const qt_sound_format *f, const uint8_t *data, size_t len, const uint32_t *sizes,
                           int npackets, int16_t **pcm)
{
    *pcm = NULL;
    uint32_t n = packets_in(f, len, sizes, npackets);
    if (!n || (uint64_t)n * f->frames_per_packet > 0x1000000)
        return 0;
    qdesign_decoder *d = qdesign_open(f->cookie, f->cookie_len, NULL);
    int16_t *out = d ? bb_malloc((size_t)n * f->frames_per_packet * (size_t)f->channels * sizeof *out, BB_BYTES) : NULL;
    uint32_t frames = out ? qdesign_packets(d, f, data, len, sizes, npackets, out, n * f->frames_per_packet) : 0;
    qdesign_close(d);
    *pcm = out;
    return frames;
}

struct qt_adec_run {
    qdesign_decoder *dec; /* the host's: gone after a snapshot */
    int64_t chunk;        /* the chunk decoded last, -1 none */
    int16_t *pcm;         /* its sound */
    uint32_t frames;
};

bool qt_adec_stateful(const qt_sound_format *f) { return qt_qdesign_format(f->format) && f->cookie; }

size_t qt_adec_run_preroll(const qt_adec_run *r, const qt_sound_format *f, uint32_t chunk)
{
    if (!qt_adec_stateful(f) || !chunk || (r && r->dec && (r->chunk == chunk || r->chunk + 1 == (int64_t)chunk)))
        return 0;
    return 2 * (size_t)f->bytes_per_packet; /* enough for QDesign Music 2 to match */
}

uint32_t qt_adec_run_decode(qt_adec_run **rp, const qt_sound_format *f, uint32_t chunk, const uint8_t *pre,
                            size_t pre_len, const uint8_t *data, size_t len, const uint32_t *sizes, int npackets,
                            int16_t **pcm)
{
    *pcm = NULL;
    qt_adec_run *r = *rp;
    if (!r) {
        if (!(r = *rp = bb_calloc(1, sizeof *r, BB_TAG(qt_adec_run))))
            return 0;
        r->chunk = -1;
    }
    if (!r->dec || r->chunk != (int64_t)chunk) {
        uint32_t n = packets_in(f, len, sizes, npackets);
        int16_t *out = n && (uint64_t)n * f->frames_per_packet <= 0x1000000
                           ? bb_malloc((size_t)n * f->frames_per_packet * (size_t)f->channels * sizeof *out, BB_BYTES)
                           : NULL;
        if (!out)
            return 0;
        bool fresh = !r->dec || r->chunk + 1 != (int64_t)chunk;
        if (!r->dec)
            r->dec = qdesign_open(f->cookie, f->cookie_len, NULL);
        else if (fresh)
            qdesign_reset(r->dec);
        if (!r->dec) {
            bb_free(out);
            return 0;
        }
        if (fresh && pre && pre_len >= f->bytes_per_packet) { /* the end of the chunk before */
            int16_t *skip = bb_malloc((size_t)f->frames_per_packet * (size_t)f->channels * sizeof *skip, BB_BYTES);
            if (skip) {
                size_t at = pre_len % f->bytes_per_packet;
                for (; at + f->bytes_per_packet <= pre_len; at += f->bytes_per_packet)
                    qdesign_decode(r->dec, pre + at, f->bytes_per_packet, skip);
            }
            bb_free(skip);
        }
        bb_free(r->pcm);
        r->pcm = out;
        r->frames = qdesign_packets(r->dec, f, data, len, sizes, npackets, out, n * f->frames_per_packet);
        r->chunk = chunk;
    }
    int16_t *copy = r->frames ? bb_malloc((size_t)r->frames * (size_t)f->channels * sizeof *copy, BB_BYTES) : NULL;
    if (!copy)
        return 0;
    memcpy(copy, r->pcm, (size_t)r->frames * (size_t)f->channels * sizeof *copy);
    *pcm = copy;
    return r->frames;
}

void qt_adec_run_forget_host(qt_adec_run *r)
{
    if (!r)
        return;
    qdesign_close(r->dec);
    r->dec = NULL;
}

void qt_adec_run_free(qt_adec_run *r)
{
    if (!r)
        return;
    qdesign_close(r->dec);
    bb_free(r->pcm);
    bb_free(r);
}
