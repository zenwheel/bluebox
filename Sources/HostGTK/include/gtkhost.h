/*
 * The Linux host (M12): the classic screen in a GTK 4 window, as the macOS
 * host's screen-in-a-window mode shows it, or rootless, each of the
 * program's windows a window of the host's.  Plain C over GTK (no bindings
 * in Swift); the shell (BlueBoxShell/HostGTK.swift) calls it once the
 * machine is booted and the program launched, and it runs the machine on
 * a thread of its own and GTK's main loop on the calling thread until the
 * program quits or the window is closed.
 *
 * Elsewhere than Linux it is empty: gtkhost_available is false.
 */
#ifndef HOSTGTK_GTKHOST_H
#define HOSTGTK_GTKHOST_H

#include <stdbool.h>

typedef struct {
    const char *title;
    int scale;              /* host pixels per Mac pixel: 1, 2 or 3 */
    /* Each of the program's windows a window of the host's, under a menu
     * bar of its menus, rather than the screen in one (until the program
     * wants the whole screen shown). */
    bool rootless;
    /* For trying it without a person: a PNG of the window as GTK draws it
     * (its title bar too, when GTK draws one), written after snap_after
     * seconds; with quit_after, the program is asked to quit after so many
     * seconds (and the host leaves three seconds after that regardless). */
    const char *snap_path;
    double snap_after;
    double quit_after;
} gtkhost_options;

/* Whether there is a display GTK can open (DISPLAY or WAYLAND_DISPLAY). */
bool gtkhost_available(void);

/* The window, until the machine halts or the window is closed (the
 * program asked to quit first, as a Mac's Quit).  The exit status. */
int gtkhost_run(const gtkhost_options *options);

/* The print panel, from the emulator's thread while the host runs: the PDF
 * at pdf printed where GTK's print dialog says or, with save_as, saved
 * where its save dialog says (title, UTF-8, names it).  Whether it was. */
bool gtkhost_print_pdf(const char *pdf, const char *title, bool save_as);

/* The Mac's ADB key code for a Linux input event code (evdev; GDK's and X11's
 * key codes are these plus 8), or -1.  For the tests. */
int gtkhost_adb_key(int evdev);

#endif
