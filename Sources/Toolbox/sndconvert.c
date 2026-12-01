/*
 * The Sound Manager 3.2 Sound Converter (SoundLib): sound from one format
 * to another, buffer by buffer.  The input is decoded by QuickTime's sound
 * decoders (uncompressed 8- and 16-bit, IMA 4:1, MACE 3:1 and 6:1, and
 * QDesign Music 1 and 2 once SoundConverterSetInfo has given the 'wave'
 * atom's parameters, decoded on from one buffer to the next), mixed
 * to the output's channels, taken to its rate by linear interpolation (the
 * last input frame kept for the next buffer), and written uncompressed.
 * ParseSndHeader describes a 'snd ' resource's sound the same way.
 *
 * SoundComponentData: flags 0, format 4, numChannels 8, sampleSize 10,
 * sampleRate 12 (UnsignedFixed), sampleCount 16, buffer 20; 28 bytes.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "os9svc.h"
#include "ppc_bridge.h"
#include "qt_codec.h"
#include "tb_internal.h"

enum { badFormat = -206, notEnoughBufferSpace = -207, kNoSampleRateConversion = 1 << 1 };

typedef struct {
    bool used;
    qt_sound_format in;
    uint32_t out_format;
    int out_channels, out_bits;
    double out_rate;
    bool resample;
    double pos;       /* the next output frame's place, in input frames after `last` */
    int16_t last[2];  /* the last input frame converted, at the output's channels */
    bool have_last;
    int32_t roll_off;  /* the rate converter's filter slope, dB (siRateConverterRollOffSlope) */
    uint8_t *pending;  /* input a FillBuffer call fetched and had no room to convert */
    uint32_t pending_len;
    uint8_t *params;   /* QDesign's: the decompression parameters ('wave' atom's contents), in.cookie */
    qt_adec_run *run;  /* and its decoder, going on from buffer to buffer */
    uint32_t buffers;
} converter;

enum { MAX_CONVERTERS = 16, CONVERTER_TAG = 0x53430000 };
static converter converters[MAX_CONVERTERS];

static void converter_free(converter *c)
{
    bb_free(c->pending);
    bb_free(c->params);
    qt_adec_run_free(c->run);
    c->pending = c->params = NULL;
    c->run = NULL;
    c->pending_len = 0;
}

void sound_converters_reset(void)
{
    for (int i = 0; i < MAX_CONVERTERS; i++)
        converter_free(&converters[i]);
    memset(converters, 0, sizeof converters);
    os9svc_reset();
}

static bool is(uint32_t f, const char *s) { return f == fourcc(s); }

static bool uncompressed(uint32_t f) { return is(f, "raw ") || is(f, "twos") || is(f, "sowt") || is(f, "NONE"); }

/* A SoundComponentData's format: 'NONE' is offset binary at 8 bits and
 * big-endian twos-complement at 16. */
static uint32_t real_format(uint32_t f, int bits)
{
    return is(f, "NONE") ? fourcc(bits == 8 ? "raw " : "twos") : f;
}

static converter *conv_of(uint32_t sc)
{
    uint32_t i = sc - CONVERTER_TAG;
    return (sc & 0xFFFF0000u) == CONVERTER_TAG && i < MAX_CONVERTERS && converters[i].used ? &converters[i] : NULL;
}

/* Bytes in one frame of the input (a packet, for the compressed formats)
 * and the samples it holds. */
static uint32_t frame_samples(const qt_sound_format *f);

static uint32_t frame_bytes(const qt_sound_format *f) { return (uint32_t)qt_adec_bytes(f, frame_samples(f)); }

static uint32_t frame_samples(const qt_sound_format *f)
{
    if (qt_qdesign_format(f->format))
        return f->frames_per_packet ? f->frames_per_packet : 1;
    return is(f->format, "ima4") ? 64 : is(f->format, "MAC3") || is(f->format, "MAC6") ? 6 : 1;
}

static double fixed_rate(uint32_t r) { return r / 65536.0; }

