/*
 * Movies played by our own decoders (qt_codec.c): the first video track's
 * frames and the first sound track's samples, found through each track's
 * sample tables and edit list and read from the file holding the movie's
 * data.  The Movie Toolbox (quicktime.c) keeps the movie's clock and asks
 * for the frame at a time and for the sound of a stretch of time.
 *
 * A music track's samples are read whole when the movie opens and turned
 * into MIDI events (qt_music.c), which the Movie Toolbox sends to the host's
 * General MIDI synthesizer a little ahead of the clock.
 *
 * Text and sprite tracks (qt_text.c, qt_sprite.c) draw into pictures of
 * their own, which are composited with the video frame in the movie's
 * frame: each track's box (its tkhd size) through its matrix, the higher
 * layers behind.  A movie with them is as big as its tracks reach.
 * Video tracks past the first decode with decoders of their own.
 *
 * A Flash track (QuickTime 4's) is its one sample, the SWF file, played
 * by qt_flash.c: its main timeline at the frame its media time reaches,
 * its movie clips stepped at the SWF's rate by the clock, drawn into the
 * track's box (the background left out in an alpha graphics mode).  A
 * movie track (QuickTime 5's movie media) shows a child movie: each
 * sample an atom container naming the movie by data reference ('mmdr',
 * the one 'ddri' names, else the first) with its clip begin ('clpb'),
 * looping ('loop') and slaving ('slti'), the child opened from its file
 * here and played by a player of its own, its time the parent's within
 * the sample (or its own clock, once wired actions set its rate or time).
 *
 * Tracks feed others (a track's 'ssrc' references, each input described
 * by its media's input map, 'imap'): a tween track's values set the
 * receiving track's matrix, clip and graphics mode, a sprite's matrix,
 * graphics mode, image, layer and visibility, or the sound's volume and
 * balance, as the tween stands at the time; an effects track (a video
 * track of effect descriptions, its samples their parameters) draws its
 * effect from the tracks it takes as srcA, srcB and a matte, through the
 * same effects as decompression sequences (qt_icm_more.c), the point in
 * the effect its time within the sample.  A track feeding another isn't
 * drawn itself.
 *
 * Sample tables: stsd (descriptions), stts (durations), stss (key frames),
 * stsc (samples per chunk), stsz (sizes), stco/co64 (chunk offsets), and
 * ctts (display offsets: a video track whose samples are shown in another
 * order than they are decoded, H.264's B-frames, shows the one whose
 * display time has come, decoded in order from its key frame, the last
 * few pictures kept so stepping back among them decodes nothing).  Sound
 * samples are frames, and a chunk's bytes follow from its frame count and
 * the format, as QuickTime 2 wrote them.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <math.h>
#include <time.h>

#include "qt_atoms.h"
#include "qt_codec.h"
#include "qt_dref.h"
#include "qt_flash.h"
#include "qt_movie_internal.h"
#include "qt_music.h"
#include "qt_native.h"
#include "qt_sprite.h"
#include "qt_text.h"
#include "qt_tween.h"

#define MAX_DESCS 8
#define PIC_CACHE 4
#define MAX_VISUAL 8
#define MAX_TWEEN 8
#define MAX_INPUTS 8
#define MAX_PLACES 32

typedef struct {
    int64_t movie_start, movie_len; /* in the movie's time scale */
    int64_t media_time;             /* in the media's; -1: empty */
} edit;

typedef struct {
    bool present;
    int32_t scale;                  /* the media's time scale */
    int64_t media_duration;
    edit *edits;
    int nedits;
    /* samples */
    uint32_t nsamples;
    uint64_t *offset;
    uint32_t *size;
    int64_t *time;                  /* each sample's start in media time */
    uint8_t *desc;                  /* each sample's description (0-based) */
    bool *key;
    /* video shown in another order (ctts): display times sorted, and whose */
    int64_t *disp_time;
    uint32_t *disp_order;
    /* video */
    qt_video_format vf[MAX_DESCS];
    uint32_t palettes[MAX_DESCS][256];
    int ndescs;
    /* music: the tune header (the description's events) */
    uint8_t *tune_header;
    uint32_t tune_header_len;
    /* text and sprites: the first sample description, whole */
    uint8_t *raw_desc;
    uint32_t raw_desc_len;
    /* sound: chunks of frames */
    qt_sound_format sf;
    uint32_t nchunks;
    uint64_t *chunk_offset;
    uint64_t *chunk_first;          /* the chunk's first frame */
    uint32_t *chunk_frames;
    uint8_t *cookie;                /* the decoder's magic cookie, a copy */
    /* sound the host decodes in packets of their own sizes (stsz) */
    uint32_t *pkt_size;
    uint32_t *chunk_pkt_first, *chunk_pkts;
    /* video: each description whole, for the host's and programs' codecs */
    uint8_t *vdesc[MAX_DESCS];
    /* sound whose decoder goes on from chunk to chunk (QDesign's) */
    qt_adec_run *run;
} trak;

/* What another track feeds one (MediaHandlers' input map): from the track
 * of an ID, a modifier type (' ty '), the sprite it is for ('obid'), the
 * tween of the sender's samples ('subi', 0 the first) and the source an
 * effect takes it as ('dtst': 'srcA', 'srcB'...). */
typedef struct {
    uint32_t type, from, obid, subi, dtst;
} input;

/* A track that draws: where its picture goes in the movie's frame. */
typedef struct {
    int kind;                       /* VIDEO, TEXT, SPRITE, EFFECT or VIDEO2 */
    int track;                      /* its track's place in the movie (0-based) */
    trak *t;
    int16_t layer;
    double a, b, c, d, tx, ty;      /* the track's matrix */
    int tw, th;                     /* its size */
    qt_text *text;
    qt_sprite *sprite;
    int64_t shown;                  /* the sample in the picture, -1 none */
    int64_t key, applied;           /* sprites: the key frame read, the last override applied */
    uint8_t *rgba;                  /* text and sprites: tw x th */
    bool drawn;
    uint8_t *alt;                   /* text: a sample's bytes changed at run time, */
    uint32_t alt_len;
    int64_t alt_for;                /* for this sample (-1 none) */
    bool alt_hidden;                /* or the sample not to be shown */
    /* what other tracks feed it: tween values, an effect's sources */
    input in[MAX_INPUTS];
    int nin;
    bool source;                    /* it feeds another track, so isn't drawn itself */
    double base[6];                 /* its matrix from its header */
    bool clipped;
    double clip[4];                 /* a modifier's clip: top, left, bottom, right in the track */
    int32_t mode;                   /* a modifier's graphics mode (0 copy), and its colour */
    uint16_t op[3];
    uint64_t mod_hash;              /* the modifiers' values last applied */
    /* a second video track's (or an effect's) own decoding */
    qt_vdec *dec;
    int dec_desc;
    int64_t decoded;
    uint8_t *frame;
    int fw, fh;
    /* a Flash track's player, the part of its stage shown and its clock */
    qt_flash *flash;
    bool flash_failed;
    double flash_view[4];
    double flash_clock;             /* seconds, when its clips last stepped */
    /* a movie track's child movie */
    qt_native *child;
    int64_t child_sample;           /* the sample it was opened for, -1 none */
    uint32_t child_id;              /* the data reference to load (0: the sample's default) */
    uint32_t child_ref_type, child_ref_for;
    uint8_t *child_ref;             /* a reference set by SetChildMovieDataReference */
    uint32_t child_ref_len;
    int32_t child_scale;
    int64_t child_dur_ms, child_begin_ms;
    int child_loop;                 /* 0 none, 1 loop, 2 back and forth */
    bool child_free;                /* its own clock: */
    double child_rate, child_ms0, child_clock0;
    uint32_t child_serial;
    char child_path[1024];
} visual;

struct qt_native {
    char self_path[1024];           /* the movie's file, for its children's references */
    FILE *fp;                       /* the movie's data, or */
    qt_native_reader reader;        /* a reader of every sample's place */
    void *reader_ctx;
    int32_t scale;                  /* the movie's */
    trak video, sound, music;
    trak extra[MAX_VISUAL];         /* text and sprite tracks */
    int nextra;
    visual vis[MAX_VISUAL + 1];     /* with the video track, in file order */
    int nvis;
    bool composite;                 /* text or sprites: frames are composited */
    bool composed;
    bool dirty;                     /* a track's picture changed: compose again */
    uint8_t *canvas;
    int cw, ch;
    qt_midi_event *midi;            /* the music track's events, times in movie ms */
    size_t nmidi;
    qt_vdec *dec;
    int dec_desc;
    int64_t decoded;                /* the last sample decoded into frame, -1 none */
    uint8_t *frame;
    int fw, fh;
    uint32_t serial;
    /* the last pictures decoded, for a track shown out of decoding order */
    uint8_t *pic[PIC_CACHE];
    int64_t pic_for[PIC_CACHE];
    size_t pic_n[PIC_CACHE];
    /* the last sample given the decoder, in decoding order, plus one (0
     * none): a picture shown from the cache leaves it where it was */
    int64_t fed1;
    uint32_t decodes;               /* samples given the decoder */
    /* tween tracks, which feed others their values */
    trak tween[MAX_TWEEN];
    int ntween;
    int tween_place[MAX_TWEEN];
    uint8_t *tween_data[MAX_TWEEN]; /* the sample last read, as an atom container */
    uint32_t tween_len[MAX_TWEEN];
    int64_t tween_k[MAX_TWEEN];
    /* each track's ID by its place */
    uint32_t place_id[MAX_PLACES];
    int nplaces;
    /* the sound track's inputs (volume, balance) */
    input sound_in[MAX_INPUTS];
    int nsound_in;
};

static uint32_t be16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint64_t be64(const uint8_t *p) { return (uint64_t)be32(p) << 32 | be32(p + 4); }
static uint32_t four(const char *s) { return (uint32_t)s[0] << 24 | (uint32_t)s[1] << 16 | (uint32_t)s[2] << 8 | (uint8_t)s[3]; }

/* The child atom of a type in [p, end) (contents after the 8-byte header). */
static const uint8_t *child(const uint8_t *p, const uint8_t *end, const char *type, uint32_t *len)
{
    while (p + 8 <= end) {
        uint32_t n = be32(p);
        if (n < 8 || n > (uint64_t)(end - p))
            return NULL;
        if (!memcmp(p + 4, type, 4)) {
            *len = n - 8;
            return p + 8;
        }
        p += n;
    }
    return NULL;
}

static const uint8_t *path(const uint8_t *p, uint32_t len, const char *const *names, int n, uint32_t *out)
{
    for (int i = 0; i < n && p; i++)
        p = child(p, p + len, names[i], &len);
    *out = len;
    return p;
}

static void free_trak(trak *t)
{
    bb_free(t->edits);
    bb_free(t->offset);
    bb_free(t->size);
    bb_free(t->time);
    bb_free(t->desc);
    bb_free(t->key);
    bb_free(t->disp_time);
    bb_free(t->disp_order);
    bb_free(t->chunk_offset);
    bb_free(t->chunk_first);
    bb_free(t->chunk_frames);
    bb_free(t->tune_header);
    bb_free(t->raw_desc);
    bb_free(t->cookie);
    bb_free(t->pkt_size);
    bb_free(t->chunk_pkt_first);
    bb_free(t->chunk_pkts);
    for (int i = 0; i < MAX_DESCS; i++)
        bb_free(t->vdesc[i]);
    qt_adec_run_free(t->run);
    memset(t, 0, sizeof *t);
}

