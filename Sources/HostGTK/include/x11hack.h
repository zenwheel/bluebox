/*
 * The screen saver as an xscreensaver hack on Linux (bluebox screensaver
 * --xscreensaver): the module's screen drawn with Xlib into the window
 * xscreensaver gives it ($XSCREENSAVER_WINDOW or --window-id), the root
 * window (--root), or a window of its own, until xscreensaver ends it
 * (SIGTERM).  GTK 4 cannot draw into a window it didn't make, so this is
 * plain Xlib: XPutImage of the rows that changed, shrunk by a whole factor
 * where the window is smaller than the Mac screen (xscreensaver-settings'
 * preview).
 *
 * Elsewhere than Linux it is empty: x11hack_open fails.
 */
#ifndef HOSTGTK_X11HACK_H
#define HOSTGTK_X11HACK_H

#include <stdbool.h>
#include <stddef.h>

/* The display opened and the window found: window (an X window ID) if not
 * 0, else the root window with root, else a new window w by h called
 * title.  Its size in *width and *height; false with why. */
bool x11hack_open(unsigned long window, bool root, int w, int h, const char *title, int *width, int *height, char *why,
                  size_t n);

/* The machine (booted, its program launched) run on a thread of its own,
 * its screen shown in the window, each Mac pixel shrink by shrink of them
 * (1: as it is), until the machine halts, SIGTERM, SIGINT or SIGHUP comes,
 * or, in a window of its own, a key, a click or the pointer moving.  The
 * exit status. */
int x11hack_run(int shrink);

#endif
