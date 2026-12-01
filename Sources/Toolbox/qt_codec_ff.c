/*
 * Sorenson Video 1 ('SVQ1') and QDesign Music 1 and 2 ('QDMC', 'QDM2'):
 * FFmpeg's decoders in the FFDecoders target (LGPL, used only through
 * ff_decoders.h), made into one of our video codecs and our sound formats.
 *
 * Sorenson's pictures are YUV 4:1:0 (a chroma sample for each 4x4 block),
 * its chroma interpolated and turned into RGB with BT.601's studio-range
 * matrix.  The decoder's state
 * is plain bytes in a tracked block, so a snapshot carries the reference
 * picture with it.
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
