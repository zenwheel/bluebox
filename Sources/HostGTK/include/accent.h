/*
 * The desktop's accent colour (Linux), which the highlight colour's host
 * setting follows as macOS's follows the system's: the settings portal's
 * org.freedesktop.appearance accent-color (GNOME 47 and later, KDE), else
 * GNOME's own org.gnome.desktop.interface accent-color by GSettings.
 *
 * Elsewhere than Linux there is none.
 */
#ifndef HOSTGTK_ACCENT_H
#define HOSTGTK_ACCENT_H

#include <stdbool.h>

/* The accent colour, each part 0 to 1; false when the desktop has none
 * (no portal, no such setting, or the setting says none is chosen). */
bool accent_read(double rgb[3]);

/* fn(r, g, b) whenever the desktop's accent colour changes (from GLib's
 * main loop, so from the thread that runs it), as long as the process
 * runs; with none chosen any more, fn is not called.  Asked once. */
typedef void (*accent_fn)(double r, double g, double b);
void accent_follow(accent_fn fn);

/* GNOME's accent-color names (blue, teal ... slate) as libadwaita draws
 * them; false for a name it doesn't have. */
bool accent_named(const char *name, double rgb[3]);

#endif
