/* Wired sprites: actions run on a sprite track's events (qt_wired.c). */
#ifndef QT_WIRED_H
#define QT_WIRED_H

#include <stdbool.h>
#include <stdint.h>

#include "mem.h"
#include "qd_internal.h"
#include "qt_model.h"

struct qt_native;
struct qt_sprite;

/* A click in the movie's box (its port's coordinates): the front-most
 * sprite with handlers there runs its mouse down and up actions; false if
 * there was none, so the controller does what it would. */
bool qt_wired_click(qtm_movie *mv, gaddr movie, struct qt_native *native, qrect box, int h, int v);
/* A movie's share of MoviesTask: frame-loaded handlers of samples shown,
 * the mouse entering, moving over and leaving sprites, idle events. */
void qt_wired_task(qtm_movie *mv, gaddr movie, struct qt_native *native, gaddr port, qrect box);
/* One sprite's handlers for an event (0: the track's own). */
bool qt_wired_sprite_event(qtm_movie *mv, gaddr movie, struct qt_native *native, int track, struct qt_sprite *s,
                           uint32_t sprite, uint32_t event);

/* One action atom of a container, as a track's media handler runs it
 * (MediaExecuteOneAction): a sprite track's sprites are its targets, other
 * tracks keep their variables in the arrays given. */
bool qt_wired_execute(qtm_movie *mv, gaddr movie, struct qt_native *native, int track, const uint8_t *atoms,
                      uint32_t len, uint32_t action, float *vars, uint32_t *ids, int *nvars, int maxvars);

/* The controller's services to a program's own (custom) action handlers:
 * mcActionExecuteAllActionsForQTEvent (63) and ...OneAction... (64) with a
 * ResolvedQTEventSpec, mcActionPerformActionList (72) with a QTAtomSpec,
 * mcActionEvaluateExpression (73) and mcActionFetchParameterAs (74). */
bool qt_wired_controller_action(qtm_movie *mv, gaddr movie, struct qt_native *native, int16_t action, gaddr params);

/* What wired actions ask of the movie's controller (quicktime.c): an
 * action for the program's filter (true if it took it); MIDI for the
 * movie's synthesizer; GoToURL (the filter, then a local movie in this
 * one's place, else the host's handler for the URL). */
bool qt_movie_mc_action(gaddr movie, int16_t action, gaddr params);
bool qt_movie_go_to_url(gaddr movie, const char *url);
#include "machine.h"
void qt_movie_midi(gaddr movie, const machine_midi_event *events, int n);
/* The strings, lists and states wired actions kept for a movie, gone with
 * it (NULL: every movie's, at a run's start). */
void qt_wired_forget(const qtm_movie *mv);

#endif
