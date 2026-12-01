/*
 * MPEG audio's synthesis filter, for QDesign Music 2 (mpadsp.c, from
 * FFmpeg's libavcodec/mpegaudiodsp.h and mpegaudio.h).
 *
 * This file is part of FFmpeg.
 *
 * FFmpeg is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */
#ifndef FFDECODERS_MPADSP_H
#define FFDECODERS_MPADSP_H

#include <stddef.h>

#define MPA_FRAME_SIZE 1152
#define MPA_MAX_CHANNELS 2
#define SBLIMIT 32

extern float ff_mpa_synth_window_float[];

void ff_mpa_synth_init_float(void);
void ff_mpa_synth_filter_float(float *synth_buf_ptr, int *synth_buf_offset,
                               float *window, int *dither_state,
                               float *samples, ptrdiff_t incr,
                               float *sb_samples);

#endif