/* SoundConverterOpen(inputFormat, outputFormat, *sc) */
int16_t sndconv_open(gaddr in, gaddr out, gaddr scp)
{
    if (scp)
        wr32(scp, 0);
    if (!in || !out || !scp)
        return paramErr;
    int in_bits = (int16_t)rd16(in + 10), out_bits = (int16_t)rd16(out + 10);
    qt_sound_format f = { .format = real_format(rd32(in + 4), in_bits), .channels = (int16_t)rd16(in + 8),
                          .bits = in_bits, .rate = fixed_rate(rd32(in + 12)) };
    if (!uncompressed(f.format))
        f.bits = 16;
    uint32_t of = real_format(rd32(out + 4), out_bits);
    int och = (int16_t)rd16(out + 8);
    double orate = fixed_rate(rd32(out + 12));
    /* the host's formats come in packets, not the frames converters take;
     * QDesign's wait for their parameters (SoundConverterSetInfo) */
    if ((!qt_qdesign_format(f.format) && (!qt_adec_supported(&f) || qt_adec_host(&f))) || !uncompressed(of) ||
        (out_bits != 8 && out_bits != 16) || och < 1 || och > 2)
        return badFormat;
    for (int i = 0; i < MAX_CONVERTERS; i++)
        if (!converters[i].used) {
            converter *c = &converters[i];
            memset(c, 0, sizeof *c);
            c->used = true;
            c->in = f;
            c->out_format = of;
            c->out_channels = och;
            c->out_bits = out_bits;
            c->out_rate = orate >= 1000 ? orate : f.rate;
            c->roll_off = 60;
            c->resample = !(rd32(out) & kNoSampleRateConversion) && fabs(c->out_rate - f.rate) > 0.5;
            wr32(scp, CONVERTER_TAG + (uint32_t)i);
            return noErr;
        }
    return memFullErr;
}

/* Output frames for this many input frames, at most. */
static uint32_t out_frames_for(const converter *c, uint32_t in_frames)
{
    double samples = (double)in_frames * frame_samples(&c->in);
    return c->resample ? (uint32_t)ceil(samples * c->out_rate / c->in.rate) + 1 : (uint32_t)samples;
}

static uint32_t out_frame_bytes(const converter *c) { return (uint32_t)(c->out_channels * c->out_bits / 8); }

static void put_sample(const converter *c, uint8_t *p, int16_t v)
{
    if (c->out_bits == 8)
        *p = is(c->out_format, "raw ") ? (uint8_t)((v >> 8) + 128) : (uint8_t)(v >> 8);
    else if (is(c->out_format, "sowt"))
        p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8);
    else
        p[0] = (uint8_t)(v >> 8), p[1] = (uint8_t)v;
}

/* Convert input bytes; the output frames written to out (host memory, of
 * room for out_frames_for frames). */
