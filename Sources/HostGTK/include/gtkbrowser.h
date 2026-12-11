/*
 * The Blue Box Browser on Linux (bluebox browser, M23): GTK 4's widgets
 * for what Sources/BlueBoxShell/BrowserGTK.swift decides to show, in the
 * shell's style (gtkshell.h): plain C over GTK, the Swift side holding the
 * model (BrowserListing.swift, shared with macOS's window) and the file
 * operations (ClassicFileOps), and hearing what the person does through
 * one handler.
 *
 * A window holds panes, one a tab (the tabs shown once there are two).  A
 * pane has a sidebar of places, a toolbar (back and forward, the three
 * views, an action menu, search), a path bar, the view and a status bar.
 * Its views: icons (cells on a GtkFixed, each where the Swift side puts
 * it: where it was dragged, or the grid's next free place), a list (a
 * GtkColumnView over a tree of the folder, sorted by any column, its
 * folders opening in place) and columns (a GtkListView a folder, ending in
 * a preview of the file selected alone).  Paths go between the two sides
 * one a line.
 *
 * Everything runs on GTK's main loop (the main thread), except
 * bbbrowser_after, which any thread may call, and bbbrowser_content_kind
 * and bbbrowser_mounts, which need no display.
 *
 * Elsewhere than Linux it is empty: bbbrowser_init is false.
 */
#ifndef HOSTGTK_GTKBROWSER_H
#define HOSTGTK_GTKBROWSER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* What the handler hears: the pane, and the event's own. */
enum {
    BBB_GO = 1,      /* text: a folder to show (the sidebar, the path bar) */
    BBB_ACTION,      /* id: a menu item, toolbar button or key (open, info, rename, trash ...) */
    BBB_ACTIVATE,    /* index: the column (-1: the view), text: the paths opened (double-click, Return) */
    BBB_SELECTION,   /* index: the column (-1: the view), text: the paths selected */
    BBB_MENU,        /* index: the column (-1: the view), text: the paths the menu is for (none: the folder) */
    BBB_RENAMED,     /* id: the path, text: its new name, from the name edited in place */
    BBB_DROP_ASK,    /* id: the folder, index: the drop's GdkDragActions, text: the paths; true: move them */
    BBB_DROP,        /* id: the folder, index: 1 move, 0 copy, text: the paths dropped */
    BBB_SEARCH,      /* text: the search field's */
    BBB_CHANGED,     /* the pane's folder changed */
    BBB_PASTE,       /* index: 1 cut (move), text: the clipboard's paths */
    BBB_ANSWER,      /* id: bbbrowser_ask's token, index: the button chosen (-1: dismissed) */
    BBB_CHOSEN,      /* id: bbbrowser_choose's token, text: the file or folder chosen */
    BBB_INFO,        /* pane: the Get Info window, id: its field, index, text: the field's value */
    BBB_INFO_CLOSED, /* pane: the Get Info window */
    BBB_CLOSED,      /* the pane closed (its tab, or its window) */
    BBB_TIMER,       /* index: bbbrowser_after's token (pane 0) */
    BBB_LAYOUT,      /* the icons want placing (bbbrowser_icons_place), index: the view's width */
    BBB_ICONS_MOVED, /* id: "DX DY", how far, text: the icons dragged within the view */
    BBB_ARROW,       /* the icon view's arrow keys: index 0 up, 1 down, 2 left, 3 right; id "extend" with Shift */
    BBB_EXPAND,      /* id: a folder opened in place in the list: its items wanted (bbbrowser_items_begin, column -2) */
    BBB_HOVER,       /* index 1: a drag entered, 0: left, id: the folder (NULL: none), for spring-loading */
    BBB_DRAG_LEFT,   /* a drag left the pane, or ended (dropped or not) */
    BBB_PREVIEW_KEY, /* pane: the preview's, index: an arrow key as BBB_ARROW's, pressed in the preview */
    BBB_PREVIEW_CLOSED,
};

typedef bool (*bbbrowser_handler)(int event, int pane, const char *id, int index, const char *text);

