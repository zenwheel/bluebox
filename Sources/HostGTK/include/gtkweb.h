/*
 * Get Software on Linux (bluebox web, the shell's Get Software…): a web
 * window of WebKitGTK 6.0 (GTK 4's), for what Sources/BlueBoxShell/WebGTK.swift
 * and WebGet.swift decide, in the shell's style (gtkshell.h): plain C over
 * GTK and WebKit, the Swift side deciding what is a download, where it goes
 * and what the rows under the page say, hearing what happens through one
 * handler.
 *
 * Windows share one WebKitNetworkSession with its data in data_dir (the
 * cookies in an SQLite file there, so signing in lasts from run to run) and
 * its cache in cache_dir.  A window has back, forward and reload, the
 * page's host (the whole address on hover; Ctrl+L asks for another), the
 * sites' menu, the page, the downloads' rows (a button "dismiss" is drawn
 * as an ×), a status line, and (its Downloads button) the downloads'
 * history beside the page.  TLS errors fail the load (WebKit's own
 * policy) and the status line says why; the one exception is a server
 * that left out its intermediate certificate, which is fetched from the
 * address its certificate gives and the whole chain verified against the
 * system's trust store (gtkweb.c says how), as browsers do.
 *
 * A server's Basic or Digest sign-in is asked about in a small modal
 * window (the Swift side gives its words); a password the person asks to
 * remember is WebKitGTK's to keep, in the desktop's Secret Service, and is
 * used by itself the next time.  A download that breaks keeps its bytes so
 * far (a second name for WebKit's file, which WebKit deletes), and its
 * rest is asked for with a Range request of our own when the server takes
 * ranges; otherwise it starts again as a new WebKit download.
 *
 * Everything runs on GTK's main loop (the main thread), except bbweb_after,
 * which any thread may call.  Elsewhere than Linux it is empty: bbweb_init
 * is false.
 */
#ifndef HOSTGTK_GTKWEB_H
#define HOSTGTK_GTKWEB_H

#include <stdbool.h>
#include <stdint.h>

/* What the handler hears: the window, the download, up to three strings
 * and a number. */
enum {
    BBWEB_RESPONSE = 1, /* win, a: the URI, b: its MIME type, c: Content-Disposition (or NULL),
                           value: 1 if the view can show it; true: make it a download */
    BBWEB_GESTURE,      /* win: a navigation the person's click or key started */
    BBWEB_DOWNLOAD,     /* win, dl, a: the URI, b: the name suggested; the handler calls
                           bbweb_download_destination or bbweb_download_cancel, now or later */
    BBWEB_PROGRESS,     /* dl, value: bytes so far, a: the fraction done ("0.42") */
    BBWEB_FINISHED,     /* dl: all its bytes written */
    BBWEB_FAILED,       /* dl, a: why, b: the bytes so far kept there (or NULL), c: the server's
                           validator when it takes ranges (or NULL), value: how many bytes */
    BBWEB_BUTTON,       /* win, a: a row's id, b: its button's */
    BBWEB_ADDRESS,      /* win, a: an address to go to (typed in Ctrl+L's Go to Address, or a site) */
    BBWEB_CLOSED,       /* win: closed */
    BBWEB_TIMER,        /* value: bbweb_after's token */
    BBWEB_AUTH,         /* win, a: the host, b: the realm, c: the user name to start with,
                           value: BBWEB_AUTH_* flags; the handler calls bbweb_auth_prompt */
    BBWEB_HISTORY,      /* win: the history's list shown; the handler fills it */
    BBWEB_HISTORY_BUTTON, /* win, a: an entry's number, b: its button's ("clear": the list's Clear) */
    BBWEB_NEW_WINDOW,   /* win: Ctrl+Shift+O pressed in it (once a press) */
};

enum {
    BBWEB_AUTH_SECURE = 1,   /* https */
    BBWEB_AUTH_DIGEST = 2,   /* Digest: the password is never sent as it is */
    BBWEB_AUTH_RETRY = 4,    /* the last try was refused */
    BBWEB_AUTH_CAN_SAVE = 8, /* WebKit can remember it */
    BBWEB_AUTH_SAVED = 16,   /* one is remembered */
};