static uint32_t convert(converter *c, const uint8_t *data, size_t len, uint8_t *out)
{
    int16_t *pcm = NULL;
    uint32_t frames = !len ? 0
                      : qt_adec_stateful(&c->in)
                          ? qt_adec_run_decode(&c->run, &c->in, c->buffers++, NULL, 0, data, len, NULL, 0, &pcm)
                          : qt_adec_decode(&c->in, data, len, &pcm);
    if (!frames) {
        bb_free(pcm);
        return 0;
    }
    /* The input at the output's channels, after the frame kept from before. */
    int nch = c->out_channels, ich = c->in.channels;
    uint32_t n = frames + (c->have_last ? 1 : 0);
    int16_t *src = bb_malloc(sizeof *src * n * (size_t)nch, BB_BYTES);
    if (c->have_last)
        for (int k = 0; k < nch; k++)
            src[k] = c->last[k];
    uint32_t at = c->have_last ? 1 : 0;
    for (uint32_t i = 0; i < frames; i++, at++)
        for (int k = 0; k < nch; k++) {
            int v = ich == nch ? pcm[i * (uint32_t)ich + (uint32_t)k]
                    : ich == 1 ? pcm[i]
                               : (pcm[i * 2] + pcm[i * 2 + 1]) / 2;
            src[at * (uint32_t)nch + (uint32_t)k] = (int16_t)v;
        }
    bb_free(pcm);
    uint32_t done = 0, fb = out_frame_bytes(c), ss = (uint32_t)c->out_bits / 8;
    if (!c->resample) {
        for (uint32_t i = c->have_last ? 1 : 0; i < n; i++, done++)
            for (int k = 0; k < nch; k++)
                put_sample(c, out + done * fb + (uint32_t)k * ss, src[i * (uint32_t)nch + (uint32_t)k]);
    } else {
        double step = c->in.rate / c->out_rate, t = c->pos;
        for (; t <= (double)(n - 1); t += step, done++) {
            uint32_t i = (uint32_t)t;
            double frac = t - i;
            for (int k = 0; k < nch; k++) {
                int a = src[i * (uint32_t)nch + (uint32_t)k];
                int b = i + 1 < n ? src[(i + 1) * (uint32_t)nch + (uint32_t)k] : a;
                put_sample(c, out + done * fb + (uint32_t)k * ss, (int16_t)lrint(a + (b - a) * frac));
            }
        }
        c->pos = t - (double)(n - 1);
    }
    for (int k = 0; k < nch; k++)
        c->last[k] = src[(n - 1) * (uint32_t)nch + (uint32_t)k];
    c->have_last = true;
    bb_free(src);
    return done;
}

/* ---- Converter settings ---- */

enum { siUnknownInfoType = -231 };

/* SoundConverterGetInfo(sc, selector, infoPtr): the converter's output
 * format (rate as an UnsignedFixed, size and channels as shorts, the format
 * as an OSType) and its rate converter's roll-off. */
int16_t tb_SoundConverterGetInfo(int32_t sc, int32_t selector, gaddr infoPtr)
{
    converter *k = conv_of((uint32_t)sc);
    if (!k || !infoPtr)
        return paramErr;
    uint32_t sel = (uint32_t)selector;
    if (sel == fourcc("srat"))
        wr32(infoPtr, (uint32_t)(k->out_rate * 65536.0));
    else if (sel == fourcc("ssiz"))
        wr16(infoPtr, (uint16_t)k->out_bits);
    else if (sel == fourcc("chan"))
        wr16(infoPtr, (uint16_t)k->out_channels);
    else if (sel == fourcc("comp"))
        wr32(infoPtr, k->out_format);
    else if (sel == fourcc("rcdb"))
        wr32(infoPtr, (uint32_t)k->roll_off);
    else
        return siUnknownInfoType;
    return noErr;
}

/* QDesign's parameters (siDecompressionParams): the 'wave' atom, or the
 * atoms in it ('frma', 'QDCA', 'QDCP', to a terminator). */
static int16_t set_params(converter *k, gaddr p)
{
    if (!p || !qt_qdesign_format(k->in.format))
        return paramErr;
    uint32_t len = 0;
    if (rd32(p + 4) == fourcc("wave")) {
        len = rd32(p) - 8;
        p += 8;
    } else {
        for (uint32_t sz; len < 4096 && (sz = rd32(p + len)) >= 8 && rd32(p + len + 4); len += sz)
            ;
        if (rd32(p + len) == 8) /* the terminator, as the atom holds it */
            len += 8;
    }
    if (len < 12 || len > 4096)
        return paramErr;
    uint8_t *params = bb_malloc(len, BB_BYTES);
    if (!params)
        return memFullErr;
    gget(params, p, len);
    qt_sound_format f = k->in;
    int channels, rate;
    if (!qt_qdesign_params(params, len, &channels, &rate, &f.frames_per_packet, &f.bytes_per_packet)) {
        bb_free(params);
        return badFormat;
    }
    bb_free(k->params);
    qt_adec_run_free(k->run);
    k->run = NULL;
    k->params = params;
    f.cookie = params;
    f.cookie_len = len;
    f.channels = channels;
    if (!k->resample && fabs(rate - f.rate) > 0.5) /* the converter's output rate is the input's */
        k->out_rate = rate;
    f.rate = rate;
    k->resample = k->resample || fabs(k->out_rate - f.rate) > 0.5;
    k->in = f;
    return noErr;
}