/* Video sample descriptions: codec, size, depth, colour table. */
static bool video_descs(trak *t, const uint8_t *stsd, uint32_t len)
{
    if (len < 8)
        return false;
    uint32_t n = be32(stsd + 4);
    const uint8_t *p = stsd + 8, *end = stsd + len;
    for (uint32_t i = 0; i < n && i < MAX_DESCS && p + 86 <= end; i++) {
        uint32_t sz = be32(p);
        if (sz < 86 || sz > (uint64_t)(end - p))
            return false;
        qt_video_format *f = &t->vf[i];
        t->vdesc[i] = bb_malloc(sz, BB_BYTES);
        if (t->vdesc[i])
            memcpy(t->vdesc[i], p, sz);
        f->desc = t->vdesc[i];
        f->desc_len = t->vdesc[i] ? sz : 0;
        f->format = be32(p + 4);
        f->width = (int)be16(p + 32);
        f->height = (int)be16(p + 34);
        f->depth = (int16_t)be16(p + 82);
        int16_t ctab = (int16_t)be16(p + 84);
        f->palette = NULL;
        int bits = f->depth > 32 ? f->depth - 32 : f->depth;
        if (ctab == 0 && bits >= 1 && bits <= 8 && f->depth <= 8 && sz >= 94) { /* the colour table follows */
            const uint8_t *c = p + 86;
            int count = (int)be16(c + 6) + 1;
            for (int k = 0; k < count && k < 256 && 94 + (uint32_t)k * 8 + 8 <= sz; k++) {
                const uint8_t *e = c + 8 + k * 8;
                int v = (int)(be16(c + 4) & 0x8000 ? (uint32_t)k : be16(e)) & 255;
                t->palettes[i][v] = (uint32_t)e[2] << 16 | (uint32_t)e[4] << 8 | e[6];
            }
            f->palette = t->palettes[i];
        }
        t->ndescs = (int)i + 1;
        p += sz;
    }
    return t->ndescs > 0;
}

static bool sound_desc(trak *t, const uint8_t *stsd, uint32_t len)
{
    if (len < 8 + 36 || be32(stsd + 4) < 1)
        return false;
    const uint8_t *p = stsd + 8;
    t->sf.format = be32(p + 4);
    t->sf.channels = (int)be16(p + 24);
    t->sf.bits = (int)be16(p + 26);
    t->sf.rate = be32(p + 32) / 65536.0;
    if (t->sf.rate < 1000)
        t->sf.rate = t->scale;
    uint32_t sz = be32(p);
    if (sz >= 36 && sz <= len - 8) {
        qt_sound_desc_extras(p, sz, &t->sf);
        if (t->sf.cookie) { /* kept past the atom it is in */
            t->cookie = bb_malloc(t->sf.cookie_len, BB_BYTES);
            if (t->cookie)
                memcpy(t->cookie, t->sf.cookie, t->sf.cookie_len);
            t->sf.cookie = t->cookie;
            if (!t->cookie)
                t->sf.cookie_len = 0;
        }
    }
    if (t->sf.format == four("raw ") || t->sf.format == four("twos") || t->sf.format == four("sowt")) {
        if (t->sf.bits != 16)
            t->sf.bits = 8;
    }
    return qt_adec_supported(&t->sf);
}

/* A music description: size, 'musi', reserved, data reference, flags, then
 * the tune header's events. */
static bool music_desc(trak *t, const uint8_t *stsd, uint32_t len)
{
    if (len < 8 + 20 || be32(stsd + 4) < 1)
        return false;
    const uint8_t *p = stsd + 8;
    uint32_t sz = be32(p);
    if (sz < 20 || sz > len - 8 || memcmp(p + 4, "musi", 4))
        return false;
    t->tune_header_len = sz - 20;
    t->tune_header = bb_malloc(t->tune_header_len ? t->tune_header_len : 1, BB_BYTES);
    if (!t->tune_header)
        return false;
    memcpy(t->tune_header, p + 20, t->tune_header_len);
    return true;
}

static int32_t mdhd_scale(const uint8_t *mdhd, uint32_t len, int64_t *duration)
{
    if (len >= 32 && mdhd[0] == 1) {
        *duration = (int64_t)be64(mdhd + 24);
        return (int32_t)be32(mdhd + 20);
    }
    if (len < 20)
        return 0;
    *duration = be32(mdhd + 16);
    return (int32_t)be32(mdhd + 12);
}

/* The track's tables; false if anything needed is missing or damaged. */
enum { SOUND, VIDEO, MUSIC, TEXT, SPRITE, EFFECT, VIDEO2, TWEEN, FLASH, CHILD };

/* The first sample description, whole (from its size field). */
static bool raw_desc(trak *t, const uint8_t *stsd, uint32_t len)
{
    if (len < 8 + 16 || be32(stsd + 4) < 1)
        return false;
    uint32_t sz = be32(stsd + 8);
    if (sz < 16 || sz > len - 8)
        return false;
    t->raw_desc = bb_malloc(sz, BB_BYTES);
    if (!t->raw_desc)
        return false;
    memcpy(t->raw_desc, stsd + 8, sz);
    t->raw_desc_len = sz;
    return true;
}

/* Samples by display time (each sample's start plus its ctts offset), when
 * that order differs from the decoding order. */
static void display_order(trak *t, const uint8_t *entries, uint32_t nentries)
{
    uint32_t n = t->nsamples, k = 0;
    if (!n)
        return;
    int64_t *disp = bb_malloc(n * sizeof *disp, BB_BYTES);
    bool reordered = false;
    for (uint32_t i = 0; i < nentries && k < n; i++) {
        uint32_t count = be32(entries + i * 8);
        int32_t off = (int32_t)be32(entries + i * 8 + 4);
        for (uint32_t j = 0; j < count && k < n; j++, k++)
            disp[k] = t->time[k] + off;
    }
    for (; k < n; k++)
        disp[k] = t->time[k];
    for (k = 1; k < n && !reordered; k++)
        reordered = disp[k] < disp[k - 1];
    if (!reordered) {
        bb_free(disp);
        return;
    }
    /* a stable merge sort of the sample numbers by display time */
    uint32_t *order = bb_malloc(n * sizeof *order, BB_BYTES), *tmp = bb_malloc(n * sizeof *tmp, BB_BYTES);
    for (k = 0; k < n; k++)
        order[k] = k;
    for (uint32_t width = 1; width < n; width *= 2) {
        for (uint32_t lo = 0; lo < n; lo += 2 * width) {
            uint32_t mid = lo + width < n ? lo + width : n, hi = lo + 2 * width < n ? lo + 2 * width : n;
            uint32_t a = lo, b = mid, o = lo;
            while (a < mid && b < hi)
                tmp[o++] = disp[order[b]] < disp[order[a]] ? order[b++] : order[a++];
            while (a < mid)
                tmp[o++] = order[a++];
            while (b < hi)
                tmp[o++] = order[b++];
        }
        memcpy(order, tmp, n * sizeof *order);
    }
    bb_free(tmp);
    t->disp_time = bb_malloc(n * sizeof *t->disp_time, BB_BYTES);
    for (k = 0; k < n; k++)
        t->disp_time[k] = disp[order[k]];
    t->disp_order = order;
    bb_free(disp);
}

static bool read_trak(trak *t, const uint8_t *tr, uint32_t len, int kind)
{
    bool video = kind != SOUND; /* video and music: tables of whole samples */
    uint32_t n;
    static const char *const mdhd_path[] = { "mdia", "mdhd" };
    const uint8_t *mdhd = path(tr, len, mdhd_path, 2, &n);
    if (!mdhd || (t->scale = mdhd_scale(mdhd, n, &t->media_duration)) <= 0)
        return false;
    /* the edit list (none: the media from the start) */
    static const char *const elst_path[] = { "edts", "elst" };
    const uint8_t *elst = path(tr, len, elst_path, 2, &n);
    if (elst && n >= 8) {
        uint32_t count = be32(elst + 4);
        if (count && count <= (n - 8) / 12) {
            t->edits = bb_calloc(count, sizeof *t->edits, BB_TAG(edit));
            int64_t at = 0;
            for (uint32_t i = 0; i < count; i++) {
                const uint8_t *e = elst + 8 + i * 12;
                t->edits[i] = (edit){ at, be32(e), (int32_t)be32(e + 4) };
                at += be32(e);
            }
            t->nedits = (int)count;
        }
    }
    static const char *const stbl_path[] = { "mdia", "minf", "stbl" };
    uint32_t sl;
    const uint8_t *stbl = path(tr, len, stbl_path, 3, &sl);
    if (!stbl)
        return false;
    const uint8_t *se = stbl + sl;
    uint32_t dl, tl, cl, zl, ol;
    const uint8_t *stsd = child(stbl, se, "stsd", &dl), *stts = child(stbl, se, "stts", &tl),
                  *stsc = child(stbl, se, "stsc", &cl), *stsz = child(stbl, se, "stsz", &zl);
    const uint8_t *stco = child(stbl, se, "stco", &ol);
    bool co64 = false;
    if (!stco) {
        stco = child(stbl, se, "co64", &ol);
        co64 = true;
    }
    if (!stsd || !stts || !stsc || !stco || tl < 8 || cl < 8 || ol < 8)
        return false;
    bool described = kind == VIDEO || kind == VIDEO2 || kind == EFFECT ? video_descs(t, stsd, dl)
                     : kind == MUSIC ? music_desc(t, stsd, dl)
                     : kind == SOUND ? sound_desc(t, stsd, dl)
                                     : raw_desc(t, stsd, dl);
    if (!described)
        return false;
    uint32_t nchunks = be32(stco + 4), nsc = be32(stsc + 4), ntts = be32(stts + 4);
    if (nchunks > (ol - 8) / (co64 ? 8 : 4) || nsc > (cl - 8) / 12 || ntts > (tl - 8) / 8 || !nchunks || !nsc)
        return false;
    /* samples (sound: frames) per chunk, and each chunk's description */
    uint32_t *per = bb_calloc(nchunks, sizeof *per, BB_BYTES);
    uint8_t *cdesc = bb_calloc(nchunks, 1, BB_BYTES);
    for (uint32_t i = 0; i < nsc; i++) {
        const uint8_t *e = stsc + 8 + i * 12;
        uint32_t first = be32(e), count = be32(e + 4), d = be32(e + 8);
        uint32_t last = i + 1 < nsc ? be32(e + 12) : nchunks + 1;
        for (uint32_t c = first; c < last && c >= 1 && c <= nchunks; c++) {
            per[c - 1] = count;
            cdesc[c - 1] = (uint8_t)(d >= 1 && d <= MAX_DESCS ? d - 1 : 0);
        }
    }
    bool ok = true;
    if (video) {
        if (!stsz || zl < 12) {
            ok = false;
        } else {
            uint32_t fixed = be32(stsz + 4), count = be32(stsz + 8);
            if (!fixed && count > (zl - 12) / 4)
                count = (zl - 12) / 4;
            if (count > 10000000)
                count = 0;
            t->nsamples = count;
            t->offset = bb_calloc(count + 1, sizeof *t->offset, BB_BYTES);
            t->size = bb_calloc(count + 1, sizeof *t->size, BB_BYTES);
            t->time = bb_calloc(count + 1, sizeof *t->time, BB_BYTES);
            t->desc = bb_calloc(count + 1, 1, BB_BYTES);
            t->key = bb_calloc(count + 1, sizeof *t->key, BB_BYTES);
            uint32_t k = 0;
            for (uint32_t c = 0; c < nchunks && k < count; c++) {
                uint64_t off = co64 ? be64(stco + 8 + c * 8) : be32(stco + 8 + c * 4);
                for (uint32_t j = 0; j < per[c] && k < count; j++, k++) {
                    t->size[k] = fixed ? fixed : be32(stsz + 12 + k * 4);
                    t->offset[k] = off;
                    t->desc[k] = cdesc[c];
                    off += t->size[k];
                }
            }
            t->nsamples = k;
            int64_t at = 0;
            k = 0;
            for (uint32_t i = 0; i < ntts && k < t->nsamples; i++)
                for (uint32_t j = 0; j < be32(stts + 8 + i * 8) && k < t->nsamples; j++, k++) {
                    t->time[k] = at;
                    at += be32(stts + 12 + i * 8);
                }
            for (; k < t->nsamples; k++)
                t->time[k] = at;
            uint32_t kn;
            const uint8_t *stss = child(stbl, se, "stss", &kn);
            if (stss && kn >= 8) {
                uint32_t count2 = be32(stss + 4);
                for (uint32_t i = 0; i < count2 && 8 + i * 4 + 4 <= kn; i++) {
                    uint32_t s = be32(stss + 8 + i * 4);
                    if (s >= 1 && s <= t->nsamples)
                        t->key[s - 1] = true;
                }
            } else {
                for (uint32_t i = 0; i < t->nsamples; i++)
                    t->key[i] = true;
            }
            if (t->nsamples)
                t->key[0] = true;
            uint32_t cn;
            const uint8_t *ctts = child(stbl, se, "ctts", &cn);
            if (ctts && cn >= 8)
                display_order(t, ctts + 8, be32(ctts + 4) < (cn - 8) / 8 ? be32(ctts + 4) : (cn - 8) / 8);
            ok = t->nsamples > 0;
        }
    } else if ((qt_adec_host(&t->sf) || qt_adec_stateful(&t->sf)) && stsz && zl >= 12 && be32(stsz + 4) != 1) {
        /* packets: a sample each, of its own size, lasting its stts time */
        uint32_t fixed = be32(stsz + 4), count = be32(stsz + 8);
        if (!fixed && count > (zl - 12) / 4)
            count = (zl - 12) / 4;
        if (count > 10000000)
            count = 0;
        t->nchunks = nchunks;
        t->pkt_size = bb_calloc(count + 1, sizeof *t->pkt_size, BB_BYTES);
        t->chunk_offset = bb_calloc(nchunks, sizeof *t->chunk_offset, BB_BYTES);
        t->chunk_first = bb_calloc(nchunks, sizeof *t->chunk_first, BB_BYTES);
        t->chunk_frames = bb_calloc(nchunks, sizeof *t->chunk_frames, BB_BYTES);
        t->chunk_pkt_first = bb_calloc(nchunks, sizeof *t->chunk_pkt_first, BB_BYTES);
        t->chunk_pkts = bb_calloc(nchunks, sizeof *t->chunk_pkts, BB_BYTES);
        for (uint32_t k = 0; k < count; k++)
            t->pkt_size[k] = fixed ? fixed : be32(stsz + 12 + k * 4);
        /* each packet's duration (media time) to frames */
        uint32_t tts = 0, left = ntts ? be32(stts + 8) : 0, delta = ntts ? be32(stts + 12) : 0;
        double fpm = t->sf.rate / (t->scale > 0 ? t->scale : 1); /* frames per media time */
        uint64_t at = 0;
        uint32_t k = 0;
        for (uint32_t c = 0; c < nchunks; c++) {
            t->chunk_offset[c] = co64 ? be64(stco + 8 + c * 8) : be32(stco + 8 + c * 4);
            t->chunk_first[c] = at;
            t->chunk_pkt_first[c] = k;
            uint64_t media = 0;
            for (uint32_t j = 0; j < per[c] && k < count; j++, k++) {
                while (!left && ++tts < ntts) {
                    left = be32(stts + 8 + tts * 8);
                    delta = be32(stts + 12 + tts * 8);
                }
                media += delta;
                if (left)
                    left--;
            }
            t->chunk_pkts[c] = k - t->chunk_pkt_first[c];
            t->chunk_frames[c] = (uint32_t)(media * fpm + 0.5);
            at += t->chunk_frames[c];
        }
        ok = count > 0;
    } else {
        t->nchunks = nchunks;
        t->chunk_offset = bb_calloc(nchunks, sizeof *t->chunk_offset, BB_BYTES);
        t->chunk_first = bb_calloc(nchunks, sizeof *t->chunk_first, BB_BYTES);
        t->chunk_frames = bb_calloc(nchunks, sizeof *t->chunk_frames, BB_BYTES);
        uint64_t at = 0;
        for (uint32_t c = 0; c < nchunks; c++) {
            t->chunk_offset[c] = co64 ? be64(stco + 8 + c * 8) : be32(stco + 8 + c * 4);
            t->chunk_first[c] = at;
            t->chunk_frames[c] = per[c];
            at += per[c];
        }
    }
    bb_free(per);
    bb_free(cdesc);
    t->present = ok;
    return ok;
}

