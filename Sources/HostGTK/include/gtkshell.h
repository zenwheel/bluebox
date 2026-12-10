/*
 * The Blue Box shell's window on Linux (bluebox shell, M12): GTK 4's
 * widgets for what Sources/BlueBoxShell/ShellGTK.swift decides to show.
 * Plain C over GTK, as the host (gtkhost.h) is: the Swift side builds the
 * sidebar and each page from the shell's model (the same model macOS's
 * SwiftUI shell draws), calling these to lay the widgets out, and hears
 * what the person does through one handler.
 *
 * Everything here runs on the thread that called bbshell_open, inside
 * bbshell_run's main loop, except bbshell_after, which any thread may call
 * (to hand work back to the main loop).
 *
 * Elsewhere than Linux it is empty: bbshell_open is false.
 */
#ifndef HOSTGTK_GTKSHELL_H
#define HOSTGTK_GTKSHELL_H

#include <stdbool.h>
#include <stdint.h>

/* What the handler hears. */
enum {
    BBSHELL_SELECT = 1, /* id: a sidebar row chosen */
    BBSHELL_ACTIVATE,   /* id: a sidebar row double-clicked (or Return) */
    BBSHELL_CHOICE,     /* id, index: a picker's choice */
    BBSHELL_TOGGLE,     /* id, index: a switch, 1 on */
    BBSHELL_TEXT,       /* id, text: a text field's text; the handler says whether it is valid */
    BBSHELL_COLOR,      /* id, text: a colour, "#RRGGBB" */
    BBSHELL_BUTTON,     /* id: a page's button */
    BBSHELL_FILES,      /* text: files dropped on the window or chosen to import, one a line */
    BBSHELL_FOLDER,     /* id, text: the folder chosen for bbshell_choose_folder */
    BBSHELL_SEARCH,     /* text: the sidebar's search */
    BBSHELL_ACTION,     /* id: a menu item or shortcut: import, refresh, launch, quit */
    BBSHELL_TIMER,      /* index: bbshell_after's token */
    BBSHELL_CHANGED,    /* text: a watched folder whose contents changed; id: the name in it */
};

typedef bool (*bbshell_handler)(int event, const char *id, int index, const char *text);

/* The window (not shown yet), or false without a display. */
bool bbshell_open(const char *title, const char *app_id, bbshell_handler handler);
/* Shown, until it is closed or bbshell_quit. */
void bbshell_run(void);
void bbshell_quit(void);
/* BBSHELL_TIMER with the token after ms milliseconds, on the main loop. */
void bbshell_after(int ms, int token);
/* BBSHELL_CHANGED when a folder's contents change. */
void bbshell_watch(const char *path);
/* A menu item and its shortcut (import, refresh, launch) dimmed or not. */
void bbshell_set_action_enabled(const char *name, bool enabled);

/* The sidebar, rebuilt whole: headings and rows between begin and end,
 * then the row whose id is selected (none for NULL).  A row's icon is
 * size x size RGBA pixels, or a named icon. */
void bbshell_sidebar_begin(void);
void bbshell_sidebar_heading(const char *text);
void bbshell_sidebar_note(const char *text, bool busy);
void bbshell_sidebar_row(const char *id, const char *label, const char *tooltip, int depth,
                         const uint8_t *rgba, int size, const char *icon_name, const char *badge);
void bbshell_sidebar_end(const char *selected);

/* A page, rebuilt whole (the same key as the page before keeps where it
 * was scrolled to).  The header's buttons go at its right; the rest go
 * one under another, a section's rows in a frame. */
void bbshell_page_begin(const char *key);
void bbshell_page_header(const char *title, const char *subtitle, const uint8_t *rgba, int size,
                         const char *icon_name, const char *state);
/* style: 0 plain, 1 the default (Return), 2 destructive. */
void bbshell_page_button(const char *id, const char *label, int style, bool sensitive, const char *tooltip);
void bbshell_page_paragraph(const char *text);
void bbshell_page_section(const char *title, const char *footer);
void bbshell_page_choice(const char *id, const char *label, const char *help, const char *const *labels, int count,
                         int selected);
void bbshell_page_toggle(const char *id, const char *label, const char *help, bool on);
void bbshell_page_entry(const char *id, const char *label, const char *help, const char *placeholder, const char *text,
                        bool valid);
void bbshell_page_color(const char *id, const char *label, const char *help, const char *hex);
/* A row with a title, a line under it and a button (none for NULL). */
void bbshell_page_item(const char *id, const char *title, const char *subtitle, const char *button);
void bbshell_page_end(void);

/* The status bar under the page: a line (none for NULL or ""), a spinner
 * while busy, and a Clear button (BBSHELL_BUTTON "clear"). */
void bbshell_status(const char *text, bool busy, bool clear);

/* The import dialog (BBSHELL_FILES), and a folder asked for (BBSHELL_FOLDER). */
void bbshell_choose_files(const char *title);
void bbshell_choose_folder(const char *id, const char *title);

/* For the tests: what a person would do, through the same signals, and
 * the window drawn to a PNG.  False when there is no such widget. */
bool bbshell_test_choose(const char *id, int index);
bool bbshell_test_toggle(const char *id, bool on);
bool bbshell_test_entry(const char *id, const char *text);
bool bbshell_test_click(const char *id);
bool bbshell_test_select(const char *id);
bool bbshell_test_search(const char *text);
/* Files dropped on the window (paths one a line), as the drop target takes them. */
void bbshell_test_drop(const char *paths);
bool bbshell_snap(const char *path);

#endif
