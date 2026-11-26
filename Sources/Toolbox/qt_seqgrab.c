/*
 * QuickTime's sequence grabber ('barg') and its video and sound channels
 * ('sgch' 'vide' and 'soun'), as Inside Macintosh: QuickTime Components
 * describes them (QuickTime 2 to 4).
 *
 * The grabber draws its channels' previews into a graphics world (the
 * current port when none is given) and records them into a movie: a movie
 * file it makes (SGSetDataOutput, SGSetDataRef with an alias), a movie in
 * memory, or none (seqGrabDontMakeMovie), the data going to the program's
 * data procedure as it is written too.  Recording is paced by the
 * grabber's time base, which pausing stops; SGSetMaximumRecordTime ends it
 * (SGIdle then answers grabTimeComplete until SGStop).
 *
 * A video channel takes its frames from a video digitizer (ours, a test
 * pattern or the host's camera, or the program's: qt_vdig.c), through the
 * digitizer's calls only: an asynchronous grab into a 32-bit buffer the
 * size of the channel's bounds, then the bottleneck steps (grab, grab
 * complete, display, transfer, compress, compress complete, add frame),
 * each the program's procedure when it set one (SGSetVideoBottlenecks),
 * which may call the channel's own (SGGrabFrame ...).  Frames come at the
 * channel's frame rate (30 a second when it is 0, the digitizer's), are
 * compressed with the Image Compression Manager (a sequence, so temporal
 * compressors make key frames as asked), and each is added to the movie
 * once the next says how long it lasted.
 *
 * A sound channel records the Sound Input Manager's device (the host's
 * microphone; silence without one) at its rate, 8 or 16 bits, mono or
 * stereo, in chunks of its chunk size.  It doesn't play its input through
 * while previewing (the host's speakers would hear the microphone).
 *
 * The settings dialog (SGSettingsDialog) is our own, simple one: the video
 * channel's compressor, quality, frame rate and source, or the sound
 * channel's rate, size and channels.  Settings round-trip through user
 * data (SGGetSettings, SGSetSettings, SGGetChannelSettings ...) in a form
 * of our own.
 *
 * Channels written by programs (SGNewChannelFromComponent) are called
 * through the Component Manager, and their calls to the grabber
 * (SGWriteMovieData, SGAddMovieData, SGAddFrameReference ...) answered.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "machine.h"
#include "qd_internal.h"
#include "qt_comp.h"
#include "tb_internal.h"

uint32_t qt_vdig_default(void); /* qt_vdig.c */

enum {
    noDeviceForChannel = -9400, grabTimeComplete = -9401, cantDoThatInCurrentMode = -9402,
    notEnoughMemoryToGrab = -9403, notEnoughDiskSpaceToGrab = -9404, couldntGetRequiredComponent = -9405,
    badSGChannel = -9406, seqGrabInfoNotAvailable = -9407, deviceCantMeetRequest = -9408,
    paramErrS = -50, fnfErrS = -43, userCanceledErrS = -128, qtParamErrS = -2202,
};
/* SGSetDataOutput's flags. */
enum {
    seqGrabToDisk = 1, seqGrabToMemory = 2, seqGrabDontUseTempMemory = 4, seqGrabAppendToFile = 8,
    seqGrabDontAddMovieResource = 16, seqGrabDontMakeMovie = 32, seqGrabPreExtendFile = 64,
};
/* Channel usage and information. */
enum {
    seqGrabRecord = 1, seqGrabPreview = 2, seqGrabPlayDuringRecord = 4,
    seqGrabHasBounds = 1, seqGrabHasVolume = 2, seqGrabHasDiscreteSamples = 4,
};
enum { seqGrabUnpause = 0, seqGrabPause = 1, seqGrabPauseForMenu = 3 };
enum { grabPictOffScreen = 1, grabPictIgnoreClip = 2, grabPictCurrentImage = 4 };
enum { seqGrabWriteAppend = 0, seqGrabWriteReserve = 1, seqGrabWriteFill = 2 };
enum { sgDeviceListWithIcons = 1, sgDeviceListDontCheckAvailability = 2 };
enum { MODE_IDLE, MODE_PREVIEW, MODE_RECORD };
enum { MAX_CHANNELS = 16, MAX_OUTPUTS = 8, MAX_REFS = 4096, NPROCS = 9 };
enum { CH_VIDEO, CH_SOUND, CH_FOREIGN };

#define RAW 0x72617720u
#define RLE 0x726C6520u
#define JPEG 0x6A706567u
#define TWOS 0x74776F73u
#define RATE_22K 0x56EE8BA3u
#define OUTPUT_TAG 0x53470000u /* 'SG' and the output's slot */

/* The bottleneck procedures' infos (QuickTimeComponents.h's uppSG...ProcInfo). */
static const uint32_t bottle_info[NPROCS] = {
    0x00000EF0, /* grab */
    0x00003EF0, /* grab complete */
    0x0000FEF0, /* display */
    0x00000EF0, /* compress */
    0x0000FEF0, /* compress complete */
    0x0003FEF0, /* add frame */
    0x0000FEF0, /* transfer frame */
    0x0000FFF0, /* grab compress complete */
    0x0003FFF0, /* display compress */
};
enum { uppSGDataProcInfo = 0x003BFFE0, uppSGModalFilterProcInfo = 0x00003FD0 };

typedef struct {
    int kind;
    uint32_t owner;             /* the grabber */
    int32_t usage, play_flags, max_frames, refcon, requested_rate;
    qrect bounds;
    gaddr clip, matrix;         /* copies, or 0 */
    int16_t volume;
    uint32_t output;            /* SGSetChannelOutput's, or 0 */
    char source_name[256];
    int16_t source_script;
    gaddr codec_settings;
    gaddr scratch;              /* 64 bytes of guest memory for the steps */
    bool active;                /* previewing or recording */
    bool recording;
    /* Recording into the movie. */
    int32_t track, media;
    gaddr desc;                 /* the sample description */
    uint32_t written;           /* bytes, for the data procedure's offsets */
    int32_t frames;             /* frames (or chunks) added */
    /* Video. */
    uint32_t vdig;
    bool own_vdig;
    qrect video_rect;
    uint32_t ctype, compressor;
    int16_t cdepth;
    int32_t spatial, temporal, keyrate, frame_rate;
    uint32_t procs[NPROCS];
    gaddr buffer, buffer_pixels;   /* the grab buffer: a 32-bit world the bounds' size */
    qrect buffer_rect;
    gaddr cbuffer, cbuffer_pixels; /* SGSetCompressBuffer's world, or 0 */
    int16_t cbuffer_depth;
    qrect cbuffer_rect;
    bool use_screen;
    int32_t cseq;
    gaddr cdata;                /* the compressed frame (a handle) */
    uint32_t csize;
    uint8_t csimilarity;
    bool have_frame;            /* a frame in the buffer */
    double next_due;            /* 600ths */
    bool pending;               /* a frame waiting for its duration */
    gaddr pending_data;         /* its data (a handle) */
    uint32_t pending_size;
    int32_t pending_time;
    bool pending_key;
    gaddr user_compressors;
    int32_t packet_size;
    /* Sound. */
    uint32_t rate;              /* UnsignedFixed */
    int16_t sample_size, channels;
    uint32_t compression;
    int32_t chunk;              /* Fixed seconds */
    gaddr more_rates;
    uint64_t taken;             /* frames taken from the device */
    int16_t *samples;           /* taken and not yet written */
    uint32_t nsamples, cap;
    bool grabbing;
} sgchan;

typedef struct {
    bool used;
    gaddr dataref;
    uint32_t type;
    int32_t flags;
    uint32_t next;
    uint64_t max_offset;
} sgoutput;

typedef struct {
    uint64_t offset;
    int32_t time, size, refcon;
    uint32_t channel, output;
} frameref;

typedef struct {
    gaddr port, gdh;
    uint32_t chans[MAX_CHANNELS];
    int nchans;
    int mode;
    uint8_t pause;
    uint8_t spec[70];
    bool has_spec;
    int32_t where;
    gaddr dataref;
    uint32_t dataref_type;
    gaddr data_proc;
    int32_t data_refcon;
    uint32_t max_ticks;
    int32_t flags;
    int32_t time_base;
    /* The recording. */
    gaddr movie;
    int16_t movie_res;          /* its file's resource refnum (-1: none) */
    bool movie_file;
    uint8_t movie_spec[70];
    int16_t last_res_id;
    int16_t error;              /* what stopped the recording */
    bool time_up;
    sgoutput outputs[MAX_OUTPUTS];
    frameref *refs;
    int nrefs;
} seqgrab;

/* ---- Small things ---- */

static gaddr scratch_new(uint32_t n) { return tb_NewPtr((int32_t)n, false, true); }

static void put32(gaddr p, uint32_t v)
{
    if (p)
        wr32(p, v);
}

static void put16(gaddr p, uint16_t v)
{
    if (p)
        wr16(p, v);
}

static void put_pstr(gaddr p, const char *s)
{
    size_t n = strlen(s);
    if (n > 255)
        n = 255;
    wr8(p, (uint8_t)n);
    gput(p + 1, s, (uint32_t)n);
}

static void get_pstr(gaddr p, char *out, size_t n)
{
    size_t len = p ? rd8(p) : 0;
    if (len >= n)
        len = n - 1;
    if (len)
        gget(out, p + 1, (uint32_t)len);
    out[len] = 0;
}

static gaddr rgn_copy(gaddr from)
{
    if (!from)
        return 0;
    gaddr r = tb_NewRgn();
    if (r)
        tb_CopyRgn(from, r);
    return r;
}

static gaddr handle_copy(gaddr h)
{
    if (!h || !rd32(h))
        return 0;
    uint32_t c = h;
    return tb_HandToHand(&c) ? 0 : c;
}

static void dispose_handle(gaddr *h)
{
    if (*h)
        tb_DisposeHandle(*h);
    *h = 0;
}

static void dispose_rgn(gaddr *r)
{
    if (*r)
        tb_DisposeRgn(*r);
    *r = 0;
}

static int16_t rect_w(qrect r) { return (int16_t)(r.right - r.left); }
static int16_t rect_h(qrect r) { return (int16_t)(r.bottom - r.top); }

/* A digitizer call. */
static int32_t vd_call(uint32_t vdig, const char *name, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3)
{
    uint32_t args[4] = { a0, a1, a2, a3 };
    return vdig ? qtc_call_named(vdig, name, args) : qtcBadInstance;
}

static qtc_class video_class, sound_class, grabber_class;

static sgchan *chan_of(uint32_t c)
{
    const qtc_class *cls = qtc_class_of(c);
    return cls == &video_class || cls == &sound_class ? qtc_self(c) : NULL;
}

static seqgrab *grabber_of(uint32_t sg) { return qtc_class_of(sg) == &grabber_class ? qtc_self(sg) : NULL; }

/* A 32-bit world of w by h, its pixels in the system heap when they fit. */
static gaddr new_world(int16_t w, int16_t h, int16_t depth, gaddr *pixels)
{
    if (w <= 0 || h <= 0)
        return 0;
    if (!depth)
        depth = 32;
    uint32_t rb = ((uint32_t)w * (uint32_t)depth / 8 + 15) & ~15u;
    *pixels = tb_NewPtr((int32_t)(rb * (uint32_t)h), true, true);
    if (!*pixels)
        *pixels = tb_NewPtr((int32_t)(rb * (uint32_t)h), false, true);
    gaddr s = scratch_new(16);
    if (!*pixels || !s) {
        if (*pixels)
            tb_DisposePtr(*pixels);
        if (s)
            tb_DisposePtr(s);
        *pixels = 0;
        return 0;
    }
    qrect_put(s + 4, (qrect){ 0, 0, h, w });
    int16_t err = tb_QTNewGWorldFromPtr(s, depth, s + 4, 0, 0, 0, *pixels, (int32_t)rb);
    gaddr world = err ? 0 : rd32(s);
    tb_DisposePtr(s);
    if (!world) {
        tb_DisposePtr(*pixels);
        *pixels = 0;
    }
    return world;
}

static void dispose_world(gaddr *world, gaddr *pixels)
{
    if (*world)
        tb_DisposeGWorld(*world);
    if (*pixels)
        tb_DisposePtr(*pixels);
    *world = *pixels = 0;
}

/* Copy between worlds or ports with the destination port's clipping
 * (when to is a port), black on white whatever its colours, through a
 * mask region in the destination's coordinates. */
static void copy_bits(gaddr from_bits, qrect sr, gaddr to_port, gaddr to_gdh, qrect dr, gaddr mask)
{
    gaddr s = scratch_new(48);
    if (!s)
        return;
    tb_GetGWorld(s, s + 4);
    tb_SetGWorld(to_port, to_gdh);
    tb_GetForeColor(s + 24);
    tb_GetBackColor(s + 30);
    tb_ForeColor(33);
    tb_BackColor(30);
    qrect_put(s + 8, sr);
    qrect_put(s + 16, dr);
    tb_CopyBits(from_bits, to_port + 2, s + 8, s + 16, 64 /* ditherCopy */, mask);
    tb_RGBForeColor(s + 24);
    tb_RGBBackColor(s + 30);
    tb_SetGWorld(rd32(s), rd32(s + 4));
    tb_DisposePtr(s);
}

/* The time base's time in 600ths. */
static int32_t sg_now(const seqgrab *g)
{
    return g->time_base ? tb_GetTimeBaseTime(g->time_base, 600, 0) : (int32_t)(machine_time_ns() / 1666667u);
}

/* ---- Writing the movie's data ---- */

/* The data procedure, when there is one: with the data where it is (in
 * guest memory), its offset in the output and its time. */
static int16_t call_data_proc(seqgrab *g, uint32_t c, sgchan *ch, gaddr p, uint32_t len, int32_t time)
{
    if (!g->data_proc)
        return noErr;
    gaddr off = scratch_new(4);
    if (!off)
        return memFullErr;
    wr32(off, ch ? ch->written : 0);
    uint32_t args[8] = { c, p, len, off, ch ? (uint32_t)ch->refcon : 0, (uint32_t)time, seqGrabWriteAppend,
                         (uint32_t)g->data_refcon };
    int16_t r = (int16_t)mm_call(g->data_proc, uppSGDataProcInfo, args, 8);
    tb_DisposePtr(off);
    return r;
}

/* A sample (or several) for the channel's media: to the data procedure,
 * and into the movie unless there is none. */
static int16_t add_sample(seqgrab *g, uint32_t c, sgchan *ch, gaddr data_h, uint32_t size, int32_t duration,
                          int32_t count, bool key, int32_t time)
{
    tb_HLock(data_h);
    int16_t err = call_data_proc(g, c, ch, rd32(data_h), size, time);
    tb_HUnlock(data_h);
    if (err)
        return err;
    if (ch->media && !(g->where & seqGrabDontMakeMovie)) {
        err = tb_AddMediaSample(ch->media, (int32_t)data_h, 0, (int32_t)size, duration, (int32_t)ch->desc, count,
                                key ? 0 : 1 /* mediaSampleNotSync */, 0);
        if (err)
            return err;
    }
    ch->written += size;
    ch->frames++;
    return noErr;
}