/* GTK set up (if the shell hasn't already), or false without a display. */
bool bbbrowser_init(const char *app_id, bbbrowser_handler handler);
/* A pane: a tab beside the pane given, or a new window (0).  Its number. */
int bbbrowser_pane_new(int beside);
void bbbrowser_pane_close(int pane);
/* The windows until the last is closed (bluebox browser on its own). */
void bbbrowser_run(void);
void bbbrowser_quit(void);
int bbbrowser_window_count(void);
/* BBB_TIMER with the token after ms milliseconds, on the main loop. */
void bbbrowser_after(int ms, int token);
/* BBB_CHANGED when the folder's contents change (the pane's one folder). */
void bbbrowser_watch(int pane, const char *folder);

void bbbrowser_set_title(int pane, const char *title);
/* The folder the view shows: drops on its background go there. */
void bbbrowser_set_location(int pane, const char *folder);
void bbbrowser_set_history(int pane, bool back, bool forward);
/* 0 icons, 1 list, 2 columns. */
void bbbrowser_set_view(int pane, int mode);
void bbbrowser_set_status(int pane, const char *text);
void bbbrowser_set_search(int pane, const char *text);
/* The path bar: "label\tpath" a line, outermost first. */
void bbbrowser_set_path(int pane, const char *parts);

void bbbrowser_sidebar_begin(int pane);
void bbbrowser_sidebar_heading(int pane, const char *text);
void bbbrowser_sidebar_row(int pane, const char *path, const char *label, const char *icon_name);
void bbbrowser_sidebar_end(int pane, const char *selected);

/* An item of a folder.  Its icon: bbbrowser_set_icon's for its path, else
 * the named one, else (icon_name NULL) the desktop's for the file. */
typedef struct {
    const char *path, *name, *kind, *size_text, *date_text;
    int64_t size;      /* for sorting: -1 a folder */
    int64_t modified;  /* seconds */
    bool folder, alias;
    int label;         /* 0 none, else 0xRRGGBB + 1 */
    const char *icon_name;
} bbbrowser_item;

/* The view's items (column -1), or column n's (the columns after it
 * removed), replaced whole; then the paths selected.  Column -2: the items
 * of the folder BBB_EXPAND asked for, while it asks.  The list's folders
 * opened in place stay open when the view's items are replaced. */
void bbbrowser_items_begin(int pane, int column);
void bbbrowser_items_add(int pane, const bbbrowser_item *item);
void bbbrowser_items_end(int pane, const char *selected);
/* The columns from n on removed. */
void bbbrowser_columns_trim(int pane, int column);
/* Column n a file's preview: its icon, name and facts ("label\tvalue" a line). */
void bbbrowser_columns_preview(int pane, int column, const uint8_t *rgba, int size, const char *icon_name,
                               const char *title, const char *facts);
/* The paths selected in the current view (its last column in columns). */
void bbbrowser_select(int pane, const char *paths);

/* The icons placed, after BBB_LAYOUT or a move: "x\ty\tpath" a line, each
 * cell's top left in the view; the view's size. */
void bbbrowser_icons_place(int pane, const char *places, int width, int height);
/* The view's width now (0 before it is shown). */
int bbbrowser_icons_width(int pane);

/* A classic file's own icon for its path in every pane (large for icons,
 * small for lists), and all of them forgotten. */
void bbbrowser_set_icon(const char *path, const uint8_t *large, int large_size, const uint8_t *small, int small_size);
void bbbrowser_forget_icons(void);

/* The context menu, built after BBB_MENU and shown where the click was:
 * items (an action, as BBB_ACTION gives it, and its key as GTK writes
 * accelerators), sections between them, a submenu's items between its
 * begin and end. */
void bbbrowser_menu_begin(void);
void bbbrowser_menu_item(const char *label, const char *action, const char *accel);
void bbbrowser_menu_section(void);
void bbbrowser_menu_submenu_begin(const char *label);
void bbbrowser_menu_submenu_end(void);
void bbbrowser_menu_show(int pane);

/* The name edited in place, characters start to end selected (BBB_RENAMED
 * when Return is pressed or the field is left; nothing on Escape). */
void bbbrowser_rename_begin(int pane, const char *path, const char *name, int start, int end);

/* A question (BBB_ANSWER): buttons one a line; cancel is the one Escape
 * chooses, def the one Return does, destructive (-1: none) drawn so. */
