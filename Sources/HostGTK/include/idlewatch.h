/*
 * The screen saver's daemon on Linux (bluebox screensaver --daemon): how
 * long the desktop session has been idle, from whatever the desktop
 * offers, and whether its own lock or blanking is up.  Plain C over GLib's
 * main loop and GDBus, libwayland-client and Xlib; the decisions are the
 * Swift side's (IdleSaver.swift), which hears events through one handler
 * and asks for timers, the saver's process and its end.
 *
 * The sources, in the order auto tries them:
 *   GNOME (Mutter, Wayland or X11): org.gnome.Mutter.IdleMonitor on the
 *     session bus, /org/gnome/Mutter/IdleMonitor/Core: AddIdleWatch(ms)
 *     fires WatchFired each time the session has been idle that long,
 *     AddUserActiveWatch (one-shot) at the next input.
 *   Wayland: ext-idle-notify-v1 (KDE's KWin, wlroots compositors such as
 *     sway, and others): a notification per seat with the delay, idled and
 *     resumed; the compositor honours idle inhibitors (a playing video).
 *   X11 (not under Wayland: Xwayland sees only its own clients' input):
 *     the MIT-SCREEN-SAVER extension's XScreenSaverQueryInfo, read.
 *   org.freedesktop.ScreenSaver's GetSessionIdleTime (KDE Plasma's,
 *     either session), read.
 * The lock: ActiveChanged(b) of org.gnome.ScreenSaver (GNOME Shell's lock
 * and blank) and of org.freedesktop.ScreenSaver (KDE's, and others').
 * Inhibitors, asked before the saver starts: org.gnome.SessionManager's
 * IsInhibited(8, idle) and org.freedesktop.PowerManagement.Inhibit's
 * HasInhibit (KDE's PowerDevil).
 *
 * Elsewhere than Linux it is empty: idlewatch_open finds no source.
 */
#ifndef HOSTGTK_IDLEWATCH_H
#define HOSTGTK_IDLEWATCH_H

#include <stdbool.h>
#include <stddef.h>

enum {
    IDLEWATCH_AUTO = -1,
    IDLEWATCH_GNOME = 0,  /* org.gnome.Mutter.IdleMonitor: tells */
    IDLEWATCH_WAYLAND,    /* ext-idle-notify-v1: tells */
    IDLEWATCH_X11,        /* MIT-SCREEN-SAVER: read */
    IDLEWATCH_FREEDESKTOP /* org.freedesktop.ScreenSaver.GetSessionIdleTime: read */
};

/* What the handler hears (value as said). */
enum {
    IDLEWATCH_IDLED = 1, /* idle for the armed time (a source that tells) */
    IDLEWATCH_RESUMED,   /* input again after IDLED */
    IDLEWATCH_LOCKED,    /* value 1: the desktop's lock or blank came up; 0: it went */
    IDLEWATCH_TIMER,     /* value: the token idlewatch_after was given */
    IDLEWATCH_CHILD,     /* value: the pid of a process idlewatch_spawn started, gone */
    IDLEWATCH_LOST,      /* the source went away (the display or the bus closed) */
    IDLEWATCH_SIGNAL     /* value: SIGTERM, SIGINT or SIGHUP came */
};
typedef void (*idlewatch_fn)(int event, long value);

/* The source wanted (or IDLEWATCH_AUTO: the first that works), opened:
 * which one, or -1 with why (in why). */
int idlewatch_open(int wanted, idlewatch_fn fn, char *why, size_t n);

/* The sources this session has, as bits (1 << IDLEWATCH_GNOME ...), each
 * opened and closed again: for --status. */
unsigned idlewatch_available(void);

/* The name of a source ("gnome", "wayland", "x11", "freedesktop"). */
const char *idlewatch_name(int source);

/* Whether the source opened tells (IDLED and RESUMED) rather than being read. */
bool idlewatch_tells(void);

/* A source that tells: IDLED each time the session has been idle ms,
 * RESUMED at the input after it.  Again with another time replaces it. */
bool idlewatch_arm(unsigned ms);

/* A source that is read: the session's idle time in its own unit (ms,
 * or for org.freedesktop.ScreenSaver whatever the desktop gives: seconds
 * by its draft, milliseconds from KDE's), -1 when it can't be read. */
long idlewatch_idle(void);

/* The desktop's lock or blank is up now (as far as it says). */
bool idlewatch_locked(void);

/* A program asked the desktop not to go idle (a video playing). */
bool idlewatch_inhibited(void);

/* TIMER with token, ms from now. */
void idlewatch_after(int ms, long token);

/* A process (argv, NULL-ended, argv[0] a path), its output the daemon's:
 * its pid (CHILD when it ends), or -1. */
long idlewatch_spawn(const char *const *argv);
/* SIGTERM to a process idlewatch_spawn started (SIGKILL three seconds
 * later if it is still there); idlewatch_stop_now waits for it to go. */
void idlewatch_stop(long pid);
void idlewatch_stop_now(long pid);

/* The main loop, until idlewatch_quit. */
void idlewatch_run(void);
void idlewatch_quit(void);

#endif