static void stop_with(seqgrab *g, int16_t err)
{
    if (!g->error)
        g->error = err;
}

/* ---- Video channels ---- */

static void video_release_buffers(sgchan *ch)
{
    if (ch->vdig)
        vd_call(ch->vdig, "VDReleaseAsyncBuffers", 0, 0, 0, 0);
    dispose_world(&ch->buffer, &ch->buffer_pixels);
    ch->have_frame = false;
}

/* The buffer the bounds' size, and the digitizer set to grab its video
 * rectangle into it. */
static int16_t video_setup_buffers(sgchan *ch)
{
    qrect b = ch->bounds;
    int16_t w = rect_w(b), h = rect_h(b);
    if (w <= 0 || h <= 0)
        return paramErrS;
    if (ch->buffer && rect_w(ch->buffer_rect) == w && rect_h(ch->buffer_rect) == h)
        return noErr;
    video_release_buffers(ch);
    ch->buffer = new_world(w, h, 32, &ch->buffer_pixels);
    if (!ch->buffer)
        return notEnoughMemoryToGrab;
    ch->buffer_rect = (qrect){ 0, 0, h, w };
    gaddr s = scratch_new(16 + 36);
    gaddr list = tb_NewHandle(10 + 12, false, true);
    if (!s || !list) {
        if (s)
            tb_DisposePtr(s);
        if (list)
            tb_DisposeHandle(list);
        return memFullErr;
    }
    qrect_put(s, ch->video_rect);
    vd_call(ch->vdig, "VDSetDigitizerRect", s, 0, 0, 0);
    /* The matrix taking the video rectangle to the buffer. */
    qrect_put(s + 8, ch->buffer_rect);
    tb_RectMatrix(s + 16, s, s + 8);
    tb_HLock(list);
    gaddr p = rd32(list);
    wr16(p, 1);
    wr32(p + 2, s + 16);
    wr32(p + 6, 0);
    wr32(p + 10, tb_GetGWorldPixMap(ch->buffer));
    wr32(p + 14, 0); /* location */
    int32_t err = vd_call(ch->vdig, "VDSetupBuffers", list, 0, 0, 0);
    tb_DisposeHandle(list);
    tb_DisposePtr(s);
    if (err) {
        dispose_world(&ch->buffer, &ch->buffer_pixels);
        return (int16_t)err;
    }
    return noErr;
}

static int16_t video_open_vdig(sgchan *ch)
{
    if (ch->vdig)
        return noErr;
    uint32_t comp = qt_vdig_default();
    int16_t err = 0;
    ch->vdig = comp ? components_open_component(comp, &err) : 0;
    ch->own_vdig = ch->vdig != 0;
    if (!ch->vdig)
        return noDeviceForChannel;
    gaddr r = scratch_new(8);
    if (r && !vd_call(ch->vdig, "VDGetActiveSrcRect", 0, r, 0, 0))
        ch->video_rect = qrect_get(r);
    if (r)
        tb_DisposePtr(r);
    return noErr;
}

static void video_close_vdig(sgchan *ch)
{
    video_release_buffers(ch);
    if (ch->vdig && ch->own_vdig)
        components_close(ch->vdig);
    ch->vdig = 0;
    ch->own_vdig = false;
}

/* The program's bottleneck procedure for step i, or 0. */
static uint32_t bottle(const sgchan *ch, int i) { return ch->procs[i]; }

static int32_t call_bottle(sgchan *ch, int i, const uint32_t *args, int n)
{
    return (int32_t)mm_call(ch->procs[i], bottle_info[i], args, n);
}

/* The default steps, also what the channel's own calls do. */
static int32_t step_grab(sgchan *ch, int16_t buf)
{
    if (buf != 0 || !ch->buffer)
        return paramErrS;
    return vd_call(ch->vdig, "VDGrabOneFrameAsync", (uint16_t)buf, 0, 0, 0);
}

static int32_t step_grab_complete(sgchan *ch, int16_t buf, gaddr done)
{
    int32_t r = vd_call(ch->vdig, "VDDone", (uint16_t)buf, 0, 0, 0);
    if (done)
        wr8(done, r > 0 ? 1 : 0);
    if (r > 0)
        ch->have_frame = true;
    return r < 0 ? r : noErr;
}

static int32_t step_display(sgchan *ch, int16_t buf, gaddr mp, gaddr clip)
{
    seqgrab *g = grabber_of(ch->owner);
    if (!g || !g->port || !ch->buffer || buf != 0)
        return noErr;
    qrect dr = ch->bounds;
    gaddr m = mp ? mp : ch->matrix;
    if (m) {
        gaddr s = scratch_new(8);
        if (s) {
            qrect_put(s, ch->buffer_rect);
            tb_TransformRect(m, s, 0);
            dr = qrect_get(s);
            tb_DisposePtr(s);
        }
    }
    gaddr mask = clip ? clip : ch->clip;
    copy_bits(ch->buffer + 2, ch->buffer_rect, g->port, g->gdh, dr, mask);
    return noErr;
}

/* What the compressor reads: the compress buffer when there is one. */
static gaddr compress_source(const sgchan *ch, qrect *r)
{
    if (ch->cbuffer) {
        *r = ch->cbuffer_rect;
        return ch->cbuffer;
    }
    *r = ch->buffer_rect;
    return ch->buffer;
}

static int32_t step_transfer(sgchan *ch, int16_t buf, gaddr mp, gaddr clip)
{
    (void)mp;
    if (!ch->cbuffer || !ch->buffer || buf != 0)
        return noErr;
    copy_bits(ch->buffer + 2, ch->buffer_rect, ch->cbuffer, 0, ch->cbuffer_rect, clip);
    return noErr;
}

static void video_compress_end(sgchan *ch)
{
    if (ch->cseq)
        tb_CDSequenceEnd(ch->cseq);
    ch->cseq = 0;
    dispose_handle(&ch->cdata);
}

static int16_t video_compress_begin(sgchan *ch)
{
    video_compress_end(ch);
    qrect r;
    gaddr world = compress_source(ch, &r);
    if (!world)
        return notEnoughMemoryToGrab;
    gaddr pm = tb_GetGWorldPixMap(world);
    gaddr s = scratch_new(32);
    if (!s)
        return memFullErr;
    qrect_put(s, r);
    if (!ch->desc)
        ch->desc = tb_NewHandle(0, false, true);
    int16_t err = tb_CompressSequenceBegin(s + 8, (int32_t)pm, 0, s, 0, ch->cdepth, (int32_t)ch->ctype,
                                           (int32_t)ch->compressor, ch->spatial, ch->temporal, ch->keyrate, 0, 0,
                                           (int32_t)ch->desc);
    if (!err) {
        ch->cseq = (int32_t)rd32(s + 8);
        err = tb_GetCSequenceMaxCompressionSize(ch->cseq, (int32_t)pm, s + 12);
    }
    if (!err) {
        ch->cdata = tb_NewHandle((int32_t)rd32(s + 12), false, false);
        if (!ch->cdata)
            err = notEnoughMemoryToGrab;
    }
    tb_DisposePtr(s);
    if (err)
        video_compress_end(ch);
    return err;
}

static int32_t step_compress(sgchan *ch, int16_t buf)
{
    if (buf != 0 || !ch->cseq || !ch->cdata)
        return badSGChannel;
    qrect r;
    gaddr world = compress_source(ch, &r);
    gaddr s = scratch_new(16);
    if (!s)
        return memFullErr;
    qrect_put(s, r);
    tb_HLock(ch->cdata);
    int16_t err = tb_CompressSequenceFrame(ch->cseq, (int32_t)tb_GetGWorldPixMap(world), s, 0,
                                           (int32_t)rd32(ch->cdata), s + 8, s + 12, 0);
    tb_HUnlock(ch->cdata);
    ch->csize = err ? 0 : rd32(s + 8);
    ch->csimilarity = rd8(s + 12);
    tb_DisposePtr(s);
    return err;
}

/* SGCompressInfo: buffer, bufferSize, similarity, reserved (10 bytes). */
static int32_t step_compress_complete(sgchan *ch, int16_t buf, gaddr done, gaddr ci)
{
    (void)buf;
    if (done)
        wr8(done, 1);
    if (ci) {
        wr32(ci, ch->cdata ? rd32(ch->cdata) : 0);
        wr32(ci + 4, ch->csize);
        wr8(ci + 8, ch->csimilarity);
        wr8(ci + 9, 0);
    }
    return noErr;
}

/* The frame waiting goes into the movie, lasting until `until`. */
static int16_t video_flush_pending(seqgrab *g, uint32_t c, sgchan *ch, int32_t until)
{
    if (!ch->pending)
        return noErr;
    ch->pending = false;
    int32_t duration = until - ch->pending_time;
    if (duration <= 0)
        duration = 1;
    int16_t err = noErr;
    if (ch->media && !(g->where & seqGrabDontMakeMovie)) {
        err = tb_AddMediaSample(ch->media, (int32_t)ch->pending_data, 0, (int32_t)ch->pending_size, duration,
                                (int32_t)ch->desc, 1, ch->pending_key ? 0 : 1, 0);
    }
    return err;
}

static int32_t step_add_frame(sgchan *ch, uint32_t c, int16_t buf, int32_t at, int32_t scale, gaddr ci)
{
    (void)buf;
    seqgrab *g = grabber_of(ch->owner);
    if (!g || !ci)
        return paramErrS;
    gaddr data = rd32(ci);
    uint32_t size = rd32(ci + 4);
    if (scale != 600 && scale > 0)
        at = (int32_t)((int64_t)at * 600 / scale);
    if (ch->max_frames >= 0 && ch->frames >= ch->max_frames)
        return noErr;
    int16_t err = video_flush_pending(g, c, ch, at);
    if (err)
        return err;
    err = call_data_proc(g, c, ch, data, size, at);
    if (err)
        return err;
    if (!ch->pending_data)
        ch->pending_data = tb_NewHandle(0, false, false);
    if (!ch->pending_data)
        return notEnoughMemoryToGrab;
    tb_SetHandleSize(ch->pending_data, (int32_t)size);
    if ((uint32_t)tb_GetHandleSize(ch->pending_data) != size)
        return notEnoughMemoryToGrab;
    gmemcpy(rd32(ch->pending_data), data, size);
    ch->pending = true;
    ch->pending_size = size;
    ch->pending_time = at;
    ch->pending_key = rd8(ci + 8) == 0; /* similarity 0: a key frame */
    ch->written += size;
    ch->frames++;
    return noErr;
}

/* One frame through the steps, the program's procedures where it has
 * them. */
static int32_t video_frame(seqgrab *g, uint32_t c, sgchan *ch, bool display, bool record, int32_t at)
{
    gaddr s = ch->scratch;
    uint32_t refcon = (uint32_t)ch->refcon;
    int32_t err;
    if (bottle(ch, 0)) {
        uint32_t args[3] = { c, 0, refcon };
        err = call_bottle(ch, 0, args, 3);
    } else {
        err = step_grab(ch, 0);
    }
    if (err)
        return err;
    wr8(s, 0);
    if (bottle(ch, 1)) {
        uint32_t args[4] = { c, 0, s, refcon };
        err = call_bottle(ch, 1, args, 4);
    } else {
        err = step_grab_complete(ch, 0, s);
    }
    if (err || !rd8(s))
        return err;
    ch->have_frame = true;
    if (display) {
        if (bottle(ch, 2)) {
            uint32_t args[5] = { c, 0, ch->matrix, ch->clip, refcon };
            err = call_bottle(ch, 2, args, 5);
        } else {
            err = step_display(ch, 0, 0, 0);
        }
        if (err)
            return err;
    }
    if (!record)
        return noErr;
    if (ch->cbuffer) {
        if (bottle(ch, 6)) {
            uint32_t args[5] = { c, 0, 0, 0, refcon };
            err = call_bottle(ch, 6, args, 5);
        } else {
            err = step_transfer(ch, 0, 0, 0);
        }
        if (err)
            return err;
    }
    if (bottle(ch, 3)) {
        uint32_t args[3] = { c, 0, refcon };
        err = call_bottle(ch, 3, args, 3);
    } else {
        err = step_compress(ch, 0);
    }
    if (err)
        return err;
    gaddr ci = s + 8;
    wr8(s, 0);
    if (bottle(ch, 4)) {
        uint32_t args[5] = { c, 0, s, ci, refcon };
        err = call_bottle(ch, 4, args, 5);
    } else {
        err = step_compress_complete(ch, 0, s, ci);
    }
    if (err || !rd8(s))
        return err;
    if (bottle(ch, 5)) {
        uint32_t args[6] = { c, 0, (uint32_t)at, 600, ci, refcon };
        err = call_bottle(ch, 5, args, 6);
    } else {
        err = step_add_frame(ch, c, 0, at, 600, ci);
    }
    return err;
}

static double frame_interval(const sgchan *ch)
{
    int32_t fps = ch->frame_rate > 0 && ch->frame_rate < (30 << 16) ? ch->frame_rate : 30 << 16;
    return 600.0 * 65536.0 / fps;
}

static int32_t video_idle(seqgrab *g, uint32_t c, sgchan *ch)
{
    if (!ch->active)
        return noErr;
    int32_t now = sg_now(g);
    if (now < ch->next_due)
        return noErr;
    double step = frame_interval(ch);
    ch->next_due += step;
    if (ch->next_due <= now)
        ch->next_due = now + step - fmod((double)now - ch->next_due, step);
    bool record = ch->recording;
    bool display = g->mode == MODE_PREVIEW ? (ch->usage & seqGrabPreview) != 0
                                           : (ch->usage & seqGrabPlayDuringRecord) != 0;
    if (record && ch->max_frames >= 0 && ch->frames >= ch->max_frames)
        record = false;
    return video_frame(g, c, ch, display, record, now);
}

static int16_t video_start(seqgrab *g, uint32_t c, sgchan *ch, bool record)
{
    (void)c;
    int16_t err = video_open_vdig(ch);
    if (!err)
        err = video_setup_buffers(ch);
    if (!err && ch->cbuffer && (rect_w(ch->cbuffer_rect) <= 0 || rect_h(ch->cbuffer_rect) <= 0))
        err = paramErrS;
    if (!err && record) {
        vd_call(ch->vdig, "VDSetTimeBase", (uint32_t)g->time_base, 0, 0, 0);
        err = video_compress_begin(ch);
    }
    if (err)
        return err;
    ch->active = true;
    ch->recording = record;
    ch->next_due = sg_now(g);
    ch->frames = 0;
    ch->written = 0;
    ch->pending = false;
    return noErr;
}