void bbbrowser_ask(int pane, const char *token, const char *message, const char *detail, const char *buttons,
                   int cancel, int def);
/* A file or folder asked for (BBB_CHOSEN). */
void bbbrowser_choose(int pane, const char *token, const char *title, const char *accept, bool folder, const char *start);

/* The host's own: a file opened with the desktop's application for it; a
 * folder shown (its items selected) in the desktop's file manager. */
bool bbbrowser_open_host(const char *path);
void bbbrowser_show_in_files(const char *paths);
/* The clipboard: these paths copied (cut: moved when pasted, as the
 * desktop's file manager does), and read back (BBB_PASTE). */
void bbbrowser_copy_files(const char *paths, bool cut);
void bbbrowser_paste(int pane);

/* A Get Info window (pane numbers and these share one count), or 0 when
 * the key's is open (brought forward). */
int bbbrowser_info_begin(const char *key, const char *title, const uint8_t *rgba, int size, const char *icon_name,
                         const char *name, const char *subtitle);
void bbbrowser_info_row(int info, const char *label, const char *value);
void bbbrowser_info_entry(int info, const char *field, const char *label, const char *value, const char *placeholder);
void bbbrowser_info_choice(int info, const char *field, const char *label, const char *choices, int selected);
void bbbrowser_info_check(int info, const char *field, const char *label, bool on);
void bbbrowser_info_comment(int info, const char *field, const char *label, const char *text);
void bbbrowser_info_note(int info, const char *text);
void bbbrowser_info_end(int info);
void bbbrowser_info_set_check(int info, const char *field, bool on);
void bbbrowser_info_close(int info);

/* The desktop's words for a file's kind (GIO's content type), and its
 * mounted volumes ("name\tpath" a line); no display needed. */
bool bbbrowser_content_kind(const char *path, char *out, size_t size);
/* When the file was made (statx's birth time), or -1 where the file system keeps none. */
int64_t bbbrowser_birth_time(const char *path);
bool bbbrowser_mounts(char *out, size_t size);

/* The preview (the space bar, as Quick Look's panel): one window for all
 * the browser's, shown for a pane and filled between begin and end, again
 * for each item; its arrow keys are the pane's (BBB_PREVIEW_KEY), the
 * space bar and Escape close it (BBB_PREVIEW_CLOSED). */
void bbbrowser_preview_begin(int pane, const char *title, const uint8_t *rgba, int size, const char *icon_name,
                             const char *name, const char *kind);
/* "label\tvalue" a line. */
void bbbrowser_preview_facts(const char *facts);
void bbbrowser_preview_heading(const char *text);
void bbbrowser_preview_text(const char *text);
/* A picture: PNG (or any image GDK reads) in memory, or a file. */
void bbbrowser_preview_picture(const uint8_t *data, size_t length, const char *caption);
void bbbrowser_preview_picture_file(const char *path, const char *caption);
/* A sound to play (a WAV file), with GTK's media controls. */
void bbbrowser_preview_sound(const char *path, const char *caption);
/* A table: cells tab-separated, a row a line, the first the headings. */
void bbbrowser_preview_table(const char *rows);
void bbbrowser_preview_end(void);
bool bbbrowser_preview_shown(void);
void bbbrowser_preview_close(void);

/* A drag is over the pane (spring-loading's folders stay open while it is). */
bool bbbrowser_drag_inside(int pane);

/* For the tests: what a person would do, through the same code. */
void bbbrowser_test_drop(int pane, const char *folder, const char *paths, int actions);
bool bbbrowser_test_rename(int pane, const char *text);
bool bbbrowser_test_activate(int pane);
bool bbbrowser_snap(int pane, const char *path);
/* The list's row for the path opened (or closed) in place. */
bool bbbrowser_test_expand(int pane, const char *path, bool open);
/* A drag over the pane, or not, as spring-loading sees it. */
void bbbrowser_test_drag(int pane, bool inside);
/* Where the icon view drew the path's cell ("x y"), false if it didn't. */
bool bbbrowser_test_icon_at(int pane, const char *path, int *x, int *y);
/* Where a person would press on the path's cell (icons, list): in the window. */
bool bbbrowser_test_cell_point(int pane, const char *path, int *x, int *y);

#endif