static bool any_reader; /* the movie being opened has a reader: every reference reaches its data */

static void self_contained_check(const uint8_t *tr, uint32_t len, bool *ok)
{
    if (any_reader)
        return;
    static const char *const dref_path[] = { "mdia", "minf", "dinf", "dref" };
    uint32_t n;
    const uint8_t *dref = path(tr, len, dref_path, 4, &n);
    if (!dref || n < 8)
        return; /* no references: the data is in the movie's file */
    uint32_t count = be32(dref + 4);
    const uint8_t *e = dref + 8;
    for (uint32_t i = 0; i < count && e + 12 <= dref + n; i++) {
        uint32_t en = be32(e);
        if (en < 12)
            return;
        if (!(e[11] & 1))
            *ok = false; /* the data is in another file */
        e += en;
    }
}

static bool read_music(qt_native *p);

/* The track's layer, matrix and size from its header. */
static void place(visual *v, const uint8_t *tkhd, uint32_t n)
{
    v->a = v->d = 1;
    if (!tkhd || n < 84)
        return;
    int at = tkhd[0] == 1 ? 12 : 0;
    if ((uint32_t)at + 84 > n)
        return;
    v->layer = (int16_t)be16(tkhd + 32 + at);
    const uint8_t *m = tkhd + 40 + at;
    v->a = (int32_t)be32(m) / 65536.0;
    v->b = (int32_t)be32(m + 4) / 65536.0;
    v->c = (int32_t)be32(m + 12) / 65536.0;
    v->d = (int32_t)be32(m + 16) / 65536.0;
    v->tx = (int32_t)be32(m + 24) / 65536.0;
    v->ty = (int32_t)be32(m + 28) / 65536.0;
    if (!v->a && !v->b && !v->c && !v->d) /* no matrix at all: as the identity */
        v->a = v->d = 1;
    v->tw = (int)(be32(tkhd + 76 + at) >> 16);
    v->th = (int)(be32(tkhd + 80 + at) >> 16);
}

/* A track's box in the movie: (0, 0, tw, th) through its matrix. */
static void box_of(const visual *v, double *x0, double *y0, double *x1, double *y1)
{
    *x0 = *y0 = 1e9;
    *x1 = *y1 = -1e9;
    for (int k = 0; k < 4; k++) {
        double x = k & 1 ? v->tw : 0, y = k & 2 ? v->th : 0;
        double X = v->a * x + v->c * y + v->tx, Y = v->b * x + v->d * y + v->ty;
        *x0 = X < *x0 ? X : *x0;
        *x1 = X > *x1 ? X : *x1;
        *y0 = Y < *y0 ? Y : *y0;
        *y1 = Y > *y1 ? Y : *y1;
    }
}

/* The visual tracks' pictures and the frame they make. */
static bool set_up_composite(qt_native *p)
{
    double right = 1, bottom = 1;
    for (int i = 0; i < p->nvis; i++) {
        visual *v = &p->vis[i];
        v->shown = v->key = v->applied = -1;
        if ((v->kind == VIDEO || v->kind == VIDEO2 || v->kind == EFFECT) && (v->tw <= 0 || v->th <= 0)) {
            v->tw = v->t->vf[0].width;
            v->th = v->t->vf[0].height;
        }
        double base[6] = { v->a, v->b, v->c, v->d, v->tx, v->ty };
        memcpy(v->base, base, sizeof base);
        if ((v->kind == FLASH || v->kind == CHILD) && (v->tw <= 0 || v->th <= 0)) {
            v->tw = 320; /* no size in its header: a stage's usual */
            v->th = 240;
        }
        if (v->kind == TEXT && (v->tw <= 0 || v->th <= 0) && v->t->raw_desc_len >= 38) {
            v->tw = (int16_t)be16(v->t->raw_desc + 36); /* the default text box's right and bottom */
            v->th = (int16_t)be16(v->t->raw_desc + 34);
        }
        if (v->tw <= 0 || v->th <= 0 || v->tw > 4096 || v->th > 4096)
            return false;
        if (v->kind == TEXT && !(v->text = qt_text_new(v->t->raw_desc, v->t->raw_desc_len, v->tw, v->th)))
            return false;
        if (v->kind == SPRITE && !(v->sprite = qt_sprite_new(v->t->raw_desc, v->t->raw_desc_len, v->tw, v->th)))
            return false;
        if (v->kind != VIDEO && !(v->rgba = bb_calloc((size_t)v->tw * (size_t)v->th, 4, BB_BYTES)))
            return false;
        double x0, y0, x1, y1;
        box_of(v, &x0, &y0, &x1, &y1);
        right = x1 > right ? x1 : right;
        bottom = y1 > bottom ? y1 : bottom;
    }
    p->cw = (int)(right + 0.5);
    p->ch = (int)(bottom + 0.5);
    if (p->cw > 4096 || p->ch > 4096)
        return false;
    p->canvas = bb_calloc((size_t)p->cw * (size_t)p->ch, 4, BB_BYTES);
    return p->canvas != NULL;
}

static qt_native *open_native(const uint8_t *moov, uint32_t len, const char *data_path, qt_native_reader reader,
                              void *ctx, int32_t movie_scale, const uint32_t *screen_palette, int screen_depth);

/* A track's graphics mode from its media header ('gmhd' 'gmin'): a Flash
 * track's in an alpha mode or transparent shows what is behind it. */
static int32_t graphics_mode(const uint8_t *tr, uint32_t len)
{
    static const char *const gmin_path[] = { "mdia", "minf", "gmhd", "gmin" };
    uint32_t n;
    const uint8_t *g = path(tr, len, gmin_path, 4, &n);
    if (!g || n < 6)
        return 0;
    int32_t mode = (int32_t)be16(g + 4);
    return mode == 32 || mode == 36 || (mode >= 256 && mode <= 260) ? mode : 0;
}

/* A video track of effects (its first description an effect's type). */
static bool effect_track(const uint8_t *tr, uint32_t len)
{
    static const char *const stsd_path[] = { "mdia", "minf", "stbl", "stsd" };
    uint32_t n;
    const uint8_t *stsd = path(tr, len, stsd_path, 4, &n);
    return stsd && n >= 16 && be32(stsd + 4) >= 1 && icm_is_effect(be32(stsd + 12));
}

/* What other tracks feed a track: its 'ssrc' references, each as its
 * media's input map ('imap', an atom container) describes the input of
 * its index. */
static void read_inputs(const uint8_t *tr, uint32_t len, input *in, int *nin)
{
    *nin = 0;
    uint32_t rn, n, mn, il = 0;
    const uint8_t *tref = child(tr, tr + len, "tref", &rn);
    const uint8_t *ssrc = tref ? child(tref, tref + rn, "ssrc", &n) : NULL;
    if (!ssrc)
        return;
    const uint8_t *mdia = child(tr, tr + len, "mdia", &mn);
    const uint8_t *imap = mdia ? child(mdia, mdia + mn, "imap", &il) : NULL;
    if (imap && !qta_root(imap, il))
        imap = NULL;
    for (uint32_t r = 1; r <= n / 4 && *nin < MAX_INPUTS; r++) {
        input x = { 0, be32(ssrc + (r - 1) * 4), 0, 0, 0 };
        uint32_t a = imap ? qta_find(imap, il, 0, 0x696E /* ' in' */, r) : 0;
        static const uint32_t kinds[4] = { 0x7479 /* ' ty ' */, 0x6F626964 /* 'obid' */, 0x73756269 /* 'subi' */,
                                           0x64747374 /* 'dtst' */ };
        uint32_t *field[4] = { &x.type, &x.obid, &x.subi, &x.dtst };
        for (int k = 0; a && k < 4; k++) {
            uint32_t dl;
            const uint8_t *d = qta_data(imap, il, qta_index(imap, il, a, kinds[k], 1, NULL), &dl);
            if (d && dl >= 4)
                *field[k] = be32(d);
        }
        in[(*nin)++] = x;
    }
}

