/*
 * hostvideo.h on Linux (and anywhere else with GStreamer): the host's
 * decoders for the codecs Blue Box has none of its own for, on GStreamer
 * 1.0, as the header anticipates.  A pipeline per decoder,
 *
 *   appsrc -> avdec_*  -> videoconvert -> appsink   (RGBA out, video)
 *   appsrc -> decodebin -> audioconvert -> appsink  (S16 out, sound)
 *
 * built with gst_parse_launch; the sample description's 'avcC' or 'esds'
 * becomes the stream's codec_data.  The video decoder is fed each sample (a
 * whole coded frame already) straight -- no parser, frame-threading off --
 * so it gives the picture that sample makes at once, in decoding order, as
 * VideoToolbox does; the picture is matched back to its sample by the
 * timestamp we stamp on it, and the player (qt_native.c) reorders by ctts.
 * Which codecs we claim (hostvideo_supported) follows the decoder elements
 * GStreamer actually has at run time: the base plugins and, for the real
 * codecs, gstreamer1.0-libav's avdec_* (packaging/debian/control,
 * packaging/arch/PKGBUILD).
 *
 * Still images on Linux are hostimage_linux.c's (JPEG and PNG); Motion
 * JPEG A, two JPEG fields, is decoded here on jpegdec.  macOS keeps
 * hostvideo_apple.m; a third platform without GStreamer keeps the stubs in
 * hostvideo_none.c.
 */
#if defined(__linux__)
#include "hostvideo.h"

#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>
#include <gst/video/video.h>

#include <stdlib.h>
#include <string.h>

/* Everything this file keeps is the host's (GStreamer's pipelines and
 * objects, the library's own global state), never saved: a snapshot cannot
 * carry a decoder and qt_codec.c closes the host's before a restore, as an
 * Objective-C file's state is the host's (bbstate.h). */
#pragma clang section bss = "bbhostz" data = "bbhost"

#define FOUR(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))

enum {
    AVC1 = FOUR('a', 'v', 'c', '1'), MP4V = FOUR('m', 'p', '4', 'v'), H263 = FOUR('h', '2', '6', '3'),
    S263 = FOUR('s', '2', '6', '3'), MJPA = FOUR('m', 'j', 'p', 'a'),
    MP3 = FOUR('.', 'm', 'p', '3'), MP3MS = FOUR('m', 's', 0, 0x55), MP2 = FOUR('.', 'm', 'p', '2'),
    MP1 = FOUR('.', 'm', 'p', '1'), MP4A = FOUR('m', 'p', '4', 'a'),
};

static uint32_t be16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t be32(const uint8_t *p) { return be16(p) << 16 | be16(p + 2); }

/* GStreamer started once, if it can be (thread-safe: tests touch several
 * decoders at once, and gst_init must finish before anyone reads gst_ok). */
static gboolean gst_ok;
static gsize gst_once;

static gboolean gst_ready(void)
{
    if (g_once_init_enter(&gst_once)) {
        gst_ok = gst_init_check(NULL, NULL, NULL);
        g_once_init_leave(&gst_once, 1);
    }
    return gst_ok;
}

/* Whether a factory (a decoder, a converter) is installed, cached. */
static gboolean have(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    if (f) {
        gst_object_unref(f);
        return TRUE;
    }
    return FALSE;
}

/* The decoder element each video codec wants (gstreamer1.0-libav), or NULL. */
static const char *video_decoder(uint32_t format)
{
    switch (format) {
    case AVC1: return "avdec_h264";
    case MP4V: return "avdec_mpeg4";
    case H263: case S263: return "avdec_h263";
    case MJPA: return "jpegdec";
    }
    return NULL;
}

static const char *audio_decoder(uint32_t format)
{
    switch (format) {
    case MP3: case MP3MS: case MP2: case MP1: return have("avdec_mp3") ? "avdec_mp3" : "mpg123audiodec";
    case MP4A: return "avdec_aac";
    }
    return NULL;
}

/* ---- Sample description's extension atoms ---- */

