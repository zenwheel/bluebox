/*
 * H.26L/H.264/AVC/JVT/14496-10/... encoder/decoder
 * Copyright (c) 2003 Michael Niedermayer <michaelni@gmx.at>
 *
 * This file is part of FFmpeg.
 *
 * FFmpeg is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * FFmpeg is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with FFmpeg; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA
 */

/**
 * @file
 * H.264 / AVC / MPEG-4 part10 prediction functions.
 * @author Michael Niedermayer <michaelni@gmx.at>
 */

#include "compat.h"
#include "h264pred.h"

#define BIT_DEPTH 8
#include "h264pred_template.c"
#undef BIT_DEPTH

static void pred4x4_down_left_svq3_c(uint8_t *src, const uint8_t *topright,
                                     ptrdiff_t stride)
{
    LOAD_TOP_EDGE
    LOAD_LEFT_EDGE

    src[0+0*stride]=(l1 + t1)>>1;
    src[1+0*stride]=
    src[0+1*stride]=(l2 + t2)>>1;
    src[2+0*stride]=
    src[1+1*stride]=
    src[0+2*stride]=
    src[3+0*stride]=
    src[2+1*stride]=
    src[1+2*stride]=
    src[0+3*stride]=
    src[3+1*stride]=
    src[2+2*stride]=
    src[1+3*stride]=
    src[3+2*stride]=
    src[2+3*stride]=
    src[3+3*stride]=(l3 + t3)>>1;
}

static void pred16x16_plane_svq3_c(uint8_t *src, ptrdiff_t stride)
{
    pred16x16_plane_compat_8_c(src, stride, 1, 0);
}

/**
 * Set the intra prediction function pointers.
 */
av_cold void ff_h264_pred_init(H264PredContext *h)
{
    h->pred4x4[VERT_PRED           ] = pred4x4_vertical_8_c;
    h->pred4x4[HOR_PRED            ] = pred4x4_horizontal_8_c;
    h->pred4x4[DC_PRED             ] = pred4x4_dc_8_c;
    h->pred4x4[DIAG_DOWN_LEFT_PRED ] = pred4x4_down_left_svq3_c;
    h->pred4x4[DIAG_DOWN_RIGHT_PRED] = pred4x4_down_right_8_c;
    h->pred4x4[VERT_RIGHT_PRED     ] = pred4x4_vertical_right_8_c;
    h->pred4x4[HOR_DOWN_PRED       ] = pred4x4_horizontal_down_8_c;
    h->pred4x4[VERT_LEFT_PRED      ] = pred4x4_vertical_left_8_c;
    h->pred4x4[HOR_UP_PRED         ] = pred4x4_horizontal_up_8_c;
    h->pred4x4[LEFT_DC_PRED        ] = pred4x4_left_dc_8_c;
    h->pred4x4[TOP_DC_PRED         ] = pred4x4_top_dc_8_c;
    h->pred4x4[DC_128_PRED         ] = pred4x4_128_dc_8_c;

    h->pred8x8[VERT_PRED8x8   ] = pred8x8_vertical_8_c;
    h->pred8x8[HOR_PRED8x8    ] = pred8x8_horizontal_8_c;
    h->pred8x8[PLANE_PRED8x8  ] = pred8x8_plane_8_c;
    h->pred8x8[DC_PRED8x8     ] = pred8x8_dc_8_c;
    h->pred8x8[LEFT_DC_PRED8x8] = pred8x8_left_dc_8_c;
    h->pred8x8[TOP_DC_PRED8x8 ] = pred8x8_top_dc_8_c;
    h->pred8x8[ALZHEIMER_DC_L0T_PRED8x8] = pred8x8_mad_cow_dc_l0t_8;
    h->pred8x8[ALZHEIMER_DC_0LT_PRED8x8] = pred8x8_mad_cow_dc_0lt_8;
    h->pred8x8[ALZHEIMER_DC_L00_PRED8x8] = pred8x8_mad_cow_dc_l00_8;
    h->pred8x8[ALZHEIMER_DC_0L0_PRED8x8] = pred8x8_mad_cow_dc_0l0_8;
    h->pred8x8[DC_128_PRED8x8 ] = pred8x8_128_dc_8_c;

    h->pred16x16[DC_PRED8x8     ] = pred16x16_dc_8_c;
    h->pred16x16[VERT_PRED8x8   ] = pred16x16_vertical_8_c;
    h->pred16x16[HOR_PRED8x8    ] = pred16x16_horizontal_8_c;
    h->pred16x16[PLANE_PRED8x8  ] = pred16x16_plane_svq3_c;
    h->pred16x16[LEFT_DC_PRED8x8] = pred16x16_left_dc_8_c;
    h->pred16x16[TOP_DC_PRED8x8 ] = pred16x16_top_dc_8_c;
    h->pred16x16[DC_128_PRED8x8 ] = pred16x16_128_dc_8_c;
}