qt_native *qt_native_open(const uint8_t *moov, uint32_t len, const char *data_path, int32_t movie_scale,
                          const uint32_t *screen_palette, int screen_depth)
{
    return open_native(moov, len, data_path, NULL, NULL, movie_scale, screen_palette, screen_depth);
}

qt_native *qt_native_open_reader(const uint8_t *moov, uint32_t len, qt_native_reader reader, void *ctx,
                                 int32_t movie_scale, const uint32_t *screen_palette, int screen_depth)
{
    return open_native(moov, len, NULL, reader, ctx, movie_scale, screen_palette, screen_depth);
}

static qt_native *open_native(const uint8_t *moov, uint32_t len, const char *data_path, qt_native_reader reader,
                              void *ctx, int32_t movie_scale, const uint32_t *screen_palette, int screen_depth)
{
    if (len < 8 || memcmp(moov + 4, "moov", 4))
        return NULL;
    any_reader = reader != NULL;
    qt_native *p = bb_calloc(1, sizeof *p, BB_TAG(qt_native));
    if (!p)
        return NULL;
    p->scale = movie_scale > 0 ? movie_scale : 600;
    p->decoded = -1;
    bool ok = true;
    const uint8_t *end = moov + len;
    int track = -1;
    for (const uint8_t *t = moov + 8; t + 8 <= end;) {
        uint32_t tn = be32(t);
        if (tn < 8 || tn > (uint64_t)(end - t))
            break;
        if (!memcmp(t + 4, "trak", 4)) {
            track++;
            uint32_t hn, kn;
            static const char *const hdlr_path[] = { "mdia", "hdlr" };
            const uint8_t *hdlr = path(t + 8, tn - 8, hdlr_path, 2, &hn);
            const uint8_t *tkhd = child(t + 8, t + tn, "tkhd", &kn);
            bool enabled = !tkhd || kn < 4 || (tkhd[3] & 1);
            uint32_t type = hdlr && hn >= 12 ? be32(hdlr + 8) : 0;
            uint32_t id = tkhd && kn >= 24 ? be32(tkhd + (tkhd[0] == 1 ? 20 : 12)) : 0;
            if (track < MAX_PLACES) {
                p->place_id[track] = id;
                p->nplaces = track + 1;
            }
            bool effect = type == four("vide") && effect_track(t + 8, tn - 8);
            if (enabled && type == four("vide") && !effect && !p->video.present) {
                self_contained_check(t + 8, tn - 8, &ok);
                if (!read_trak(&p->video, t + 8, tn - 8, VIDEO))
                    ok = false;
                visual *v = &p->vis[p->nvis++];
                v->track = track;
                v->kind = VIDEO;
                v->t = &p->video;
                place(v, tkhd, kn);
                read_inputs(t + 8, tn - 8, v->in, &v->nin);
            } else if (enabled && type == four("soun") && !p->sound.present) {
                self_contained_check(t + 8, tn - 8, &ok);
                if (!read_trak(&p->sound, t + 8, tn - 8, SOUND))
                    ok = false;
                read_inputs(t + 8, tn - 8, p->sound_in, &p->nsound_in);
            } else if (enabled && type == four("musi") && !p->music.present) {
                self_contained_check(t + 8, tn - 8, &ok);
                if (!read_trak(&p->music, t + 8, tn - 8, MUSIC))
                    ok = false;
            } else if (enabled && (type == four("text") || type == four("sprt") || type == four("vide") ||
                                   type == four("flsh") || type == four("moov")) &&
                       p->nextra < MAX_VISUAL) {
                /* text, sprites, effects, video tracks past the first, Flash and child movies */
                self_contained_check(t + 8, tn - 8, &ok);
                trak *x = &p->extra[p->nextra++];
                int kind = type == four("text")   ? TEXT
                           : type == four("sprt") ? SPRITE
                           : type == four("flsh") ? FLASH
                           : type == four("moov") ? CHILD
                           : effect               ? EFFECT
                                                  : VIDEO2;
                if (!read_trak(x, t + 8, tn - 8, kind))
                    ok = false;
                for (int i = 0; ok && kind == VIDEO2 && i < x->ndescs; i++)
                    ok = qt_vdec_supported(x->vf[i].format, x->vf[i].depth);
                visual *v = &p->vis[p->nvis++];
                v->track = track;
                v->alt_for = -1;
                v->kind = kind;
                v->t = x;
                v->decoded = -1;
                v->child_sample = -1;
                place(v, tkhd, kn);
                read_inputs(t + 8, tn - 8, v->in, &v->nin);
                if (kind == FLASH)
                    v->mode = graphics_mode(t + 8, tn - 8);
                p->composite = true;
            } else if (enabled && type == four("twen") && p->ntween < MAX_TWEEN) {
                self_contained_check(t + 8, tn - 8, &ok);
                int k = p->ntween++;
                p->tween_place[k] = track;
                p->tween_k[k] = -1;
                if (!read_trak(&p->tween[k], t + 8, tn - 8, TWEEN))
                    ok = false;
            } else if (enabled && type != four("tmcd") && type != 0) {
                ok = false; /* MPEG, QuickDraw 3D, Flash: not ours */
            }
        }
        t += tn;
    }
    /* tracks feeding others aren't drawn themselves; a track fed is composited */
    for (int i = 0; i < p->nvis; i++)
        for (int k = 0; k < p->vis[i].nin; k++) {
            p->composite = true;
            for (int j = 0; j < p->nvis; j++)
                if (j != i && p->vis[j].track < MAX_PLACES && p->place_id[p->vis[j].track] == p->vis[i].in[k].from)
                    p->vis[j].source = true;
        }
    for (int i = 0; ok && i < p->video.ndescs; i++) {
        qt_video_format *f = &p->video.vf[i];
        if (!qt_vdec_supported(f->format, f->depth))
            ok = false;
        /* Palettized pictures without colours of their own took the screen's. */
        if (!f->palette && f->depth == screen_depth && screen_palette && f->depth <= 8) {
            memcpy(p->video.palettes[i], screen_palette, sizeof(uint32_t) << f->depth);
            f->palette = p->video.palettes[i];
        }
    }
    if (ok && p->composite)
        ok = set_up_composite(p);
    p->reader = reader;
    p->reader_ctx = ctx;
    if (data_path)
        snprintf(p->self_path, sizeof p->self_path, "%s", data_path);
    if (ok && !reader && (p->video.present || p->sound.present || p->music.present || p->nextra))
        p->fp = fopen(data_path, "rb");
    if (ok && (p->fp || p->reader) && p->music.present)
        ok = read_music(p);
    if (!ok || (!p->fp && !p->reader)) {
        qt_native_close(p);
        return NULL;
    }
    return p;
}

static uint8_t *read_at(const qt_native *p, uint64_t off, uint32_t size);

/* Movie time (ms) of a moment of the track's media (the first edit that
 * shows media, or none). */
static int64_t media_to_ms(const trak *t, int32_t movie_scale, int64_t media)
{
    for (int i = 0; i < t->nedits; i++)
        if (t->edits[i].media_time >= 0)
            return t->edits[i].movie_start * 1000 / movie_scale + (media - t->edits[i].media_time) * 1000 / t->scale;
    return media * 1000 / t->scale;
}

/* The whole music track as MIDI events, in movie time. */
static bool read_music(qt_native *p)
{
    trak *t = &p->music;
    qt_music_sample *s = bb_calloc(t->nsamples ? t->nsamples : 1, sizeof *s, BB_TAG(qt_music_sample));
    if (!s)
        return false;
    bool ok = true;
    for (uint32_t k = 0; k < t->nsamples && ok; k++) {
        s[k].data = read_at(p, t->offset[k], t->size[k]);
        s[k].len = t->size[k];
        s[k].time = t->time[k];
        ok = s[k].data != NULL;
    }
    if (ok)
        p->midi = qt_music_events(t->tune_header, t->tune_header_len, s, t->nsamples, &p->nmidi);
    for (uint32_t k = 0; k < t->nsamples; k++)
        bb_free((void *)s[k].data);
    bb_free(s);
    for (size_t i = 0; i < p->nmidi; i++)
        p->midi[i].time = media_to_ms(t, p->scale, p->midi[i].time);
    return ok;
}

void qt_native_close(qt_native *p)
{
    if (!p)
        return;
    if (p->fp)
        fclose(p->fp);
    qt_vdec_free(p->dec);
    free_trak(&p->video);
    free_trak(&p->sound);
    free_trak(&p->music);
    for (int i = 0; i < p->ntween; i++) {
        free_trak(&p->tween[i]);
        bb_free(p->tween_data[i]);
    }
    for (int i = 0; i < p->nvis; i++) {
        qt_vdec_free(p->vis[i].dec);
        bb_free(p->vis[i].frame);
        qt_text_free(p->vis[i].text);
        bb_free(p->vis[i].alt);
        qt_sprite_free(p->vis[i].sprite);
        bb_free(p->vis[i].rgba);
        qt_flash_free(p->vis[i].flash);
        qt_native_close(p->vis[i].child);
        bb_free(p->vis[i].child_ref);
    }
    for (int i = 0; i < p->nextra; i++)
        free_trak(&p->extra[i]);
    bb_free(p->canvas);
    bb_free(p->midi);
    bb_free(p->frame);
    for (int i = 0; i < PIC_CACHE; i++)
        bb_free(p->pic[i]);
    bb_free(p);
}

void qt_native_before_restore(qt_native *p)
{
    if (!p)
        return;
    qt_adec_run_forget_host(p->sound.run);
    for (int i = 0; i < p->nvis; i++)
        qt_native_before_restore(p->vis[i].child);
}

uint32_t qt_native_decoder_calls(const qt_native *p) { return p ? p->decodes : 0; }
bool qt_native_has_video(const qt_native *p) { return p && (p->video.present || p->composite); }
bool qt_native_has_sound(const qt_native *p) { return p && p->sound.present; }
bool qt_native_has_music(const qt_native *p) { return p && p->music.present; }

/* The music's events in movie time [from_ms, to_ms): *first and the count. */
size_t qt_native_music(qt_native *p, int64_t from_ms, int64_t to_ms, const qt_midi_event **first)
{
    size_t lo = 0, hi = p->nmidi;
    while (lo < hi) { /* the first at or after from_ms */
        size_t mid = (lo + hi) / 2;
        if (p->midi[mid].time < from_ms)
            lo = mid + 1;
        else
            hi = mid;
    }
    size_t end = lo;
    while (end < p->nmidi && p->midi[end].time < to_ms)
        end++;
    *first = p->midi + lo;
    return end - lo;
}

/* Movie time (ms) to the track's media time; -1 in an empty edit or past the end. */
static int64_t media_time(const trak *t, int32_t movie_scale, int64_t ms)
{
    int64_t mt = ms * movie_scale / 1000; /* movie time units */
    if (!t->nedits)
        return mt * t->scale / movie_scale;
    for (int i = 0; i < t->nedits; i++) {
        const edit *e = &t->edits[i];
        if (mt >= e->movie_start && mt < e->movie_start + e->movie_len) {
            if (e->media_time < 0)
                return -1;
            return e->media_time + (mt - e->movie_start) * t->scale / movie_scale;
        }
    }
    /* At the very end: the last edit's last moment. */
    const edit *e = &t->edits[t->nedits - 1];
    if (mt == e->movie_start + e->movie_len && e->media_time >= 0 && e->movie_len > 0)
        return e->media_time + (e->movie_len - 1) * t->scale / movie_scale;
    return -1;
}

/* The sample showing at media time mt. */
static int64_t sample_at(const trak *t, int64_t mt)
{
    uint32_t lo = 0, hi = t->nsamples;
    while (hi - lo > 1) {
        uint32_t mid = (lo + hi) / 2;
        if (t->time[mid] <= mt)
            lo = mid;
        else
            hi = mid;
    }
    return lo;
}