/* The extension atom of this type in the image description (past the fixed
 * header and any colour table), its payload and length; NULL if none. */
static const uint8_t *extension(const uint8_t *d, size_t n, uint32_t type, size_t *out_len)
{
    *out_len = 0;
    if (!d || n < 86)
        return NULL;
    size_t at = 86;
    int depth = (int16_t)be16(d + 82);
    if ((int16_t)be16(d + 84) == 0 && depth >= 1 && depth <= 8 && n >= 94)
        at = 86 + 8 + ((size_t)be16(d + 86 + 6) + 1) * 8;
    while (at + 8 <= n) {
        uint32_t sz = be32(d + at);
        if (sz < 8 || at + sz > n)
            break;
        if (be32(d + at + 4) == type) {
            *out_len = sz - 8;
            return d + at + 8;
        }
        at += sz;
    }
    return NULL;
}

/* An MPEG-4 (esds) or AAC (esds) descriptor's DecoderSpecificInfo (tag 5):
 * the codec_data GStreamer wants, inside the ES and DecoderConfig
 * descriptors.  cookie is the esds past its four version/flags bytes. */
static const uint8_t *dsi(const uint8_t *e, size_t n, size_t *out_len)
{
    *out_len = 0;
    size_t at = 0;
    while (at < n) {
        uint8_t tag = e[at++];
        size_t len = 0;
        for (int i = 0; i < 4 && at < n; i++) {
            uint8_t b = e[at++];
            len = len << 7 | (b & 0x7F);
            if (!(b & 0x80))
                break;
        }
        if (at + len > n)
            return NULL;
        if (tag == 0x03) {             /* ES_Descriptor: skip ES_ID (2) and flags (1) */
            at += 3;
            n = at + len - 3;
            continue;
        }
        if (tag == 0x04) {             /* DecoderConfigDescriptor: skip its 13-byte fixed part */
            at += 13;
            n = at + len - 13;
            continue;
        }
        if (tag == 0x05) {             /* DecoderSpecificInfo: the payload */
            *out_len = len;
            return e + at;
        }
        at += len;
    }
    return NULL;
}

/* codec_data as a GstBuffer, or NULL. */
static GstBuffer *codec_data(const uint8_t *p, size_t n)
{
    return p && n ? gst_buffer_new_memdup(p, n) : NULL;
}

/* ---- Video ---- */

struct frame_pend {
    guint64 idx;
    uint8_t *rgba;
    int w, h;
};

struct hostvideo_dec {
    uint32_t format;
    int w, h;
    gboolean image;            /* Motion JPEG A: decoded one sample at a time, no pipeline */
    GstElement *pipeline, *src, *sink;
    GstBus *bus;
    guint64 fed;               /* next sample's index, stamped as its timestamp */
    struct frame_pend *pend;   /* decoded pictures pulled but not yet handed back */
    int npend;
    gboolean error;
};

static _Atomic int live;

int hostvideo_live(void) { return live; }

/* The caps the appsrc announces, from the sample description. */
static GstCaps *video_caps(uint32_t format, int w, int h, const uint8_t *desc, size_t desc_len)
{
    GstCaps *caps = NULL;
    size_t n = 0;
    const uint8_t *p = NULL;
    switch (format) {
    case AVC1:
        caps = gst_caps_new_simple("video/x-h264", "stream-format", G_TYPE_STRING, "avc", "alignment",
                                   G_TYPE_STRING, "au", NULL);
        p = extension(desc, desc_len, FOUR('a', 'v', 'c', 'C'), &n);
        break;
    case MP4V:
        caps = gst_caps_new_simple("video/mpeg", "mpegversion", G_TYPE_INT, 4, "systemstream", G_TYPE_BOOLEAN,
                                   FALSE, NULL);
        p = extension(desc, desc_len, FOUR('e', 's', 'd', 's'), &n);
        if (p && n > 4) { /* esds payload past its version/flags, then its DSI */
            size_t dn = 0;
            const uint8_t *d = dsi(p + 4, n - 4, &dn);
            p = d;
            n = dn;
        } else {
            p = NULL;
        }
        break;
    case H263: case S263:
        caps = gst_caps_new_simple("video/x-h263", "variant", G_TYPE_STRING, "itu", NULL);
        break;
    case MJPA:
        caps = gst_caps_new_empty_simple("image/jpeg");
        break;
    default:
        return NULL;
    }
    if (caps && w > 0 && h > 0)
        gst_caps_set_simple(caps, "width", G_TYPE_INT, w, "height", G_TYPE_INT, h, NULL);
    GstBuffer *cd = codec_data(p, n);
    if (caps && cd) {
        gst_caps_set_simple(caps, "codec_data", GST_TYPE_BUFFER, cd, NULL);
        gst_buffer_unref(cd);
    }
    return caps;
}