/* SoundConverterSetInfo(sc, selector, infoPtr): the rate converter's
 * roll-off, a long passed as the pointer, 20 (fast) to 90 (best), and a
 * compressed format's decompression parameters ('wave'); the output format
 * is fixed when the converter opens. */
int16_t tb_SoundConverterSetInfo(int32_t sc, int32_t selector, gaddr infoPtr)
{
    converter *k = conv_of((uint32_t)sc);
    if (!k)
        return paramErr;
    if ((uint32_t)selector == fourcc("wave"))
        return set_params(k, infoPtr);
    if ((uint32_t)selector != fourcc("rcdb"))
        return siUnknownInfoType;
    if ((int32_t)infoPtr < 20 || (int32_t)infoPtr > 90)
        return paramErr;
    k->roll_off = (int32_t)infoPtr;
    return noErr;
}

/* ---- PowerPC exports ---- */

#define R(n) (c->gpr[3 + (n)])
#define RETURN(v) do { c->gpr[3] = (uint32_t)(int32_t)(v); c->pc = c->lr; } while (0)

static void out32(gaddr p, uint32_t v)
{
    if (p)
        wr32(p, v);
}

int16_t sndconv_close(uint32_t sc)
{
    converter *k = conv_of(sc);
    if (k) {
        converter_free(k);
        k->used = false;
    }
    return k ? noErr : paramErr;
}

/* SoundConverterGetBufferSizes(sc, inputBytesTarget, *inputFrames,
 * *inputBytes, *outputBytes): whole input frames within the target. */
int16_t sndconv_buffer_sizes(uint32_t sc, uint32_t target, gaddr framesp, gaddr bytesp, gaddr outp)
{
    converter *k = conv_of(sc);
    if (!k)
        return paramErr;
    uint32_t fb = frame_bytes(&k->in), frames = target / fb;
    out32(framesp, frames);
    out32(bytesp, frames * fb);
    out32(outp, out_frames_for(k, frames) * out_frame_bytes(k));
    return noErr;
}

int16_t sndconv_begin(uint32_t sc)
{
    converter *k = conv_of(sc);
    if (k) {
        k->pos = 0, k->have_last = false;
        bb_free(k->pending);
        k->pending = NULL, k->pending_len = 0;
        qt_adec_run_free(k->run); /* QDesign's decoder starts afresh */
        k->run = NULL;
        k->buffers = 0;
    }
    return k ? noErr : paramErr;
}

/* An input frame's bytes (a packet's, compressed) or an output frame's,
 * and the most output frames so many input frames make: 0 for no such
 * converter.  (The native SDK sizes its copies with them.) */
uint32_t sndconv_frame_bytes(uint32_t sc, bool output)
{
    converter *k = conv_of(sc);
    return !k ? 0 : output ? out_frame_bytes(k) : frame_bytes(&k->in);
}

uint32_t sndconv_out_frames(uint32_t sc, uint32_t in_frames)
{
    converter *k = conv_of(sc);
    return k ? out_frames_for(k, in_frames) : 0;
}

/* SoundConverterConvertBuffer(sc, input, inputFrames, output,
 * *outputFrames, *outputBytes) */
int16_t sndconv_convert(uint32_t sc, gaddr inp, uint32_t frames, gaddr outp, gaddr framesp, gaddr bytesp)
{
    converter *k = conv_of(sc);
    if (!k || !inp || !outp)
        return paramErr;
    uint32_t len = frames * frame_bytes(&k->in);
    uint8_t *in = bb_malloc(len ? len : 1, BB_BYTES);
    uint8_t *out = bb_malloc((size_t)out_frames_for(k, frames) * out_frame_bytes(k) + 4, BB_BYTES);
    gget(in, inp, len);
    uint32_t n = convert(k, in, len, out);
    gput(outp, out, n * out_frame_bytes(k));
    bb_free(in);
    bb_free(out);
    out32(framesp, n);
    out32(bytesp, n * out_frame_bytes(k));
    return noErr;
}

