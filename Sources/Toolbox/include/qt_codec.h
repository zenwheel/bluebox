/* QuickTime's classic codecs, decoded natively (qt_codec_*.c). */
#ifndef QT_CODEC_H
#define QT_CODEC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "mem.h"
#include "qd_internal.h"

/* ---- Video ----
 *
 * A decoder turns a video track's samples into a frame of RGBA bytes
 * (R, G, B, 255 per pixel, rows top down, width * 4 bytes each).  The frame
 * belongs to the caller and is kept between samples: the classic codecs
 * code most frames as changes to the one before.  Samples come in decoding
 * order, a key frame first.
 */
typedef struct qt_vdec qt_vdec;

typedef struct {
    uint32_t format;       /* the sample description's codec: 'cvid', 'rle ', 'smc ', 'rpza', 'raw ' */
    int width, height;     /* the sample description's size */
    int depth;             /* its depth: 1-32, or 33-40 for 1-8-bit grey */
    const uint32_t *palette; /* depths 1-8: 1 << depth colours, 0x00RRGGBB; NULL for the standard Mac ones */
    const uint8_t *desc;   /* the whole ImageDescription when known (for the host's and programs' codecs, */
    uint32_t desc_len;     /* which want its extensions); only while the decoder is made */
} qt_video_format;

/* An ImageDescription's (big-endian bytes) format; palette gets its colour
 * table, if any.  desc stays pointing into d. */
bool qt_video_format_of_desc(const uint8_t *d, uint32_t len, qt_video_format *f, uint32_t palette[256]);

/* Whether there is a decoder for this codec at this depth. */
bool qt_vdec_supported(uint32_t format, int depth);
qt_vdec *qt_vdec_new(const qt_video_format *f);
/* Decode one sample into frame (f->width * f->height * 4 bytes); false if
 * the sample is damaged (the frame may be partly updated). */
bool qt_vdec_decode(qt_vdec *d, const uint8_t *data, size_t len, uint8_t *frame);
/* At end of stream, emit a frame the decoder held back for reordering
 * (B-frames); false when none is left (so call again until it is false).
 * The frame is f->width*f->height*4 bytes, as for qt_vdec_decode.  Most
 * codecs hold nothing back and always return false. */
bool qt_vdec_drain(qt_vdec *d, uint8_t *frame);
void qt_vdec_free(qt_vdec *d);
/* A save point about to be put back in this process: the host's decoders
 * closed (each made again at its next sample). */
void qt_vdecs_before_restore(void);

/* The standard Mac colours for depths 1, 2, 4 and 8 (0x00RRGGBB), and the
 * grey ramps for depths 33-40 (white first, as QuickDraw's grey tables). */
const uint32_t *qt_standard_palette(int depth);

/* One codec's entry points, for qt_codec.c's table. */
typedef struct {
    uint32_t format;
    bool (*supports)(int depth);
    void *(*open)(const qt_video_format *f);
    bool (*decode)(void *state, const qt_video_format *f, const uint32_t *palette, const uint8_t *data,
                   size_t len, uint8_t *frame);
    void (*close)(void *state);
    /* End of stream: emit a frame held back for reordering (B-frames), or
     * false when none is left.  NULL for codecs that hold nothing back. */
    bool (*drain)(void *state, const qt_video_format *f, uint8_t *frame);
} qt_video_codec;

extern const qt_video_codec qt_codec_cvid;  /* Cinepak (qt_codec_cvid.c) */
extern const qt_video_codec qt_codec_rle;   /* Animation (qt_codec_apple.c) */
extern const qt_video_codec qt_codec_smc;   /* Graphics */
extern const qt_video_codec qt_codec_rpza;  /* Apple Video (Road Pizza) */
extern const qt_video_codec qt_codec_raw;   /* None */
extern const qt_video_codec qt_codec_8bps;  /* Planar RGB (Photoshop's) */
extern const qt_video_codec qt_codec_mjpb;  /* Motion JPEG B, on the host's JPEG decoder (qt_codec_mjpb.c) */
extern const qt_video_codec qt_codec_svq1;  /* Sorenson Video 1, FFmpeg's (qt_codec_ff.c, the FFDecoders target) */
extern const qt_video_codec qt_codec_svq3;  /* Sorenson Video 3, FFmpeg's likewise: its state is the host's */
/* Motion JPEG B fields: one (len bytes from f) as a JPEG (*jpeg
 * malloc'd), *next the offset of the field after it (0: none); a JPEG of
 * the host's encoder as a field (malloc'd). */