/* The video sample to show at media time mt: by display time when the
 * track has its own display order. */
static int64_t picture_at(const trak *t, int64_t mt)
{
    if (!t->disp_order)
        return sample_at(t, mt);
    uint32_t lo = 0, hi = t->nsamples;
    while (hi - lo > 1) {
        uint32_t mid = (lo + hi) / 2;
        if (t->disp_time[mid] <= mt)
            lo = mid;
        else
            hi = mid;
    }
    return t->disp_order[lo];
}

static uint8_t *read_at(const qt_native *p, uint64_t off, uint32_t size)
{
    if (size > 64u << 20)
        return NULL;
    uint8_t *buf = bb_malloc(size ? size : 1, BB_BYTES);
    if (buf && p->reader) {
        if (!p->reader(p->reader_ctx, off, buf, size)) {
            bb_free(buf);
            return NULL;
        }
        return buf;
    }
    if (!buf || !p->fp || fseeko(p->fp, (off_t)off, SEEK_SET) != 0 || fread(buf, 1, size, p->fp) != size) {
        bb_free(buf);
        return NULL;
    }
    return buf;
}

static bool decode_sample(qt_native *p, int64_t k)
{
    trak *t = &p->video;
    int d = t->desc[k] < t->ndescs ? t->desc[k] : 0;
    if (!p->dec || p->dec_desc != d) {
        qt_vdec_free(p->dec);
        p->dec = qt_vdec_new(&t->vf[d]);
        p->dec_desc = d;
        int w = t->vf[d].width, h = t->vf[d].height;
        if (!p->dec || w <= 0 || h <= 0)
            return false;
        if (w != p->fw || h != p->fh) {
            bb_free(p->frame);
            p->frame = bb_calloc((size_t)w * (size_t)h, 4, BB_BYTES);
            p->fw = w;
            p->fh = h;
        }
    }
    uint8_t *data = read_at(p, t->offset[k], t->size[k]);
    if (!data)
        return false;
    p->decodes++;
    bool ok = qt_vdec_decode(p->dec, data, t->size[k], p->frame);
    bb_free(data);
    return ok;
}

/* Keep the frame just decoded as sample k's picture, in a cache slot. */
static void cache_pic(qt_native *p, int64_t k)
{
    if (!p->video.disp_order || !p->frame)
        return;
    int slot = (int)(k % PIC_CACHE);
    size_t fn = (size_t)p->fw * (size_t)p->fh * 4;
    if (p->pic_n[slot] != fn) {
        bb_free(p->pic[slot]);
        p->pic[slot] = bb_malloc(fn, BB_BYTES);
        p->pic_n[slot] = fn;
    }
    if (p->pic[slot]) {
        memcpy(p->pic[slot], p->frame, fn);
        p->pic_for[slot] = k;
    }
}

/* Decode on to video sample want. */
static void video_to(qt_native *p, int64_t want)
{
    trak *t = &p->video;
    /* From the last key frame at or before it, unless decoding on from
     * the last sample the decoder was given gets there without passing
     * one (a B-frame shown after the picture it refers to, that picture
     * from the cache, decodes only itself, not the B-frames before it
     * again). */
    size_t n = (size_t)p->fw * (size_t)p->fh * 4;
    if (t->disp_order && p->frame) /* a picture decoded already */
        for (int i = 0; i < PIC_CACHE; i++)
            if (p->pic[i] && p->pic_for[i] == want && p->pic_n[i] == n) {
                memcpy(p->frame, p->pic[i], n);
                p->decoded = want;
                return;
            }
    int64_t from = want, fed = p->dec ? p->fed1 - 1 : -1;
    while (from > 0 && !t->key[from])
        from--;
    if (fed >= 0 && fed < want && fed >= from)
        from = fed + 1;
    for (int64_t k = from; k <= want; k++) {
        if (!decode_sample(p, k)) {
            p->fed1 = 0;
            continue;
        }
        p->fed1 = k + 1;
        cache_pic(p, k); /* kept, in the slot of the oldest */
    }
    p->decoded = want;
    /* End of stream: a non-low-delay codec holds the last picture back for
     * B-frame reordering; drain it so the final frame isn't lost.  Low-delay
     * streams (the usual ones) hold nothing back, so this is a no-op. */
    if (want == (int64_t)t->nsamples - 1 && p->fed1 == (int64_t)t->nsamples && p->frame &&
        qt_vdec_drain(p->dec, p->frame))
        cache_pic(p, want);
}

/* The sample of a text or sprite track showing at ms, or -1. */
static int64_t showing(const qt_native *p, const trak *t, int64_t ms)
{
    int64_t mt = media_time(t, p->scale, ms);
    if (mt < 0 || !t->nsamples || (t->media_duration > 0 && mt >= t->media_duration))
        return -1;
    return sample_at(t, mt);
}

static void text_to(qt_native *p, visual *v, int64_t want)
{
    v->drawn = false;
    if (want < 0)
        return;
    if (v->alt_for == want) {
        if (!v->alt_hidden)
            v->drawn = qt_text_draw(v->text, v->alt, v->alt_len, v->rgba);
        return;
    }
    uint8_t *data = read_at(p, v->t->offset[want], v->t->size[want]);
    if (data)
        v->drawn = qt_text_draw(v->text, data, v->t->size[want], v->rgba);
    bb_free(data);
}

static void sprite_apply(qt_native *p, visual *v, int64_t k)
{
    uint8_t *data = read_at(p, v->t->offset[k], v->t->size[k]);
    if (data)
        qt_sprite_override(v->sprite, data, v->t->size[k]);
    bb_free(data);
}

static void sprite_to(qt_native *p, visual *v, int64_t want)
{
    v->drawn = false;
    if (want < 0)
        return;
    trak *t = v->t;
    /* The key frame: the last sync sample at or before it that has the
     * shared images. */
    int64_t k = want;
    while (k > 0 && !t->key[k])
        k--;
    if (k != v->key) {
        for (;;) {
            uint8_t *data = read_at(p, t->offset[k], t->size[k]);
            bool is_key = data && qt_sprite_key(v->sprite, data, t->size[k]);
            bb_free(data);
            if (is_key || k == 0)
                break;
            for (k--; k > 0 && !t->key[k]; k--)
                ;
        }
        v->key = v->applied = k;
    }
    if (qt_sprite_all_overrides(v->sprite)) {
        if (v->applied > want || v->applied < k) {
            qt_sprite_reset(v->sprite);
            v->applied = k;
        }
        for (int64_t j = v->applied + 1; j <= want; j++)
            sprite_apply(p, v, j);
        v->applied = want;
    } else {
        qt_sprite_reset(v->sprite);
        if (want != k)
            sprite_apply(p, v, want);
    }
    v->drawn = qt_sprite_draw(v->sprite, v->rgba);
}

/* A picture (sw x sh) into box (x0, y0)-(x1, y1) of the frame, nearest
 * pixel, leaving the frame where the picture's alpha is 0; within a
 * modifier's clip (in the track's tw x th) and in its graphics mode. */
static void blit(qt_native *p, const visual *v, const uint8_t *src, int sw, int sh, double x0, double y0, double x1,
                 double y1)
{
    if (x1 - x0 < 0.5 || y1 - y0 < 0.5)
        return;
    int c0 = (int)(x0 + 0.5), c1 = (int)(x1 + 0.5), r0 = (int)(y0 + 0.5), r1 = (int)(y1 + 0.5);
    int32_t mode = v ? v->mode : 0;
    for (int row = r0 < 0 ? 0 : r0; row < r1 && row < p->ch; row++) {
        int sy = (int)((row + 0.5 - y0) * sh / (y1 - y0));
        if (sy < 0 || sy >= sh)
            continue;
        for (int col = c0 < 0 ? 0 : c0; col < c1 && col < p->cw; col++) {
            int sx = (int)((col + 0.5 - x0) * sw / (x1 - x0));
            if (sx < 0 || sx >= sw)
                continue;
            if (v && v->clipped) {
                double tx = (sx + 0.5) * v->tw / sw, ty = (sy + 0.5) * v->th / sh;
                if (ty < v->clip[0] || tx < v->clip[1] || ty >= v->clip[2] || tx >= v->clip[3])
                    continue;
            }
            const uint8_t *s = src + ((size_t)sy * (size_t)sw + (size_t)sx) * 4;
            uint8_t *d = p->canvas + ((size_t)row * (size_t)p->cw + (size_t)col) * 4;
            if (!s[3])
                continue;
            if (mode == 32) { /* blend: the colour's weights */
                for (int k = 0; k < 3; k++)
                    d[k] = (uint8_t)((d[k] * (65535u - v->op[k]) + s[k] * (uint32_t)v->op[k]) / 65535u);
            } else if (mode == 36) { /* transparent: the colour shows what is behind */
                if (s[0] != v->op[0] >> 8 || s[1] != v->op[1] >> 8 || s[2] != v->op[2] >> 8)
                    memcpy(d, s, 3);
            } else if (mode >= 256 && mode <= 260 && s[3] < 255) { /* the alpha modes */
                for (int k = 0; k < 3; k++)
                    d[k] = (uint8_t)((d[k] * (255u - s[3]) + s[k] * (uint32_t)s[3]) / 255u);
            } else {
                memcpy(d, s, 4);
            }
        }
    }
}

/* The frame: white, then the tracks from the highest layer to the lowest
 * (later tracks in front within a layer). */
static void compose(qt_native *p)
{
    memset(p->canvas, 255, (size_t)p->cw * (size_t)p->ch * 4);
    int order[MAX_VISUAL + 1];
    for (int i = 0; i < p->nvis; i++)
        order[i] = i;
    for (int i = 1; i < p->nvis; i++)
        for (int j = i; j > 0 && p->vis[order[j - 1]].layer < p->vis[order[j]].layer; j--) {
            int t = order[j];
            order[j] = order[j - 1];
            order[j - 1] = t;
        }
    for (int i = 0; i < p->nvis; i++) {
        visual *v = &p->vis[order[i]];
        double x0, y0, x1, y1;
        box_of(v, &x0, &y0, &x1, &y1);
        if (v->source)
            continue;
        if (v->kind == VIDEO && p->frame && p->decoded >= 0)
            blit(p, v, p->frame, p->fw, p->fh, x0, y0, x1, y1);
        else if ((v->kind == VIDEO2 || v->kind == CHILD) && v->frame && v->decoded >= 0)
            blit(p, v, v->frame, v->fw, v->fh, x0, y0, x1, y1);
        else if (v->kind != VIDEO && v->kind != VIDEO2 && v->kind != CHILD && v->drawn)
            blit(p, v, v->rgba, v->tw, v->th, x0, y0, x1, y1);
    }
}

/* ---- A second video track, with a decoder of its own ---- */

static bool decode2(qt_native *p, visual *v, int64_t k)
{
    trak *t = v->t;
    int d = t->desc[k] < t->ndescs ? t->desc[k] : 0;
    if (!v->dec || v->dec_desc != d) {
        qt_vdec_free(v->dec);
        v->dec = qt_vdec_new(&t->vf[d]);
        v->dec_desc = d;
        int w = t->vf[d].width, h = t->vf[d].height;
        if (!v->dec || w <= 0 || h <= 0)
            return false;
        if (w != v->fw || h != v->fh) {
            bb_free(v->frame);
            v->frame = bb_calloc((size_t)w * (size_t)h, 4, BB_BYTES);
            v->fw = w;
            v->fh = h;
        }
    }
    uint8_t *data = read_at(p, t->offset[k], t->size[k]);
    bool ok = data && v->frame && qt_vdec_decode(v->dec, data, t->size[k], v->frame);
    bb_free(data);
    return ok;
}

static void video2_to(qt_native *p, visual *v, int64_t want)
{
    trak *t = v->t;
    int64_t from = want;
    while (from > 0 && !t->key[from])
        from--;
    if (v->decoded >= from && v->decoded < want)
        from = v->decoded + 1;
    for (int64_t k = from; k <= want; k++)
        decode2(p, v, k);
    v->decoded = want;
}

