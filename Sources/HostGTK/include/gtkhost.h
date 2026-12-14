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

#include "machine.h"

typedef struct {
    const char *title;
    double scale;           /* host pixels per Mac pixel: 1, 1.5, 2 or 3 */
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
    /* The screen saver over the whole display (bluebox screensaver
     * --fullscreen): undecorated windows filling the monitors, each showing
     * its part of the Mac screen stretched over it, the pointer hidden; a
     * key, a click or the mouse moving wakes the module.  monitors holds
     * nmonitors Mac rectangles (left, top, right, bottom), the n-th shown on
     * the host's n-th monitor; with none, the whole screen on the first. */
    bool fullscreen;
    const int *monitors;
    int nmonitors;
    /* Rootless on Wayland (whose windows can't be placed or followed), a
     * program whose windows belong together at the places it gives them
     * (machine_windows_together) is shown on the whole screen: 0 when the
     * second such window opens, 1 from the start (its placed-windows
     * setting, or a known program's), -1 never. */
    int together;
    /* Rootless, kept rootless when the program wants the whole screen (its
     * display setting rootless, as macOS's host keeps it). */
    bool stays_rootless;
    /* Rootless, on the whole screen from the start (its display setting
     * whole: as a program that went there was shown, remembered). */
    bool whole;
    /* Called when, rootless, the program goes to the whole screen because
     * it wants it (machine_rootless_whole_screen), with why: the shell
     * makes that its display setting, as on macOS.  May be NULL. */
    void (*whole_chosen)(const char *why);
    /* Called whenever, rootless, the whole screen opens, for any reason
     * (wanted, windows that belong together, from the start): the shell
     * records it for a snapshot.  May be NULL. */
    void (*whole_shown)(void);
} gtkhost_options;

/* The host's monitors (GDK's, in their order), up to max, as x, y, width,
 * height in the desktop's logical pixels: how many there are.  GTK started
 * (gtkhost_available) first. */
int gtkhost_monitors(int *rects, int max);

/* Whether there is a display GTK can open (DISPLAY or WAYLAND_DISPLAY). */
bool gtkhost_available(void);

/* The window, until the machine halts or the window is closed (the
 * program asked to quit first, as a Mac's Quit).  The exit status. */
int gtkhost_run(const gtkhost_options *options);

/* The print panel, from the emulator's thread while the host runs: GTK's
 * print dialog, printing (or saving, Print to File) the pages, cairo
 * recording surfaces (cairo_surface_t *) of a width x height point sheet,
 * as it says; copies is where its count starts.  Whether they were. */
bool gtkhost_print_pages(void *const *pages, int npages, double width, double height, const char *title, int copies);

/* The job dialog's Save as PDF: the PDF at pdf saved where GTK's save
 * dialog says (title, UTF-8, names it).  Whether it was. */
bool gtkhost_print_pdf(const char *pdf, const char *title);

/* Page Setup, as the macOS host's page layout panel: GTK's page setup
 * dialog (GtkPageSetupUnixDialog), from the emulator's thread while the
 * host runs, starting from ps (its paper when it is one of GTK's, else the
 * session's last choice) and changing it; false if cancelled.  What is
 * chosen is the session's, which the print dialog then starts from. */
bool gtkhost_page_setup(machine_page_setup *ps);

/* The host's default page (GTK's default paper for the locale, with its
 * default margins), for new print records; callable before the host runs. */
void gtkhost_page_defaults(machine_page_setup *ps);

/* The first display's size in pixels, opening it if need be; false without one. */
bool gtkhost_display_size(int *width, int *height);

/* Work for the Swift side on GTK's main loop: fn(token) there, ms from now
 * (0: when the loop is next idle).  gtkhost_after may be called from any
 * thread. */
typedef void (*gtkhost_timer_fn)(int token);
void gtkhost_set_timer(gtkhost_timer_fn fn);
void gtkhost_after(int ms, int token);

/* What the host's own controls ask of the Swift side (RunControlGTK.swift):
 * the Resume and Hibernate buttons over a suspended program's windows,
 * Hibernate's and the debugger's keys (Super-Alt-Ctrl-H and -D, as macOS's
 * Control-Option-Command), and closing a suspended program's window
 * (resume it, so it can quit). */
enum { GTKHOST_ASK_RESUME, GTKHOST_ASK_HIBERNATE, GTKHOST_ASK_DEBUGGER };
typedef void (*gtkhost_ask_fn)(int what);
void gtkhost_set_ask(gtkhost_ask_fn fn);