static int16_t video_stop(seqgrab *g, uint32_t c, sgchan *ch)
{
    int16_t err = noErr;
    if (ch->recording)
        err = video_flush_pending(g, c, ch, sg_now(g));
    video_compress_end(ch);
    dispose_handle(&ch->pending_data);
    ch->active = ch->recording = false;
    return err;
}

/* The channel's sample description: the recording sequence's image
 * description, else one for the buffer as it would be compressed. */
static int16_t video_sample_description(sgchan *ch, gaddr h)
{
    if (!h)
        return paramErrS;
    if (ch->cseq && ch->desc && rd32(ch->desc) && tb_GetHandleSize(ch->desc) > 0) {
        tb_SetHandleSize(h, tb_GetHandleSize(ch->desc));
        if (tb_GetHandleSize(h) != tb_GetHandleSize(ch->desc))
            return memFullErr;
        gmemcpy(rd32(h), rd32(ch->desc), (uint32_t)tb_GetHandleSize(h));
        return noErr;
    }
    tb_SetHandleSize(h, 86);
    if (tb_GetHandleSize(h) != 86)
        return memFullErr;
    gaddr p = rd32(h);
    gmemset(p, 0, 86);
    wr32(p, 86);
    wr32(p + 4, ch->ctype);
    wr16(p + 16, 1);
    wr16(p + 18, 1);
    wr32(p + 20, 0x6170706C);
    wr32(p + 24, (uint32_t)ch->temporal);
    wr32(p + 28, (uint32_t)ch->spatial);
    qrect r = ch->cbuffer ? ch->cbuffer_rect : ch->bounds;
    wr16(p + 32, (uint16_t)rect_w(r));
    wr16(p + 34, (uint16_t)rect_h(r));
    wr32(p + 36, 72u << 16);
    wr32(p + 40, 72u << 16);
    wr16(p + 48, 1);
    /* The depth the compressor will take: Photo-JPEG's 24, else the one
     * asked for, else the 32-bit buffer's. */
    wr16(p + 82, (uint16_t)(ch->ctype == JPEG ? 24 : ch->cdepth ? ch->cdepth : 32));
    wr16(p + 84, 0xFFFF);
    return noErr;
}

/* ---- Sound channels ---- */

static double sound_hz(const sgchan *ch) { return (double)ch->rate / 65536.0; }

/* Taken samples as the channel records them: 8-bit offset binary ('raw ')
 * or two's complement ('twos', 8 or 16 bits), mono or stereo. */
static gaddr sound_bytes(const sgchan *ch, const int16_t *mono, uint32_t n, uint32_t *size)
{
    int bytes = ch->sample_size == 16 ? 2 : 1, chans = ch->channels == 2 ? 2 : 1;
    *size = n * (uint32_t)(bytes * chans);
    gaddr h = tb_NewHandle((int32_t)*size, false, false);
    if (!h)
        return 0;
    uint8_t *out = bb_malloc(*size ? *size : 1, BB_BYTES);
    if (!out) {
        tb_DisposeHandle(h);
        return 0;
    }
    uint8_t *o = out;
    bool twos = ch->compression == TWOS;
    for (uint32_t i = 0; i < n; i++)
        for (int k = 0; k < chans; k++) {
            int16_t v = mono[i];
            if (bytes == 2) {
                *o++ = (uint8_t)((uint16_t)v >> 8);
                *o++ = (uint8_t)v;
            } else {
                *o++ = (uint8_t)((v >> 8) + (twos ? 0 : 128));
            }
        }
    gput(rd32(h), out, *size);
    bb_free(out);
    return h;
}

static int16_t sound_write(seqgrab *g, uint32_t c, sgchan *ch, uint32_t n, int32_t at)
{
    if (!n)
        return noErr;
    uint32_t size;
    gaddr h = sound_bytes(ch, ch->samples, n, &size);
    if (!h)
        return notEnoughMemoryToGrab;
    int16_t err = add_sample(g, c, ch, h, size, 1, (int32_t)n, true, at);
    tb_DisposeHandle(h);
    memmove(ch->samples, ch->samples + n, (ch->nsamples - n) * sizeof *ch->samples);
    ch->nsamples -= n;
    return err;
}

static int32_t sound_idle(seqgrab *g, uint32_t c, sgchan *ch)
{
    if (!ch->active || !ch->recording)
        return noErr;
    double hz = sound_hz(ch);
    int32_t now = sg_now(g);
    uint64_t due = now > 0 ? (uint64_t)((double)now * hz / 600.0) : 0;
    if (due > ch->taken) {
        uint64_t want = due - ch->taken;
        if (want > (uint64_t)(hz * 8))
            want = (uint64_t)(hz * 8);
        if (ch->nsamples + want > ch->cap) {
            uint32_t cap = (uint32_t)(ch->nsamples + want) * 2;
            int16_t *grown = bb_realloc(ch->samples, cap * sizeof *grown, BB_BYTES);
            if (!grown)
                return notEnoughMemoryToGrab;
            ch->samples = grown;
            ch->cap = cap;
        }
        uint32_t got = sound_input_grab(ch->samples + ch->nsamples, (uint32_t)want, hz);
        ch->nsamples += got;
        ch->taken += got;
    }
    uint32_t chunk = (uint32_t)((double)(ch->chunk > 0 ? ch->chunk : 2 << 16) / 65536.0 * hz);
    if (chunk < 1)
        chunk = 1;
    int16_t err = noErr;
    while (!err && ch->nsamples >= chunk)
        err = sound_write(g, c, ch, chunk, now);
    return err;
}

static int16_t sound_start(seqgrab *g, sgchan *ch, bool record)
{
    (void)g;
    ch->active = true;
    ch->recording = record;
    if (record) {
        ch->taken = 0;
        ch->nsamples = 0;
        ch->frames = 0;
        ch->written = 0;
        sound_input_grab_begin(sound_hz(ch));
        ch->grabbing = true;
    }
    return noErr;
}

static int16_t sound_stop(seqgrab *g, uint32_t c, sgchan *ch)
{
    int16_t err = noErr;
    if (ch->recording) {
        sound_idle(g, c, ch);
        err = sound_write(g, c, ch, ch->nsamples, sg_now(g));
    }
    if (ch->grabbing)
        sound_input_grab_end();
    ch->grabbing = false;
    ch->active = ch->recording = false;
    return err;
}

/* SoundDescription: size, format, 6 reserved, data reference index,
 * version, revision, vendor, channels, sample size, compression ID,
 * packet size, rate: 36 bytes. */
static int16_t sound_sample_description(const sgchan *ch, gaddr h)
{
    if (!h)
        return paramErrS;
    tb_SetHandleSize(h, 36);
    if (tb_GetHandleSize(h) != 36)
        return memFullErr;
    gaddr p = rd32(h);
    gmemset(p, 0, 36);
    wr32(p, 36);
    wr32(p + 4, ch->compression == TWOS || ch->sample_size == 16 ? TWOS : RAW);
    wr16(p + 14, 1);
    wr16(p + 24, (uint16_t)(ch->channels == 2 ? 2 : 1));
    wr16(p + 26, (uint16_t)(ch->sample_size == 16 ? 16 : 8));
    wr32(p + 32, ch->rate);
    return noErr;
}

/* ---- Channels: what both kinds share ---- */

static int16_t chan_start(seqgrab *g, uint32_t c, sgchan *ch, bool record)
{
    if (ch->kind == CH_VIDEO)
        return video_start(g, c, ch, record);
    return sound_start(g, ch, record);
}

static int16_t chan_stop(seqgrab *g, uint32_t c, sgchan *ch)
{
    if (ch->kind == CH_VIDEO)
        return video_stop(g, c, ch);
    return sound_stop(g, c, ch);
}

static int32_t chan_idle(seqgrab *g, uint32_t c, sgchan *ch)
{
    if (ch->kind == CH_VIDEO)
        return video_idle(g, c, ch);
    return sound_idle(g, c, ch);
}

/* A device list (SGDeviceListRecord): count, selectedIndex, reserved,
 * then 80-byte SGDeviceNames (name Str63, icon, flags, refCon, reserved). */
static int16_t device_list(sgchan *ch, int32_t flags, gaddr out)
{
    if (!out)
        return paramErrS;
    uint32_t comps[32];
    int n = 0, selected = 0;
    if (ch->kind == CH_VIDEO) {
        uint32_t current = ch->vdig ? components_component_of(ch->vdig) : qt_vdig_default();
        for (uint32_t k = components_find_next(0, fourcc("vdig"), 0, 0); k && n < 32;
             k = components_find_next(k, fourcc("vdig"), 0, 0)) {
            if (k == current)
                selected = n;
            comps[n++] = k;
        }
    } else {
        comps[n++] = 0;
    }
    gaddr h = tb_NewHandle(8 + n * 80, false, true);
    if (!h)
        return memFullErr;
    gaddr p = rd32(h);
    wr16(p, (uint16_t)n);
    wr16(p + 2, (uint16_t)selected);
    for (int i = 0; i < n; i++) {
        gaddr e = p + 8 + (gaddr)i * 80;
        char name[64];
        if (ch->kind == CH_VIDEO)
            components_name(comps[i], name, sizeof name);
        else
            snprintf(name, sizeof name, "Built-in");
        put_pstr(e, name);
        (void)flags; /* no icons of ours: icon nil */
    }
    wr32(out, h);
    return noErr;
}

static int16_t set_device(sgchan *ch, gaddr namep)
{
    char want[256];
    get_pstr(namep, want, sizeof want);
    if (ch->kind == CH_SOUND)
        return !want[0] || !strcmp(want, "Built-in") ? noErr : noDeviceForChannel;
    for (uint32_t k = components_find_next(0, fourcc("vdig"), 0, 0); k; k = components_find_next(k, fourcc("vdig"), 0, 0)) {
        char name[64];
        components_name(k, name, sizeof name);
        if (strcmp(name, want))
            continue;
        if (ch->vdig && components_component_of(ch->vdig) == k)
            return noErr;
        int16_t err = 0;
        uint32_t vdig = components_open_component(k, &err);
        if (!vdig)
            return err ? err : noDeviceForChannel;
        bool active = ch->active;
        video_close_vdig(ch);
        ch->vdig = vdig;
        ch->own_vdig = true;
        return active ? video_setup_buffers(ch) : noErr;
    }
    return noDeviceForChannel;
}

/* ---- Settings in user data ----
 * A channel's settings are items of its user data, each a type of ours
 * and big-endian values. */

static void ud_add(int32_t ud, uint32_t type, const void *bytes, uint32_t n)
{
    gaddr h = tb_NewHandle((int32_t)n, false, false);
    if (!h)
        return;
    gput(rd32(h), bytes, n);
    tb_AddUserData(ud, (int32_t)h, (int32_t)type);
    tb_DisposeHandle(h);
}

static bool ud_get(int32_t ud, uint32_t type, void *bytes, uint32_t n)
{
    gaddr h = tb_NewHandle(0, false, false);
    if (!h)
        return false;
    bool ok = !tb_GetUserData(ud, (int32_t)h, (int32_t)type, 1) && (uint32_t)tb_GetHandleSize(h) >= n;
    if (ok)
        gget(bytes, rd32(h), n);
    tb_DisposeHandle(h);
    return ok;
}

static void be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24), p[1] = (uint8_t)(v >> 16), p[2] = (uint8_t)(v >> 8), p[3] = (uint8_t)v;
}
static uint32_t get_be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static void be_rect(uint8_t *p, qrect r)
{
    be32(p, (uint32_t)(uint16_t)r.top << 16 | (uint16_t)r.left);
    be32(p + 4, (uint32_t)(uint16_t)r.bottom << 16 | (uint16_t)r.right);
}
static qrect get_be_rect(const uint8_t *p)
{
    return (qrect){ (int16_t)(get_be32(p) >> 16), (int16_t)get_be32(p), (int16_t)(get_be32(p + 4) >> 16),
                    (int16_t)get_be32(p + 4) };
}

static void chan_settings_out(sgchan *ch, int32_t ud)
{
    uint8_t b[32];
    be32(b, (uint32_t)ch->usage);
    ud_add(ud, fourcc("usag"), b, 4);
    be32(b, (uint32_t)ch->volume);
    ud_add(ud, fourcc("volu"), b, 4);
    if (ch->kind == CH_VIDEO) {
        be_rect(b, ch->bounds);
        ud_add(ud, fourcc("bnds"), b, 8);
        be_rect(b, ch->video_rect);
        ud_add(ud, fourcc("vrct"), b, 8);
        be32(b, ch->ctype);
        be32(b + 4, (uint32_t)ch->cdepth);
        be32(b + 8, (uint32_t)ch->spatial);
        be32(b + 12, (uint32_t)ch->temporal);
        be32(b + 16, (uint32_t)ch->keyrate);
        ud_add(ud, fourcc("cmpr"), b, 20);
        be32(b, (uint32_t)ch->frame_rate);
        ud_add(ud, fourcc("frat"), b, 4);
        char name[64] = "";
        if (ch->vdig)
            components_name(components_component_of(ch->vdig), name, sizeof name);
        ud_add(ud, fourcc("vdig"), name, (uint32_t)strlen(name));
        /* The digitizer's picture controls. */
        gaddr s = scratch_new(16);
        if (s && ch->vdig &&
            !vd_call(ch->vdig, "VDGetBrightness", s, 0, 0, 0) && !vd_call(ch->vdig, "VDGetContrast", s + 2, 0, 0, 0) &&
            !vd_call(ch->vdig, "VDGetSaturation", s + 4, 0, 0, 0) && !vd_call(ch->vdig, "VDGetHue", s + 6, 0, 0, 0) &&
            !vd_call(ch->vdig, "VDGetSharpness", s + 8, 0, 0, 0)) {
            uint8_t pc[10];
            gget(pc, s, 10);
            ud_add(ud, fourcc("vdpc"), pc, 10);
        }
        if (s)
            tb_DisposePtr(s);
    } else {
        be32(b, ch->rate);
        be32(b + 4, (uint32_t)ch->sample_size);
        be32(b + 8, (uint32_t)ch->channels);
        be32(b + 12, ch->compression);
        be32(b + 16, (uint32_t)ch->chunk);
        ud_add(ud, fourcc("sond"), b, 20);
    }
}