/* ---- Tween tracks: the values they send ---- */

static int tween_of_id(const qt_native *p, uint32_t id)
{
    for (int i = 0; i < p->ntween; i++)
        if (p->tween_place[i] < MAX_PLACES && p->place_id[p->tween_place[i]] == id)
            return i;
    return -1;
}

static visual *visual_of_id(qt_native *p, uint32_t id)
{
    for (int i = 0; i < p->nvis; i++)
        if (p->vis[i].track < MAX_PLACES && p->place_id[p->vis[i].track] == id)
            return &p->vis[i];
    return NULL;
}

/* A sample's bytes as an atom container (some writers leave out its header). */
static uint8_t *as_container(uint8_t *data, uint32_t *len)
{
    if (qta_root(data, *len))
        return data;
    uint8_t *c = bb_calloc(1, *len + 32, BB_BYTES);
    if (!c) {
        bb_free(data);
        return NULL;
    }
    uint32_t n = *len + 20;
    c[12] = (uint8_t)(n >> 24), c[13] = (uint8_t)(n >> 16), c[14] = (uint8_t)(n >> 8), c[15] = (uint8_t)n;
    memcpy(c + 16, "sean", 4);
    c[23] = 1;
    int kids = 0;
    for (uint32_t at = 0; at + 20 <= *len && kids < 0xFFFF;) {
        uint32_t k = be32(data + at);
        if (k < 20 || k > *len - at)
            break;
        kids++;
        at += k;
    }
    c[26] = (uint8_t)(kids >> 8), c[27] = (uint8_t)kids;
    memcpy(c + 32, data, *len);
    bb_free(data);
    *len += 32;
    return c;
}

/* The value an input's tween track sends at ms (malloc'd), or false. */
static bool tween_now(qt_native *p, const input *in, int64_t ms, uint8_t **v, size_t *len, uint32_t *type)
{
    int i = tween_of_id(p, in->from);
    if (i < 0)
        return false;
    trak *t = &p->tween[i];
    int64_t mt = media_time(t, p->scale, ms);
    if (mt < 0 || !t->nsamples)
        return false;
    int64_t k = sample_at(t, mt);
    if (k != p->tween_k[i]) {
        bb_free(p->tween_data[i]);
        uint32_t n = t->size[k];
        uint8_t *d = read_at(p, t->offset[k], n);
        p->tween_data[i] = d ? as_container(d, &n) : NULL;
        p->tween_len[i] = p->tween_data[i] ? n : 0;
        p->tween_k[i] = k;
    }
    const uint8_t *c = p->tween_data[i];
    if (!c)
        return false;
    uint32_t tw = in->subi ? qta_find(c, p->tween_len[i], 0, four("twen"), in->subi)
                           : qta_index(c, p->tween_len[i], 0, four("twen"), 1, NULL);
    if (!tw)
        return false;
    int64_t end = k + 1 < t->nsamples ? t->time[k + 1] : t->media_duration;
    double pc = qt_tween_percent(c, p->tween_len[i], tw, (double)(mt - t->time[k]), (double)(end - t->time[k]));
    return qt_tween_value(c, p->tween_len[i], tw, 0, pc, v, len, type) == 0;
}

static uint64_t fnv(uint64_t h, const uint8_t *b, size_t n)
{
    for (size_t i = 0; i < n; i++)
        h = (h ^ b[i]) * 1099511628211u;
    return h;
}

static double fixed_at(const uint8_t *b) { return (int32_t)be32(b) / 65536.0; }

/* The tween values a track is fed, applied: its matrix, clip and graphics
 * mode, or its sprites' properties.  True if they changed. */
static bool apply_modifiers(qt_native *p, visual *v, int64_t ms)
{
    uint64_t h = 14695981039346656037u;
    double m[6];
    memcpy(m, v->base, sizeof m);
    bool clipped = false;
    double clip[4] = { 0 };
    int32_t mode = 0;
    uint16_t op[3] = { 0 };
    bool sprites = false;
    for (int i = 0; i < v->nin; i++) {
        const input *in = &v->in[i];
        uint8_t *d = NULL;
        size_t n;
        uint32_t ty;
        if (!tween_now(p, in, ms, &d, &n, &ty)) {
            bb_free(d);
            continue;
        }
        h = fnv(h, d, n);
        h = fnv(h, (const uint8_t *)&in->type, sizeof in->type);
        switch (in->type) {
        case 1: /* kTrackModifierTypeMatrix */
            if (n >= 36)
                m[0] = fixed_at(d), m[1] = fixed_at(d + 4), m[2] = fixed_at(d + 12), m[3] = fixed_at(d + 16),
                m[4] = fixed_at(d + 24), m[5] = fixed_at(d + 28);
            break;
        case 2: /* kTrackModifierTypeClip: a rectangle */
            if (n >= 8) {
                clipped = true;
                for (int k = 0; k < 4; k++)
                    clip[k] = (int16_t)be16(d + k * 2);
            }
            break;
        case 5: /* kTrackModifierTypeGraphicsMode: mode and colour */
            if (n >= 10) {
                mode = (int32_t)be32(d);
                for (int k = 0; k < 3; k++)
                    op[k] = (uint16_t)be16(d + 4 + k * 2);
            }
            break;
        case 6: case 7: case 11: case 12: case 13: /* a sprite's matrix, mode, image, layer, visibility */
            if (v->sprite) {
                static const uint32_t props[14] = { [6] = 1, [7] = 6, [11] = 100, [12] = 5, [13] = 4 };
                uint8_t val[36];
                uint32_t vl = in->type == 6 ? 36 : in->type == 7 ? 10 : 2;
                memset(val, 0, sizeof val);
                if (in->type == 6 || in->type == 7)
                    memcpy(val, d, n < vl ? n : vl);
                else /* a short from whatever number type sends it */
                    val[0] = (uint8_t)((n >= 4 && ty != 1 ? (int32_t)be32(d) >> (ty == 3 ? 16 : 0) : (int16_t)be16(d)) >> 8),
                    val[1] = (uint8_t)(n >= 4 && ty != 1 ? (int32_t)be32(d) >> (ty == 3 ? 16 : 0) : (int16_t)be16(d));
                qt_sprite_set(v->sprite, in->obid, props[in->type], val, vl);
                sprites = true;
            }
            break;
        }
        bb_free(d);
    }
    if (h == v->mod_hash)
        return false;
    v->mod_hash = h;
    v->a = m[0], v->b = m[1], v->c = m[2], v->d = m[3], v->tx = m[4], v->ty = m[5];
    v->clipped = clipped;
    memcpy(v->clip, clip, sizeof clip);
    v->mode = mode;
    memcpy(v->op, op, sizeof op);
    if (sprites && v->rgba)
        v->drawn = qt_sprite_draw(v->sprite, v->rgba);
    return true;
}

/* A visual's picture now, for an effect: RGBA, its size. */
static const uint8_t *picture_of(const qt_native *p, const visual *u, int *w, int *h)
{
    if (u->kind == VIDEO) {
        *w = p->fw, *h = p->fh;
        return p->frame && p->decoded >= 0 ? p->frame : NULL;
    }
    if (u->kind == VIDEO2) {
        *w = u->fw, *h = u->fh;
        return u->frame && u->decoded >= 0 ? u->frame : NULL;
    }
    *w = u->tw, *h = u->th;
    return u->drawn ? u->rgba : NULL;
}

static uint8_t *scaled(const uint8_t *src, int sw, int sh, int w, int h)
{
    uint8_t *o = bb_malloc((size_t)w * (size_t)h * 4, BB_BYTES);
    for (int y = 0; o && y < h; y++)
        for (int x = 0; x < w; x++)
            memcpy(o + ((size_t)y * (size_t)w + (size_t)x) * 4,
                   src + ((size_t)(y * sh / h) * (size_t)sw + (size_t)(x * sw / w)) * 4, 4);
    return o;
}

/* An effect track's frame: its sample's parameters, the point in the
 * sample, its sources (the tracks its inputs name srcA, srcB, srcC, in
 * the order of its references where they don't say). */
static bool effect_to(qt_native *p, visual *v, int64_t ms, bool sources_changed)
{
    trak *t = v->t;
    int64_t mt = media_time(t, p->scale, ms);
    int64_t k = mt >= 0 && t->nsamples && (t->media_duration <= 0 || mt < t->media_duration) ? sample_at(t, mt) : -1;
    if (k < 0) {
        bool was = v->drawn;
        v->drawn = false;
        v->shown = -1;
        return was;
    }
    int64_t end = k + 1 < t->nsamples ? t->time[k + 1] : t->media_duration;
    double at = end > t->time[k] ? (double)(mt - t->time[k]) / (double)(end - t->time[k]) : 0;
    uint64_t h = fnv(fnv(14695981039346656037u, (const uint8_t *)&k, sizeof k), (const uint8_t *)&at, sizeof at);
    if (!sources_changed && v->drawn && h == v->mod_hash && v->shown == k)
        return false;
    v->mod_hash = h;
    v->shown = k;
    uint32_t type = t->vf[t->desc[k] < t->ndescs ? t->desc[k] : 0].format;
    const uint8_t *src[3] = { NULL, NULL, NULL };
    uint8_t *own[3] = { NULL, NULL, NULL };
    int next = 0;
    for (int i = 0; i < v->nin; i++) {
        const visual *u = visual_of_id(p, v->in[i].from);
        uint32_t ds = v->in[i].dtst; /* 'srcA' (or 'srca', as iShell's movies have it), 'srcB', 'srcC' */
        int letter = (int)((ds & 0xFF) | 0x20) - 'a';
        int slot = (ds & 0xFFFFFF00u) == 0x73726300u && letter >= 0 && letter < 3 ? letter : next;
        next = slot + 1;
        int w, hh;
        const uint8_t *pic = u ? picture_of(p, u, &w, &hh) : NULL;
        if (!pic || slot > 2 || w <= 0 || hh <= 0)
            continue;
        if (w == v->tw && hh == v->th) {
            src[slot] = pic;
        } else {
            bb_free(own[slot]);
            src[slot] = own[slot] = scaled(pic, w, hh, v->tw, v->th);
        }
    }
    uint8_t *params = read_at(p, t->offset[k], t->size[k]);
    uint32_t pn = params ? t->size[k] : 0;
    if (params)
        params = as_container(params, &pn);
    uint8_t *o = icm_effect_apply(type, params, params ? pn : 0, at, src, v->tw, v->th);
    bb_free(params);
    for (int i = 0; i < 3; i++)
        bb_free(own[i]);
    v->drawn = o != NULL;
    if (o) {
        memcpy(v->rgba, o, (size_t)v->tw * (size_t)v->th * 4);
        bb_free(o);
    }
    return true;
}

/* ---- Flash ---- */

static double clock_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ts.tv_nsec / 1e9;
}

/* A Flash track at a time: its main timeline at the frame the media time
 * reaches, its clips stepped by the clock, drawn when anything changed. */
