/*
 * The GTK host's keyboard read apart from GTK's key events (rawkeys.c).
 *
 * GTK hands its events out on its main thread, between the frames it
 * draws; where those are slow (a desktop drawn in software: a virtual
 * machine without 3D) a key waits a frame or more, and a tap's press and
 * release come together, so a program polling the keyboard (GetKeys, the
 * KeyMap) saw it late or for no time at all: Tristan's flippers missed,
 * Space Junkie's ship lagged.  A thread of the host's reads the keyboard
 * as the display server sends it and tells the machine at once which keys
 * are down (machine_post_key_state); GTK's events still carry the
 * characters, the modifiers and the autorepeat.
 *
 *   Wayland: a wl_keyboard of its own on an event queue of its own (the
 *     compositor sends each of the client's keyboards the keys while one
 *     of its surfaces has the focus: enter and leave say when).
 *   X11: XInput 2's raw key events on a connection of its own, counted
 *     while one of the host's windows is active.
 *
 * Where neither can be had, the key events carry the state as before.
 * GTK's events back the reader up: a press it didn't see (the focus not
 * known yet) is told when GTK's event for it comes.
 */
#ifndef HOSTGTK_RAWKEYS_H
#define HOSTGTK_RAWKEYS_H

#include <stdbool.h>

/* Start reading the keyboard of the display named (GDK's display: its
 * Wayland wl_display, or NULL with x11_name an X display's name).  True
 * when the machine's KeyMap now follows the reader. */
bool rawkeys_start(void *wl_display, const char *x11_name);
/* The host has the keyboard (suspended): presses are not the program's. */
void rawkeys_hold(bool held);
/* X11: whether one of the host's windows is active (Wayland's reader
 * knows from the compositor; X11's asks the server at each press, and
 * goes by this only while it knows none of the program's windows). */
void rawkeys_focus(bool focused);
/* A window of the program's (a view's) shown or gone: its Wayland
 * wl_surface, or its X11 window ID.  The keyboard in another of the
 * host's windows (a menu of the menu bar, an alert, Standard File) is not
 * the program's: no key is told and those held are let go of. */
void rawkeys_window(void *id, bool add);
/* The host's own part of a window has the keyboard (a menu of the menu
 * bar open; on X11 its keys still go by the window): as above. */
void rawkeys_away(bool away);
/* All keys up, the machine told (the host lost the keyboard). */
void rawkeys_release_all(void);
/* A key event of GTK's (Linux input event code), after the reader's. */
void rawkeys_gtk_key(int evdev, bool down, bool repeat);

/* What the reader saw, as its backends tell it (and the tests). */
void rawkeys_key(int evdev, bool down);
void rawkeys_enter(void *window, const int *evdev, int n);
void rawkeys_leave(void);
/* For the tests: the reader's state forgotten and its posts sent to sink
 * (ADB key code, down) in place of the machine (NULL: the machine). */
void rawkeys_reset_for_tests(void (*sink)(int adb, int down));

#endif