static bool video_claims(uint32_t format)
{
    const char *dec = video_decoder(format);
    return gst_ready() && dec && have(dec) && have("decodebin") && have("videoconvert") && have("appsink") &&
           have("appsrc");
}

bool hostvideo_supported(uint32_t format)
{
    static uint32_t tried[16], answer[16];
    static int ntried;
    for (int i = 0; i < ntried; i++)
        if (tried[i] == format)
            return answer[i];
    bool ok = video_claims(format);
    if (ntried < 16) {
        tried[ntried] = format;
        answer[ntried++] = ok;
    }
    return ok;
}

/* A decoded RGBA picture (its own width and height), kept until wanted. */
static void keep(hostvideo_dec *d, guint64 idx, uint8_t *rgba, int w, int h)
{
    struct frame_pend *q = bb_host_realloc(d->pend, (size_t)(d->npend + 1) * sizeof *q);
    if (!q) {
        bb_host_free(rgba);
        return;
    }
    d->pend = q;
    d->pend[d->npend++] = (struct frame_pend){ idx, rgba, w, h };
}

/* The pending picture with this index copied into frame (cropped to the
 * decoder's width and height, padded black, alpha 255), and dropped. */
static bool take(hostvideo_dec *d, guint64 idx, uint8_t *frame)
{
    for (int i = 0; i < d->npend; i++) {
        if (d->pend[i].idx != idx)
            continue;
        struct frame_pend f = d->pend[i];
        for (int y = 0; y < d->h; y++) {
            uint8_t *o = frame + (size_t)y * (size_t)d->w * 4;
            if (y >= f.h) {
                memset(o, 0, (size_t)d->w * 4);
                for (int x = 0; x < d->w; x++)
                    o[x * 4 + 3] = 255;
                continue;
            }
            const uint8_t *s = f.rgba + (size_t)y * (size_t)f.w * 4;
            for (int x = 0; x < d->w; x++, o += 4) {
                if (x >= f.w) {
                    o[0] = o[1] = o[2] = 0;
                } else {
                    o[0] = s[x * 4];
                    o[1] = s[x * 4 + 1];
                    o[2] = s[x * 4 + 2];
                }
                o[3] = 255;
            }
        }
        bb_host_free(f.rgba);
        d->pend[i] = d->pend[--d->npend];
        return true;
    }
    return false;
}

/* A pulled RGBA sample kept under its timestamp (the index we stamped the
 * matching input with, so decoding order is recovered). */
static void stow(hostvideo_dec *d, GstSample *s)
{
    GstCaps *caps = gst_sample_get_caps(s);
    GstBuffer *buf = gst_sample_get_buffer(s);
    GstVideoInfo info;
    GstVideoFrame vf;
    if (caps && buf && gst_video_info_from_caps(&info, caps) && gst_video_frame_map(&vf, &info, buf, GST_MAP_READ)) {
        int w = GST_VIDEO_FRAME_WIDTH(&vf), h = GST_VIDEO_FRAME_HEIGHT(&vf);
        int stride = GST_VIDEO_FRAME_PLANE_STRIDE(&vf, 0);
        const uint8_t *base = GST_VIDEO_FRAME_PLANE_DATA(&vf, 0);
        uint8_t *rgba = bb_host_malloc((size_t)w * (size_t)h * 4);
        if (rgba) {
            for (int y = 0; y < h; y++)
                memcpy(rgba + (size_t)y * (size_t)w * 4, base + (size_t)y * stride, (size_t)w * 4);
            guint64 pts = GST_BUFFER_PTS(buf);
            keep(d, GST_CLOCK_TIME_IS_VALID(pts) ? pts / GST_SECOND : d->fed - 1, rgba, w, h);
        }
        gst_video_frame_unmap(&vf);
    }
    gst_sample_unref(s);
}