static void chan_settings_in(sgchan *ch, int32_t ud)
{
    uint8_t b[32];
    if (ud_get(ud, fourcc("usag"), b, 4))
        ch->usage = (int32_t)get_be32(b);
    if (ud_get(ud, fourcc("volu"), b, 4))
        ch->volume = (int16_t)get_be32(b);
    if (ch->kind == CH_VIDEO) {
        if (ud_get(ud, fourcc("bnds"), b, 8))
            ch->bounds = get_be_rect(b);
        if (ud_get(ud, fourcc("vrct"), b, 8))
            ch->video_rect = get_be_rect(b);
        if (ud_get(ud, fourcc("cmpr"), b, 20)) {
            ch->ctype = get_be32(b);
            ch->cdepth = (int16_t)get_be32(b + 4);
            ch->spatial = (int32_t)get_be32(b + 8);
            ch->temporal = (int32_t)get_be32(b + 12);
            ch->keyrate = (int32_t)get_be32(b + 16);
        }
        if (ud_get(ud, fourcc("frat"), b, 4))
            ch->frame_rate = (int32_t)get_be32(b);
        gaddr h = tb_NewHandle(0, false, false);
        if (h && !tb_GetUserData(ud, (int32_t)h, (int32_t)fourcc("vdig"), 1)) {
            gaddr name = scratch_new(256);
            int32_t n = tb_GetHandleSize(h);
            if (name && n > 0 && n < 256) {
                wr8(name, (uint8_t)n);
                gmemcpy(name + 1, rd32(h), (uint32_t)n);
                set_device(ch, name);
            }
            if (name)
                tb_DisposePtr(name);
        }
        if (h)
            tb_DisposeHandle(h);
        uint8_t pc[10];
        gaddr s = scratch_new(16);
        if (s && ch->vdig && ud_get(ud, fourcc("vdpc"), pc, 10)) {
            gput(s, pc, 10);
            vd_call(ch->vdig, "VDSetBrightness", s, 0, 0, 0);
            vd_call(ch->vdig, "VDSetContrast", s + 2, 0, 0, 0);
            vd_call(ch->vdig, "VDSetSaturation", s + 4, 0, 0, 0);
            vd_call(ch->vdig, "VDSetHue", s + 6, 0, 0, 0);
            vd_call(ch->vdig, "VDSetSharpness", s + 8, 0, 0, 0);
        }
        if (s)
            tb_DisposePtr(s);
        if (ch->active)
            video_setup_buffers(ch);
    } else if (ud_get(ud, fourcc("sond"), b, 20)) {
        ch->rate = get_be32(b);
        ch->sample_size = (int16_t)get_be32(b + 4);
        ch->channels = (int16_t)get_be32(b + 8);
        ch->compression = get_be32(b + 12);
        ch->chunk = (int32_t)get_be32(b + 16);
    }
}

/* ---- The channels' calls ---- */

static int32_t chan_open(qtc_call *k, int kind)
{
    sgchan *ch = k->self;
    ch->kind = kind;
    ch->max_frames = -1;
    ch->volume = 0x100;
    ch->scratch = tb_NewPtr(64, true, true);
    if (!ch->scratch)
        ch->scratch = tb_NewPtr(64, false, true);
    if (!ch->scratch)
        return memFullErr;
    if (kind == CH_VIDEO) {
        ch->video_rect = (qrect){ 0, 0, 480, 640 };
        ch->bounds = (qrect){ 0, 0, 240, 320 };
        ch->ctype = RLE;
        ch->cdepth = 0;
        ch->spatial = 0x200; /* codecNormalQuality */
        ch->temporal = 0x200;
        ch->keyrate = 30;
    } else {
        ch->rate = RATE_22K;
        ch->sample_size = 8;
        ch->channels = 1;
        ch->compression = RAW;
        ch->chunk = 2 << 16;
    }
    return noErr;
}

static void chan_close(sgchan *ch)
{
    seqgrab *g = grabber_of(ch->owner);
    if (g && ch->active)
        chan_stop(g, 0, ch);
    if (ch->grabbing)
        sound_input_grab_end();
    ch->grabbing = false;
    if (ch->kind == CH_VIDEO) {
        video_compress_end(ch);
        video_close_vdig(ch);
        dispose_world(&ch->cbuffer, &ch->cbuffer_pixels);
        dispose_handle(&ch->pending_data);
        dispose_handle(&ch->user_compressors);
    }
    dispose_handle(&ch->desc);
    dispose_handle(&ch->codec_settings);
    dispose_handle(&ch->more_rates);
    dispose_rgn(&ch->clip);
    if (ch->matrix)
        tb_DisposePtr(ch->matrix);
    if (ch->scratch)
        tb_DisposePtr(ch->scratch);
    bb_free(ch->samples);
    ch->samples = NULL;
}

static int32_t chan_common(qtc_call *k, sgchan *ch)
{
    const uint32_t *a = k->a;
    const char *name = k->call->name;
    seqgrab *g = grabber_of(ch->owner);
    switch ((uint16_t)k->what) {
    case 0x80: /* SGSetChannelUsage */
        ch->usage = (int32_t)a[0];
        return noErr;
    case 0x81:
        put32(a[0], (uint32_t)ch->usage);
        return noErr;
    case 0x82: /* SGSetChannelBounds */
        if (!a[0])
            return paramErrS;
        if (ch->kind != CH_VIDEO)
            return noErr;
        ch->bounds = qrect_get(a[0]);
        return ch->active ? video_setup_buffers(ch) : noErr;
    case 0x83:
        if (a[0])
            qrect_put(a[0], ch->bounds);
        return noErr;
    case 0x84: /* SGSetChannelVolume */
        ch->volume = (int16_t)a[0];
        return noErr;
    case 0x85:
        put16(a[0], (uint16_t)ch->volume);
        return noErr;
    case 0x86: /* SGGetChannelInfo */
        put32(a[0], ch->kind == CH_VIDEO ? seqGrabHasBounds | seqGrabHasDiscreteSamples : seqGrabHasVolume);
        return noErr;
    case 0x87:
        ch->play_flags = (int32_t)a[0];
        return noErr;
    case 0x88:
        put32(a[0], (uint32_t)ch->play_flags);
        return noErr;
    case 0x89:
        ch->max_frames = (int32_t)a[0];
        return noErr;
    case 0x8A:
        put32(a[0], (uint32_t)ch->max_frames);
        return noErr;
    case 0x8B:
        ch->refcon = (int32_t)a[0];
        return noErr;
    case 0x8C: /* SGSetChannelClip */
        dispose_rgn(&ch->clip);
        ch->clip = rgn_copy(a[0]);
        return noErr;
    case 0x8D: /* SGGetChannelClip: a copy, the caller's */
        put32(a[0], rgn_copy(ch->clip));
        return noErr;
    case 0x8E: /* SGGetChannelSampleDescription */
        return ch->kind == CH_VIDEO ? video_sample_description(ch, a[0]) : sound_sample_description(ch, a[0]);
    case 0x8F: /* SGGetChannelDeviceList */
        return device_list(ch, (int32_t)a[0], a[1]);
    case 0x90: /* SGSetChannelDevice */
        return set_device(ch, a[0]);
    case 0x91: /* SGSetChannelMatrix */
        if (!a[0]) {
            if (ch->matrix)
                tb_DisposePtr(ch->matrix);
            ch->matrix = 0;
            return noErr;
        }
        if (!ch->matrix)
            ch->matrix = tb_NewPtr(36, true, false);
        if (!ch->matrix)
            return memFullErr;
        gmemcpy(ch->matrix, a[0], 36);
        return noErr;
    case 0x92:
        if (!a[0])
            return paramErrS;
        if (ch->matrix)
            gmemcpy(a[0], ch->matrix, 36);
        else
            tb_SetIdentityMatrix(a[0]);
        return noErr;
    case 0x93: /* SGGetChannelTimeScale */
        put32(a[0], ch->kind == CH_VIDEO ? 600 : ch->rate >> 16);
        return noErr;
    case 0x94: /* SGChannelPutPicture */
        return noErr;
    case 0x95:
        ch->requested_rate = (int32_t)a[0];
        return noErr;
    case 0x96:
        put32(a[0], (uint32_t)ch->requested_rate);
        return noErr;
    case 0x97: /* SGChannelSetDataSourceName(name, script) */
        get_pstr(a[0], ch->source_name, sizeof ch->source_name);
        ch->source_script = (int16_t)a[1];
        return noErr;
    case 0x98:
        if (a[0])
            put_pstr(a[0], ch->source_name);
        put16(a[1], (uint16_t)ch->source_script);
        return noErr;
    case 0x99: /* SGChannelSetCodecSettings */
        dispose_handle(&ch->codec_settings);
        ch->codec_settings = handle_copy(a[0]);
        return noErr;
    case 0x9A:
        put32(a[0], handle_copy(ch->codec_settings));
        return ch->codec_settings ? noErr : seqGrabInfoNotAvailable;
    case 0x9B: /* SGGetChannelTimeBase */
        put32(a[0], g ? (uint32_t)g->time_base : 0);
        return noErr;
    case 0x180: /* SGInitChannel(owner) */
        ch->owner = a[0];
        return ch->kind == CH_VIDEO ? video_open_vdig(ch) : noErr;
    case 0x181: /* SGWriteSamples(movie, theFile): ours are in already */
        return noErr;
    case 0x182: { /* SGGetDataRate(long *bytesPerSecond) */
        uint32_t rate;
        if (ch->kind == CH_VIDEO) {
            double fps = 65536.0 / frame_interval(ch) * 600.0 / 65536.0;
            uint32_t frame = (uint32_t)rect_w(ch->bounds) * (uint32_t)rect_h(ch->bounds) * 3;
            rate = (uint32_t)(frame / (ch->ctype == JPEG ? 10 : ch->ctype == RLE ? 3 : 1) * fps);
        } else {
            rate = (uint32_t)(sound_hz(ch) * (ch->sample_size / 8) * (ch->channels == 2 ? 2 : 1));
        }
        put32(a[0], rate);
        return noErr;
    }
    case 0x183: /* SGAlignChannelRect */
        return noErr;
    }
    /* The grabber's calls a channel takes too. */
    if (!strcmp(name, "SGStartPreview") || !strcmp(name, "SGStartRecord"))
        return g ? chan_start(g, k->ci, ch, k->what == 0x11) : badSGChannel;
    if (!strcmp(name, "SGIdle"))
        return g ? chan_idle(g, k->ci, ch) : noErr;
    if (!strcmp(name, "SGStop"))
        return g ? chan_stop(g, k->ci, ch) : noErr;
    if (!strcmp(name, "SGPause") || !strcmp(name, "SGPrepare") || !strcmp(name, "SGRelease"))
        return noErr;
    if (!strcmp(name, "SGUpdate")) {
        if (ch->kind == CH_VIDEO && ch->have_frame)
            step_display(ch, 0, 0, 0);
        return noErr;
    }
    return qtcBadSelector;
}

static int32_t video_call(qtc_call *k, sgchan *ch)
{
    const uint32_t *a = k->a;
    switch ((uint16_t)k->what) {
    case 0x100: /* SGGetSrcVideoBounds */
        if (!a[0])
            return paramErrS;
        video_open_vdig(ch);
        return vd_call(ch->vdig, "VDGetActiveSrcRect", 0, a[0], 0, 0);
    case 0x101: /* SGSetVideoRect */
        if (!a[0])
            return paramErrS;
        ch->video_rect = qrect_get(a[0]);
        if (ch->active) {
            dispose_world(&ch->buffer, &ch->buffer_pixels);
            return video_setup_buffers(ch);
        }
        return noErr;
    case 0x102:
        if (a[0])
            qrect_put(a[0], ch->video_rect);
        return noErr;
    case 0x103: /* SGGetVideoCompressorType */
        put32(a[0], ch->ctype);
        return noErr;
    case 0x104:
        ch->ctype = a[0] ? a[0] : RAW;
        ch->compressor = 0;
        return noErr;
    case 0x105: /* SGSetVideoCompressor(depth, compressor, spatial, temporal, keyFrameRate) */
        ch->cdepth = (int16_t)a[0];
        ch->compressor = a[1];
        ch->spatial = (int32_t)a[2];
        ch->temporal = (int32_t)a[3];
        ch->keyrate = (int32_t)a[4];
        if (a[1]) {
            uint32_t t, sub, m;
            uint32_t comp = components_component_of(a[1]) ? components_component_of(a[1]) : a[1];
            if (components_describe(comp, &t, &sub, &m) && t == fourcc("imco"))
                ch->ctype = sub;
        }
        return noErr;
    case 0x106:
        put16(a[0], (uint16_t)ch->cdepth);
        put32(a[1], ch->compressor);
        put32(a[2], (uint32_t)ch->spatial);
        put32(a[3], (uint32_t)ch->temporal);
        put32(a[4], (uint32_t)ch->keyrate);
        return noErr;
    case 0x107: /* SGGetVideoDigitizerComponent */
        video_open_vdig(ch);
        return (int32_t)ch->vdig;
    case 0x108: /* SGSetVideoDigitizerComponent */
        if (!a[0])
            return paramErrS;
        if (a[0] == ch->vdig)
            return noErr;
        {
            bool active = ch->active;
            video_close_vdig(ch);
            ch->vdig = a[0];
            ch->own_vdig = false;
            return active ? video_setup_buffers(ch) : noErr;
        }
    case 0x109: /* SGVideoDigitizerChanged */
        if (ch->active) {
            dispose_world(&ch->buffer, &ch->buffer_pixels);
            return video_setup_buffers(ch);
        }
        return noErr;
    case 0x10A: { /* SGSetVideoBottlenecks(VideoBottles *): procCount, then the procedures */
        memset(ch->procs, 0, sizeof ch->procs);
        if (!a[0])
            return noErr;
        int n = (int16_t)rd16(a[0]);
        for (int i = 0; i < n && i < NPROCS; i++)
            ch->procs[i] = rd32(a[0] + 2 + (gaddr)i * 4);
        return noErr;
    }
    case 0x10B: {
        if (!a[0])
            return paramErrS;
        int n = (int16_t)rd16(a[0]);
        if (n <= 0 || n > NPROCS)
            n = NPROCS;
        wr16(a[0], (uint16_t)n);
        for (int i = 0; i < n; i++)
            wr32(a[0] + 2 + (gaddr)i * 4, ch->procs[i]);
        return noErr;
    }
    case 0x10C: /* SGGrabFrame(bufferNum) */
        return step_grab(ch, (int16_t)a[0]);
    case 0x10D: /* SGGrabFrameComplete(bufferNum, Boolean *done) */
        return step_grab_complete(ch, (int16_t)a[0], a[1]);
    case 0x10E: /* SGDisplayFrame(bufferNum, MatrixRecord *, RgnHandle) */
        return step_display(ch, (int16_t)a[0], a[1], a[2]);
    case 0x10F: /* SGCompressFrame(bufferNum) */
        return step_compress(ch, (int16_t)a[0]);
    case 0x110: /* SGCompressFrameComplete(bufferNum, Boolean *done, SGCompressInfo *) */
        return step_compress_complete(ch, (int16_t)a[0], a[1], a[2]);
    case 0x111: /* SGAddFrame(bufferNum, atTime, scale, SGCompressInfo *) */
        return step_add_frame(ch, k->ci, (int16_t)a[0], (int32_t)a[1], (int32_t)a[2], a[3]);
    case 0x112: /* SGTransferFrameForCompress(bufferNum, MatrixRecord *, RgnHandle) */
        return step_transfer(ch, (int16_t)a[0], a[1], a[2]);
    case 0x113: { /* SGSetCompressBuffer(depth, Rect *compressSize) */
        dispose_world(&ch->cbuffer, &ch->cbuffer_pixels);
        if (!a[1] || qrect_empty(qrect_get(a[1])))
            return noErr;
        qrect r = qrect_get(a[1]);
        ch->cbuffer_depth = (int16_t)a[0] ? (int16_t)a[0] : 32;
        ch->cbuffer = new_world(rect_w(r), rect_h(r), ch->cbuffer_depth, &ch->cbuffer_pixels);
        ch->cbuffer_rect = (qrect){ 0, 0, rect_h(r), rect_w(r) };
        return ch->cbuffer ? noErr : notEnoughMemoryToGrab;
    }
    case 0x114:
        put16(a[0], (uint16_t)(ch->cbuffer ? ch->cbuffer_depth : 0));
        if (a[1])
            qrect_put(a[1], ch->cbuffer ? ch->cbuffer_rect : (qrect){ 0, 0, 0, 0 });
        return noErr;
    case 0x115: /* SGGetBufferInfo(bufferNum, PixMapHandle *, Rect *, GWorldPtr *, Rect *) */
        if ((int16_t)a[0] != 0 || !ch->buffer)
            return paramErrS;
        put32(a[1], tb_GetGWorldPixMap(ch->buffer));
        if (a[2])
            qrect_put(a[2], ch->buffer_rect);
        put32(a[3], ch->cbuffer);
        if (a[4])
            qrect_put(a[4], ch->cbuffer ? ch->cbuffer_rect : (qrect){ 0, 0, 0, 0 });
        return noErr;
    case 0x116:
        ch->use_screen = (a[0] & 0xFF) != 0;
        return noErr;
    case 0x117:
        if (a[0])
            wr8(a[0], ch->use_screen ? 1 : 0);
        return noErr;
    case 0x118: /* SGGrabCompressComplete: a compressing digitizer's frame; ours compress after */
        if (a[0])
            wr8(a[0], 0);
        return noErr;
    case 0x119: { /* SGDisplayCompress(Ptr data, ImageDescriptionHandle, MatrixRecord *, RgnHandle) */
        seqgrab *g = grabber_of(ch->owner);
        if (!g || !g->port || !a[0] || !a[1])
            return paramErrS;
        gaddr s = scratch_new(16);
        if (!s)
            return memFullErr;
        tb_GetGWorld(s, s + 4);
        tb_SetGWorld(g->port, g->gdh);
        qrect_put(s + 8, ch->bounds);
        gaddr pm = rd16(g->port + 6) & 0xC000 ? rd32(g->port + 2) : 0;
        int16_t err = pm ? tb_DecompressImage((int32_t)a[0], (int32_t)a[1], (int32_t)pm, 0, s + 8, 64,
                                              (int32_t)(a[3] ? a[3] : ch->clip))
                         : paramErrS;
        tb_SetGWorld(rd32(s), rd32(s + 4));
        tb_DisposePtr(s);
        return err;
    }
    case 0x11A: /* SGSetFrameRate(Fixed) */
        ch->frame_rate = (int32_t)a[0];
        return noErr;
    case 0x11B:
        put32(a[0], (uint32_t)ch->frame_rate);
        return noErr;
    case 0x121:
        ch->packet_size = (int32_t)a[0];
        return noErr;
    case 0x122:
        put32(a[0], (uint32_t)ch->packet_size);
        return noErr;
    case 0x123: /* SGSetUserVideoCompressorList(Handle) */
        dispose_handle(&ch->user_compressors);
        ch->user_compressors = handle_copy(a[0]);
        return noErr;
    case 0x124:
        put32(a[0], handle_copy(ch->user_compressors));
        return noErr;
    }
    return chan_common(k, ch);
}

