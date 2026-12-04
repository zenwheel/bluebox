/*
 * The parts of libavcodec's AVCodecContext the decoders read and set
 * (QDesign's and SVQ3's), and the glue between the audio decoders and
 * ff_decoders.h.
 *
 * This file is part of Blue Box's FFDecoders target, which is licensed
 * under the GNU Lesser General Public License 2.1 or later (see
 * COPYING.LGPLv2.1).
 */
#ifndef FFDECODERS_CODEC_H
#define FFDECODERS_CODEC_H

#include "compat.h"

typedef struct AVChannelLayout {
    int nb_channels;
} AVChannelLayout;
#define AV_CHANNEL_LAYOUT_MONO { 1 }
#define AV_CHANNEL_LAYOUT_STEREO { 2 }
static inline void av_channel_layout_uninit(AVChannelLayout *l) { l->nb_channels = 0; }
static inline void av_channel_layout_default(AVChannelLayout *l, int n) { l->nb_channels = n; }

enum { AV_SAMPLE_FMT_S16 = 1 };

typedef struct AVCodecContext {
    void *priv_data;
    const uint8_t *extradata;
    int extradata_size;
    int sample_rate;
    int64_t bit_rate;
    AVChannelLayout ch_layout;
    int sample_fmt;
    int width, height;   /* the video decoder's (svq3.c) */
    int has_b_frames;
} AVCodecContext;

/* Each decoder (qdm2.c, qdmc.c) for qdesign.c: its context's size, set
 * up from avctx's extradata (priv_data zeroed), the frames and bytes of a
 * packet, one packet decoded into out, its context's memory let go. */
size_t ff_qdm2_context_size(void);
int ff_qdm2_init(AVCodecContext *avctx);
void ff_qdm2_packet(AVCodecContext *avctx, int *frames, int *bytes);
int ff_qdm2_decode(AVCodecContext *avctx, const uint8_t *buf, int16_t *out);
void ff_qdm2_close(AVCodecContext *avctx);

size_t ff_qdmc_context_size(void);
int ff_qdmc_init(AVCodecContext *avctx);
void ff_qdmc_packet(AVCodecContext *avctx, int *frames, int *bytes);
int ff_qdmc_decode(AVCodecContext *avctx, const uint8_t *buf, int16_t *out);
void ff_qdmc_close(AVCodecContext *avctx);

#endif