/* Whether the pipeline has posted an error. */
static gboolean pipeline_error(hostvideo_dec *d)
{
    GstMessage *m;
    while ((m = gst_bus_pop_filtered(d->bus, GST_MESSAGE_ERROR))) {
        gst_message_unref(m);
        d->error = TRUE;
    }
    return d->error;
}

/* Everything the appsink has ready, pulled without waiting. */
static void drain(hostvideo_dec *d)
{
    GstSample *s;
    while ((s = gst_app_sink_try_pull_sample(GST_APP_SINK(d->sink), 0)))
        stow(d, s);
}

/* The pipeline described, with its "src" and "sink" elements fetched (both
 * needed, or it fails and nothing is returned). */
static GstElement *build(const char *pipeline, GstElement **src, GstElement **sink)
{
    GError *err = NULL;
    GstElement *p = gst_parse_launch(pipeline, &err);
    if (err)
        g_error_free(err);
    if (!p)
        return NULL;
    *src = gst_bin_get_by_name(GST_BIN(p), "src");
    *sink = gst_bin_get_by_name(GST_BIN(p), "sink");
    if (!*src || !*sink) {
        if (*src)
            gst_object_unref(*src);
        if (*sink)
            gst_object_unref(*sink);
        *src = *sink = NULL;
        gst_object_unref(p);
        return NULL;
    }
    return p;
}

