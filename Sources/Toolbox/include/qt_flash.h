/* Flash movies as QuickTime 4 and 5's Flash media handler played them
 * (qt_flash.c, qt_flash_draw.c, qt_flash_as.c). */
#ifndef QT_FLASH_H
#define QT_FLASH_H

#include <stdbool.h>
#include <stdint.h>

typedef struct qt_flash qt_flash;

/* A player for an SWF file's bytes (copied; FWS, or CWS compressed), or
 * NULL when they aren't one. */
qt_flash *qt_flash_new(const uint8_t *swf, uint32_t len);
void qt_flash_free(qt_flash *f);

/* The movie's stage in pixels, its version, frames a second and frames. */
void qt_flash_stage(const qt_flash *f, int *w, int *h);
int qt_flash_version(const qt_flash *f);
double qt_flash_rate(const qt_flash *f);
int qt_flash_frames(const qt_flash *f);
/* The frame (1-based) a label names, ignoring case; 0 none. */
int qt_flash_label(const qt_flash *f, const char *label);
/* The main timeline's frame showing (1-based, 0 before the first). */
int qt_flash_current(const qt_flash *f);

/* The main timeline to a frame, as the movie's time reached it: the
 * frames' placements done, their actions run (each frame's, played in
 * order; a jump runs the frame reached's). */
void qt_flash_seek(qt_flash *f, int frame);
/* One frame of the movie clips' own timelines (each playing one
 * steps), their enterFrame events and the actions they queue. */
void qt_flash_tick(qt_flash *f);

/* The picture: the stage drawn into a w x h RGBA picture, the shown part
 * (in twips: left, top, right, bottom; all 0 the whole stage) filling it,
 * the background colour first when opaque (else left transparent). */
void qt_flash_draw(qt_flash *f, uint8_t *rgba, int w, int h, const double view[4], bool opaque);
/* Whether anything shown changed since the last drawing. */
bool qt_flash_changed(const qt_flash *f);

/* The mouse, in the stage's pixels: buttons' states and their actions,
 * clip events, dragging.  Returns whether a button is under it. */
bool qt_flash_mouse(qt_flash *f, double x, double y, bool down);
/* A key pressed (its character; Flash's codes for the arrows and such). */
void qt_flash_key(qt_flash *f, int ch);

/* What the actions asked of the movie playing it, oldest first: the
 * movie stopped or played, the main timeline at a frame, a URL. */
enum { QT_FLASH_STOP = 1, QT_FLASH_PLAY, QT_FLASH_GOTO, QT_FLASH_URL };
typedef struct {
    int kind;
    int frame;              /* GOTO: 1-based */
    char url[512], target[128];
} qt_flash_request;
bool qt_flash_request_next(qt_flash *f, qt_flash_request *r);

/* A variable of a timeline ("/" or "" the main one, "/clip/sub" or
 * "_root.clip"), as a string (malloc'd, NULL when the path is no clip);
 * setting one makes it. */
char *qt_flash_get_variable(qt_flash *f, const char *path, const char *name);
bool qt_flash_set_variable(qt_flash *f, const char *path, const char *name, const char *value);
/* A button's actions for a transition (DoButtonActions: the button
 * character's ID, the condition bits as DefineButton2 has them). */
bool qt_flash_button_actions(qt_flash *f, const char *path, uint32_t button, uint32_t transition);
/* The trace() output so far (for the log and the tests); cleared. */
void qt_flash_trace(qt_flash *f, char *out, int n);

/* Sound (qt_flash_sound.c).  Whether the SWF has any sounds or streams. */
bool qt_flash_has_sound(const qt_flash *f);
/* The sounds playing, mixed into mix: frames of 44.1 kHz stereo (-1 to 1,
 * added to what is there).  lead is how many frames the host has queued
 * ahead of what is being heard (a stream starts that far in, to stay with
 * its frames); playing whether the movie plays (its frames' sounds start
 * and its streams play only then; a button's sounds start whenever).
 * Returns whether anything sounded. */
bool qt_flash_sound(qt_flash *f, float *mix, int frames, int lead, bool playing);
/* Every sound stopped. */
void qt_flash_stop_sounds(qt_flash *f);

#endif