static int32_t sound_call(qtc_call *k, sgchan *ch)
{
    const uint32_t *a = k->a;
    switch ((uint16_t)k->what) {
    case 0x100: /* SGSetSoundInputDriver(name) */ {
        char name[256];
        get_pstr(a[0], name, sizeof name);
        return !name[0] || !strcmp(name, "Built-in") ? noErr : noDeviceForChannel;
    }
    case 0x101: /* SGGetSoundInputDriver: the device, as SPBOpenDevice's refnum would be */
        return 0x53490001;
    case 0x102: /* SGSoundInputDriverChanged */
        return noErr;
    case 0x103: /* SGSetSoundRecordChunkSize(Fixed seconds) */
        ch->chunk = (int32_t)a[0];
        return noErr;
    case 0x104:
        return ch->chunk;
    case 0x105: /* SGSetSoundInputRate(Fixed) */
        if (!a[0])
            return paramErrS;
        ch->rate = a[0];
        return noErr;
    case 0x106:
        return (int32_t)ch->rate;
    case 0x107: { /* SGSetSoundInputParameters(sampleSize, numChannels, compressionType) */
        int16_t size = (int16_t)a[0], chans = (int16_t)a[1];
        if ((size != 8 && size != 16) || (chans != 1 && chans != 2))
            return paramErrS;
        ch->sample_size = size;
        ch->channels = chans;
        /* Uncompressed only: 8-bit 'raw ', else two's complement. */
        ch->compression = a[2] == RAW && size == 8 ? RAW : TWOS;
        if (a[2] != RAW && a[2] != TWOS && a[2] != fourcc("NONE") && a[2])
            LOGF(LOG_UNIMPL, "SGSetSoundInputParameters: %c%c%c%c recorded uncompressed\n", (int)(a[2] >> 24),
                 (int)(a[2] >> 16 & 0xFF), (int)(a[2] >> 8 & 0xFF), (int)(a[2] & 0xFF));
        return noErr;
    }
    case 0x108:
        put16(a[0], (uint16_t)ch->sample_size);
        put16(a[1], (uint16_t)ch->channels);
        put32(a[2], ch->compression);
        return noErr;
    case 0x109: /* SGSetAdditionalSoundRates(Handle) */
        dispose_handle(&ch->more_rates);
        ch->more_rates = handle_copy(a[0]);
        return noErr;
    case 0x10A:
        put32(a[0], handle_copy(ch->more_rates));
        return noErr;
    }
    return chan_common(k, ch);
}

static int32_t video_chan_fn(qtc_call *k)
{
    sgchan *ch = k->self;
    if (!k->call) {
        if (k->what == kQTCOpen)
            return chan_open(k, CH_VIDEO);
        if (k->what == kQTCClose) {
            chan_close(ch);
            return noErr;
        }
        return qtcBadSelector;
    }
    return video_call(k, ch);
}

static int32_t sound_chan_fn(qtc_call *k)
{
    sgchan *ch = k->self;
    if (!k->call) {
        if (k->what == kQTCOpen)
            return chan_open(k, CH_SOUND);
        if (k->what == kQTCClose) {
            chan_close(ch);
            return noErr;
        }
        return qtcBadSelector;
    }
    return sound_call(k, ch);
}

static qtc_class video_class = {
    0x73676368 /* 'sgch' */, 0x76696465 /* 'vide' */, 0x6170706C /* 'appl' */, 0, "Video", "The video channel",
    0x00020001, { "SGVideo", "SGChannel", "SG" }, sizeof(sgchan), video_chan_fn, 0,
};

static qtc_class sound_class = {
    0x73676368 /* 'sgch' */, 0x736F756E /* 'soun' */, 0x6170706C /* 'appl' */, 0, "Sound", "The sound channel",
    0x00020001, { "SGSound", "SGChannel", "SG" }, sizeof(sgchan), sound_chan_fn, 0,
};

/* ---- The grabber ---- */

/* A channel's call by name, ours or the program's. */
static int32_t chan_call(uint32_t c, const char *name, uint32_t a0, uint32_t a1)
{
    uint32_t args[2] = { a0, a1 };
    return qtc_call_named(c, name, args);
}

static bool spec_exists(gaddr spec)
{
    gaddr info = scratch_new(16);
    bool ok = info && !tb_FSpGetFInfo(spec, info);
    if (info)
        tb_DisposePtr(info);
    return ok;
}

/* The file the movie goes in: SGSetDataOutput's, or an alias data
 * reference's target.  False when it goes in memory (or nowhere). */
static bool output_spec(seqgrab *g, gaddr spec)
{
    if (g->has_spec && (g->where & seqGrabToDisk)) {
        gput(spec, g->spec, 70);
        return true;
    }
    if (g->dataref && g->dataref_type == fourcc("alis")) {
        gaddr changed = scratch_new(2);
        int16_t err = tb_ResolveAlias(0, g->dataref, spec, changed);
        if (changed)
            tb_DisposePtr(changed);
        return !err || err == fnfErrS;
    }
    return false;
}

static void dispose_movie(seqgrab *g)
{
    if (g->movie)
        tb_DisposeMovie(g->movie);
    g->movie = 0;
}

/* The movie and its file for a recording. */
static int16_t make_movie(seqgrab *g)
{
    dispose_movie(g);
    g->movie_res = -1;
    g->movie_file = false;
    if (g->where & seqGrabDontMakeMovie)
        return noErr;
    gaddr s = scratch_new(80 + 8);
    if (!s)
        return memFullErr;
    int16_t err = noErr;
    if (output_spec(g, s)) {
        int32_t flags = (int32_t)(1u << 31); /* createMovieFileDeleteCurFile */
        if (g->where & seqGrabDontAddMovieResource)
            flags |= 1 << 28; /* createMovieFileDontCreateResFile */
        if ((g->where & seqGrabAppendToFile) && spec_exists(s))
            LOGF(LOG_UNIMPL, "SGStartRecord: seqGrabAppendToFile makes the file again\n");
        wr16(s + 72, (uint16_t)-1);
        err = tb_CreateMovieFile(s, (int32_t)fourcc("TVOD"), -1 /* smSystemScript */, flags, s + 72, s + 76);
        if (!err) {
            g->movie = rd32(s + 76);
            g->movie_res = (int16_t)rd16(s + 72);
            g->movie_file = true;
            gget(g->movie_spec, s, 70);
        }
    } else {
        g->movie = (gaddr)tb_NewMovie(1 /* newMovieActive */);
        if (!g->movie)
            err = tb_GetMoviesError() ? tb_GetMoviesError() : memFullErr;
    }
    tb_DisposePtr(s);
    if (!err && g->movie)
        tb_SetMovieTimeScale((int32_t)g->movie, 600);
    return err;
}

static sgoutput *output_of(seqgrab *g, uint32_t out)
{
    uint32_t i = out - OUTPUT_TAG;
    return (out & 0xFFFF0000u) == OUTPUT_TAG && i < MAX_OUTPUTS && g->outputs[i].used ? &g->outputs[i] : NULL;
}

/* The channel's track and media in the movie: its data in the movie's
 * file, or its output's. */
static int16_t make_track(seqgrab *g, sgchan *ch)
{
    ch->track = ch->media = 0;
    if (!g->movie)
        return noErr;
    gaddr dataref = 0;
    uint32_t type = 0;
    sgoutput *o = ch->output ? output_of(g, ch->output) : NULL;
    if (o) {
        dataref = o->dataref;
        type = o->type;
    } else if (!g->movie_file && g->dataref && g->dataref_type != fourcc("alis")) {
        dataref = g->dataref;
        type = g->dataref_type;
    }
    if (ch->kind == CH_VIDEO) {
        qrect r = ch->cbuffer ? ch->cbuffer_rect : ch->bounds;
        ch->track = tb_NewMovieTrack((int32_t)g->movie, (int32_t)rect_w(r) << 16, (int32_t)rect_h(r) << 16, 0);
        if (ch->track)
            ch->media = tb_NewTrackMedia(ch->track, (int32_t)fourcc("vide"), 600, (int32_t)dataref, (int32_t)type);
    } else {
        ch->track = tb_NewMovieTrack((int32_t)g->movie, 0, 0, ch->volume);
        if (ch->track)
            ch->media = tb_NewTrackMedia(ch->track, (int32_t)fourcc("soun"), (int32_t)(ch->rate >> 16),
                                         (int32_t)dataref, (int32_t)type);
        if (!ch->desc)
            ch->desc = tb_NewHandle(0, false, true);
        if (ch->desc)
            sound_sample_description(ch, ch->desc);
    }
    if (!ch->media)
        return tb_GetMoviesError() ? tb_GetMoviesError() : memFullErr;
    return tb_BeginMediaEdits(ch->media);
}

static int16_t finish_track(sgchan *ch)
{
    if (!ch->media)
        return noErr;
    tb_EndMediaEdits(ch->media);
    int32_t d = tb_GetMediaDuration(ch->media);
    int16_t err = d > 0 ? tb_InsertMediaIntoTrack(ch->track, 0, 0, d, 0x10000) : noErr;
    ch->track = ch->media = 0;
    return err;
}

/* Everything stops: previews end, a recording's movie is finished (its
 * movie resource added unless asked not to) and its file closed. */
static int16_t grabber_stop(seqgrab *g)
{
    int16_t err = noErr;
    bool recording = g->mode == MODE_RECORD;
    for (int i = 0; i < g->nchans; i++) {
        uint32_t c = g->chans[i];
        sgchan *ch = chan_of(c);
        int16_t e = ch ? chan_stop(g, c, ch) : (int16_t)chan_call(c, "SGStop", 0, 0);
        if (!err && e)
            err = e;
        if (ch && recording) {
            e = finish_track(ch);
            if (!err && e)
                err = e;
        }
    }
    if (recording && g->movie_file) {
        if (!(g->where & seqGrabDontAddMovieResource) && g->movie_res != -1) {
            gaddr id = scratch_new(2);
            if (id) {
                int16_t e = tb_AddMovieResource((int32_t)g->movie, g->movie_res, id, 0);
                g->last_res_id = (int16_t)rd16(id);
                tb_DisposePtr(id);
                if (!err && e)
                    err = e;
            }
        }
        if (g->movie_res != -1)
            tb_CloseMovieFile(g->movie_res);
        g->movie_res = -1;
    }
    if (g->time_base)
        tb_SetTimeBaseRate(g->time_base, 0);
    g->mode = MODE_IDLE;
    g->time_up = false;
    return err;
}

