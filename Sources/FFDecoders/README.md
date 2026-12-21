# FFDecoders

The Sorenson Video 1 and 3 ('SVQ1', 'SVQ3') and QDesign Music 1 and 2
('QDMC', 'QDM2') decoders, taken from FFmpeg n7.1 (`ffmpeg-7.1.tar.xz` from
ffmpeg.org). This directory is licensed under the GNU Lesser General Public
License 2.1 or later (`COPYING.LGPLv2.1`); the rest of Blue Box is MIT
licensed and uses it only through `include/ff_decoders.h`. No encoders are
here.

From FFmpeg's `libavcodec`, with their licence headers:

- `svq1dec.c` (the decoder), `svq1.c` and `svq1.h` (the frame sizes),
  `svq1_cb.h` (the codebooks), `svq1_vlc.h` (the VLC tables), and H.263's
  motion vector table (`ff_mvtab`, from `h263data.c`, now in `svq1.c`).
- `svq3.c` (the decoder), and what it takes from FFmpeg's H.264 decoder
  and its helpers, 8 bits and 4:2:0 only:
  - `h264pred.c`, `h264pred.h` and `h264pred_template.c`: the intra
    predictions (4x4, 8x8 chroma, 16x16, with SVQ3's own diagonal and plane
    ones; the 8x8 luma, 4:2:2, lossless and other codecs' ones taken out);
  - `h264dsp.c` and `h264dsp.h`: the chroma DC transform (from
    `h264idct_template.c`), the one entry of H.264's DSP table SVQ3 uses;
  - `h264data.c` and `h264data.h`: the macroblock, CBP, quantizer and scan
    tables it uses (with `ff_zigzag_scan` from `mathtables.c`);
  - `h264_parse.c` and `h264_parse.h`: `scan8`, `pack16to32` and the two
    checks of the intra prediction modes;
  - `golomb.c` and `golomb.h`: the interleaved exp-Golomb codes;
  - `hpeldsp.c`, `hpeldsp.h`, `hpel_template.c`, `pel_template.c`,
    `pixels.h` and `rnd_avg.h`: half-pel motion compensation, C only;
  - `tpeldsp.c` and `tpeldsp.h`: third-pel motion compensation;
  - `videodsp.c`, `videodsp.h` and `videodsp_template.c`: the edge
    emulation for motion vectors pointing out of the picture;
  - `bit_depth_template.c`, `mpegutils.h` (the macroblock types) and
    `rectangle.h`.
- `qdm2.c`, `qdm2data.h` and `qdm2_tablegen.h` (the tables made at start).
- `qdmc.c`.
- `get_bits.h` (the bit reader, without the cached reader), `vlc.h` and
  `vlc.c` (VLC tables, without the multi-symbol ones).
- `mpadsp.c` and `mpadsp.h`: MPEG audio's 32-band synthesis filter, which
  QDesign Music 2 uses, from `mpegaudiodsp_template.c`,
  `mpegaudiodsp_data.c`, `dct32_template.c`, `mpegaudiodsp.h` and
  `mpegaudio.h`, the float form only.

The `*_template.c` files are included by the others, not built alone
(`Package.swift` leaves them out).

What was changed:

- libavcodec's plumbing taken out: no AVCodec, AVFrame, AVPacket or
  buffer pool. The decoders' own code is as FFmpeg has it, apart from the
  entry points at each file's end (`svq1_decode`, `svq3_decode`,
  `ff_qdm2_decode`, `ff_qdmc_decode` in place of the decode callbacks),
  SVQ1's pictures and header kept in one block of plain bytes the caller
  provides (so it can be moved and saved: `svq1_state_size`), its hpeldsp
  calls as a small C function (`put_hpel`), SVQ1's packet checksum (only
  ever logged) skipped, and assertions on damaged input turned into errors.
- SVQ3: its pictures are a small `AVFrame` of planes in `svq3.c` (whole
  macroblocks each way, a line of room above and past each line's end,
  kept from one picture to the next in place of the buffer pool); the
  picture to show is copied out rather than referenced; frame skipping,
  debug output and `draw_horiz_band` are left out; the grey-only flag is
  gone; the watermark's CRC (libavutil's `AV_CRC_16_CCITT`) is written out
  in `svq3.c`. A reference picture that is missing (the decoder made again
  after a restore) is drawn by the caller's `svq3_fill_fn` when it gives
  one, else black as FFmpeg has it. Without low delay FFmpeg holds each
  picture back a frame (for B-frames); where it would give nothing (the
  first after a key frame) `svq3_decode` gives the picture just decoded,
  and `svq3_drain` (FFmpeg's end-of-stream flush, an empty packet) gives
  the last picture held back, so the final frame of such a stream is not
  lost.
- What the files took from libavutil is in `compat.h`, written again:
  macros, the byte reader, native-order reads and writes, `av_log` as
  nothing, `ff_thread_once` as `pthread_once`.
- `tx.c` (Blue Box's) stands in for libavutil's `tx`: the inverse complex
  FFT QDesign Music 1 uses and the complex-to-real transform of QDesign
  Music 2.
- `codec.h` and `qdesign.c` (Blue Box's): the few AVCodecContext fields
  the decoders read, and the `qdesign_*` calls of `ff_decoders.h`.
- Built as FFmpeg builds them: without strict aliasing, and without the
  warning for shifts of sums left without parentheses; SVQ3's watermarks
  are compressed with zlib, which the target links.

Checked against FFmpeg 7.1's own decoders on the 95 Sorenson Video 1 and
86 QDesign tracks of the corpus: the same pictures (YUV) and the same
sound within one step of 16 bits (the float transforms' rounding). The
corpus has no Sorenson Video 3 movie, only one picture (Sloppy Sokoban
1.7's PICT 10004), which decodes to FFmpeg's YUV to the byte; and 80
random streams (sizes not whole macroblocks among them, low delay or B-frames,
each of the motion modes, watermarked or not, every macroblock kind)
decode to FFmpeg's pictures, every frame, to the byte.