typedef bool (*bbweb_handler)(int event, int win, int dl, const char *a, const char *b, const char *c,
                              int64_t value);

/* GTK set up and the network session made (once); false without a
 * display.  bookmarks: the sites' menu, "name\turl" a line. */
bool bbweb_init(const char *app_id, bbweb_handler handler, const char *data_dir, const char *cache_dir,
                const char *bookmarks);
/* A new window (shown unless hidden: the tests'), its id; 0 if none. */
int bbweb_window_new(bool hidden);
int bbweb_window_count(void);
void bbweb_load(int win, const char *uri);
void bbweb_load_html(int win, const char *html);
void bbweb_status(int win, const char *text);
/* The page's own script run, its result not wanted (the tests' clicks). */
void bbweb_eval(int win, const char *script);
bool bbweb_is_loading(int win);
/* The page's address (g_free it). */
char *bbweb_uri(int win);

/* The rows under the page, made again: each a line, a smaller line under
 * it (or NULL), a progress bar (fraction 0...1; negative: busy, no
 * amount; NAN: none) and buttons, "id\tlabel\tdefault" a line
 * (default 1 for the suggested one). */
void bbweb_rows_begin(int win);
void bbweb_row(int win, int id, const char *text, const char *detail, double progress, const char *buttons);
void bbweb_rows_end(int win);
/* A row's words and progress changed in place (its buttons the same);
 * false if it isn't shown. */
bool bbweb_row_update(int win, int id, const char *text, const char *detail, double progress);
/* For the tests: a row's button pressed as a person does, released ms later
 * on the same button only if it is still in the window; false if none. */
bool bbweb_hold_press(int win, int id, const char *button, int ms);
/* The window closed as its close button does. */
void bbweb_close(int win);
/* Ctrl+Shift+O's key event (pressed or released, the event's time in ms,
 * 0 if it has none) in any of the process's windows: true when it should
 * open a window (once a press: not for a held key's repeats, wherever the
 * focus went). */
bool bbweb_new_window_key(unsigned int keyval, unsigned int state, uint32_t time, bool pressed);

void bbweb_download_destination(int dl, const char *path);
void bbweb_download_cancel(int dl);
/* Try Again: uri downloaded anew by WebKit (BBWEB_DOWNLOAD follows); its id, 0 if not. */
int bbweb_download_start(int win, const char *uri);
/* Resume: the rest of uri after partial's bytes asked for with Range and
 * If-Range: validator (the whole file if the server sends it all again),
 * added to partial, which becomes path when it is all there; then
 * BBWEB_PROGRESS, BBWEB_FINISHED or BBWEB_FAILED as for WebKit's.  Its id,
 * 0 if not started. */
int bbweb_download_resume(int win, const char *uri, const char *path, const char *partial, const char *validator);

/* The sign-in prompt for BBWEB_AUTH's request: its title and words, the
 * user name to start with, whether it can be remembered (and is). */
void bbweb_auth_prompt(int win, const char *title, const char *message, const char *user, bool can_save, bool saved);
/* For the tests: the prompt's title and words ("title\nwords", g_free it), NULL if none;
 * and the prompt answered (ok false: Cancel). */
char *bbweb_auth_text(int win);
void bbweb_auth_answer(int win, const char *user, const char *password, bool remember, bool ok);

/* The history's list, made again: rows as bbweb_row's, without progress. */
void bbweb_history_begin(int win);
void bbweb_history_row(int win, int id, const char *text, const char *detail, const char *buttons);
void bbweb_history_end(int win);
void bbweb_history_show(int win, bool shown);
bool bbweb_history_shown(int win);
/* A file opened as the desktop opens it, or shown in its folder. */
void bbweb_open_file(int win, const char *path, bool folder);
/* The page's title (g_free it). */
char *bbweb_title(int win);

/* BBWEB_TIMER with the token after ms milliseconds, on the main loop. */
void bbweb_after(int ms, int64_t token);
/* Until every web window (and Blue Box Browser window) is closed, or bbweb_quit. */
void bbweb_run(void);
void bbweb_quit(void);
/* For the tests: the window drawn to a PNG. */
bool bbweb_snap(int win, const char *path);

#endif
