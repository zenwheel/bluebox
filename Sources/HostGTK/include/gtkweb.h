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
 * as an ×) and a status line.  TLS errors fail the load (WebKit's own
 * policy) and the status line says why; the one exception is a server
 * that left out its intermediate certificate, which is fetched from the
 * address its certificate gives and the whole chain verified against the
 * system's trust store (gtkweb.c says how), as browsers do.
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
    BBWEB_FAILED,       /* dl, a: why */
    BBWEB_BUTTON,       /* win, a: a row's id, b: its button's */
    BBWEB_ADDRESS,      /* win, a: an address to go to (typed in Ctrl+L's Go to Address, or a site) */
    BBWEB_CLOSED,       /* win: closed */
    BBWEB_TIMER,        /* value: bbweb_after's token */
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

void bbweb_download_destination(int dl, const char *path);
void bbweb_download_cancel(int dl);

/* BBWEB_TIMER with the token after ms milliseconds, on the main loop. */
void bbweb_after(int ms, int64_t token);
/* Until every web window (and Blue Box Browser window) is closed, or bbweb_quit. */
void bbweb_run(void);
void bbweb_quit(void);
/* For the tests: the window drawn to a PNG. */
bool bbweb_snap(int win, const char *path);

#endif