static int16_t grabber_start(seqgrab *g, bool record)
{
    if (g->mode != MODE_IDLE)
        grabber_stop(g);
    if (!g->port) {
        gaddr s = scratch_new(8);
        if (s) {
            tb_GetGWorld(s, s + 4);
            g->port = rd32(s);
            g->gdh = rd32(s + 4);
            tb_DisposePtr(s);
        }
    }
    g->error = 0;
    g->time_up = false;
    g->nrefs = 0;
    int16_t err = record ? make_movie(g) : noErr;
    if (err)
        return err;
    tb_SetTimeBaseValue(g->time_base, 0, 600);
    tb_SetTimeBaseRate(g->time_base, g->pause ? 0 : 0x10000);
    g->mode = record ? MODE_RECORD : MODE_PREVIEW;
    int32_t want = record ? seqGrabRecord : seqGrabPreview;
    for (int i = 0; i < g->nchans && !err; i++) {
        uint32_t c = g->chans[i];
        sgchan *ch = chan_of(c);
        if (!ch) {
            gaddr u = scratch_new(4);
            int32_t usage = u && !chan_call(c, "SGGetChannelUsage", u, 0) ? (int32_t)rd32(u) : 0;
            if (u)
                tb_DisposePtr(u);
            if (usage & want)
                err = (int16_t)chan_call(c, record ? "SGStartRecord" : "SGStartPreview", 0, 0);
            continue;
        }
        bool rec = record && (ch->usage & seqGrabRecord);
        bool show = record ? (ch->usage & seqGrabPlayDuringRecord) : (ch->usage & seqGrabPreview);
        if (!rec && !show)
            continue;
        if (rec)
            err = make_track(g, ch);
        if (!err)
            err = chan_start(g, c, ch, rec);
    }
    if (err) {
        grabber_stop(g);
        dispose_movie(g);
    }
    return err;
}

static int32_t grabber_idle(seqgrab *g)
{
    if (g->mode == MODE_IDLE)
        return noErr;
    if (g->error)
        return g->error;
    if (g->mode == MODE_RECORD && g->max_ticks) {
        int32_t limit = (int32_t)((int64_t)g->max_ticks * 10);
        if (sg_now(g) >= limit) {
            if (!g->time_up) {
                g->time_up = true;
                tb_SetTimeBaseRate(g->time_base, 0);
                tb_SetTimeBaseValue(g->time_base, limit, 600);
            }
            return grabTimeComplete;
        }
    }
    if (g->pause) /* paused (or for a menu): no frames, the preview kept as it is */
        return noErr;
    for (int i = 0; i < g->nchans; i++) {
        uint32_t c = g->chans[i];
        sgchan *ch = chan_of(c);
        int32_t err = ch ? chan_idle(g, c, ch) : chan_call(c, "SGIdle", 0, 0);
        if (err) {
            stop_with(g, (int16_t)err);
            return err;
        }
    }
    return noErr;
}

static int16_t new_channel(seqgrab *g, uint32_t sg, uint32_t comp, gaddr out)
{
    if (out)
        wr32(out, 0);
    if (g->nchans >= MAX_CHANNELS)
        return noDeviceForChannel;
    int16_t err = 0;
    uint32_t c = components_open_component(comp, &err);
    if (!c)
        return err ? err : couldntGetRequiredComponent;
    int32_t r = chan_call(c, "SGInitChannel", sg, 0);
    if (r) {
        components_close(c);
        return (int16_t)r;
    }
    g->chans[g->nchans++] = c;
    if (out)
        wr32(out, c);
    return noErr;
}

static void dispose_channel(seqgrab *g, uint32_t c)
{
    for (int i = 0; i < g->nchans; i++)
        if (g->chans[i] == c) {
            sgchan *ch = chan_of(c);
            if (ch && ch->active)
                chan_stop(g, c, ch);
            memmove(&g->chans[i], &g->chans[i + 1], (size_t)(g->nchans - i - 1) * sizeof g->chans[0]);
            g->nchans--;
            components_close(c);
            return;
        }
}

/* SGGrabPict: a fresh frame from the first video channel (or the one in
 * its buffer, grabPictCurrentImage) as a picture of the bounds' size. */
static int16_t grab_pict(seqgrab *g, gaddr picp, gaddr boundsp, int16_t depth, int32_t flags)
{
    if (!picp)
        return paramErrS;
    wr32(picp, 0);
    sgchan *ch = NULL;
    for (int i = 0; i < g->nchans && !ch; i++) {
        sgchan *c = chan_of(g->chans[i]);
        if (c && c->kind == CH_VIDEO)
            ch = c;
    }
    if (!ch)
        return noDeviceForChannel;
    qrect b = boundsp ? qrect_get(boundsp) : ch->bounds;
    int16_t w = rect_w(b), h = rect_h(b);
    if (w <= 0 || h <= 0)
        return paramErrS;
    int16_t err = video_open_vdig(ch);
    if (err)
        return err;
    gaddr pixels;
    gaddr world = new_world(w, h, depth > 0 && depth <= 32 ? depth : 32, &pixels);
    if (!world)
        return notEnoughMemoryToGrab;
    qrect r = { 0, 0, h, w };
    if ((flags & grabPictCurrentImage) && ch->buffer && ch->have_frame) {
        copy_bits(ch->buffer + 2, ch->buffer_rect, world, 0, r, 0);
    } else {
        /* A frame of its own, the channel's buffers set again after. */
        gaddr s = scratch_new(16 + 36);
        gaddr list = tb_NewHandle(22, false, true);
        if (s && list) {
            qrect_put(s, ch->video_rect);
            vd_call(ch->vdig, "VDSetDigitizerRect", s, 0, 0, 0);
            qrect_put(s + 8, r);
            tb_RectMatrix(s + 16, s, s + 8);
            gaddr p = rd32(list);
            wr16(p, 1);
            wr32(p + 2, s + 16);
            wr32(p + 10, tb_GetGWorldPixMap(world));
            vd_call(ch->vdig, "VDSetupBuffers", list, 0, 0, 0);
            vd_call(ch->vdig, "VDGrabOneFrameAsync", 0, 0, 0, 0);
            vd_call(ch->vdig, "VDReleaseAsyncBuffers", 0, 0, 0, 0);
        }
        if (s)
            tb_DisposePtr(s);
        if (list)
            tb_DisposeHandle(list);
        if (ch->buffer) {
            dispose_world(&ch->buffer, &ch->buffer_pixels);
            video_setup_buffers(ch);
        }
    }
    /* The picture: the world copied onto itself while one is recorded. */
    gaddr s = scratch_new(64);
    if (!s) {
        dispose_world(&world, &pixels);
        return memFullErr;
    }
    tb_GetGWorld(s, s + 4);
    tb_SetGWorld(world, 0);
    qrect_put(s + 8, r);
    wr32(s + 16, 0xFFFE0000); /* OpenCPicParams: srcRect, hRes, vRes, version -2, reserved */
    qrect_put(s + 16, r);
    wr32(s + 24, 72u << 16);
    wr32(s + 28, 72u << 16);
    wr16(s + 32, 0xFFFE);
    wr16(s + 34, 0);
    wr32(s + 36, 0);
    gaddr pic = tb_OpenCPicture(s + 16);
    if (pic) {
        tb_ClipRect(s + 8);
        tb_CopyBits(world + 2, world + 2, s + 8, s + 8, 0 /* srcCopy */, 0);
        tb_ClosePicture();
    }
    tb_SetGWorld(rd32(s), rd32(s + 4));
    tb_DisposePtr(s);
    dispose_world(&world, &pixels);
    if (!pic)
        return memFullErr;
    wr32(picp, pic);
    return noErr;
}

/* ---- The settings dialog ---- */

enum {
    itemOK = 1, itemCancel,
    /* video */
    vLabelCompressor = 3, vNone, vAnimation, vJPEG, vLabelQuality, vLow, vNormal, vHigh, vBest, vLabelRate, vRate,
    vLabelSource, vSource, vItems = vSource,
    /* sound */
    sLabelRate = 3, s11, s22, s44, sLabelSize, s8, s16, sMono, sStereo, sLabelSource, sSource, sItems = sSource,
};

static gaddr dialog, dialog_filter, filter_stub;
static int32_t dialog_refcon;

static int16_t ditl_item(gaddr p, qrect r, uint8_t type, const char *text)
{
    size_t n = strlen(text);
    wr32(p, 0);
    qrect_put(p + 4, r);
    wr8(p + 12, type);
    wr8(p + 13, (uint8_t)n);
    gput(p + 14, text, (uint32_t)n);
    return (int16_t)(14 + (((uint32_t)n + 1) & ~1u));
}

static gaddr item_handle(int item)
{
    gaddr s = scratch_new(16);
    if (!s)
        return 0;
    tb_GetDialogItem(dialog, (int16_t)item, s, s + 2, s + 6);
    gaddr h = rd32(s + 2);
    tb_DisposePtr(s);
    return h;
}

static void set_value(int item, int v)
{
    gaddr h = item_handle(item);
    if (h)
        tb_SetControlValue(h, (int16_t)v);
}

static void radio(int first, int last, int on)
{
    for (int i = first; i <= last; i++)
        set_value(i, i == on);
}

static bool value_of(int item)
{
    gaddr h = item_handle(item);
    return h && tb_GetControlValue(h);
}

/* The program's filter first (pascal Boolean (DialogRef, EventRecord *,
 * short *itemHit, long refCon)), then Return and Escape. */
static void settings_filter(cpu68k *c, uint16_t tw)
{
    (void)tw;
    uint32_t ret = cpu_pop32(c);
    gaddr itemp = cpu_pop32(c), evt = cpu_pop32(c), d = cpu_pop32(c);
    bool r = false;
    if (dialog_filter) {
        uint32_t args[4] = { d, evt, itemp, (uint32_t)dialog_refcon };
        r = (mm_call(dialog_filter, uppSGModalFilterProcInfo, args, 4) & 0xFF) != 0;
    }
    if (!r && rd16(evt) == 3 /* keyDown */) {
        uint8_t ch = (uint8_t)rd32(evt + 2);
        if (ch == 13 || ch == 3) {
            wr16(itemp, itemOK);
            r = true;
        } else if (ch == 27) {
            wr16(itemp, itemCancel);
            r = true;
        }
    }
    wr16(c->a[7], r ? 0x0100 : 0);
    cpu_push32(c, ret);
}

static gaddr build_dialog(sgchan *ch)
{
    bool video = ch->kind == CH_VIDEO;
    int n = video ? vItems : sItems;
    gaddr ditl = tb_NewHandle(2 + n * (14 + 32), false, true);
    if (!ditl)
        return 0;
    gaddr p = rd32(ditl) + 2;
    p += (gaddr)ditl_item(p, (qrect){ 196, 250, 216, 320 }, 4, "OK");
    p += (gaddr)ditl_item(p, (qrect){ 196, 166, 216, 236 }, 4, "Cancel");
    if (video) {
        p += (gaddr)ditl_item(p, (qrect){ 12, 12, 28, 100 }, 8 | 0x80, "Compressor:");
        p += (gaddr)ditl_item(p, (qrect){ 12, 104, 28, 164 }, 4 | 2, "None");
        p += (gaddr)ditl_item(p, (qrect){ 12, 166, 28, 250 }, 4 | 2, "Animation");
        p += (gaddr)ditl_item(p, (qrect){ 12, 252, 28, 330 }, 4 | 2, "Photo - JPEG");
        p += (gaddr)ditl_item(p, (qrect){ 44, 12, 60, 100 }, 8 | 0x80, "Quality:");
        p += (gaddr)ditl_item(p, (qrect){ 44, 104, 60, 160 }, 4 | 2, "Low");
        p += (gaddr)ditl_item(p, (qrect){ 44, 162, 60, 226 }, 4 | 2, "Normal");
        p += (gaddr)ditl_item(p, (qrect){ 44, 228, 60, 280 }, 4 | 2, "High");
        p += (gaddr)ditl_item(p, (qrect){ 44, 282, 60, 330 }, 4 | 2, "Best");
        p += (gaddr)ditl_item(p, (qrect){ 80, 12, 96, 150 }, 8 | 0x80, "Frames per second:");
        p += (gaddr)ditl_item(p, (qrect){ 80, 156, 96, 196 }, 16, "");
        p += (gaddr)ditl_item(p, (qrect){ 116, 12, 132, 100 }, 8 | 0x80, "Source:");
        ditl_item(p, (qrect){ 116, 104, 132, 330 }, 8 | 0x80, "");
    } else {
        p += (gaddr)ditl_item(p, (qrect){ 12, 12, 28, 100 }, 8 | 0x80, "Rate:");
        p += (gaddr)ditl_item(p, (qrect){ 12, 104, 28, 174 }, 4 | 2, "11 kHz");
        p += (gaddr)ditl_item(p, (qrect){ 12, 176, 28, 246 }, 4 | 2, "22 kHz");
        p += (gaddr)ditl_item(p, (qrect){ 12, 248, 28, 330 }, 4 | 2, "44.1 kHz");
        p += (gaddr)ditl_item(p, (qrect){ 44, 12, 60, 100 }, 8 | 0x80, "Sample:");
        p += (gaddr)ditl_item(p, (qrect){ 44, 104, 60, 174 }, 4 | 2, "8-bit");
        p += (gaddr)ditl_item(p, (qrect){ 44, 176, 60, 246 }, 4 | 2, "16-bit");
        p += (gaddr)ditl_item(p, (qrect){ 68, 104, 84, 174 }, 4 | 2, "Mono");
        p += (gaddr)ditl_item(p, (qrect){ 68, 176, 84, 246 }, 4 | 2, "Stereo");
        p += (gaddr)ditl_item(p, (qrect){ 116, 12, 132, 100 }, 8 | 0x80, "Source:");
        ditl_item(p, (qrect){ 116, 104, 132, 330 }, 8 | 0x80, "Built-in");
    }
    wr16(rd32(ditl), (uint16_t)(n - 1));
    gaddr s = scratch_new(32);
    if (!s)
        return 0;
    int16_t top = 80, left = (int16_t)((g_screen_width - 344) / 2);
    qrect_put(s, (qrect){ top, left, (int16_t)(top + 228), (int16_t)(left + 344) });
    put_pstr(s + 8, video ? "Video Settings" : "Sound Settings");
    gaddr d = tb_NewDialog(0, s, s + 8, 1, 5 /* movableDBoxProc */, 0xFFFFFFFF, 0, 0, ditl);
    tb_DisposePtr(s);
    return d;
}

static void item_text(int item, const char *text)
{
    gaddr h = item_handle(item);
    gaddr s = scratch_new(256);
    if (h && s) {
        put_pstr(s, text);
        tb_SetDialogItemText(h, s);
    }
    if (s)
        tb_DisposePtr(s);
}

