/*
 * The host's sound where there is no AVAudioEngine (Linux): a mixer of the
 * Sound Manager's channels, and PipeWire's streams to play it and to
 * capture the microphone.
 *
 * The mixer does what AVAudioEngine's players and main mixer do on macOS
 * (Sources/BlueBoxHost/Audio.swift): a voice for each of the machine's
 * channels, holding the buffers it was given in order, resampled from
 * their own rate and mixed to stereo floats at the output's, each at the
 * volume it was last given.  The machine paces its channels by its own
 * clock and stays about a tenth of a second ahead, so nothing here waits
 * or asks for more: a voice whose backlog has grown past half a second
 * when the next buffer comes drops it and goes on from that buffer.
 *
 * PipeWire is loaded when it is first wanted (dlopen of libpipewire-0.3),
 * so the program runs where it is missing, and a run with no server to
 * connect to plays nothing, as a headless one.
 */
#ifndef HOST_SOUND_H
#define HOST_SOUND_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---- The mixer ---- */

typedef struct hs_mixer hs_mixer;

/* Stereo, interleaved floats at `rate`. */
hs_mixer *hs_mixer_new(double rate);
void hs_mixer_free(hs_mixer *m);
double hs_mixer_rate(const hs_mixer *m);

/* A channel's buffer (16-bit, interleaved when stereo) to play after what
 * it has; copied.  A buffer in another format than the channel's last
 * drops what it had, as a new player would. */
void hs_mixer_play(hs_mixer *m, int channel, const int16_t *pcm, int frames, int channels, double rate,
                   float volume);
/* A channel's buffers dropped (the machine stopped it). */
void hs_mixer_stop(hs_mixer *m, int channel);
/* Every channel's buffers dropped (a save point put back). */
void hs_mixer_stop_all(hs_mixer *m);
/* Paused: nothing plays and what the voices hold waits (the host's
 * Suspend), then goes on from where it stopped. */
void hs_mixer_set_paused(hs_mixer *m, bool paused);
/* The voices there are (for tests). */
int hs_mixer_voices(hs_mixer *m);
/* Seconds the channel has been given and not played yet (for tests). */
double hs_mixer_backlog(hs_mixer *m, int channel);

/* The next `frames` frames of the mix (stereo, interleaved) into out. */
void hs_mixer_render(hs_mixer *m, float *out, int frames);

/* ---- Music: the General MIDI synthesizer (FluidSynth) ---- */

/* What macOS's DLS synthesizers do (Sources/BlueBoxHost/Music.swift):
 * QuickTime's music and the MIDI Manager's notes played on a General MIDI
 * synthesizer, here FluidSynth with a General MIDI SoundFont, mixed into a
 * mixer as a source of its own.  libfluidsynth is opened when music is
 * first wanted (dlopen), so a run without it has no music and nothing
 * else changes. */
typedef struct hs_music hs_music;

/* A channel message to play delay_ms from when it is sent (the machine's
 * machine_midi_event). */
typedef struct {
    int32_t delay_ms;
    uint8_t status, data1, data2;
} hs_midi_event;

/* The SoundFont used: BLUEBOX_SOUNDFONT if set (and there), else
 * ~/.local/share/soundfonts/default.sf2, else the first of the
 * distributions' General MIDI SoundFonts installed (FluidR3_GM.sf2 in
 * /usr/share/sounds/sf2 or /usr/share/soundfonts, and the like). */
bool hs_soundfont_path(char *path, size_t len);
/* Whether libfluidsynth can be loaded; if not, why. */
bool hs_fluidsynth_available(char *why, size_t whylen);

/* A synthesizer rendering at `rate`, with `soundfont` (NULL: the one
 * hs_soundfont_path finds), its SoundFont loading on a thread of its own;
 * NULL (and why) without the library or a SoundFont. */
hs_music *hs_music_new(double rate, const char *soundfont, char *err, size_t errlen);
/* Waits for the SoundFont: whether it loaded (if not, why). */
bool hs_music_wait(hs_music *m, char *why, size_t whylen);
void hs_music_free(hs_music *m);
/* The machine's synthesizer `id` (each has sixteen channels of its own)
 * plays these channel messages, each at its delay from now as the
 * output's frames count; n 0 silences it (all notes off, and what it has
 * waiting dropped). */
void hs_music_send(hs_music *m, int id, const hs_midi_event *events, int n);
/* The next `frames` frames of the music (stereo, interleaved) added to out. */
void hs_music_render(hs_music *m, float *out, int frames);
/* Messages waiting (for tests). */
int hs_music_queued(hs_music *m);

/* The music rendered into the mixer's output with its voices (NULL: none);
 * paused with them. */
void hs_mixer_set_music(hs_mixer *m, hs_music *music);

/* ---- MIDI ports: the ALSA sequencer ---- */

/* The MIDI Manager's host client, as CoreMIDI's on macOS: an ALSA
 * sequencer client whose output port is connected to every MIDI
 * destination there is (not Midi Through or PipeWire's bridge) and whose
 * input port every source is connected to, as ports come and go.
 * libasound is opened when the client is made (dlopen). */
typedef struct hs_midi_host hs_midi_host;
typedef void (*hs_midi_in_fn)(const uint8_t *bytes, int n, void *ctx);

/* Whether libasound can be loaded; if not, why. */
bool hs_midi_available(char *why, size_t whylen);
/* The client, `got` given what its sources play (whole messages, each
 * with its status, on a thread of its own); NULL (and why) without the
 * library or a sequencer. */
hs_midi_host *hs_midi_open(const char *name, hs_midi_in_fn got, void *ctx, char *err, size_t errlen);
/* One whole message (System Exclusive F0 to F7, up to 4K) to every
 * destination; false when there are none. */
bool hs_midi_send(hs_midi_host *h, const uint8_t *bytes, int n);
int hs_midi_destinations(hs_midi_host *h);
int hs_midi_sources(hs_midi_host *h);
void hs_midi_close(hs_midi_host *h);
/* MIDI bytes made into the sequencer's events and back, as they go out
 * and come in (for tests); the bytes' count, or -1 without the library. */
int hs_midi_reencode(const uint8_t *bytes, int n, uint8_t *out, int cap);

/* ---- PipeWire ---- */

typedef struct hs_stream hs_stream;

/* Whether a PipeWire server can be reached (the library loaded and a
 * connection made); if not, why, in `why`. */
bool hs_pipewire_available(char *why, size_t whylen);

/* A playback stream pulling the mixer, at the mixer's rate, `latency`
 * frames a cycle; NULL (and why) when there is no server. */
hs_stream *hs_output_open(const char *name, hs_mixer *m, int latency, char *err, size_t errlen);

/* A capture stream from the default source (or, with `sink_monitor`, what
 * the default sink plays): each buffer of floats (-1 to 1, interleaved)
 * handed to `got` on PipeWire's thread as it comes. */
typedef void (*hs_input_fn)(const float *pcm, int frames, int channels, double rate, void *ctx);
hs_stream *hs_input_open(const char *name, int channels, double rate, bool sink_monitor, hs_input_fn got,
                         void *ctx, char *err, size_t errlen);

/* Running (true) or paused. */
void hs_stream_set_active(hs_stream *s, bool active);
/* Whether the stream has reached the server's graph and runs (its state
 * is "streaming"); false while it connects, or after an error. */
bool hs_stream_streaming(hs_stream *s);
/* Cycles the stream has been processed (for tests). */
uint64_t hs_stream_cycles(hs_stream *s);
void hs_stream_close(hs_stream *s);

#endif