bool qt_mjpb_field_jpeg(const uint8_t *f, size_t len, uint8_t **jpeg, size_t *jpeg_len, size_t *next);
uint8_t *qt_mjpb_from_jpeg(const uint8_t *jpeg, size_t len, size_t *field_len);
extern const qt_video_codec qt_codec_program; /* a program's own 'imdc' (qt_codec_comp.c) */
bool qt_codec_program_supports(uint32_t format);

/* ---- Codecs as components (qt_codec_comp.c) ---- */

void qt_codec_components_register(void);
bool qt_codec_component_is_ours(uint32_t component);
/* A codec type's name ("Cinepak"), NULL for one we don't know. */
const char *qt_codec_type_name(uint32_t type);
bool qt_codec_decodes(uint32_t type);
bool qt_codec_encodes(uint32_t type);
/* A CodecInfo record (72 bytes) for one of ours. */
void qt_codec_fill_info(gaddr info, uint32_t type, bool decompress, bool compress);
/* RGBA scaled into a rectangle of a PixMap (the record; its bounds'
 * coordinates), and a rectangle of one as RGBA (malloc'd). */
void qt_codec_frame_to_pixmap(const uint8_t *rgba, int w, int h, gaddr pm, qrect r);
uint8_t *qt_codec_pixmap_to_rgba(gaddr pm, qrect r);

/* ---- Video compression (qt_encode.c) ----
 *
 * A frame to compress is width * height pixel values at the codec depth:
 * colour indices at 1-8 bits and 33-40 (grey), xRGB 1-5-5-5 at 16,
 * 0x00RRGGBB at 24 and 32.  Formats: 'raw ', 'rle ', 'jpeg' (with the
 * host's encoder).  Quality is a CodecQ (0 to 0x400, lossless).
 */
typedef struct {
    uint32_t format;
    int width, height, depth;
    int32_t quality;
} qt_venc_format;

bool qt_venc_supported(uint32_t format, int depth);
/* Whether the format codes frames as changes to the one before. */
bool qt_venc_temporal(uint32_t format);
/* The most bytes a frame can take. */
size_t qt_venc_max_size(const qt_venc_format *f);
/* Compress one frame into *out (malloc'd); prev, when not NULL, is the
 * frame before for a difference frame.  Returns the size, 0 on failure. */
size_t qt_venc_encode(const qt_venc_format *f, const uint32_t *px, const uint32_t *prev, uint8_t **out);

/* ---- The Image Compression Manager's compression side (qt_icm_compress.c) ---- */

void icm_compress_reset(void);
/* qt_icm.c for qt_icm_more.c: one image decoded (RGBA, malloc'd); the
 * decompression sequences' formats; a sequence's description replaced. */
uint8_t *icm_decode(gaddr desc, gaddr data, int32_t len, int *w, int *h, int16_t *err);
bool icm_dseq_exists(int32_t id);
const qt_video_format *icm_dseq_format(int32_t id);
int16_t icm_dseq_replace(int32_t id, gaddr desc);
/* qt_icm_more.c: effects (their types, a frame rendered from a sequence's
 * sources at frameTime's point, RGBA malloc'd), the sources gone with
 * their sequence. */