static void show_settings(sgchan *ch)
{
    if (ch->kind == CH_VIDEO) {
        radio(vNone, vJPEG, ch->ctype == RAW ? vNone : ch->ctype == JPEG ? vJPEG : vAnimation);
        int q = ch->spatial;
        radio(vLow, vBest, q >= 0x3FF ? vBest : q >= 0x300 ? vHigh : q >= 0x200 ? vNormal : vLow);
        char text[16];
        int fps = ch->frame_rate > 0 ? (ch->frame_rate + 0x8000) >> 16 : 30;
        snprintf(text, sizeof text, "%d", fps);
        item_text(vRate, text);
        char name[64] = "";
        if (ch->vdig)
            components_name(components_component_of(ch->vdig), name, sizeof name);
        item_text(vSource, name);
        tb_SelectDialogItemText(dialog, vRate, 0, 32767);
    } else {
        double hz = sound_hz(ch);
        radio(s11, s44, hz < 16000 ? s11 : hz < 33000 ? s22 : s44);
        radio(s8, s16, ch->sample_size == 16 ? s16 : s8);
        radio(sMono, sStereo, ch->channels == 2 ? sStereo : sMono);
    }
}

static void take_settings(sgchan *ch)
{
    if (ch->kind == CH_VIDEO) {
        ch->ctype = value_of(vNone) ? RAW : value_of(vJPEG) ? JPEG : RLE;
        ch->compressor = 0;
        ch->spatial = value_of(vBest) ? 0x3FF : value_of(vHigh) ? 0x300 : value_of(vNormal) ? 0x200 : 0x100;
        ch->temporal = ch->ctype == RLE ? ch->spatial : 0;
        gaddr h = item_handle(vRate), s = scratch_new(256 + 4);
        if (h && s) {
            tb_GetDialogItemText(h, s);
            uint32_t n = 0;
            tb_StringToNum(s, &n);
            int32_t fps = (int32_t)n;
            ch->frame_rate = fps > 0 && fps < 30 ? fps << 16 : 0;
        }
        if (s)
            tb_DisposePtr(s);
    } else {
        ch->rate = value_of(s11) ? 0x2B7745D1u : value_of(s44) ? 0xAC440000u : RATE_22K;
        ch->sample_size = value_of(s16) ? 16 : 8;
        ch->channels = value_of(sStereo) ? 2 : 1;
        ch->compression = ch->sample_size == 16 ? TWOS : RAW;
    }
}

static int16_t settings_dialog(seqgrab *g, uint32_t c, gaddr proc, int32_t refcon)
{
    sgchan *ch = chan_of(c);
    for (int i = 0; i < g->nchans && !ch; i++) /* nil: the first of ours */
        ch = chan_of(g->chans[i]);
    if (!ch)
        return badSGChannel;
    if (dialog)
        return cantDoThatInCurrentMode;
    dialog = build_dialog(ch);
    if (!dialog)
        return memFullErr;
    tb_SetDialogDefaultItem(dialog, itemOK);
    tb_SetDialogCancelItem(dialog, itemCancel);
    if (!filter_stub)
        filter_stub = native_register(settings_filter, "SGSettingsFilter", 0);
    dialog_filter = proc;
    dialog_refcon = refcon;
    show_settings(ch);
    gaddr hit = scratch_new(2);
    int16_t n = 0;
    while (hit && !g_cpu->halted) {
        tb_ModalDialog(filter_stub, hit);
        n = (int16_t)rd16(hit);
        if (n == itemOK || n == itemCancel)
            break;
        if (ch->kind == CH_VIDEO) {
            if (n >= vNone && n <= vJPEG)
                radio(vNone, vJPEG, n);
            else if (n >= vLow && n <= vBest)
                radio(vLow, vBest, n);
        } else {
            if (n >= s11 && n <= s44)
                radio(s11, s44, n);
            else if (n == s8 || n == s16)
                radio(s8, s16, n);
            else if (n == sMono || n == sStereo)
                radio(sMono, sStereo, n);
        }
    }
    if (n == itemOK)
        take_settings(ch);
    tb_DisposeDialog(dialog);
    dialog = 0;
    dialog_filter = 0;
    if (hit)
        tb_DisposePtr(hit);
    if (n == itemOK && ch->kind == CH_VIDEO && ch->active)
        video_setup_buffers(ch);
    return n == itemOK ? noErr : userCanceledErrS;
}

/* ---- Settings of the whole grabber ----
 * Its user data holds a 'chan' item per channel: the channel's type, then
 * its own user data flattened (PutUserDataIntoHandle). */

static int16_t channel_settings_get(uint32_t c, gaddr udp)
{
    if (!udp)
        return paramErrS;
    sgchan *ch = chan_of(c);
    int16_t err = tb_NewUserData(udp);
    if (err)
        return err;
    if (ch)
        chan_settings_out(ch, (int32_t)rd32(udp));
    return noErr;
}

static int16_t channel_settings_set(uint32_t c, int32_t ud)
{
    sgchan *ch = chan_of(c);
    if (ch && ud)
        chan_settings_in(ch, ud);
    return noErr;
}

static int16_t grabber_settings_get(seqgrab *g, gaddr udp)
{
    if (!udp)
        return paramErrS;
    int16_t err = tb_NewUserData(udp);
    if (err)
        return err;
    int32_t ud = (int32_t)rd32(udp);
    gaddr s = scratch_new(4);
    for (int i = 0; i < g->nchans && s; i++) {
        sgchan *ch = chan_of(g->chans[i]);
        if (!ch)
            continue;
        if (channel_settings_get(g->chans[i], s))
            continue;
        int32_t cud = (int32_t)rd32(s);
        gaddr flat = tb_NewHandle(0, false, false);
        if (flat && !tb_PutUserDataIntoHandle(cud, (int32_t)flat)) {
            gaddr item = tb_NewHandle(4 + tb_GetHandleSize(flat), false, false);
            if (item) {
                wr32(rd32(item), ch->kind == CH_VIDEO ? fourcc("vide") : fourcc("soun"));
                gmemcpy(rd32(item) + 4, rd32(flat), (uint32_t)tb_GetHandleSize(flat));
                tb_AddUserData(ud, (int32_t)item, (int32_t)fourcc("chan"));
                tb_DisposeHandle(item);
            }
        }
        if (flat)
            tb_DisposeHandle(flat);
        tb_DisposeUserData(cud);
    }
    if (s)
        tb_DisposePtr(s);
    return noErr;
}

/* Channels made again from the settings: the ones there were are
 * disposed. */
static int16_t grabber_settings_set(seqgrab *g, uint32_t sg, int32_t ud)
{
    if (!ud)
        return paramErrS;
    if (g->mode != MODE_IDLE)
        grabber_stop(g);
    while (g->nchans)
        dispose_channel(g, g->chans[g->nchans - 1]);
    int n = tb_CountUserDataType(ud, (int32_t)fourcc("chan"));
    gaddr s = scratch_new(8);
    int16_t err = s ? noErr : memFullErr;
    for (int i = 1; i <= n && !err; i++) {
        gaddr item = tb_NewHandle(0, false, false);
        if (!item || tb_GetUserData(ud, (int32_t)item, (int32_t)fourcc("chan"), i) || tb_GetHandleSize(item) < 4) {
            if (item)
                tb_DisposeHandle(item);
            continue;
        }
        uint32_t type = rd32(rd32(item));
        uint32_t comp = components_find_next(0, fourcc("sgch"), type, 0);
        err = comp ? new_channel(g, sg, comp, s) : noDeviceForChannel;
        if (!err) {
            gaddr flat = tb_NewHandle(tb_GetHandleSize(item) - 4, false, false);
            if (flat) {
                gmemcpy(rd32(flat), rd32(item) + 4, (uint32_t)tb_GetHandleSize(flat));
                if (!tb_NewUserDataFromHandle((int32_t)flat, s + 4)) {
                    channel_settings_set(rd32(s), (int32_t)rd32(s + 4));
                    tb_DisposeUserData((int32_t)rd32(s + 4));
                }
                tb_DisposeHandle(flat);
            }
        }
        tb_DisposeHandle(item);
    }
    if (s)
        tb_DisposePtr(s);
    return err;
}

/* ---- Calls from channels: data and frame references ---- */

/* SGWriteMovieData: bytes appended to the movie file's data fork; the
 * offset they went at. */
static int16_t write_movie_data(seqgrab *g, gaddr p, uint32_t len, gaddr offp)
{
    if (!g->movie_file)
        return cantDoThatInCurrentMode;
    gaddr s = scratch_new(80 + 80);
    if (!s)
        return memFullErr;
    gput(s + 80, g->movie_spec, 70);
    int16_t err = tb_FSpOpenDF(s + 80, 3 /* fsRdWrPerm */, s);
    int16_t ref = (int16_t)rd16(s);
    if (!err) {
        gaddr pb = s + 2;
        gmemset(pb, 0, 78);
        wr16(pb + 24, (uint16_t)ref);
        err = tb_PBGetEOF(pb, false);
        uint32_t eof = rd32(pb + 28);
        if (!err) {
            wr16(pb + 44, 1); /* fsFromStart */
            wr32(pb + 46, eof);
            wr32(pb + 32, p);
            wr32(pb + 36, len);
            err = tb_PBWrite(pb, false);
        }
        if (!err)
            put32(offp, eof);
        gmemset(pb, 0, 78);
        wr16(pb + 24, (uint16_t)ref);
        tb_PBClose(pb, false);
    }
    tb_DisposePtr(s);
    return err;
}

static int16_t add_frame_ref(seqgrab *g, uint64_t off, int32_t time, int32_t size, uint32_t c, int32_t refcon,
                             uint32_t out)
{
    if (!g->refs)
        g->refs = bb_malloc(MAX_REFS * sizeof *g->refs, BB_BYTES);
    if (!g->refs || g->nrefs >= MAX_REFS)
        return memFullErr;
    g->refs[g->nrefs++] = (frameref){ off, time, size, refcon, c, out };
    return noErr;
}

/* The channel's frame after frameNumber (-1: its first), and how long it
 * lasts (until the next; 0 for the last). */
static int16_t next_frame_ref(seqgrab *g, uint32_t c, gaddr numberp, frameref *out, int32_t *duration)
{
    int32_t after = numberp ? (int32_t)rd32(numberp) : -1, seen = -1;
    for (int i = 0; i < g->nrefs; i++) {
        if (g->refs[i].channel != c)
            continue;
        if (++seen <= after)
            continue;
        *out = g->refs[i];
        *duration = 0;
        for (int j = i + 1; j < g->nrefs; j++)
            if (g->refs[j].channel == c) {
                *duration = g->refs[j].time - g->refs[i].time;
                break;
            }
        put32(numberp, (uint32_t)seen);
        return noErr;
    }
    return paramErrS;
}

/* ---- The grabber's calls ---- */

static int32_t grabber_open(qtc_call *k)
{
    seqgrab *g = k->self;
    g->time_base = tb_NewTimeBase();
    g->movie_res = -1;
    return g->time_base ? noErr : memFullErr;
}

static void grabber_close(seqgrab *g)
{
    if (g->mode != MODE_IDLE)
        grabber_stop(g);
    while (g->nchans)
        dispose_channel(g, g->chans[g->nchans - 1]);
    dispose_movie(g);
    dispose_handle(&g->dataref);
    for (int i = 0; i < MAX_OUTPUTS; i++)
        if (g->outputs[i].used)
            dispose_handle(&g->outputs[i].dataref);
    if (g->time_base)
        tb_DisposeTimeBase(g->time_base);
    bb_free(g->refs);
    g->refs = NULL;
}

