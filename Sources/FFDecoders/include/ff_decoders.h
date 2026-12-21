/*
 * Sorenson Video 1 and 3 and QDesign Music 1 and 2 decoding, from FFmpeg
 * (LGPL 2.1 or later: see ../COPYING.LGPLv2.1 and ../README.md).
 */
#ifndef FF_DECODERS_H
#define FF_DECODERS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---- Sorenson Video 1 ('SVQ1') ----
 *
 * The decoder's state lives in memory the caller provides: it holds no
 * pointers (two YUV 4:1:0 pictures and the header's fields), so it may
 * be moved, saved and reloaded as plain bytes.  It must be 16-byte
 * aligned. */

/* Bytes of state for pictures up to width by height (0 if too big). */
size_t svq1_state_size(int width, int height);
/* Make size bytes at state a decoder for pictures up to width by height
 * (no reference picture yet). */
void svq1_state_init(void *state, size_t size, int width, int height);

typedef struct {
    int width, height;        /* the picture's size, from its key frame */
    const uint8_t *plane[3];  /* Y, then U and V at a quarter of each dimension */
    int stride[3];
    bool key;                 /* a key frame */
} svq1_picture;

enum {
    SVQ1_OK = 0,
    SVQ1_ERROR = -1,     /* damaged, or a delta frame with no picture before it */
    SVQ1_TOO_BIG = -2,   /* a key frame larger than the state was made for: */
                         /* pic->width and height say how large */
};

/* Decode one frame (a sample's bytes).  On SVQ1_OK pic shows the picture
 * decoded, which stays in the state until the next call. */
int svq1_decode(void *state, const uint8_t *data, size_t len, svq1_picture *pic);

/* ---- Sorenson Video 3 ('SVQ3') ----
 *
 * A decoder is set up from the whole ImageDescription (its 'SMI ' atom
 * holds the "SEQH" header with the size and coding flags), with the
 * description's width and height for a stream without one.  Its state is
 * the host's own memory (malloc'd), pictures and all. */
typedef struct svq3_decoder svq3_decoder;

typedef struct {
    int width, height;        /* the picture's size */
    const uint8_t *plane[3];  /* Y, then U and V at half of each dimension (4:2:0), */
    int stride[3];            /* full range (0-255, JPEG's) */
    bool key;                 /* a key frame */
} svq3_picture;

enum {
    SVQ3_OK = 0,
    SVQ3_ERROR = -1,     /* damaged, or not one the decoder knows */
    SVQ3_NO_FRAME = 1,   /* a drain with nothing held back (see svq3_drain) */
};

/* Called when a frame predicts from a picture the decoder hasn't got (it
 * was made since the frames before were decoded): fill the planes, of
 * width by height (U and V half that), with the best guess at it.
 * Without one the picture is black. */
typedef void (*svq3_fill_fn)(void *ctx, uint8_t *const plane[3], const int stride[3], int width, int height);

/* NULL if the description's header can't be read. */
svq3_decoder *svq3_open(const uint8_t *desc, size_t len, int width, int height);
/* Decode one frame (a sample's bytes, in decoding order).  On SVQ3_OK pic
 * shows the picture to show now, which stays in the decoder until the
 * next call: with B-frames, the reference picture before this one, as
 * FFmpeg holds them back; otherwise (and for the first after a key frame)
 * this frame's own. */
int svq3_decode(svq3_decoder *d, const uint8_t *data, size_t len, svq3_fill_fn fill, void *ctx,
                svq3_picture *pic);
/* At the end of the stream, emit the picture the decoder held back for
 * B-frame reordering (there is at most one, the last frame decoded).
 * SVQ3_OK with pic set the first call after the last frame; SVQ3_NO_FRAME
 * when nothing is held (a low-delay stream, or already drained).  pic
 * stays valid until the next call, as after svq3_decode. */
int svq3_drain(svq3_decoder *d, svq3_picture *pic);
void svq3_close(svq3_decoder *d);

/* ---- QDesign Music 1 ('QDMC') and 2 ('QDM2') ----
 *
 * A decoder is set up from the sound description's 'wave' atom (its
 * contents: 'frma' naming the format, then 'QDCA' with the parameters).
 * Its state is the host's own memory (malloc'd). */
typedef struct qdesign_decoder qdesign_decoder;

typedef struct {
    bool qdm2;              /* QDesign Music 2, else 1 */
    int channels;           /* 1 or 2 */
    int rate;               /* frames per second */
    int frames_per_packet;  /* each packet decodes to this many frames */
    int bytes_per_packet;   /* and takes this many bytes (all channels) */
} qdesign_info;

/* NULL if the parameters can't be read or aren't ones the decoder knows. */
qdesign_decoder *qdesign_open(const uint8_t *wave, size_t len, qdesign_info *info);
/* One packet (at least bytes_per_packet bytes) into out (frames_per_packet
 * frames, interleaved); returns the frames written, or -1 if damaged (out
 * then holds silence and the decoder starts again). */
int qdesign_decode(qdesign_decoder *d, const uint8_t *packet, size_t len, int16_t *out);
/* Forget the sound before: the next packet starts afresh. */
void qdesign_reset(qdesign_decoder *d);
void qdesign_close(qdesign_decoder *d);

#endif