/* The program's windows to the front, focused with the window system's
 * activation token the shell handed on (xdg-activation's, or an X11
 * startup ID; NULL for none). */
void gtkhost_present(const char *token);

/* Suspended (the machine held still): its windows greyed and inert, with
 * Resume and Hibernate over each that has room (Hibernate dimmed, why its
 * tooltip, unless can_hibernate), or as they were. */
void gtkhost_show_suspended(bool on, bool can_hibernate, const char *why);

/* An alert over the program's windows (why a request was refused). */
void gtkhost_message(const char *heading, const char *body);

/* After gtkhost_run, its windows gone: an alert (why the program stopped)
 * until it is dismissed, as macOS's "has unexpectedly quit". */
void gtkhost_stopped(const char *heading, const char *body);

/* MacsBug's console (macsbug.c's commands, as macOS's Debugger.swift has
 * it): attached to the machine, its key and the shell's request then
 * work.  gtkhost_debugger_break shows it and stops the machine. */
void gtkhost_debugger_enable(const char *title);
bool gtkhost_debugger_enabled(void);
void gtkhost_debugger_break(void);

/* Save points (Make Save Point and Restore Save Point: Super-Alt-Ctrl-S
 * and -R, as macOS's Control-Option-Command-S and -R; or a scripted step):
 * the handler is called on GTK's thread once the machine has stopped
 * (parked: at a safe point, else held where it is after six seconds) with
 * action MACHINE_SAVEPOINT_SAVE or _RESTORE; it saves or goes back and lets
 * the machine go on (machine_unpause).  gtkhost_savepoint asks for one
 * from any thread; gtkhost_toast shows a word for a moment over the
 * program's windows ("Saved", or why not), from any thread. */
typedef void (*gtkhost_savepoint_fn)(int action, bool parked);
void gtkhost_set_savepoint_handler(gtkhost_savepoint_fn fn);
void gtkhost_savepoint(int action);
void gtkhost_toast(const char *text);

/* What the host tells machine_set_host_visibility, as macOS's does: 0 with
 * a window of its own in front (rootless: the program active at all), 1 with
 * one shown behind another application's, 2 with none shown (minimized,
 * suspended).  Exposed for the tests. */
int gtkhost_visibility(bool shown, bool active, bool rootless);

/* The Mac's ADB key code for a Linux input event code (evdev; GDK's and X11's
 * key codes are these plus 8), or -1.  For the tests. */
int gtkhost_adb_key(int evdev);

/* For the tests (no display wanted): the menus was, as a menu bar shows
 * them, changed in place to now as the host does while a menu is open:
 * how many items (or sections) were put in again, or -1 if what is shown
 * then is not now's menus made afresh. */
int gtkhost_menus_update_count(const machine_menu *was, int nwas, const machine_menu *now, int nnow);

/* Where the program's window goes when the desktop has moved the host's
 * by dx, dy of its pixels (scale to a Mac pixel): its structure's left
 * and top from left, top (w by h), as far in Mac pixels, kept on the Mac
 * screen (sw by sh) under the menu bar, whole where it fits, and never
 * further off it than it was.  Rootless, on X11 (gtkhost.c); plain
 * arithmetic, for the tests too. */
void gtkhost_moved_place(int left, int top, int w, int h, int dx, int dy, double scale, int sw, int sh, int *nl,
                         int *nt);

/* The desktop's own cursor (a CSS cursor name) the host shows for the
 * machine's cursor kind (MACHINE_CURSOR_*): the arrow and the System's
 * cursors; NULL for the program's own image, which gtkhost_cursor_pixels
 * draws n by n pixels (RGBA, nearest neighbour). */
const char *gtkhost_cursor_name(int kind);
void gtkhost_cursor_pixels(const machine_cursor *c, int n, uint8_t *out);

/* A scroll's deltas as GTK gives them (dx, dy: right and down positive;
 * in wheel notches, or with pixels the surface's: a touchpad's) as the
 * machine's lines and columns (*lx, *ly: left and up positive, as
 * machine_post_wheel takes them): a notch three lines, a touchpad's
 * twelve pixels one, as the macOS host has them.  *left_x and *left_y
 * carry what is not yet a whole line to the next scroll.  Plain
 * arithmetic, for the tests too. */
void gtkhost_wheel_lines(double dx, double dy, bool pixels, double *left_x, double *left_y, int *lx, int *ly);

#endif