static bool flash_to(qt_native *p, visual *v, int64_t ms)
{
    trak *t = v->t;
    if (!v->flash && !v->flash_failed) {
        uint8_t *data = t->nsamples ? read_at(p, t->offset[0], t->size[0]) : NULL;
        v->flash = data ? qt_flash_new(data, t->size[0]) : NULL;
        v->flash_failed = !v->flash;
        bb_free(data);
        v->flash_clock = clock_s();
    }
    if (!v->flash)
        return false;
    int64_t mt = media_time(t, p->scale, ms);
    if (mt < 0) {
        /* past the track's end (the clock jumped over its last frame): that frame */
        int64_t end = 0;
        for (int i = 0; i < t->nedits; i++)
            end = t->edits[i].movie_start + t->edits[i].movie_len;
        int64_t end_ms = t->nedits ? end * 1000 / p->scale : t->media_duration * 1000 / t->scale;
        if (ms >= end_ms && end_ms > 0 && t->media_duration > 0) {
            mt = t->media_duration;
        } else {
            bool was = v->drawn;
            v->drawn = false;
            return was;
        }
    }
    /* at (or past) the media's end: its last frame, whose actions (a loop
     * back to the start, often) run as the movie ends */
    double rate = qt_flash_rate(v->flash);
    /* (two milliseconds' grace: the movie's clock keeps milliseconds, a
     * frame's start comes back a little early) */
    int frame = (int)floor(((double)mt + t->scale * 0.002) * rate / t->scale) + 1;
    if (t->media_duration > 0 && mt >= t->media_duration - 1)
        frame = qt_flash_frames(v->flash);
    qt_flash_seek(v->flash, frame);
    double now = clock_s();
    if (now - v->flash_clock >= 1 / rate) {
        qt_flash_tick(v->flash);
        v->flash_clock = now - v->flash_clock > 4 / rate ? now : v->flash_clock + 1 / rate;
    }
    if (!qt_flash_changed(v->flash) && v->drawn)
        return false;
    bool opaque = !(v->mode >= 256 && v->mode <= 260);
    qt_flash_draw(v->flash, v->rgba, v->tw, v->th, v->flash_view, opaque);
    v->drawn = true;
    return true;
}

qt_flash *qt_native_flash(qt_native *p, int track)
{
    for (int i = 0; p && i < p->nvis; i++)
        if (p->vis[i].track == track && p->vis[i].kind == FLASH) {
            visual *v = &p->vis[i];
            if (!v->flash && !v->flash_failed)
                flash_to(p, v, 0);
            return v->flash;
        }
    return NULL;
}

bool qt_native_has_flash(const qt_native *p)
{
    for (int i = 0; p && i < p->nvis; i++)
        if (p->vis[i].kind == FLASH && !p->vis[i].flash_failed)
            return true;
    return false;
}

bool qt_native_flash_sound(qt_native *p, float *mix, int frames, int lead, bool playing)
{
    bool any = false;
    for (int i = 0; p && i < p->nvis; i++)
        if (p->vis[i].kind == FLASH && p->vis[i].flash)
            any |= qt_flash_sound(p->vis[i].flash, mix, frames, lead, playing);
    return any;
}

bool qt_native_flash_point(qt_native *p, int track, double x, double y, double *sx, double *sy)
{
    for (int i = 0; p && i < p->nvis; i++) {
        visual *v = &p->vis[i];
        if (v->track != track || v->kind != FLASH || !v->flash || v->tw <= 0 || v->th <= 0)
            continue;
        int w, h;
        qt_flash_stage(v->flash, &w, &h);
        const double *vw = v->flash_view;
        if (vw[2] > vw[0] && vw[3] > vw[1]) {
            /* a zoomed view: twips of the stage, from its left top */
            double tx = vw[0] + x * (vw[2] - vw[0]) / v->tw, ty = vw[1] + y * (vw[3] - vw[1]) / v->th;
            *sx = tx / 20, *sy = ty / 20;
        } else {
            *sx = x * w / v->tw;
            *sy = y * h / v->th;
        }
        return true;
    }
    return false;
}

void qt_native_flash_view(qt_native *p, int track, const double view[4])
{
    for (int i = 0; p && i < p->nvis; i++)
        if (p->vis[i].track == track && p->vis[i].kind == FLASH) {
            memcpy(p->vis[i].flash_view, view, sizeof p->vis[i].flash_view);
            p->vis[i].drawn = false;
            p->dirty = true;
        }
}

/* ---- Child movies ---- */

/* The data reference a movie track's sample names (id 0: the default). */
static bool child_ref_of(const uint8_t *c, uint32_t n, uint32_t id, uint32_t *type, const uint8_t **ref,
                         uint32_t *len, uint32_t *id_out)
{
    if (!id) {
        uint32_t dl;
        const uint8_t *d = qta_data(c, n, qta_find(c, n, 0, four("ddri"), 1), &dl);
        if (d && dl >= 4)
            id = be32(d);
    }
    uint32_t got = 0;
    uint32_t a = id ? qta_find(c, n, 0, four("mmdr"), id) : qta_index(c, n, 0, four("mmdr"), 1, &got);
    if (!a)
        a = qta_index(c, n, 0, four("mmdr"), 1, &got);
    else if (id)
        got = id;
    uint32_t dl;
    const uint8_t *d = a ? qta_data(c, n, a, &dl) : NULL;
    if (!d || dl < 4)
        return false;
    *type = be32(d);
    *ref = d + 4;
    *len = dl - 4;
    if (id_out)
        *id_out = got ? got : qta_id(c, a);
    return true;
}

static uint32_t leaf32(const uint8_t *c, uint32_t n, const char *type, uint32_t dflt, int bytes)
{
    uint32_t dl;
    const uint8_t *d = qta_data(c, n, qta_find(c, n, 0, four(type), 1), &dl);
    if (!d || dl < (uint32_t)bytes)
        return dflt;
    return bytes == 1 ? d[0] : bytes == 2 ? be16(d) : be32(d);
}

static int64_t time_record_ms(const uint8_t *c, uint32_t n, const char *type)
{
    uint32_t dl;
    const uint8_t *d = qta_data(c, n, qta_find(c, n, 0, four(type), 1), &dl);
    if (!d || dl < 12 || !be32(d + 8))
        return 0;
    return (int64_t)be64(d) * 1000 / (int32_t)be32(d + 8);
}

static void load_child(qt_native *p, visual *v, int64_t s)
{
    qt_native_close(v->child);
    v->child = NULL;
    v->child_sample = s;
    v->decoded = -1;
    v->child_serial = 0;
    v->child_path[0] = 0;
    if (s < 0)
        return;
    uint32_t n = v->t->size[s];
    uint8_t *c = as_container(read_at(p, v->t->offset[s], n), &n);
    if (!c)
        return;
    uint32_t type = 0, len = 0, id = 0;
    const uint8_t *ref = NULL;
    bool have = child_ref_of(c, n, v->child_id, &type, &ref, &len, &id);
    if (v->child_ref && (!have || v->child_ref_for == id || !v->child_ref_for)) {
        type = v->child_ref_type;
        ref = v->child_ref;
        len = v->child_ref_len;
        have = true;
    }
    v->child_begin_ms = time_record_ms(c, n, "clpb");
    v->child_loop = (int)leaf32(c, n, "loop", 0, 1);
    char path[1024];
    bool found = false;
    if (have && type == four("url ") && len && !memchr(ref, ':', strnlen((const char *)ref, len)) && p->self_path[0]) {
        /* a relative URL: beside the movie's file */
        const char *slash = strrchr(p->self_path, '/');
        snprintf(path, sizeof path, "%.*s/%.*s", slash ? (int)(slash - p->self_path) : 0, p->self_path,
                 (int)strnlen((const char *)ref, len), (const char *)ref);
        found = true;
    }
    if (found || (have && qt_dref_path(type, ref, len, p->self_path[0] ? p->self_path : NULL, path, sizeof path))) {
        uint32_t ml = 0;
        uint8_t *moov = qt_moov_of_file(path, &ml);
        const uint8_t *mvhd = NULL;
        uint32_t hn = 0;
        if (moov)
            mvhd = child(moov + 8, moov + ml, "mvhd", &hn);
        if (mvhd && hn >= 20) {
            int at = mvhd[0] == 1 ? 20 : 12;
            v->child_scale = (int32_t)be32(mvhd + at);
            uint64_t dur = mvhd[0] == 1 ? be64(mvhd + at + 4) : be32(mvhd + at + 4);
            v->child_dur_ms = v->child_scale > 0 ? (int64_t)(dur * 1000 / (uint64_t)v->child_scale) : 0;
            int64_t clip_d = time_record_ms(c, n, "clpd");
            if (clip_d > 0 && v->child_begin_ms + clip_d < v->child_dur_ms)
                v->child_dur_ms = v->child_begin_ms + clip_d;
            v->child = qt_native_open(moov, ml, path, v->child_scale, NULL, 0);
            snprintf(v->child_path, sizeof v->child_path, "%s", path);
        }
        bb_free(moov);
    }
    bb_free(c);
}

static bool child_to(qt_native *p, visual *v, int64_t ms)
{
    int64_t s = showing(p, v->t, ms);
    if (s != v->child_sample)
        load_child(p, v, s);
    if (!v->child) {
        bool was = v->decoded >= 0;
        v->decoded = -1;
        return was;
    }
    double cms;
    if (v->child_free) {
        cms = v->child_ms0 + (clock_s() - v->child_clock0) * 1000 * v->child_rate;
    } else {
        int64_t start = media_to_ms(v->t, p->scale, v->t->time[s]);
        cms = (double)(ms - start) + v->child_begin_ms;
    }
    int64_t dur = v->child_dur_ms;
    if (dur > v->child_begin_ms && cms >= dur) {
        double span = (double)(dur - v->child_begin_ms);
        double k = fmod(cms - v->child_begin_ms, span);
        if (v->child_loop == 1)
            cms = v->child_begin_ms + k;
        else if (v->child_loop == 2)
            cms = ((int64_t)((cms - v->child_begin_ms) / span) & 1) ? dur - k : v->child_begin_ms + k;
        else
            cms = (double)dur - 1;
    }
    if (cms < 0)
        cms = 0;
    uint32_t serial = v->child_serial;
    if (!qt_native_frame(v->child, (int64_t)cms, &serial, &v->frame, &v->fw, &v->fh))
        return false;
    v->child_serial = serial;
    v->decoded = 0;
    return true;
}

static visual *child_visual(qt_native *p, int track)
{
    for (int i = 0; p && i < p->nvis; i++)
        if (p->vis[i].kind == CHILD && (track < 0 || p->vis[i].track == track))
            return &p->vis[i];
    return NULL;
}

bool qt_native_child_info(qt_native *p, int track, char *path, size_t n, int64_t *dur_ms)
{
    visual *v = child_visual(p, track);
    if (!v || !v->child)
        return false;
    if (path)
        snprintf(path, n, "%s", v->child_path);
    if (dur_ms)
        *dur_ms = v->child_dur_ms;
    return true;
}

bool qt_native_child_ref(qt_native *p, int track, uint32_t id, int index, uint32_t *type, uint8_t **ref,
                         uint32_t *len, uint32_t *id_out)
{
    visual *v = child_visual(p, track);
    if (!v || !v->t->nsamples)
        return false;
    int64_t s = v->child_sample >= 0 ? v->child_sample : 0;
    uint32_t n = v->t->size[s];
    uint8_t *c = as_container(read_at(p, v->t->offset[s], n), &n);
    if (!c)
        return false;
    if (!id && index > 0) {
        uint32_t got = 0;
        if (qta_index(c, n, 0, four("mmdr"), index, &got))
            id = got;
    }
    const uint8_t *r;
    bool ok = child_ref_of(c, n, id, type, &r, len, id_out);
    if (ok && v->child_ref && v->child_ref_for == *id_out) {
        *type = v->child_ref_type;
        r = v->child_ref;
        *len = v->child_ref_len;
    }
    if (ok) {
        *ref = bb_malloc(*len ? *len : 1, BB_BYTES);
        if (*ref)
            memcpy(*ref, r, *len);
    }
    bb_free(c);
    return ok && *ref;
}

bool qt_native_child_set_ref(qt_native *p, int track, uint32_t id, uint32_t type, const uint8_t *ref, uint32_t len)
{
    visual *v = child_visual(p, track);
    if (!v)
        return false;
    bb_free(v->child_ref);
    v->child_ref = bb_malloc(len ? len : 1, BB_BYTES);
    if (!v->child_ref)
        return false;
    memcpy(v->child_ref, ref, len);
    v->child_ref_len = len;
    v->child_ref_type = type;
    v->child_ref_for = id;
    return true;
}