bool icm_is_effect(uint32_t type);
/* The effects as 'eff ' components, registered at each run's start. */
void icm_effect_components_register(void);
/* The 'eff ' components of the component files in the Extensions folder, once a run. */
void icm_extension_effects_register(void);
uint8_t *icm_effect_render(int32_t seq, uint32_t type, gaddr params, int32_t size, gaddr frameTime, int *w, int *h);
/* An effect's frame from host images: its sources (RGBA, W x H; srcA,
 * srcB and a matte, NULL where there is none) and parameters (an atom
 * container's bytes) t of the way through it; malloc'd, NULL if it isn't
 * an effect or lacks a source.  How many sources an effect takes, -1 if
 * the type isn't one. */
uint8_t *icm_effect_apply(uint32_t type, const uint8_t *params, size_t pn, double t, const uint8_t *const src[3], int W,
                          int H);
int icm_effect_sources(uint32_t type);
bool icm_effect_name(uint32_t type, char *out, size_t n);
/* Effects' parameters (qt_effect_params.c): an 'atms' resource as an atom
 * container (malloc'd); one of our effects' description in that form; a
 * description into a new handle (*out), as an 'atms' or a container; a
 * parameter's number or colour at the point t (a tween over the effect,
 * or its value), the default without one; an effect component's
 * standard dialog calls; the dialogs gone at a run's start. */
uint8_t *qt_atms_container(const uint8_t *r, size_t n, size_t *len);
uint8_t *qt_effect_atms(uint32_t type, size_t *len);
int32_t qt_effect_parameter_list(uint32_t type, gaddr out, bool as_atms);
double qt_effect_number(const uint8_t *c, size_t n, uint32_t type, double t, double dflt, bool fixed);
bool qt_effect_color(const uint8_t *c, size_t n, uint32_t type, double t, uint16_t rgb[3]);
int32_t qt_effect_codec_dialog(uint32_t type, uint32_t what, const uint32_t *a);
void qt_effect_dialogs_reset(void);
void icm_sources_drop(int32_t seq);
/* The projective map (row vectors) of one quadrilateral onto another. */
bool icm_quad_map(const double s[4][2], const double d[4][2], double m[3][3]);
void icm_more_reset(void);
/* A picture drawn at w by h on white (RGBA, malloc'd). */
uint8_t *icm_picture_rgba(gaddr pic, int w, int h);
/* The graphics importer's image (qt_gimport.c): its pixels, or for a PICT
 * its picture (a new handle); false if ci isn't one of ours with an image. */
bool qt_gimport_image(uint32_t ci, uint8_t **rgba, int *w, int *h, gaddr *pict);
/* Graphics exporters (qt_gexport.c): registered each run; an importer's
 * image exported to a file of a type, or through the user's choice. */
void qt_gexport_register(void);
int32_t qt_gexport_importer(uint32_t gi, uint32_t file_type, uint32_t creator, gaddr spec, int16_t script);
int32_t qt_gexport_dialog(uint32_t gi, gaddr default_spec, gaddr prompt, gaddr out_type, gaddr out_spec,
                          gaddr out_script);
/* CDSequenceEnd for a compression sequence: false if seqID is not one. */
bool icm_csequence_end(int32_t seqID);
bool icm_csequence_exists(int32_t seqID);
/* The Standard Image Compression dialog component ('scdi', qt_scdi.c),
 * registered again after the Component Manager is reset. */
void icm_components_reset(void);
/* A still image through the host's decoder (qt_codec.c): RGBA, malloc'd;
 * whether there is one. */
bool qt_has_image_decoder(void);
bool qt_decode_image(const uint8_t *data, size_t len, uint8_t **rgba, int *w, int *h);
/* The graphics importer component (qt_gimport.c): a new run. */
void qt_gimport_register(void);
/* A PowerPC program's component call through ComponentDispatch: the
 * instance in r3, then arguments of the sizes given, "4" a long and "2" a
 * word (qt_gimport.c). */
struct ppc_cpu;
void qt_component_call_ppc(struct ppc_cpu *c, int16_t what, const char *sizes);
/* QuickTime's clock component (vam.c): a new run; an instance for a sound
 * channel's getClockComponentCmd. */