hostvideo_dec *hostvideo_open(uint32_t format, int width, int height, const uint8_t *desc, size_t desc_len)
{
    if (!hostvideo_supported(format) || width <= 0 || height <= 0)
        return NULL;
    hostvideo_dec *d = bb_host_calloc(1, sizeof *d);
    if (!d)
        return NULL;
    d->format = format;
    d->w = width;
    d->h = height;
    live++;
    if (format == MJPA) { /* decoded a sample at a time, like macOS's ImageIO */
        d->image = TRUE;
        return d;
    }
    /* The libav decoder is fed each sample (a whole coded frame already)
     * straight, no parser: a parser would hold a frame back waiting for the
     * next, so the player would not get the picture each sample makes at
     * once, in decoding order, as VideoToolbox hands them back. */
    char pipeline[256];
    g_snprintf(pipeline, sizeof pipeline,
               "appsrc name=src ! %s name=dec ! videoconvert ! "
               "video/x-raw,format=RGBA ! appsink name=sink sync=false max-buffers=0",
               video_decoder(format));
    d->pipeline = build(pipeline, &d->src, &d->sink);
    GstCaps *caps = d->pipeline ? video_caps(format, width, height, desc, desc_len) : NULL;
    if (!caps) {
        hostvideo_close(d);
        return NULL;
    }
    /* Frame-threading pipelines several pictures and so delays the one this
     * sample makes; turn it off where the decoder has the knob (avdec_h264,
     * avdec_mpeg4 -- avdec_h263 has none and is single-threaded already). */
    GstElement *dec = gst_bin_get_by_name(GST_BIN(d->pipeline), "dec");
    if (dec) {
        if (g_object_class_find_property(G_OBJECT_GET_CLASS(dec), "max-threads"))
            g_object_set(dec, "max-threads", 1, NULL);
        gst_object_unref(dec);
    }
    g_object_set(d->src, "caps", caps, "format", GST_FORMAT_TIME, "is-live", FALSE, "block", FALSE, "max-bytes",
                 (guint64)16 * 1024 * 1024, NULL);
    gst_caps_unref(caps);
    gst_app_sink_set_max_buffers(GST_APP_SINK(d->sink), 0);
    gst_app_sink_set_drop(GST_APP_SINK(d->sink), FALSE);
    d->bus = gst_element_get_bus(d->pipeline);
    if (gst_element_set_state(d->pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
        hostvideo_close(d);
        return NULL;
    }
    return d;
}

/* One JPEG field as RGBA into frame, every row_step'th row from first_row
 * (Motion JPEG A interleaves two fields). */
static bool jpeg_field(const uint8_t *data, size_t len, uint8_t *frame, int w, int h, int row_step, int first_row)
{
    gboolean ok = FALSE;
    GstElement *src = NULL, *sink = NULL;
    GstElement *p = build("appsrc name=src ! jpegdec ! videoconvert ! video/x-raw,format=RGBA ! "
                          "appsink name=sink sync=false max-buffers=1",
                          &src, &sink);
    if (!p)
        return false;
    GstCaps *caps = gst_caps_new_empty_simple("image/jpeg");
    g_object_set(src, "caps", caps, NULL);
    gst_caps_unref(caps);
    if (gst_element_set_state(p, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE) {
        GstBuffer *buf = gst_buffer_new_memdup(data, len);
        if (gst_app_src_push_buffer(GST_APP_SRC(src), buf) == GST_FLOW_OK) {
            gst_app_src_end_of_stream(GST_APP_SRC(src));
            GstSample *s = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 5 * GST_SECOND);
            if (s) {
                GstCaps *c = gst_sample_get_caps(s);
                GstBuffer *b = gst_sample_get_buffer(s);
                GstVideoInfo info;
                GstVideoFrame vf;
                if (c && b && gst_video_info_from_caps(&info, c) &&
                    gst_video_frame_map(&vf, &info, b, GST_MAP_READ)) {
                    int iw = GST_VIDEO_FRAME_WIDTH(&vf), ih = GST_VIDEO_FRAME_HEIGHT(&vf);
                    int stride = GST_VIDEO_FRAME_PLANE_STRIDE(&vf, 0);
                    const uint8_t *src = GST_VIDEO_FRAME_PLANE_DATA(&vf, 0);
                    int rows = (h - first_row + row_step - 1) / row_step;
                    for (int y = 0; y < rows && y < ih; y++) {
                        uint8_t *o = frame + (size_t)(first_row + y * row_step) * (size_t)w * 4;
                        const uint8_t *s0 = src + (size_t)y * stride;
                        for (int x = 0; x < w && x < iw; x++) {
                            o[x * 4] = s0[x * 4];
                            o[x * 4 + 1] = s0[x * 4 + 1];
                            o[x * 4 + 2] = s0[x * 4 + 2];
                            o[x * 4 + 3] = 255;
                        }
                    }
                    gst_video_frame_unmap(&vf);
                    ok = TRUE;
                }
                gst_sample_unref(s);
            }
        }
    }
    gst_element_set_state(p, GST_STATE_NULL);
    gst_object_unref(src);
    gst_object_unref(sink);
    gst_object_unref(p);
    return ok;
}

/* Motion JPEG A: one JPEG per field, the second at the next start-of-image
 * past the first's end-of-image (mirrors hostvideo_apple.m). */
static bool mjpa_decode(const uint8_t *data, size_t len, uint8_t *frame, int w, int h)
{
    size_t second = 0;
    for (size_t i = 4; i + 3 < len; i++)
        if (data[i] == 0xFF && data[i + 1] == 0xD9 && data[i + 2] == 0xFF && data[i + 3] == 0xD8) {
            second = i + 2;
            break;
        }
    if (!second)
        return jpeg_field(data, len, frame, w, h, 1, 0);
    return jpeg_field(data, second, frame, w, h, 2, 0) && jpeg_field(data + second, len - second, frame, w, h, 2, 1);
}

bool hostvideo_decode(hostvideo_dec *d, const uint8_t *data, size_t len, uint8_t *frame)
{
    if (!d || !data || !len)
        return false;
    if (d->image)
        return mjpa_decode(data, len, frame, d->w, d->h);
    if (!d->pipeline || pipeline_error(d))
        return false;
    guint64 idx = d->fed++;
    if (take(d, idx, frame)) /* already pulled, from reordering */
        return true;
    GstBuffer *buf = gst_buffer_new_memdup(data, len);
    GST_BUFFER_PTS(buf) = idx * GST_SECOND;
    GST_BUFFER_DTS(buf) = idx * GST_SECOND;
    GST_BUFFER_DURATION(buf) = GST_SECOND;
    if (gst_app_src_push_buffer(GST_APP_SRC(d->src), buf) != GST_FLOW_OK)
        return false;
    drain(d);
    if (take(d, idx, frame))
        return true;
    /* Wait for the decoder to hand this picture over.  A low-delay stream
     * (the usual one, with max-threads off) gives it on the first pull; a
     * stream that reorders may hold a reference frame until later samples
     * come, and then this call has no picture (the next will catch up). */
    for (int i = 0; i < 10 && !pipeline_error(d); i++) {
        GstSample *s = gst_app_sink_try_pull_sample(GST_APP_SINK(d->sink), 100 * GST_MSECOND);
        if (!s)
            continue;
        stow(d, s);
        drain(d);
        if (take(d, idx, frame))
            return true;
    }
    return false;
}

void hostvideo_close(hostvideo_dec *d)
{
    if (!d)
        return;
    if (d->pipeline) {
        gst_element_set_state(d->pipeline, GST_STATE_NULL);
        if (d->src)
            gst_object_unref(d->src);
        if (d->sink)
            gst_object_unref(d->sink);
        if (d->bus)
            gst_object_unref(d->bus);
        gst_object_unref(d->pipeline);
    }
    for (int i = 0; i < d->npend; i++)
        bb_host_free(d->pend[i].rgba);
    bb_host_free(d->pend);
    live--;
    bb_host_free(d);
}

/* ---- Sound ---- */

struct hostaudio_dec {
    uint32_t format;
    int channels;
    double rate;
    uint8_t *cookie;
    size_t cookie_len;
};

bool hostaudio_supported(uint32_t format)
{
    static uint32_t tried[16], answer[16];
    static int ntried;
    for (int i = 0; i < ntried; i++)
        if (tried[i] == format)
            return answer[i];
    const char *dec = audio_decoder(format);
    bool ok = gst_ready() && dec && have(dec) && have("decodebin") && have("audioconvert") && have("appsink") &&
              have("appsrc");
    if (ntried < 16) {
        tried[ntried] = format;
        answer[ntried++] = ok;
    }
    return ok;
}

hostaudio_dec *hostaudio_open(uint32_t format, int channels, double rate, const uint8_t *cookie, size_t cookie_len)
{
    if (!hostaudio_supported(format) || channels < 1 || channels > 2)
        return NULL;
    hostaudio_dec *d = bb_host_calloc(1, sizeof *d);
    if (!d)
        return NULL;
    d->format = format;
    d->channels = channels;
    d->rate = rate;
    if (cookie && cookie_len) {
        d->cookie = bb_host_malloc(cookie_len);
        if (d->cookie) {
            memcpy(d->cookie, cookie, cookie_len);
            d->cookie_len = cookie_len;
        }
    }
    return d;
}

static GstCaps *audio_caps(hostaudio_dec *d)
{
    GstCaps *caps = NULL;
    switch (d->format) {
    case MP3: case MP3MS: caps = gst_caps_new_simple("audio/mpeg", "mpegversion", G_TYPE_INT, 1, "layer",
                                                     G_TYPE_INT, 3, NULL); break;
    case MP2: caps = gst_caps_new_simple("audio/mpeg", "mpegversion", G_TYPE_INT, 1, "layer", G_TYPE_INT, 2, NULL);
        break;
    case MP1: caps = gst_caps_new_simple("audio/mpeg", "mpegversion", G_TYPE_INT, 1, "layer", G_TYPE_INT, 1, NULL);
        break;
    case MP4A:
        caps = gst_caps_new_simple("audio/mpeg", "mpegversion", G_TYPE_INT, 4, "stream-format", G_TYPE_STRING,
                                   "raw", NULL);
        if (d->cookie && d->cookie_len > 4) { /* esds past version/flags, then its DSI (the AudioSpecificConfig) */
            size_t dn = 0;
            const uint8_t *p = dsi(d->cookie + 4, d->cookie_len - 4, &dn);
            GstBuffer *cd = codec_data(p, dn);
            if (cd) {
                gst_caps_set_simple(caps, "codec_data", GST_TYPE_BUFFER, cd, NULL);
                gst_buffer_unref(cd);
            }
        }
        break;
    default: return NULL;
    }
    gst_caps_set_simple(caps, "rate", G_TYPE_INT, (int)d->rate, "channels", G_TYPE_INT, d->channels, NULL);
    return caps;
}

uint32_t hostaudio_decode(hostaudio_dec *d, const uint8_t *data, size_t len, const uint32_t *sizes, int npackets,
                          int16_t **pcm)
{
    *pcm = NULL;
    if (!d || !data || !len)
        return 0;
    GstElement *src = NULL, *sink = NULL;
    GstElement *p = build("appsrc name=src ! decodebin ! audioconvert ! "
                          "audio/x-raw,format=S16LE,layout=interleaved ! appsink name=sink sync=false max-buffers=0",
                          &src, &sink);
    GstCaps *caps = p ? audio_caps(d) : NULL;
    if (!caps) {
        if (p) {
            gst_object_unref(src);
            gst_object_unref(sink);
            gst_object_unref(p);
        }
        return 0;
    }
    g_object_set(src, "caps", caps, "format", GST_FORMAT_TIME, "is-live", FALSE, NULL);
    gst_caps_unref(caps);
    gst_app_sink_set_max_buffers(GST_APP_SINK(sink), 0);

    uint32_t frames = 0;
    if (gst_element_set_state(p, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE) {
        GstFlowReturn flow = GST_FLOW_OK;
        if (sizes) { /* packets of the sizes given */
            size_t at = 0;
            for (int i = 0; i < npackets && at + sizes[i] <= len && flow == GST_FLOW_OK; i++) {
                flow = gst_app_src_push_buffer(GST_APP_SRC(src), gst_buffer_new_memdup(data + at, sizes[i]));
                at += sizes[i];
            }
        } else { /* self-framing (MPEG audio): the decoder frames it */
            flow = gst_app_src_push_buffer(GST_APP_SRC(src), gst_buffer_new_memdup(data, len));
        }
        (void)flow;
        gst_app_src_end_of_stream(GST_APP_SRC(src));
        int16_t *out = NULL;
        size_t cap = 0, got = 0; /* bytes */
        GstSample *s;
        while ((s = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 5 * GST_SECOND))) {
            GstBuffer *b = gst_sample_get_buffer(s);
            GstMapInfo map;
            if (b && gst_buffer_map(b, &map, GST_MAP_READ)) {
                if (got + map.size > cap) {
                    size_t ncap = (got + map.size) * 2 + 4096;
                    int16_t *q = bb_host_realloc(out, ncap);
                    if (q) {
                        out = q;
                        cap = ncap;
                    }
                }
                if (out && got + map.size <= cap) {
                    memcpy((uint8_t *)out + got, map.data, map.size);
                    got += map.size;
                }
                gst_buffer_unmap(b, &map);
            }
            gst_sample_unref(s);
            if (gst_app_sink_is_eos(GST_APP_SINK(sink)))
                break;
        }
        if (out && got) {
            *pcm = out;
            frames = (uint32_t)(got / (size_t)(2 * d->channels));
        } else {
            bb_host_free(out);
        }
    }
    gst_element_set_state(p, GST_STATE_NULL);
    gst_object_unref(src);
    gst_object_unref(sink);
    gst_object_unref(p);
    return frames;
}

void hostaudio_close(hostaudio_dec *d)
{
    if (!d)
        return;
    bb_host_free(d->cookie);
    bb_host_free(d);
}
#endif