static int32_t grabber_fn(qtc_call *k)
{
    seqgrab *g = k->self;
    const uint32_t *a = k->a;
    if (!k->call) {
        if (k->what == kQTCOpen)
            return grabber_open(k);
        if (k->what == kQTCClose) {
            grabber_close(g);
            return noErr;
        }
        if (k->what == kQTCVersion)
            return 0x00030000;
        return qtcBadSelector;
    }
    switch ((uint16_t)k->what) {
    case 0x01: /* SGInitialize */
        if (!g->port) {
            gaddr s = scratch_new(8);
            if (s) {
                tb_GetGWorld(s, s + 4);
                g->port = rd32(s);
                g->gdh = rd32(s + 4);
                tb_DisposePtr(s);
            }
        }
        return noErr;
    case 0x02: /* SGSetDataOutput(FSSpec *, whereFlags) */
        if (g->mode == MODE_RECORD)
            return cantDoThatInCurrentMode;
        g->has_spec = a[0] != 0;
        if (a[0])
            gget(g->spec, a[0], 70);
        g->where = (int32_t)a[1];
        dispose_handle(&g->dataref);
        g->dataref_type = 0;
        return noErr;
    case 0x03: /* SGGetDataOutput(FSSpec *, long *) */
        if (a[0] && g->has_spec)
            gput(a[0], g->spec, 70);
        put32(a[1], (uint32_t)g->where);
        return noErr;
    case 0x04: /* SGSetGWorld(CGrafPtr, GDHandle): nil the current port */
        if (a[0]) {
            g->port = a[0];
            g->gdh = a[1];
        } else {
            gaddr s = scratch_new(8);
            if (s) {
                tb_GetGWorld(s, s + 4);
                g->port = rd32(s);
                g->gdh = rd32(s + 4);
                tb_DisposePtr(s);
            }
        }
        return noErr;
    case 0x05:
        put32(a[0], g->port);
        put32(a[1], g->gdh);
        return noErr;
    case 0x06: { /* SGNewChannel(channelType, SGChannel *) */
        uint32_t comp = components_find_next(0, fourcc("sgch"), a[0], 0);
        if (!comp) {
            put32(a[1], 0);
            return noDeviceForChannel;
        }
        return new_channel(g, k->ci, comp, a[1]);
    }
    case 0x07: /* SGDisposeChannel */
        dispose_channel(g, a[0]);
        return noErr;
    case 0x10: /* SGStartPreview */
        return grabber_start(g, false);
    case 0x11: /* SGStartRecord */
        return grabber_start(g, true);
    case 0x12: /* SGIdle */
        return grabber_idle(g);
    case 0x13: /* SGStop */
        return grabber_stop(g);
    case 0x14: { /* SGPause(Byte) */
        uint8_t p = (uint8_t)a[0];
        g->pause = p;
        if (g->mode == MODE_RECORD && !g->time_up)
            tb_SetTimeBaseRate(g->time_base, p ? 0 : 0x10000);
        for (int i = 0; i < g->nchans; i++)
            if (!chan_of(g->chans[i]))
                chan_call(g->chans[i], "SGPause", p, 0);
        return noErr;
    }
    case 0x15: /* SGPrepare(prepareForPreview, prepareForRecord) */
    case 0x16: /* SGRelease */
        return noErr;
    case 0x17: /* SGGetMovie */
        return (int32_t)g->movie;
    case 0x18: /* SGSetMaximumRecordTime(ticks) */
        g->max_ticks = a[0];
        return noErr;
    case 0x19:
        put32(a[0], g->max_ticks);
        return noErr;
    case 0x1A: /* SGGetStorageSpaceRemaining(unsigned long *bytes) */
        put32(a[0], 0x40000000);
        return noErr;
    case 0x1B: { /* SGGetTimeRemaining(long *ticksLeft) */
        int32_t left = 0x7FFFFFFF;
        if (g->max_ticks)
            left = (int32_t)g->max_ticks - (g->mode == MODE_RECORD ? sg_now(g) / 10 : 0);
        put32(a[0], (uint32_t)(left < 0 ? 0 : left));
        return noErr;
    }
    case 0x1C: /* SGGrabPict(PicHandle *, Rect *, depth, flags) */
        return grab_pict(g, a[0], a[1], (int16_t)a[2], (int32_t)a[3]);
    case 0x1D:
        put16(a[0], (uint16_t)g->last_res_id);
        return noErr;
    case 0x1E:
        g->flags = (int32_t)a[0];
        return noErr;
    case 0x1F:
        put32(a[0], (uint32_t)g->flags);
        return noErr;
    case 0x20: /* SGSetDataProc(proc, refCon) */
        g->data_proc = a[0];
        g->data_refcon = (int32_t)a[1];
        return noErr;
    case 0x21: /* SGNewChannelFromComponent(SGChannel *, Component) */
        return new_channel(g, k->ci, a[1], a[0]);
    case 0x22: /* SGDisposeDeviceList */
        if (a[0])
            tb_DisposeHandle(a[0]);
        return noErr;
    case 0x23: { /* SGAppendDeviceListToMenu(list, MenuRef) */
        if (!a[0] || !rd32(a[0]) || !a[1])
            return paramErrS;
        gaddr p = rd32(a[0]);
        int n = (int16_t)rd16(p), sel = (int16_t)rd16(p + 2);
        gaddr s = scratch_new(256);
        if (!s)
            return memFullErr;
        for (int i = 0; i < n; i++) {
            int16_t before = tb_CountMItems(a[1]);
            put_pstr(s, " ");
            tb_AppendMenu(a[1], s);
            gaddr e = rd32(a[0]) + 8 + (gaddr)i * 80;
            gmemcpy(s, e, (uint32_t)rd8(e) + 1);
            tb_SetMenuItemText(a[1], (int16_t)(before + 1), s);
            if (i == sel)
                tb_CheckItem(a[1], (int16_t)(before + 1), 1);
            if (rd32(e + 68) & 1) /* sgDeviceNameFlagDeviceUnavailable */
                tb_DisableItem(a[1], (int16_t)(before + 1));
        }
        tb_DisposePtr(s);
        return noErr;
    }
    case 0x24: /* SGSetSettings(UserData, flags) */
        return grabber_settings_set(g, k->ci, (int32_t)a[0]);
    case 0x25: /* SGGetSettings(UserData *, flags) */
        return grabber_settings_get(g, a[0]);
    case 0x26: { /* SGGetIndChannel(index, SGChannel *, OSType *) */
        int i = (int16_t)a[0];
        if (i < 1 || i > g->nchans)
            return paramErrS;
        uint32_t c = g->chans[i - 1];
        put32(a[1], c);
        uint32_t t = 0, sub = 0, m = 0;
        components_describe(components_component_of(c), &t, &sub, &m);
        put32(a[2], sub);
        return noErr;
    }
    case 0x27: { /* SGUpdate(RgnHandle) */
        for (int i = 0; i < g->nchans; i++) {
            sgchan *ch = chan_of(g->chans[i]);
            if (ch && ch->kind == CH_VIDEO && ch->have_frame && ch->active)
                step_display(ch, 0, 0, 0);
            else if (!ch)
                chan_call(g->chans[i], "SGUpdate", a[0], 0);
        }
        return noErr;
    }
    case 0x28: /* SGGetPause(Byte *) */
        if (a[0])
            wr8(a[0], g->pause);
        return noErr;
    case 0x29: /* SGSettingsDialog(c, numPanels, panelList, flags, proc, procRefNum) */
        return settings_dialog(g, a[0], a[4], (int32_t)a[5]);
    case 0x2A: /* SGGetAlignmentProc(ICMAlignmentProcRecordPtr): none */
        if (a[0]) {
            wr32(a[0], 0);
            wr32(a[0] + 4, 0);
        }
        return noErr;
    case 0x2B: /* SGSetChannelSettings(c, UserData, flags) */
        return channel_settings_set(a[0], (int32_t)a[1]);
    case 0x2C: /* SGGetChannelSettings(c, UserData *, flags) */
        return channel_settings_get(a[0], a[1]);
    case 0x2D: /* SGGetMode(Boolean *preview, Boolean *record) */
        if (a[0])
            wr8(a[0], g->mode == MODE_PREVIEW);
        if (a[1])
            wr8(a[1], g->mode == MODE_RECORD);
        return noErr;
    case 0x2E: /* SGSetDataRef(Handle, OSType, whereFlags) */
        if (g->mode == MODE_RECORD)
            return cantDoThatInCurrentMode;
        dispose_handle(&g->dataref);
        g->dataref = handle_copy(a[0]);
        g->dataref_type = a[1];
        g->where = (int32_t)a[2];
        g->has_spec = false;
        return noErr;
    case 0x2F: /* SGGetDataRef(Handle *, OSType *, long *) */
        put32(a[0], g->dataref);
        put32(a[1], g->dataref_type);
        put32(a[2], (uint32_t)g->where);
        return noErr;
    case 0x30: { /* SGNewOutput(dataRef, type, whereFlags, SGOutput *) */
        for (int i = 0; i < MAX_OUTPUTS; i++)
            if (!g->outputs[i].used) {
                g->outputs[i] = (sgoutput){ true, handle_copy(a[0]), a[1], (int32_t)a[2], 0, 0 };
                put32(a[3], OUTPUT_TAG + (uint32_t)i);
                return noErr;
            }
        return memFullErr;
    }
    case 0x31: { /* SGDisposeOutput */
        sgoutput *o = output_of(g, a[0]);
        if (!o)
            return paramErrS;
        dispose_handle(&o->dataref);
        o->used = false;
        return noErr;
    }
    case 0x32: { /* SGSetOutputFlags(output, flags) */
        sgoutput *o = output_of(g, a[0]);
        if (!o)
            return paramErrS;
        o->flags = (int32_t)a[1];
        return noErr;
    }
    case 0x33: { /* SGSetChannelOutput(c, output) */
        sgchan *ch = chan_of(a[0]);
        if (!ch)
            return badSGChannel;
        ch->output = a[1];
        return noErr;
    }
    case 0x34: /* SGGetDataOutputStorageSpaceRemaining(output, unsigned long *) */
        put32(a[1], 0x40000000);
        return noErr;
    case 0x35: { /* SGHandleUpdateEvent(EventRecord *, Boolean *handled) */
        bool handled = a[0] && rd16(a[0]) == 6 /* updateEvt */ && rd32(a[0] + 2) == g->port && g->port;
        if (handled) {
            tb_BeginUpdate(g->port);
            for (int i = 0; i < g->nchans; i++) {
                sgchan *ch = chan_of(g->chans[i]);
                if (ch && ch->kind == CH_VIDEO && ch->have_frame && ch->active)
                    step_display(ch, 0, 0, 0);
            }
            tb_EndUpdate(g->port);
        }
        if (a[1])
            wr8(a[1], handled);
        return noErr;
    }
    case 0x36: case 0x37: { /* SGSetOutputNextOutput / SGGetOutputNextOutput */
        sgoutput *o = output_of(g, a[0]);
        if (!o)
            return paramErrS;
        if (k->what == 0x36)
            o->next = a[1];
        else
            put32(a[1], o->next);
        return noErr;
    }
    case 0x38: case 0x39: { /* SGSetOutputMaximumOffset / SGGetOutputMaximumOffset (wide *) */
        sgoutput *o = output_of(g, a[0]);
        if (!o || !a[1])
            return paramErrS;
        if (k->what == 0x38) {
            o->max_offset = (uint64_t)rd32(a[1]) << 32 | rd32(a[1] + 4);
        } else {
            wr32(a[1], (uint32_t)(o->max_offset >> 32));
            wr32(a[1] + 4, (uint32_t)o->max_offset);
        }
        return noErr;
    }
    case 0x3A: { /* SGGetOutputDataReference(output, Handle *, OSType *) */
        sgoutput *o = output_of(g, a[0]);
        if (!o)
            return paramErrS;
        put32(a[1], o->dataref);
        put32(a[2], o->type);
        return noErr;
    }
    case 0x3B: { /* SGWriteExtendedMovieData(c, p, len, wide *offset, SGOutput *) */
        gaddr off = scratch_new(4);
        if (!off)
            return memFullErr;
        int16_t err = write_movie_data(g, a[1], a[2], off);
        if (a[3]) {
            wr32(a[3], 0);
            wr32(a[3] + 4, rd32(off));
        }
        put32(a[4], chan_of(a[0]) ? chan_of(a[0])->output : 0);
        tb_DisposePtr(off);
        return err;
    }
    case 0x3C: /* SGGetStorageSpaceRemaining64(wide *) */
    case 0x3D: { /* SGGetDataOutputStorageSpaceRemaining64(output, wide *) */
        gaddr w = k->what == 0x3C ? a[0] : a[1];
        if (w) {
            wr32(w, 0);
            wr32(w + 4, 0x40000000);
        }
        return noErr;
    }
    case 0x100: /* SGWriteMovieData(c, p, len, long *offset) */
        return write_movie_data(g, a[1], a[2], a[3]);
    case 0x101: { /* SGAddFrameReference(SeqGrabFrameInfoPtr): offset, time, size, channel, refCon */
        gaddr f = a[0];
        if (!f)
            return paramErrS;
        return add_frame_ref(g, rd32(f), (int32_t)rd32(f + 4), (int32_t)rd32(f + 8), rd32(f + 12),
                             (int32_t)rd32(f + 16), 0);
    }
    case 0x102: { /* SGGetNextFrameReference(frameInfo, TimeValue *duration, long *frameNumber) */
        gaddr f = a[0];
        frameref r;
        int32_t d;
        if (!f)
            return paramErrS;
        int16_t err = next_frame_ref(g, rd32(f + 12), a[2], &r, &d);
        if (err)
            return err;
        wr32(f, (uint32_t)r.offset);
        wr32(f + 4, (uint32_t)r.time);
        wr32(f + 8, (uint32_t)r.size);
        wr32(f + 16, (uint32_t)r.refcon);
        put32(a[1], (uint32_t)d);
        return noErr;
    }
    case 0x103: /* SGGetTimeBase(TimeBase *) */
        put32(a[0], (uint32_t)g->time_base);
        return noErr;
    case 0x104: /* SGSortDeviceList */
    case 0x106: /* SGChangedSource */
        return noErr;
    case 0x105: { /* SGAddMovieData(c, p, len, long *offset, chRefCon, time, writeType) */
        sgchan *ch = chan_of(a[0]);
        int16_t err = noErr;
        if (g->data_proc) {
            uint32_t args[8] = { a[0], a[1], a[2], a[3], a[4], a[5], a[6] & 0xFFFF, (uint32_t)g->data_refcon };
            err = (int16_t)mm_call(g->data_proc, uppSGDataProcInfo, args, 8);
        }
        if (!err && !(g->where & seqGrabDontMakeMovie) && g->movie_file)
            err = write_movie_data(g, a[1], a[2], a[3]);
        if (ch)
            ch->written += a[2];
        return err;
    }
    case 0x107: { /* SGAddExtendedFrameReference: wide offset, time, size, channel, refCon, output */
        gaddr f = a[0];
        if (!f)
            return paramErrS;
        uint64_t off = (uint64_t)rd32(f) << 32 | rd32(f + 4);
        return add_frame_ref(g, off, (int32_t)rd32(f + 8), (int32_t)rd32(f + 12), rd32(f + 16),
                             (int32_t)rd32(f + 20), rd32(f + 24));
    }
    case 0x108: { /* SGGetNextExtendedFrameReference */
        gaddr f = a[0];
        frameref r;
        int32_t d;
        if (!f)
            return paramErrS;
        int16_t err = next_frame_ref(g, rd32(f + 16), a[2], &r, &d);
        if (err)
            return err;
        wr32(f, (uint32_t)(r.offset >> 32));
        wr32(f + 4, (uint32_t)r.offset);
        wr32(f + 8, (uint32_t)r.time);
        wr32(f + 12, (uint32_t)r.size);
        wr32(f + 20, (uint32_t)r.refcon);
        wr32(f + 24, r.output);
        put32(a[1], (uint32_t)d);
        return noErr;
    }
    case 0x109: { /* SGAddExtendedMovieData(c, p, len, wide *offset, chRefCon, time, writeType, SGOutput *) */
        gaddr off = scratch_new(4);
        if (!off)
            return memFullErr;
        int16_t err = noErr;
        if (g->data_proc) {
            uint32_t args[8] = { a[0], a[1], a[2], off, a[4], a[5], a[6] & 0xFFFF, (uint32_t)g->data_refcon };
            err = (int16_t)mm_call(g->data_proc, uppSGDataProcInfo, args, 8);
        }
        if (!err && !(g->where & seqGrabDontMakeMovie) && g->movie_file)
            err = write_movie_data(g, a[1], a[2], off);
        if (a[3]) {
            wr32(a[3], 0);
            wr32(a[3] + 4, rd32(off));
        }
        put32(a[7], chan_of(a[0]) ? chan_of(a[0])->output : 0);
        tb_DisposePtr(off);
        return err;
    }
    case 0x10A: { /* SGAddOutputDataRefToMedia(output, Media, SampleDescriptionHandle) */
        sgoutput *o = output_of(g, a[0]);
        if (!o)
            return paramErrS;
        gaddr idx = scratch_new(2);
        int16_t err = idx ? tb_AddMediaDataRef((int32_t)a[1], idx, (int32_t)o->dataref, (int32_t)o->type) : memFullErr;
        if (idx)
            tb_DisposePtr(idx);
        return err;
    }
    }
    return qtcBadSelector;
}

static qtc_class grabber_class = {
    0x62617267 /* 'barg' */, 0, 0x6170706C /* 'appl' */, 0, "Sequence Grabber", "QuickTime's sequence grabber",
    0x00030000, { "SG" }, sizeof(seqgrab), grabber_fn, 0,
};

void qt_vdig_register(void); /* qt_vdig.c */

/* Each run: the grabber, its channels and our digitizers. */
void qt_seqgrab_register(void)
{
    dialog = dialog_filter = filter_stub = 0;
    qtc_register(&grabber_class);
    qtc_register(&video_class);
    qtc_register(&sound_class);
    qt_vdig_register();
}