/* SoundConverterEndConversion(sc, output, *outputFrames, *outputBytes):
 * nothing is held back. */
int16_t sndconv_end(uint32_t sc, gaddr framesp, gaddr bytesp)
{
    converter *k = conv_of(sc);
    out32(framesp, 0);
    out32(bytesp, 0);
    if (k)
        k->have_last = false;
    return k ? noErr : paramErr;
}

static void s_SoundConverterOpen(ppc_cpu *c) { RETURN(sndconv_open(R(0), R(1), R(2))); }
static void s_SoundConverterClose(ppc_cpu *c) { RETURN(sndconv_close(R(0))); }
static void s_SoundConverterGetBufferSizes(ppc_cpu *c) { RETURN(sndconv_buffer_sizes(R(0), R(1), R(2), R(3), R(4))); }
static void s_SoundConverterBeginConversion(ppc_cpu *c) { RETURN(sndconv_begin(R(0))); }
static void s_SoundConverterConvertBuffer(ppc_cpu *c) { RETURN(sndconv_convert(R(0), R(1), R(2), R(3), R(4), R(5))); }
static void s_SoundConverterEndConversion(ppc_cpu *c) { RETURN(sndconv_end(R(0), R(2), R(3))); }

/* SoundConverterFillBuffer(sc, fillBufferDataUPP, refCon, outputBuffer,
 * outputBufferByteSize, *bytesWritten, *framesWritten, *outputFlags): the
 * converter asks the program's routine for input (a SoundComponentData,
 * pascal Boolean (SoundComponentDataPtr *data, void *refCon)) until the
 * output buffer is full or the routine has no more.  What it fetched and
 * had no room for waits for the next call. */
enum { kSoundConverterDidntFillBuffer = 1 << 0, kSoundConverterHasLeftOverData = 1 << 1 };
enum { uppFillBufferDataProcInfo = 0x000003D0 };

int16_t tb_SoundConverterFillBuffer(int32_t sc, gaddr upp, gaddr refcon, gaddr outbuf, uint32_t outsize, gaddr bytes,
                                    gaddr frames, gaddr flags)
{
    converter *k = conv_of((uint32_t)sc);
    out32(bytes, 0);
    out32(frames, 0);
    out32(flags, 0);
    if (!k || !upp || !outbuf)
        return paramErr;
    uint32_t fb_in = frame_bytes(&k->in), fb_out = out_frame_bytes(k);
    uint32_t room = outsize / fb_out, done = 0;
    gaddr slot = tb_NewPtr(4, true, true);
    if (!slot)
        return memFullErr;
    while (done < room) {
        if (!k->pending_len) {
            wr32(slot, 0);
            uint32_t args[2] = { slot, refcon };
            uint8_t ok = (uint8_t)aem_call_proc(upp, uppFillBufferDataProcInfo, args, 2);
            gaddr scd = rd32(slot);
            if (!ok || !scd) {
                break;
            }
            uint32_t count = rd32(scd + 16);
            if (!count) {
                break;
            }
            uint32_t len = count * fb_in;
            bb_free(k->pending);
            k->pending = bb_malloc(len, BB_BYTES);
            if (!k->pending) {
                tb_DisposePtr(slot);
                return memFullErr;
            }
            gget(k->pending, rd32(scd + 20), len);
            k->pending_len = len;
        }
        /* As many whole input frames as the room left holds. */
        uint32_t frames_in = k->pending_len / fb_in;
        while (frames_in > 1 && out_frames_for(k, frames_in) > room - done)
            frames_in--;
        if (!frames_in || out_frames_for(k, frames_in) > room - done)
            break;
        uint8_t *out = bb_malloc((size_t)out_frames_for(k, frames_in) * fb_out + 4, BB_BYTES);
        uint32_t n = convert(k, k->pending, frames_in * fb_in, out);
        gput(outbuf + done * fb_out, out, n * fb_out);
        bb_free(out);
        done += n;
        k->pending_len -= frames_in * fb_in;
        memmove(k->pending, k->pending + frames_in * fb_in, k->pending_len);
    }
    tb_DisposePtr(slot);
    out32(bytes, done * fb_out);
    out32(frames, done);
    out32(flags, (done < room ? kSoundConverterDidntFillBuffer : 0) | (k->pending_len ? kSoundConverterHasLeftOverData : 0));
    return noErr;
}

