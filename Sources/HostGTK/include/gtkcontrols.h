/*
 * Native controls on Linux (M12): the native appearance's control renderer
 * (machine_set_control_renderer), as macOS's NativeControls.swift is with
 * AppKit.  Push buttons, check boxes, radio buttons, scroll bars, pop-up
 * menus' boxes and edit-text frames are real GTK 4 widgets in the desktop's
 * GTK theme (its light variant: classic windows are white), drawn offscreen
 * and shown in the control's place; a scroll bar's knob and slot are given
 * back for the Control Manager's hit testing.
 *
 * Elsewhere than Linux it is empty: gtkcontrols_install is false.
 */
#ifndef HOSTGTK_GTKCONTROLS_H
#define HOSTGTK_GTKCONTROLS_H

#include <stdbool.h>
#include <stdint.h>

#include "machine.h"

/* Install the renderer, opening GTK's display if need be; false (nothing
 * installed) without one.  Called on the thread that runs GTK: with
 * main_loop, GTK's main loop runs there (gtkhost_run) and controls asked
 * for on other threads are drawn by it; without, they are drawn on the
 * thread that asks (a headless run, whose machine runs on this thread). */
bool gtkcontrols_install(bool main_loop);

/* One control drawn on the calling thread (GTK's), as the renderer draws
 * it, uncached: rgba is width*height*4, premultiplied, top row first.
 * False if GTK can't draw it.  For the tests. */
bool gtkcontrols_render(machine_control_request *rq, uint8_t *rgba);

#endif