void qt_clock_register(void);
uint32_t qt_clock_open(void); /* a ComponentInstance */

/* ---- Sound ----
 *
 * A sound track's samples as 16-bit PCM, interleaved when stereo.
 */
typedef struct {
    uint32_t format;       /* 'raw ' (8-bit offset), 'twos', 'sowt', 'ima4', 'MAC3', 'MAC6', 'ulaw', 'alaw',
                              'in24', 'in32', 'fl32', 'fl64', 'QDMC', 'QDM2', and the host's ('.mp3', 'mp4a', ...) */
    int channels;          /* 1 or 2 */
    int bits;              /* 8 or 16 for the uncompressed formats */
    double rate;           /* frames per second */
    /* a version 1 sound description's packets: frames in one, and bytes
     * in one for all channels (0: not known) */
    uint32_t frames_per_packet, bytes_per_packet;
    bool little;           /* 'in24'...'fl64' little-endian (an 'enda' atom) */
    const uint8_t *cookie; /* the decoder's magic cookie (an 'esds'; QDesign's: the 'wave' atom's contents), */
                           /* owned by the caller */
    uint32_t cookie_len;
} qt_sound_format;

bool qt_adec_supported(const qt_sound_format *f);
/* Whether the host decodes it (in packets rather than frames). */
bool qt_adec_host(const qt_sound_format *f);
/* Bytes of coded data holding n frames (whole packets for 'ima4' and MACE). */
size_t qt_adec_bytes(const qt_sound_format *f, uint32_t frames);
/* Decode len bytes into *pcm (malloc'd); returns the frames decoded. */
uint32_t qt_adec_decode(const qt_sound_format *f, const uint8_t *data, size_t len, int16_t **pcm);
/* Packets of the sizes given (the host's formats with a size per sample). */
uint32_t qt_adec_decode_packets(const qt_sound_format *f, const uint8_t *data, size_t len, const uint32_t *sizes,
                                int npackets, int16_t **pcm);
/* A sound description's packet fields, endianness and cookie: the entry
 * (from its size field) of len bytes.  For QDesign's formats the packets,
 * channels and rate are the parameters' in the 'wave' atom. */
void qt_sound_desc_extras(const uint8_t *entry, uint32_t len, qt_sound_format *f);

/* Formats whose decoder keeps state from packet to packet (QDesign's):
 * decoded a chunk at a time, in order, through a run kept for the track,
 * so that chunks played one after another sound as one stream.  A chunk
 * that doesn't follow the one decoded last is decoded after the end of
 * the chunk before it (pre: qt_adec_run_preroll's bytes, NULL at the
 * start).  The PCM is a copy (malloc'd); sizes as for qt_adec_decode_packets. */
typedef struct qt_adec_run qt_adec_run;
bool qt_adec_stateful(const qt_sound_format *f);
size_t qt_adec_run_preroll(const qt_adec_run *r, const qt_sound_format *f, uint32_t chunk);
uint32_t qt_adec_run_decode(qt_adec_run **r, const qt_sound_format *f, uint32_t chunk, const uint8_t *pre,
                            size_t pre_len, const uint8_t *data, size_t len, const uint32_t *sizes, int npackets,
                            int16_t **pcm);
void qt_adec_run_free(qt_adec_run *r);
/* A save point about to be put back over the run: its decoder (the
 * host's, which the save point's copy no longer points to) closed. */
void qt_adec_run_forget_host(qt_adec_run *r);
/* QDesign Music 1 and 2 (qt_codec_ff.c): the format; the parameters in a
 * 'wave' atom's contents; packets decoded through a decoder of their own. */
bool qt_qdesign_format(uint32_t format);
bool qt_qdesign_params(const uint8_t *wave, size_t len, int *channels, int *rate, uint32_t *frames_per_packet,
                       uint32_t *bytes_per_packet);
uint32_t qt_qdesign_decode(const qt_sound_format *f, const uint8_t *data, size_t len, const uint32_t *sizes,
                           int npackets, int16_t **pcm);

#endif