static void s_SoundConverterFillBuffer(ppc_cpu *c)
{
    RETURN(tb_SoundConverterFillBuffer((int32_t)R(0), R(1), R(2), R(3), R(4), R(5), R(6), R(7)));
}

/* ParseSndHeader(sndHandle, *sndInfo, *numFrames, *dataOffset): the first
 * sound's format, its frames (packets, when compressed), and where its
 * samples start in the handle. */
int16_t snd_parse_header(gaddr h, gaddr info, gaddr framesp, gaddr offsetp)
{
    gaddr offp = tb_NewPtr(4, false, true);
    int16_t err = h && rd32(h) && offp ? tb_GetSoundHeaderOffset(h, offp) : paramErr;
    uint32_t off = offp ? rd32(offp) : 0;
    if (offp)
        tb_DisposePtr(offp);
    if (err)
        return err;
    gaddr p = rd32(h) + off, samples = rd32(p);
    uint8_t encode = rd8(p + 20);
    uint32_t format, frames, data;
    int channels = 1, bits = 8;
    if (encode == 0x00) {
        format = fourcc("raw ");
        frames = rd32(p + 4);
        data = off + 22;
    } else if (encode == 0xFF || encode == 0xFE) {
        channels = (int)rd32(p + 4);
        frames = rd32(p + 22);
        data = off + 64;
        if (encode == 0xFF) {
            bits = (int16_t)rd16(p + 48);
            format = fourcc(bits == 16 ? "twos" : "raw ");
        } else {
            int16_t cid = (int16_t)rd16(p + 56);
            format = rd32(p + 40);
            bits = (int16_t)rd16(p + 62);
            if (cid == 3 || cid == 4)
                format = fourcc(cid == 3 ? "MAC3" : "MAC6");
            else if (!format || cid == 0)
                format = fourcc(bits == 16 ? "twos" : "raw ");
        }
    } else {
        return badFormat;
    }
    if (info) {
        wr32(info, 0);
        wr32(info + 4, format);
        wr16(info + 8, (uint16_t)channels);
        wr16(info + 10, (uint16_t)bits);
        wr32(info + 12, rd32(p + 8));
        wr32(info + 16, frames);
        wr32(info + 20, samples ? samples : rd32(h) + data);
        wr32(info + 24, 0);
    }
    out32(framesp, frames);
    out32(offsetp, data);
    return noErr;
}

static void s_ParseSndHeader(ppc_cpu *c) { RETURN(snd_parse_header(R(0), R(1), R(2), R(3))); }

const ppc_export snd_exports[] = {
    { "ParseSndHeader", s_ParseSndHeader },
    { "SoundConverterBeginConversion", s_SoundConverterBeginConversion },
    { "SoundConverterClose", s_SoundConverterClose },
    { "SoundConverterConvertBuffer", s_SoundConverterConvertBuffer },
    { "SoundConverterEndConversion", s_SoundConverterEndConversion },
    { "SoundConverterFillBuffer", s_SoundConverterFillBuffer },
    { "SoundConverterGetBufferSizes", s_SoundConverterGetBufferSizes },
    { "SoundConverterOpen", s_SoundConverterOpen },
};
const unsigned snd_export_count = sizeof snd_exports / sizeof snd_exports[0];
