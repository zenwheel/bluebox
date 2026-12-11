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
#include <stddef.h>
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
    BBSHELL_CONTEXT,    /* id: a sidebar row right-clicked: the handler shows its menu (bbshell_menu_*) */
    BBSHELL_MENU,       /* id: a context menu's item chosen */
    BBSHELL_CONFIRMED,  /* id: bbshell_confirm's accepting button */
    BBSHELL_FILE,       /* id, text: the file chosen for bbshell_choose_file */
    BBSHELL_TRAY,       /* index: the tray icon's menu about to show (0), the icon clicked (1),
                           an item chosen (2, id); its host there or gone (3, id "1" or "0") */
    BBSHELL_SAY,        /* text: something to say in the status bar (a reveal that failed) */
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

/* A sidebar row's menu, shown where it was right-clicked (BBSHELL_CONTEXT):
 * items (BBSHELL_MENU with their id), dimmed or not, in sections. */
void bbshell_menu_begin(void);
void bbshell_menu_item(const char *id, const char *label, bool enabled);
void bbshell_menu_section(void);
void bbshell_menu_end(void);

/* A question before something that cannot be undone here: Cancel and the
 * accepting button (destructive), BBSHELL_CONFIRMED with id if accepted. */
void bbshell_confirm(const char *id, const char *heading, const char *body, const char *accept);

/* One file asked for (BBSHELL_FILE with id and its path). */
void bbshell_choose_file(const char *id, const char *title, const char *accept);

/* The last page item's more buttons (style as bbshell_page_button's), and
 * a picture at its left (a PNG, shown width pixels wide). */
void bbshell_page_item_button(const char *id, const char *label, int style, bool sensitive, const char *tooltip);
/* ... and a switch at its end (BBSHELL_TOGGLE with id). */
void bbshell_page_item_switch(const char *id, bool on, const char *tooltip);
void bbshell_page_item_png(const uint8_t *png, size_t length, int width);

/* The window shown (and focused) again, or hidden (closing it hides it
 * while the tray icon keeps the shell, hide_on_close). */
void bbshell_show_window(void);
void bbshell_set_hide_on_close(bool hide);
bool bbshell_window_visible(void);

/* The desktop (gtkdesktop.c): files shown selected in the file manager
 * (org.freedesktop.FileManager1's ShowItems over D-Bus, else their folder
 * opened with xdg-open; paths one a line); a file or folder moved to the
 * Trash (GIO's, the freedesktop.org Trash), false with why in err; an
 * activation token for handing the focus to another process (the tray's,
 * if it gave one, else one asked of the window system; g_free it, NULL
 * if there is none). */
void bbshell_reveal(const char *paths);
char *bbshell_activation_token(void);

/* The tray icon (gtktray.c): a StatusNotifierItem on the session bus, its
 * menu over com.canonical.dbusmenu, for the desktops that show them (KDE,
 * Xfce, Cinnamon, MATE, GNOME with the AppIndicator extension); nothing
 * where none does.  Its menu is built when it is about to show
 * (BBSHELL_TRAY 0) between begin and end; a header is a dimmed item. */
void bbshell_tray_start(const char *id, const char *title, const char *icon_name);
void bbshell_tray_begin(void);
void bbshell_tray_item(const char *id, const char *label, bool enabled);
void bbshell_tray_separator(void);
void bbshell_tray_end(void);
/* For the tests: whether a host shows it, and its menu's items as lines of
 * "id\tlabel" (enabled ones; g_free it). */
bool bbshell_tray_shown(void);
char *bbshell_tray_items(void);
/* Within HostGTK: the token the tray's host gave with its last click, taken
 * once (g_free it; NULL if none); BBSHELL_SAY's line. */
char *bbshell_tray_take_token(void);
void bbshell_say(const char *text);
bool bbshell_tray_emit(int index, const char *id);

/* For the tests: what a person would do, through the same signals, and
 * the window drawn to a PNG.  False when there is no such widget. */
bool bbshell_test_choose(const char *id, int index);
bool bbshell_test_toggle(const char *id, bool on);
bool bbshell_test_entry(const char *id, const char *text);
bool bbshell_test_click(const char *id);
bool bbshell_test_select(const char *id);
bool bbshell_test_search(const char *text);
/* The confirmation showing accepted, as its button would. */
bool bbshell_test_confirm(void);
/* A sidebar row right-clicked (its menu shown). */
bool bbshell_test_context(const char *id);
/* The item of the row's menu showing with this id chosen, as a click
 * would; false if it is not there or dimmed. */
bool bbshell_test_menu(const char *id);
/* Files dropped on the window (paths one a line), as the drop target takes them. */
void bbshell_test_drop(const char *paths);
bool bbshell_snap(const char *path);

#endif
