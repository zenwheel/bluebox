/* Movies played by our own decoders (qt_native.c). */
#ifndef QT_NATIVE_H
#define QT_NATIVE_H

#include <stdbool.h>
#include <stdint.h>

#include "qt_music.h"

typedef struct qt_native qt_native;

/* A player for a movie from its whole 'moov' atom, its samples read from
 * data_path (chunk offsets are into that file), or NULL when a track needs
 * something we don't decode.  Palettized video without colours of its own
 * takes screen_palette (0x00RRGGBB) when screen_depth matches. */
qt_native *qt_native_open(const uint8_t *moov, uint32_t len, const char *data_path, int32_t movie_scale,
                          const uint32_t *screen_palette, int screen_depth);
/* The same with a reader for the samples: offset is the chunk offset as
 * the description has it (one with virtual offsets: data reference index
 * << 40 | offset). */
typedef bool (*qt_native_reader)(void *ctx, uint64_t offset, void *buf, uint32_t n);
qt_native *qt_native_open_reader(const uint8_t *moov, uint32_t len, qt_native_reader reader, void *ctx,
                                 int32_t movie_scale, const uint32_t *screen_palette, int screen_depth);
void qt_native_close(qt_native *p);
/* A save point about to be put back in this process: what the player
 * holds of the host's that the save point's copy forgets, let go (its
 * tracked blocks go with the restore). */
void qt_native_before_restore(qt_native *p);
bool qt_native_has_video(const qt_native *p);
/* How many video samples the decoders have been given (each once, played
 * forward, B-frames too). */
uint32_t qt_native_decoder_calls(const qt_native *p);
bool qt_native_has_sound(const qt_native *p);
bool qt_native_has_music(const qt_native *p);

/* The picture at movie time ms, if it differs from the one *serial names:
 * copied to *rgba (realloc'd, *w * *h * 4 bytes) and *serial updated. */
bool qt_native_frame(qt_native *p, int64_t ms, uint32_t *serial, uint8_t **rgba, int *w, int *h);
/* The sound of movie time [from_ms, to_ms) as 16-bit PCM (*pcm malloc'd,
 * interleaved); returns the frames.  Consecutive stretches join exactly. */
uint32_t qt_native_sound(qt_native *p, int64_t from_ms, int64_t to_ms, int16_t **pcm, int *channels, double *rate);

/* A music track's MIDI events in movie time [from_ms, to_ms) (their time
 * fields in ms): *first, and the count. */
size_t qt_native_music(qt_native *p, int64_t from_ms, int64_t to_ms, const qt_midi_event **first);

/* The media handlers' hold on what plays: a sprite track's sprites (its
 * place among the movie's tracks, 0-based), a track's picture made again
 * after they changed, and the sample showing (-1 none). */
struct qt_sprite;
struct qt_sprite *qt_native_sprite(qt_native *p, int track);
struct qt_text;
struct qt_text *qt_native_text(qt_native *p, int track);
void qt_native_redraw(qt_native *p, int track);
int64_t qt_native_showing(qt_native *p, int track);
/* The text sample a text track shows (malloc'd, as changed), NULL if none. */
uint8_t *qt_native_text_sample(qt_native *p, int track, uint32_t *len);
void qt_native_text_override(qt_native *p, int track, int64_t sample, const uint8_t *bytes, uint32_t len, bool hidden);

/* A Flash track's player (NULL none), a point of the track (its own
 * coordinates) on its stage in pixels, and the part of the stage shown
 * (twips: left, top, right, bottom; all 0 the whole). */
struct qt_flash;
struct qt_flash *qt_native_flash(qt_native *p, int track);
bool qt_native_flash_point(qt_native *p, int track, double x, double y, double *sx, double *sy);
void qt_native_flash_view(qt_native *p, int track, const double view[4]);
/* The Flash tracks' sounds: whether there is a Flash track, and their
 * sounds mixed into frames of 44.1 kHz stereo (qt_flash_sound's lead and
 * playing); whether any sounded. */
bool qt_native_has_flash(const qt_native *p);
bool qt_native_flash_sound(qt_native *p, float *mix, int frames, int lead, bool playing);

/* A movie track's child movie (track -1: the first): its file and length;
 * the data reference of an ID (0 the default, or the index-th), *ref
 * malloc'd; another reference for an ID; the child loaded again from an
 * ID's reference; and wired actions on it (0 rate, 1 time in ms, 2 to
 * its start (value -1) or end (-2)). */
#include <stddef.h>
bool qt_native_child_info(qt_native *p, int track, char *path, size_t n, int64_t *dur_ms);
bool qt_native_child_ref(qt_native *p, int track, uint32_t id, int index, uint32_t *type, uint8_t **ref,
                         uint32_t *len, uint32_t *id_out);
bool qt_native_child_set_ref(qt_native *p, int track, uint32_t id, uint32_t type, const uint8_t *ref, uint32_t len);
bool qt_native_child_load(qt_native *p, int track, uint32_t id);
bool qt_native_child_control(qt_native *p, int track, int what, double value);

#endif
