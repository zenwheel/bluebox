# FFDecoders

The Sorenson Video 1 ('SVQ1') and QDesign Music 1 and 2 ('QDMC', 'QDM2')
decoders, taken from FFmpeg n7.1 (`ffmpeg-7.1.tar.xz` from ffmpeg.org).
This directory is licensed under the GNU Lesser General Public License 2.1
or later (`COPYING.LGPLv2.1`); the rest of Blue Box is MIT licensed and uses
it only through `include/ff_decoders.h`. No encoders are here.

From FFmpeg's `libavcodec`, with their licence headers:

- `svq1dec.c` (the decoder), `svq1.c` and `svq1.h` (the frame sizes),
  `svq1_cb.h` (the codebooks), `svq1_vlc.h` (the VLC tables), and H.263's
  motion vector table (`ff_mvtab`, from `h263data.c`, now in `svq1.c`).
- `qdm2.c`, `qdm2data.h` and `qdm2_tablegen.h` (the tables made at start).
- `qdmc.c`.
- `get_bits.h` (the bit reader, without the cached reader), `vlc.h` and
  `vlc.c` (VLC tables, without the multi-symbol ones).
- `mpadsp.c` and `mpadsp.h`: MPEG audio's 32-band synthesis filter, which
  QDesign Music 2 uses, from `mpegaudiodsp_template.c`,
  `mpegaudiodsp_data.c`, `dct32_template.c`, `mpegaudiodsp.h` and
  `mpegaudio.h`, the float form only.

What was changed:

- libavcodec's plumbing taken out: no AVCodec, AVFrame, AVPacket or
  buffer pool. The decoders' own code is as FFmpeg has it, apart from the
  entry points at each file's end (`svq1_decode`, `ff_qdm2_decode`,
  `ff_qdmc_decode` in place of the decode callbacks), SVQ1's pictures and
  header kept in one block of plain bytes the caller provides (so it can
  be moved and saved: `svq1_state_size`), its hpeldsp calls as a small C
  function (`put_hpel`), SVQ1's packet checksum (only ever logged) skipped,
  and assertions on damaged input turned into errors.
- What the files took from libavutil is in `compat.h`, written again:
  macros, the byte reader, `av_log` as nothing, `ff_thread_once` as
  `pthread_once`.
- `tx.c` (Blue Box's) stands in for libavutil's `tx`: the inverse complex
  FFT QDesign Music 1 uses and the complex-to-real transform of QDesign
  Music 2.
- `codec.h` and `qdesign.c` (Blue Box's): the few AVCodecContext fields
  the audio decoders read, and the `qdesign_*` calls of `ff_decoders.h`.

Checked against FFmpeg 7.1's own decoders on the 95 Sorenson Video 1 and
86 QDesign tracks of the corpus: the same pictures (YUV) and the same
sound within one step of 16 bits (the float transforms' rounding).