bool qt_native_child_load(qt_native *p, int track, uint32_t id)
{
    visual *v = child_visual(p, track);
    if (!v)
        return false;
    v->child_id = id;
    v->child_sample = -2; /* opened again when next shown */
    p->dirty = true;
    return true;
}

/* A wired action on a child movie: rate (65536 normal), time (ms), or
 * the start (-1) or end (-2). */
bool qt_native_child_control(qt_native *p, int track, int what, double value)
{
    visual *v = child_visual(p, track);
    if (!v || !v->child)
        return false;
    double now = clock_s();
    double cur = v->child_free ? v->child_ms0 + (now - v->child_clock0) * 1000 * v->child_rate : v->child_begin_ms;
    if (!v->child_free)
        v->child_rate = 1;
    v->child_free = true;
    switch (what) {
    case 0: v->child_rate = value / 65536.0; break;
    case 1: cur = value; break;
    case 2: cur = value < -1.5 ? (double)v->child_dur_ms : v->child_begin_ms; break;
    default: return false;
    }
    v->child_ms0 = cur;
    v->child_clock0 = now;
    p->dirty = true;
    return true;
}

static bool composite_frame(qt_native *p, int64_t ms)
{
    bool changed = !p->composed || p->dirty;
    p->dirty = false;
    for (int i = 0; i < p->nvis; i++) {
        visual *v = &p->vis[i];
        if (v->kind == EFFECT)
            continue;
        bool now = false;
        if (v->kind == VIDEO || v->kind == VIDEO2) {
            int64_t mt = media_time(v->t, p->scale, ms);
            int64_t want = mt >= 0 ? picture_at(v->t, mt) : -1; /* an empty edit keeps the last picture */
            if (want >= 0 && want != (v->kind == VIDEO ? p->decoded : v->decoded)) {
                if (v->kind == VIDEO)
                    video_to(p, want);
                else
                    video2_to(p, v, want);
                now = true;
            }
        } else if (v->kind == FLASH) {
            now = flash_to(p, v, ms);
        } else if (v->kind == CHILD) {
            now = child_to(p, v, ms);
        } else {
            int64_t want = showing(p, v->t, ms);
            if (want != v->shown || !p->composed) {
                if (v->kind == TEXT)
                    text_to(p, v, want);
                else
                    sprite_to(p, v, want);
                v->shown = want;
                v->mod_hash = 0; /* a sprite's modifiers again on the sample's state */
                now = true;
            }
        }
        if (v->nin && apply_modifiers(p, v, ms))
            now = true;
        changed |= now;
    }
    /* effects after their sources, twice for an effect of an effect */
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < p->nvis; i++) {
            visual *v = &p->vis[i];
            bool chained = false;
            for (int k = 0; k < v->nin && !chained; k++) {
                const visual *u = visual_of_id(p, v->in[k].from);
                chained = u && u->kind == EFFECT;
            }
            if (v->kind == EFFECT && (!pass || chained) && effect_to(p, v, ms, changed))
                changed = true;
        }
    if (changed) {
        compose(p);
        p->composed = true;
        p->serial++;
    }
    return true;
}

bool qt_native_frame(qt_native *p, int64_t ms, uint32_t *serial, uint8_t **rgba, int *w, int *h)
{
    trak *t = &p->video;
    const uint8_t *frame;
    int fw, fh;
    if (p->composite) {
        composite_frame(p, ms);
        frame = p->canvas;
        fw = p->cw;
        fh = p->ch;
    } else {
        if (!t->present)
            return false;
        int64_t mt = media_time(t, p->scale, ms);
        if (mt < 0) /* an empty edit keeps the last picture */
            return false;
        int64_t want = picture_at(t, mt);
        if (want != p->decoded) {
            video_to(p, want);
            p->serial++;
        }
        frame = p->frame;
        fw = p->fw;
        fh = p->fh;
    }
    if (!frame || *serial == p->serial)
        return false;
    size_t n = (size_t)fw * (size_t)fh * 4;
    if (*w != fw || *h != fh || !*rgba) {
        bb_free(*rgba);
        *rgba = bb_malloc(n, BB_BYTES);
    }
    memcpy(*rgba, frame, n);
    *w = fw;
    *h = fh;
    *serial = p->serial;
    return true;
}

/* The sound for movie time [from, to) ms (within one edit), as PCM. */
uint32_t qt_native_sound(qt_native *p, int64_t from_ms, int64_t to_ms, int16_t **pcm, int *channels, double *rate)
{
    *pcm = NULL;
    trak *t = &p->sound;
    if (!t->present || to_ms <= from_ms)
        return 0;
    *channels = t->sf.channels;
    *rate = t->sf.rate;
    int64_t a = media_time(t, p->scale, from_ms), b = media_time(t, p->scale, to_ms);
    if (b < 0) /* past the end of the edit */
        b = media_time(t, p->scale, to_ms - 1) + 1;
    if (a < 0 || b <= a)
        return 0;
    /* media time to frames */
    uint64_t fa = (uint64_t)((double)a * t->sf.rate / t->scale), fb = (uint64_t)((double)b * t->sf.rate / t->scale);
    if (fb <= fa)
        return 0;
    if (fb - fa > (uint64_t)t->sf.rate * 10)
        fb = fa + (uint64_t)t->sf.rate * 10;
    size_t nch = (size_t)t->sf.channels;
    int16_t *out = bb_calloc((size_t)(fb - fa) * nch, sizeof *out, BB_BYTES);
    if (!out)
        return 0;
    for (uint32_t c = 0; c < t->nchunks; c++) {
        uint64_t c0 = t->chunk_first[c], c1 = c0 + t->chunk_frames[c];
        if (c1 <= fa || c0 >= fb)
            continue;
        size_t bytes = 0;
        const uint32_t *sizes = NULL;
        if (t->pkt_size) {
            sizes = t->pkt_size + t->chunk_pkt_first[c];
            for (uint32_t j = 0; j < t->chunk_pkts[c]; j++)
                bytes += sizes[j];
        } else {
            bytes = qt_adec_bytes(&t->sf, t->chunk_frames[c]);
        }
        uint8_t *data = bytes ? read_at(p, t->chunk_offset[c], (uint32_t)bytes) : NULL;
        if (!data)
            continue;
        int16_t *dec = NULL;
        uint32_t got;
        if (qt_adec_stateful(&t->sf)) {
            /* in order through the track's run; else after the end of the chunk before */
            size_t pre = qt_adec_run_preroll(t->run, &t->sf, c), before = 0;
            uint8_t *pd = NULL;
            if (pre) {
                if (t->pkt_size)
                    for (uint32_t j = 0; j < t->chunk_pkts[c - 1]; j++)
                        before += t->pkt_size[t->chunk_pkt_first[c - 1] + j];
                else
                    before = qt_adec_bytes(&t->sf, t->chunk_frames[c - 1]);
                if (pre > before)
                    pre = before;
                pd = pre ? read_at(p, t->chunk_offset[c - 1] + before - pre, (uint32_t)pre) : NULL;
            }
            got = qt_adec_run_decode(&t->run, &t->sf, c, pd, pd ? pre : 0, data, bytes, sizes,
                                     sizes ? (int)t->chunk_pkts[c] : 0, &dec);
            bb_free(pd);
        } else {
            got = sizes ? qt_adec_decode_packets(&t->sf, data, bytes, sizes, (int)t->chunk_pkts[c], &dec)
                        : qt_adec_decode(&t->sf, data, bytes, &dec);
        }
        bb_free(data);
        for (uint64_t f = c0 > fa ? c0 : fa; f < c1 && f < fb && f - c0 < got; f++)
            memcpy(out + (f - fa) * nch, dec + (f - c0) * nch, nch * sizeof *out);
        bb_free(dec);
    }
    /* tween tracks' volume (8.8) and balance (-128 to 128) */
    double vol = 1, bal = 0;
    for (int i = 0; i < p->nsound_in; i++) {
        uint8_t *d = NULL;
        size_t n;
        uint32_t ty;
        if ((p->sound_in[i].type == 3 || p->sound_in[i].type == 4) && tween_now(p, &p->sound_in[i], from_ms, &d, &n, &ty) &&
            n >= 2) {
            double v = ty == 3 && n >= 4 ? fixed_at(d) * 256 : ty == 2 && n >= 4 ? (int32_t)be32(d) : (int16_t)be16(d);
            if (p->sound_in[i].type == 3)
                vol = v / 256;
            else
                bal = v < -128 ? -1 : v > 128 ? 1 : v / 128;
        }
        bb_free(d);
    }
    if (vol != 1 || bal != 0)
        for (uint64_t f = 0; f < fb - fa; f++)
            for (size_t c = 0; c < nch; c++) {
                double g = vol * (nch == 2 ? (c == 0 ? (bal > 0 ? 1 - bal : 1) : (bal < 0 ? 1 + bal : 1)) : 1);
                double x = out[f * nch + c] * g;
                out[f * nch + c] = (int16_t)(x > 32767 ? 32767 : x < -32768 ? -32768 : x);
            }
    *pcm = out;
    return (uint32_t)(fb - fa);
}

/* A sprite track's sprites as they are showing (for the sprite media
 * handler), and its picture made again after they changed. */
qt_sprite *qt_native_sprite(qt_native *p, int track)
{
    for (int i = 0; p && i < p->nvis; i++)
        if (p->vis[i].track == track && p->vis[i].kind == SPRITE)
            return p->vis[i].sprite;
    return NULL;
}

void qt_native_redraw(qt_native *p, int track)
{
    for (int i = 0; p && i < p->nvis; i++) {
        visual *v = &p->vis[i];
        if (v->track != track)
            continue;
        if (v->kind == SPRITE && v->sprite && v->rgba)
            v->drawn = qt_sprite_draw(v->sprite, v->rgba);
        else if (v->kind == TEXT)
            v->shown = -2; /* drawn again from its sample */
        p->dirty = true;
    }
}

/* A text track's drawing, as it shows. */
qt_text *qt_native_text(qt_native *p, int track)
{
    for (int i = 0; p && i < p->nvis; i++)
        if (p->vis[i].track == track && p->vis[i].kind == TEXT)
            return p->vis[i].text;
    return NULL;
}

/* A text sample shown other than as it is (TextMediaSetTextProperty and
 * the text procedure's dfDontDisplay), until another is. */
void qt_native_text_override(qt_native *p, int track, int64_t sample, const uint8_t *bytes, uint32_t len, bool hidden)
{
    for (int i = 0; p && i < p->nvis; i++) {
        visual *v = &p->vis[i];
        if (v->track != track || v->kind != TEXT)
            continue;
        bb_free(v->alt);
        v->alt = NULL;
        v->alt_len = 0;
        v->alt_for = sample;
        v->alt_hidden = hidden;
        if (bytes && len) {
            v->alt = bb_malloc(len, BB_BYTES);
            memcpy(v->alt, bytes, len);
            v->alt_len = len;
        }
        v->shown = -2;
        p->dirty = true;
    }
}

uint8_t *qt_native_text_sample(qt_native *p, int track, uint32_t *len)
{
    *len = 0;
    for (int i = 0; p && i < p->nvis; i++) {
        visual *v = &p->vis[i];
        if (v->track != track || v->kind != TEXT || v->shown < 0)
            continue;
        if (v->alt_for == v->shown && v->alt) {
            uint8_t *b = bb_malloc(v->alt_len ? v->alt_len : 1, BB_BYTES);
            if (b)
                memcpy(b, v->alt, v->alt_len), *len = v->alt_len;
            return b;
        }
        uint8_t *b = read_at(p, v->t->offset[v->shown], v->t->size[v->shown]);
        if (b)
            *len = v->t->size[v->shown];
        return b;
    }
    return NULL;
}

/* The sample of a track showing at ms, and its size (text and sprites). */
int64_t qt_native_showing(qt_native *p, int track)
{
    for (int i = 0; p && i < p->nvis; i++)
        if (p->vis[i].track == track)
            return p->vis[i].shown;
    return -1;
}
