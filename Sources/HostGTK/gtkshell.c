/*
 * The Blue Box shell's window on Linux (gtkshell.h): a header bar with
 * Import, Refresh and a menu; a sidebar (a search field over a list of
 * headings, folders and applications); the page the sidebar's choice
 * shows; and a status bar under it.  Files dropped anywhere on the window
 * are imported.  The Swift side (ShellGTK.swift) says what goes in them.
 */
#ifdef __linux__

#include "gtkshell.h"
#include "gtkweb.h"

#include <gtk/gtk.h>
#include <stdio.h>
#include <string.h>

static struct {
    bbshell_handler handler;
    GtkWidget *win;
    GtkWidget *search;
    GtkWidget *sidebar;       /* GtkListBox */
    GtkWidget *page_scroll;
    GtkWidget *page;          /* the page's GtkBox */
    GtkWidget *section;       /* the GtkListBox rows go in */
    GtkWidget *header_buttons, *header;
    GtkWidget *status_bar, *status_label, *status_spinner, *status_clear;
    GSimpleActionGroup *actions;
    GHashTable *widgets;      /* the page's controls by id */
    GHashTable *rows;         /* the sidebar's rows by id */
    GPtrArray *monitors;
    char *page_key;
    double scroll;
    bool building;            /* widgets being set up: their signals are not the person's */
    bool done;
    bool hide_on_close;       /* the tray icon keeps the shell: closing hides the window */
    GtkWidget *item_box;      /* the last page item's row: its buttons go at its end */
    /* A sidebar row's menu: its items' ids by action number, where it was asked for. */
    GtkWidget *menu, *side;
    GMenu *menu_model, *menu_section;
    GSimpleActionGroup *menu_actions;
    GPtrArray *menu_ids;
    double menu_x, menu_y;
    bool menu_test; /* shown by a test, with no click to grab with */
    /* The confirmation showing. */
    GCancellable *confirm;
    char *confirm_id;
} sh;

static bool emit(int event, const char *id, int index, const char *text)
{
    return sh.handler ? sh.handler(event, id, index, text) : true;
}

static void set_id(GtkWidget *w, const char *id)
{
    g_object_set_data_full(G_OBJECT(w), "bb-id", g_strdup(id ? id : ""), g_free);
}

static const char *get_id(gpointer w)
{
    return g_object_get_data(G_OBJECT(w), "bb-id");
}

static GtkWidget *icon_image(const uint8_t *rgba, int size, const char *icon_name, int pixels)
{
    GtkWidget *img;
    if (rgba && size > 0) {
        GBytes *bytes = g_bytes_new(rgba, (gsize)size * size * 4);
        GdkTexture *t = gdk_memory_texture_new(size, size, GDK_MEMORY_R8G8B8A8, bytes, (gsize)size * 4);
        g_bytes_unref(bytes);
        img = gtk_image_new_from_paintable(GDK_PAINTABLE(t));
        g_object_unref(t);
    } else {
        img = gtk_image_new_from_icon_name(icon_name ? icon_name : "application-x-executable-symbolic");
    }
    gtk_image_set_pixel_size(GTK_IMAGE(img), pixels);
    return img;
}

static GtkWidget *dim_label(const char *text)
{
    GtkWidget *l = gtk_label_new(text);
    gtk_widget_add_css_class(l, "dim-label");
    gtk_label_set_xalign(GTK_LABEL(l), 0);
    gtk_label_set_wrap(GTK_LABEL(l), true);
    return l;
}

/* ---- Actions, timers, folders watched ---- */

static void on_action(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    const char *name = g_action_get_name(G_ACTION(action));
    if (!strcmp(name, "search"))
        gtk_widget_grab_focus(sh.search);
    else
        emit(BBSHELL_ACTION, name, 0, NULL);
}

void bbshell_set_action_enabled(const char *name, bool enabled)
{
    GAction *a = g_action_map_lookup_action(G_ACTION_MAP(sh.actions), name);
    if (a)
        g_simple_action_set_enabled(G_SIMPLE_ACTION(a), enabled);
}

static gboolean timer_fire(gpointer data)
{
    emit(BBSHELL_TIMER, NULL, GPOINTER_TO_INT(data), NULL);
    return G_SOURCE_REMOVE;
}

void bbshell_after(int ms, int token)
{
    if (ms <= 0)
        g_idle_add(timer_fire, GINT_TO_POINTER(token));
    else
        g_timeout_add(ms, timer_fire, GINT_TO_POINTER(token));
}

static void folder_changed(GFileMonitor *m, GFile *file, GFile *other, GFileMonitorEvent event, gpointer data)
{
    if (event == G_FILE_MONITOR_EVENT_CREATED || event == G_FILE_MONITOR_EVENT_DELETED ||
        event == G_FILE_MONITOR_EVENT_MOVED_IN || event == G_FILE_MONITOR_EVENT_MOVED_OUT ||
        event == G_FILE_MONITOR_EVENT_RENAMED || event == G_FILE_MONITOR_EVENT_CHANGES_DONE_HINT) {
        char *name = g_file_get_basename(file);
        emit(BBSHELL_CHANGED, name, 0, data);
        g_free(name);
    }
}

void bbshell_watch(const char *path)
{
    GFile *f = g_file_new_for_path(path);
    GFileMonitor *m = g_file_monitor_directory(f, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);
    g_object_unref(f);
    if (!m)
        return;
    char *copy = g_strdup(path);
    g_object_set_data_full(G_OBJECT(m), "bb-path", copy, g_free);
    g_signal_connect(m, "changed", G_CALLBACK(folder_changed), copy);
    g_ptr_array_add(sh.monitors, m);
}

/* ---- Files: dropped, chosen ---- */

static void emit_files(GString *paths)
{
    if (paths->len)
        emit(BBSHELL_FILES, NULL, 0, paths->str);
    g_string_free(paths, true);
}

static gboolean on_drop(GtkDropTarget *target, const GValue *value, double x, double y, gpointer data)
{
    if (!G_VALUE_HOLDS(value, GDK_TYPE_FILE_LIST))
        return false;
    GString *paths = g_string_new(NULL);
    for (GSList *l = g_value_get_boxed(value); l; l = l->next) {
        char *p = g_file_get_path(l->data);
        if (p)
            g_string_append_printf(paths, "%s\n", p);
        g_free(p);
    }
    emit_files(paths);
    return true;
}

void bbshell_test_drop(const char *paths)
{
    emit_files(g_string_new(paths));
}

static void files_chosen(GObject *source, GAsyncResult *result, gpointer data)
{
    GListModel *list = gtk_file_dialog_open_multiple_finish(GTK_FILE_DIALOG(source), result, NULL);
    g_object_unref(source);
    if (!list)
        return;
    GString *paths = g_string_new(NULL);
    for (guint i = 0; i < g_list_model_get_n_items(list); i++) {
        GFile *f = g_list_model_get_item(list, i);
        char *p = g_file_get_path(f);
        if (p)
            g_string_append_printf(paths, "%s\n", p);
        g_free(p);
        g_object_unref(f);
    }
    g_object_unref(list);
    emit_files(paths);
}

void bbshell_choose_files(const char *title)
{
    GtkFileDialog *d = gtk_file_dialog_new();
    gtk_file_dialog_set_title(d, title);
    gtk_file_dialog_set_accept_label(d, "Import");
    gtk_file_dialog_open_multiple(d, GTK_WINDOW(sh.win), NULL, files_chosen, NULL);
}

static void folder_chosen(GObject *source, GAsyncResult *result, gpointer data)
{
    GFile *f = gtk_file_dialog_select_folder_finish(GTK_FILE_DIALOG(source), result, NULL);
    g_object_unref(source);
    if (f) {
        char *p = g_file_get_path(f);
        if (p)
            emit(BBSHELL_FOLDER, data, 0, p);
        g_free(p);
        g_object_unref(f);
    }
    g_free(data);
}

void bbshell_choose_folder(const char *id, const char *title)
{
    GtkFileDialog *d = gtk_file_dialog_new();
    gtk_file_dialog_set_title(d, title);
    gtk_file_dialog_set_accept_label(d, "Choose");
    gtk_file_dialog_select_folder(d, GTK_WINDOW(sh.win), NULL, folder_chosen, g_strdup(id));
}

/* ---- The sidebar ---- */

static void on_row_selected(GtkListBox *box, GtkListBoxRow *row, gpointer data)
{
    if (!sh.building && row && get_id(row))
        emit(BBSHELL_SELECT, get_id(row), 0, NULL);
}

static void on_row_activated(GtkListBox *box, GtkListBoxRow *row, gpointer data)
{
    if (get_id(row))
        emit(BBSHELL_ACTIVATE, get_id(row), 0, NULL);
}

static void on_search(GtkSearchEntry *entry, gpointer data)
{
    emit(BBSHELL_SEARCH, NULL, 0, gtk_editable_get_text(GTK_EDITABLE(entry)));
}

void bbshell_sidebar_begin(void)
{
    sh.building = true;
    gtk_list_box_remove_all(GTK_LIST_BOX(sh.sidebar));
    g_hash_table_remove_all(sh.rows);
}

static void plain_row(GtkWidget *child)
{
    GtkWidget *row = gtk_list_box_row_new();
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), child);
    gtk_list_box_row_set_selectable(GTK_LIST_BOX_ROW(row), false);
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), false);
    gtk_list_box_append(GTK_LIST_BOX(sh.sidebar), row);
}

void bbshell_sidebar_heading(const char *text)
{
    GtkWidget *l = gtk_label_new(text);
    gtk_widget_add_css_class(l, "heading");
    gtk_widget_add_css_class(l, "dim-label");
    gtk_label_set_xalign(GTK_LABEL(l), 0);
    gtk_widget_set_margin_top(l, 10);
    gtk_widget_set_margin_start(l, 8);
    plain_row(l);
}

void bbshell_sidebar_note(const char *text, bool busy)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_margin_start(box, 8);
    if (busy) {
        GtkWidget *spin = gtk_spinner_new();
        gtk_spinner_start(GTK_SPINNER(spin));
        gtk_box_append(GTK_BOX(box), spin);
    }
    gtk_box_append(GTK_BOX(box), dim_label(text));
    plain_row(box);
}

void bbshell_sidebar_row(const char *id, const char *label, const char *tooltip, int depth,
                         const uint8_t *rgba, int size, const char *icon_name, const char *badge)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_margin_start(box, 8 + 16 * depth);
    gtk_widget_set_margin_end(box, 8);
    gtk_widget_set_margin_top(box, 3);
    gtk_widget_set_margin_bottom(box, 3);
    gtk_box_append(GTK_BOX(box), icon_image(rgba, size, icon_name, 16));
    GtkWidget *l = gtk_label_new(label);
    gtk_label_set_xalign(GTK_LABEL(l), 0);
    gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
    gtk_widget_set_hexpand(l, true);
    gtk_box_append(GTK_BOX(box), l);
    if (badge && !strncmp(badge, "icon:", 5)) {
        /* A state's icon (suspended, hibernated), its name after "icon:". */
        GtkWidget *b = gtk_image_new_from_icon_name(badge + 5);
        gtk_widget_add_css_class(b, "dim-label");
        gtk_box_append(GTK_BOX(box), b);
    } else if (badge && *badge) {
        GtkWidget *b = gtk_label_new(badge);
        gtk_widget_add_css_class(b, "bb-badge");
        gtk_box_append(GTK_BOX(box), b);
    }
    GtkWidget *row = gtk_list_box_row_new();
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), box);
    if (tooltip && *tooltip)
        gtk_widget_set_tooltip_text(row, tooltip);
    set_id(row, id);
    g_hash_table_replace(sh.rows, g_strdup(id), row);
    gtk_list_box_append(GTK_LIST_BOX(sh.sidebar), row);
}

void bbshell_sidebar_end(const char *selected)
{
    GtkWidget *row = selected ? g_hash_table_lookup(sh.rows, selected) : NULL;
    if (row)
        gtk_list_box_select_row(GTK_LIST_BOX(sh.sidebar), GTK_LIST_BOX_ROW(row));
    else
        gtk_list_box_unselect_all(GTK_LIST_BOX(sh.sidebar));
    sh.building = false;
}

/* ---- Pages ---- */

static gboolean restore_scroll(gpointer data)
{
    GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(sh.page_scroll));
    gtk_adjustment_set_value(adj, sh.scroll);
    return G_SOURCE_REMOVE;
}

void bbshell_page_begin(const char *key)
{
    sh.building = true;
    GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(sh.page_scroll));
    bool same = sh.page_key && key && !strcmp(sh.page_key, key);
    sh.scroll = same ? gtk_adjustment_get_value(adj) : 0;
    g_free(sh.page_key);
    sh.page_key = g_strdup(key);
    g_hash_table_remove_all(sh.widgets);
    gtk_window_set_default_widget(GTK_WINDOW(sh.win), NULL);
    sh.page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_margin_start(sh.page, 20);
    gtk_widget_set_margin_end(sh.page, 20);
    gtk_widget_set_margin_top(sh.page, 16);
    gtk_widget_set_margin_bottom(sh.page, 20);
    sh.section = NULL;
    sh.header_buttons = NULL;
    sh.header = NULL;
    sh.item_box = NULL;
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(sh.page_scroll), sh.page);
}

void bbshell_page_end(void)
{
    sh.building = false;
    if (sh.scroll > 0)
        g_idle_add(restore_scroll, NULL);
}

void bbshell_page_header(const char *title, const char *subtitle, const uint8_t *rgba, int size,
                         const char *icon_name, const char *state)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_box_append(GTK_BOX(box), icon_image(rgba, size, icon_name, 32));
    GtkWidget *names = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    GtkWidget *t = gtk_label_new(title);
    gtk_widget_add_css_class(t, "title-2");
    gtk_label_set_xalign(GTK_LABEL(t), 0);
    gtk_label_set_wrap(GTK_LABEL(t), true);
    gtk_box_append(GTK_BOX(names), t);
    if (subtitle && *subtitle)
        gtk_box_append(GTK_BOX(names), dim_label(subtitle));
    gtk_widget_set_hexpand(names, true);
    gtk_widget_set_valign(names, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(box), names);
    if (state && *state) {
        GtkWidget *s = dim_label(state);
        gtk_widget_set_valign(s, GTK_ALIGN_CENTER);
        gtk_box_append(GTK_BOX(box), s);
    }
    sh.header_buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_valign(sh.header_buttons, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(box), sh.header_buttons);
    gtk_box_append(GTK_BOX(sh.page), box);
    sh.header = box;
}

/* More than three buttons do not fit beside the name: they go in a row of
 * their own under it, at its end. */
static void header_buttons_fit(void)
{
    GtkWidget *row = sh.header_buttons;
    if (!row || !sh.header || gtk_widget_get_parent(row) != sh.header)
        return;
    int n = 0;
    for (GtkWidget *c = gtk_widget_get_first_child(row); c; c = gtk_widget_get_next_sibling(c))
        n++;
    if (n <= 3)
        return;
    g_object_ref(row);
    gtk_box_remove(GTK_BOX(sh.header), row);
    gtk_widget_set_halign(row, GTK_ALIGN_END);
    gtk_box_insert_child_after(GTK_BOX(sh.page), row, sh.header);
    g_object_unref(row);
}

static void on_button(GtkButton *b, gpointer data)
{
    emit(BBSHELL_BUTTON, get_id(b), 0, NULL);
}

static void style_button(GtkWidget *b, int style, bool sensitive, const char *tooltip);

static GtkWidget *button(const char *id, const char *label)
{
    GtkWidget *b = gtk_button_new_with_label(label);
    set_id(b, id);
    g_hash_table_replace(sh.widgets, g_strdup(id), b);
    g_signal_connect(b, "clicked", G_CALLBACK(on_button), NULL);
    gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
    return b;
}

void bbshell_page_button(const char *id, const char *label, int style, bool sensitive, const char *tooltip)
{
    GtkWidget *b = button(id, label);
    style_button(b, style, sensitive, tooltip);
    if (style == 1 && sensitive)
        gtk_window_set_default_widget(GTK_WINDOW(sh.win), b);
    gtk_box_append(GTK_BOX(sh.header_buttons ? sh.header_buttons : sh.page), b);
    header_buttons_fit();
}

void bbshell_page_paragraph(const char *text)
{
    gtk_box_append(GTK_BOX(sh.page), dim_label(text));
}

void bbshell_page_section(const char *title, const char *footer)
{
    if (title && *title) {
        GtkWidget *l = gtk_label_new(title);
        gtk_widget_add_css_class(l, "heading");
        gtk_label_set_xalign(GTK_LABEL(l), 0);
        gtk_widget_set_margin_top(l, 12);
        gtk_box_append(GTK_BOX(sh.page), l);
    }
    sh.section = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(sh.section), GTK_SELECTION_NONE);
    gtk_widget_add_css_class(sh.section, "boxed-list");
    GtkWidget *frame = gtk_frame_new(NULL);
    gtk_frame_set_child(GTK_FRAME(frame), sh.section);
    gtk_box_append(GTK_BOX(sh.page), frame);
    if (footer && *footer)
        gtk_box_append(GTK_BOX(sh.page), dim_label(footer));
}

/* A row of the section: its label at the left, its control at the right. */
static void control_row(const char *label, const char *help, GtkWidget *control)
{
    if (!sh.section)
        bbshell_page_section(NULL, NULL);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_set_margin_start(box, 12);
    gtk_widget_set_margin_end(box, 12);
    gtk_widget_set_margin_top(box, 6);
    gtk_widget_set_margin_bottom(box, 6);
    GtkWidget *l = gtk_label_new(label);
    gtk_label_set_xalign(GTK_LABEL(l), 0);
    gtk_label_set_wrap(GTK_LABEL(l), true);
    gtk_widget_set_hexpand(l, true);
    gtk_box_append(GTK_BOX(box), l);
    gtk_widget_set_valign(control, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(box), control);
    GtkWidget *row = gtk_list_box_row_new();
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), box);
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), false);
    if (help && *help)
        gtk_widget_set_tooltip_text(row, help);
    gtk_list_box_append(GTK_LIST_BOX(sh.section), row);
}

static void on_choice(GObject *dd, GParamSpec *pspec, gpointer data)
{
    if (sh.building)
        return;
    guint i = gtk_drop_down_get_selected(GTK_DROP_DOWN(dd));
    if (i != GTK_INVALID_LIST_POSITION)
        emit(BBSHELL_CHOICE, get_id(dd), (int)i, NULL);
}

void bbshell_page_choice(const char *id, const char *label, const char *help, const char *const *labels, int count,
                         int selected)
{
    GtkStringList *list = gtk_string_list_new(NULL);
    for (int i = 0; i < count; i++)
        gtk_string_list_append(list, labels[i]);
    GtkWidget *dd = gtk_drop_down_new(G_LIST_MODEL(list), NULL);
    gtk_drop_down_set_selected(GTK_DROP_DOWN(dd), selected >= 0 ? (guint)selected : GTK_INVALID_LIST_POSITION);
    set_id(dd, id);
    g_hash_table_replace(sh.widgets, g_strdup(id), dd);
    g_signal_connect(dd, "notify::selected", G_CALLBACK(on_choice), NULL);
    control_row(label, help, dd);
}

static void on_toggle(GObject *sw, GParamSpec *pspec, gpointer data)
{
    if (!sh.building)
        emit(BBSHELL_TOGGLE, get_id(sw), gtk_switch_get_active(GTK_SWITCH(sw)), NULL);
}

void bbshell_page_toggle(const char *id, const char *label, const char *help, bool on)
{
    GtkWidget *sw = gtk_switch_new();
    gtk_switch_set_active(GTK_SWITCH(sw), on);
    set_id(sw, id);
    g_hash_table_replace(sh.widgets, g_strdup(id), sw);
    g_signal_connect(sw, "notify::active", G_CALLBACK(on_toggle), NULL);
    control_row(label, help, sw);
}

static void show_valid(GtkWidget *entry, bool valid)
{
    if (valid)
        gtk_widget_remove_css_class(entry, "error");
    else
        gtk_widget_add_css_class(entry, "error");
}

static void on_entry(GtkEditable *e, gpointer data)
{
    if (!sh.building)
        show_valid(GTK_WIDGET(e), emit(BBSHELL_TEXT, get_id(e), 0, gtk_editable_get_text(e)));
}

void bbshell_page_entry(const char *id, const char *label, const char *help, const char *placeholder, const char *text,
                        bool valid)
{
    GtkWidget *e = gtk_entry_new();
    gtk_editable_set_width_chars(GTK_EDITABLE(e), 30);
    if (placeholder)
        gtk_entry_set_placeholder_text(GTK_ENTRY(e), placeholder);
    gtk_editable_set_text(GTK_EDITABLE(e), text ? text : "");
    show_valid(e, valid);
    set_id(e, id);
    g_hash_table_replace(sh.widgets, g_strdup(id), e);
    g_signal_connect(e, "changed", G_CALLBACK(on_entry), NULL);
    control_row(label, help, e);
}

static void on_color(GObject *b, GParamSpec *pspec, gpointer data)
{
    if (sh.building)
        return;
    const GdkRGBA *c = gtk_color_dialog_button_get_rgba(GTK_COLOR_DIALOG_BUTTON(b));
    char hex[8];
    snprintf(hex, sizeof hex, "#%02X%02X%02X", (int)(c->red * 255 + 0.5), (int)(c->green * 255 + 0.5),
             (int)(c->blue * 255 + 0.5));
    emit(BBSHELL_COLOR, get_id(b), 0, hex);
}

void bbshell_page_color(const char *id, const char *label, const char *help, const char *hex)
{
    GtkColorDialog *dialog = gtk_color_dialog_new();
    gtk_color_dialog_set_with_alpha(dialog, false);
    GtkWidget *b = gtk_color_dialog_button_new(dialog);
    GdkRGBA c = {0, 0, 1, 1};
    if (hex)
        gdk_rgba_parse(&c, hex);
    gtk_color_dialog_button_set_rgba(GTK_COLOR_DIALOG_BUTTON(b), &c);
    set_id(b, id);
    g_hash_table_replace(sh.widgets, g_strdup(id), b);
    g_signal_connect(b, "notify::rgba", G_CALLBACK(on_color), NULL);
    control_row(label, help, b);
}

void bbshell_page_item(const char *id, const char *title, const char *subtitle, const char *button_label)
{
    if (!sh.section)
        bbshell_page_section(NULL, NULL);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_set_margin_start(box, 12);
    gtk_widget_set_margin_end(box, 12);
    gtk_widget_set_margin_top(box, 6);
    gtk_widget_set_margin_bottom(box, 6);
    GtkWidget *names = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    GtkWidget *t = gtk_label_new(title);
    gtk_label_set_xalign(GTK_LABEL(t), 0);
    gtk_label_set_wrap(GTK_LABEL(t), true);
    gtk_box_append(GTK_BOX(names), t);
    if (subtitle && *subtitle) {
        GtkWidget *s = dim_label(subtitle);
        gtk_widget_add_css_class(s, "caption");
        /* Not squeezed to a word a line by a row's buttons. */
        gtk_label_set_width_chars(GTK_LABEL(s), 28);
        gtk_box_append(GTK_BOX(names), s);
    }
    gtk_widget_set_hexpand(names, true);
    gtk_box_append(GTK_BOX(box), names);
    if (button_label)
        gtk_box_append(GTK_BOX(box), button(id, button_label));
    sh.item_box = box;
    GtkWidget *row = gtk_list_box_row_new();
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), box);
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), false);
    gtk_list_box_append(GTK_LIST_BOX(sh.section), row);
}

static void style_button(GtkWidget *b, int style, bool sensitive, const char *tooltip)
{
    if (style == 1)
        gtk_widget_add_css_class(b, "suggested-action");
    else if (style == 2)
        gtk_widget_add_css_class(b, "destructive-action");
    gtk_widget_set_sensitive(b, sensitive);
    if (tooltip && *tooltip)
        gtk_widget_set_tooltip_text(b, tooltip);
}

void bbshell_page_item_button(const char *id, const char *label, int style, bool sensitive, const char *tooltip)
{
    if (!sh.item_box)
        return;
    GtkWidget *b = button(id, label);
    style_button(b, style, sensitive, tooltip);
    gtk_box_append(GTK_BOX(sh.item_box), b);
}

void bbshell_page_item_switch(const char *id, bool on, const char *tooltip)
{
    if (!sh.item_box)
        return;
    GtkWidget *sw = gtk_switch_new();
    gtk_switch_set_active(GTK_SWITCH(sw), on);
    gtk_widget_set_valign(sw, GTK_ALIGN_CENTER);
    if (tooltip && *tooltip)
        gtk_widget_set_tooltip_text(sw, tooltip);
    set_id(sw, id);
    g_hash_table_replace(sh.widgets, g_strdup(id), sw);
    g_signal_connect(sw, "notify::active", G_CALLBACK(on_toggle), NULL);
    gtk_box_append(GTK_BOX(sh.item_box), sw);
}

void bbshell_page_item_png(const uint8_t *png, size_t length, int width)
{
    if (!sh.item_box)
        return;
    GtkWidget *img = NULL;
    if (png && length) {
        GBytes *bytes = g_bytes_new(png, length);
        GdkTexture *t = gdk_texture_new_from_bytes(bytes, NULL);
        g_bytes_unref(bytes);
        if (t) {
            img = gtk_picture_new_for_paintable(GDK_PAINTABLE(t));
            gtk_picture_set_content_fit(GTK_PICTURE(img), GTK_CONTENT_FIT_CONTAIN);
            g_object_unref(t);
        }
    }
    if (!img) {
        img = gtk_image_new_from_icon_name("image-missing-symbolic");
        gtk_image_set_pixel_size(GTK_IMAGE(img), 32);
    }
    gtk_widget_set_size_request(img, width, width * 3 / 4);
    gtk_widget_set_valign(img, GTK_ALIGN_CENTER);
    gtk_box_prepend(GTK_BOX(sh.item_box), img);
}

/* ---- A sidebar row's menu ---- */

static void menu_chosen(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)parameter, (void)data;
    guint i = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(action), "bb-index"));
    if (sh.menu_ids && i < sh.menu_ids->len)
        emit(BBSHELL_MENU, g_ptr_array_index(sh.menu_ids, i), 0, NULL);
}

void bbshell_menu_begin(void)
{
    if (sh.menu_model)
        g_object_unref(sh.menu_model);
    if (sh.menu_section)
        g_object_unref(sh.menu_section);
    sh.menu_model = g_menu_new();
    sh.menu_section = g_menu_new();
    g_menu_append_section(sh.menu_model, NULL, G_MENU_MODEL(sh.menu_section));
    if (sh.menu_ids)
        g_ptr_array_unref(sh.menu_ids);
    sh.menu_ids = g_ptr_array_new_with_free_func(g_free);
    if (sh.menu_actions)
        g_object_unref(sh.menu_actions);
    sh.menu_actions = g_simple_action_group_new();
}

void bbshell_menu_item(const char *id, const char *label, bool enabled)
{
    char name[24];
    snprintf(name, sizeof name, "i%u", sh.menu_ids->len);
    GSimpleAction *a = g_simple_action_new(name, NULL);
    g_object_set_data(G_OBJECT(a), "bb-index", GUINT_TO_POINTER(sh.menu_ids->len));
    g_simple_action_set_enabled(a, enabled);
    g_signal_connect(a, "activate", G_CALLBACK(menu_chosen), NULL);
    g_action_map_add_action(G_ACTION_MAP(sh.menu_actions), G_ACTION(a));
    g_object_unref(a);
    g_ptr_array_add(sh.menu_ids, g_strdup(id));
    char *detailed = g_strconcat("ctx.", name, NULL);
    g_menu_append(sh.menu_section, label, detailed);
    g_free(detailed);
}

void bbshell_menu_section(void)
{
    g_object_unref(sh.menu_section);
    sh.menu_section = g_menu_new();
    g_menu_append_section(sh.menu_model, NULL, G_MENU_MODEL(sh.menu_section));
}

void bbshell_menu_end(void)
{
    /* Over the sidebar, which outlives its rows, where the click was. */
    if (!sh.menu) {
        /* Not on the list itself, whose remove_all would take it for a row. */
        sh.menu = gtk_popover_menu_new_from_model(NULL);
        gtk_widget_set_parent(sh.menu, sh.side);
        gtk_popover_set_has_arrow(GTK_POPOVER(sh.menu), false);
        gtk_widget_set_halign(sh.menu, GTK_ALIGN_START);
    }
    gtk_widget_insert_action_group(sh.menu, "ctx", G_ACTION_GROUP(sh.menu_actions));
    gtk_popover_menu_set_menu_model(GTK_POPOVER_MENU(sh.menu), G_MENU_MODEL(sh.menu_model));
    graphene_point_t p = GRAPHENE_POINT_INIT((float)sh.menu_x, (float)sh.menu_y), q = p;
    if (!gtk_widget_compute_point(sh.sidebar, sh.side, &p, &q))
        q = p;
    GdkRectangle at = {(int)q.x, (int)q.y, 1, 1};
    gtk_popover_set_pointing_to(GTK_POPOVER(sh.menu), &at);
    /* A popup that hides itself grabs the pointer, which wants the click
     * that asked for it: a test's has none, and stays until chosen from. */
    gtk_popover_set_autohide(GTK_POPOVER(sh.menu), !sh.menu_test);
    sh.menu_test = false;
    gtk_popover_popup(GTK_POPOVER(sh.menu));
}

static void on_sidebar_press(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    (void)n, (void)data;
    GtkListBoxRow *row = gtk_list_box_get_row_at_y(GTK_LIST_BOX(sh.sidebar), (int)y);
    if (!row || !get_id(row))
        return;
    gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_CLAIMED);
    sh.menu_x = x;
    sh.menu_y = y;
    emit(BBSHELL_CONTEXT, get_id(row), 0, NULL);
}

/* ---- Asking first; one file ---- */

static void confirm_answered(GObject *source, GAsyncResult *result, gpointer data)
{
    (void)data;
    GError *e = NULL;
    int i = gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(source), result, &e);
    char *id = sh.confirm_id;
    sh.confirm_id = NULL;
    g_clear_object(&sh.confirm);
    if (i == 1 && id)
        emit(BBSHELL_CONFIRMED, id, 0, NULL);
    g_clear_error(&e);
    g_free(id);
}

void bbshell_confirm(const char *id, const char *heading, const char *body, const char *accept)
{
    if (sh.confirm)
        g_cancellable_cancel(sh.confirm);
    GtkAlertDialog *d = gtk_alert_dialog_new("%s", heading);
    if (body && *body)
        gtk_alert_dialog_set_detail(d, body);
    const char *buttons[] = {"Cancel", accept, NULL};
    gtk_alert_dialog_set_buttons(d, buttons);
    gtk_alert_dialog_set_cancel_button(d, 0);
    gtk_alert_dialog_set_default_button(d, 0);
    g_free(sh.confirm_id);
    sh.confirm_id = g_strdup(id);
    sh.confirm = g_cancellable_new();
    gtk_alert_dialog_choose(d, GTK_WINDOW(sh.win), sh.confirm, confirm_answered, NULL);
    g_object_unref(d);
}

bool bbshell_test_confirm(void)
{
    if (!sh.confirm_id)
        return false;
    char *id = g_strdup(sh.confirm_id);
    g_cancellable_cancel(sh.confirm); /* the dialog goes; its answer is the cancel's */
    g_free(sh.confirm_id);
    sh.confirm_id = NULL;
    emit(BBSHELL_CONFIRMED, id, 0, NULL);
    g_free(id);
    return true;
}

static void file_chosen(GObject *source, GAsyncResult *result, gpointer data)
{
    GFile *f = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source), result, NULL);
    g_object_unref(source);
    if (f) {
        char *p = g_file_get_path(f);
        if (p)
            emit(BBSHELL_FILE, data, 0, p);
        g_free(p);
        g_object_unref(f);
    }
    g_free(data);
}

void bbshell_choose_file(const char *id, const char *title, const char *accept)
{
    GtkFileDialog *d = gtk_file_dialog_new();
    gtk_file_dialog_set_title(d, title);
    gtk_file_dialog_set_accept_label(d, accept);
    gtk_file_dialog_open(d, GTK_WINDOW(sh.win), NULL, file_chosen, g_strdup(id));
}

/* ---- The window shown and hidden ---- */

void bbshell_show_window(void)
{
    if (!sh.win)
        return;
    char *token = bbshell_activation_token();
    if (token)
        gtk_window_set_startup_id(GTK_WINDOW(sh.win), token);
    g_free(token);
    gtk_window_present(GTK_WINDOW(sh.win));
}

void bbshell_set_hide_on_close(bool hide) { sh.hide_on_close = hide; }

bool bbshell_window_visible(void) { return sh.win && gtk_widget_get_visible(sh.win); }

/* ---- The status bar ---- */

void bbshell_say(const char *text)
{
    emit(BBSHELL_SAY, NULL, 0, text);
}

bool bbshell_tray_emit(int index, const char *id)
{
    return emit(BBSHELL_TRAY, id, index, NULL);
}

void bbshell_status(const char *text, bool busy, bool clear)
{
    bool any = (text && *text) || busy;
    gtk_widget_set_visible(sh.status_bar, any);
    gtk_label_set_text(GTK_LABEL(sh.status_label), text ? text : "");
    gtk_widget_set_visible(sh.status_spinner, busy);
    gtk_spinner_set_spinning(GTK_SPINNER(sh.status_spinner), busy);
    gtk_widget_set_visible(sh.status_clear, clear);
}

/* ---- For the tests ---- */

bool bbshell_test_choose(const char *id, int index)
{
    GtkWidget *w = g_hash_table_lookup(sh.widgets, id);
    if (!w || !GTK_IS_DROP_DOWN(w))
        return false;
    gtk_drop_down_set_selected(GTK_DROP_DOWN(w), (guint)index);
    return true;
}

bool bbshell_test_toggle(const char *id, bool on)
{
    GtkWidget *w = g_hash_table_lookup(sh.widgets, id);
    if (!w || !GTK_IS_SWITCH(w))
        return false;
    gtk_switch_set_active(GTK_SWITCH(w), on);
    return true;
}

bool bbshell_test_entry(const char *id, const char *text)
{
    GtkWidget *w = g_hash_table_lookup(sh.widgets, id);
    if (!w || !GTK_IS_EDITABLE(w))
        return false;
    gtk_editable_set_text(GTK_EDITABLE(w), text);
    return true;
}

bool bbshell_test_click(const char *id)
{
    GtkWidget *w = g_hash_table_lookup(sh.widgets, id);
    if (!w || !GTK_IS_BUTTON(w) || !gtk_widget_is_sensitive(w))
        return false;
    g_signal_emit_by_name(w, "clicked");
    return true;
}

bool bbshell_test_select(const char *id)
{
    GtkWidget *row = g_hash_table_lookup(sh.rows, id);
    if (!row)
        return false;
    gtk_list_box_select_row(GTK_LIST_BOX(sh.sidebar), GTK_LIST_BOX_ROW(row));
    return true;
}

bool bbshell_test_context(const char *id)
{
    GtkWidget *row = g_hash_table_lookup(sh.rows, id);
    graphene_rect_t b;
    if (!row || !gtk_widget_compute_bounds(row, sh.sidebar, &b))
        return false;
    sh.menu_x = b.origin.x + 40;
    sh.menu_y = b.origin.y + b.size.height / 2;
    sh.menu_test = true;
    emit(BBSHELL_CONTEXT, id, 0, NULL);
    sh.menu_test = false;
    return true;
}

bool bbshell_test_menu(const char *id)
{
    if (!sh.menu || !gtk_widget_get_visible(sh.menu) || !sh.menu_ids)
        return false;
    for (guint i = 0; i < sh.menu_ids->len; i++) {
        if (strcmp(g_ptr_array_index(sh.menu_ids, i), id))
            continue;
        char name[16];
        snprintf(name, sizeof name, "i%u", i);
        GAction *a = g_action_map_lookup_action(G_ACTION_MAP(sh.menu_actions), name);
        if (!a || !g_action_get_enabled(a))
            return false;
        gtk_popover_popdown(GTK_POPOVER(sh.menu));
        g_action_activate(a, NULL);
        return true;
    }
    return false;
}

bool bbshell_test_search(const char *text)
{
    gtk_editable_set_text(GTK_EDITABLE(sh.search), text);
    return true;
}

bool bbshell_snap(const char *path)
{
    GtkWidget *w = sh.win;
    int width = gtk_widget_get_width(w), height = gtk_widget_get_height(w);
    if (width <= 0 || height <= 0)
        return false;
    GdkPaintable *paintable = gtk_widget_paintable_new(w);
    GtkSnapshot *snapshot = gtk_snapshot_new();
    gdk_paintable_snapshot(paintable, snapshot, width, height);
    GskRenderNode *node = gtk_snapshot_free_to_node(snapshot);
    GskRenderer *renderer = gtk_native_get_renderer(GTK_NATIVE(w));
    bool ok = false;
    if (node && renderer) {
        GdkTexture *t = gsk_renderer_render_texture(renderer, node, NULL);
        ok = gdk_texture_save_to_png(t, path);
        g_object_unref(t);
    }
    if (node)
        gsk_render_node_unref(node);
    g_object_unref(paintable);
    return ok;
}

/* ---- The window ---- */

static gboolean on_close(GtkWindow *w, gpointer data)
{
    /* With the tray icon there, the shell stays in it (as macOS's status
     * item keeps it); Quit, there or in the menu, ends it. */
    if (sh.hide_on_close)
        gtk_widget_set_visible(GTK_WIDGET(w), false);
    else
        sh.done = true;
    return true; /* bbshell_run destroys it */
}

static void shortcut(GtkEventController *c, const char *keys, const char *action)
{
    gtk_shortcut_controller_add_shortcut(GTK_SHORTCUT_CONTROLLER(c),
                                         gtk_shortcut_new(gtk_shortcut_trigger_parse_string(keys),
                                                          gtk_named_action_new(action)));
}

/* Ctrl+Shift+O, Get Software: once a press.  A shortcut fires again at
 * every key repeat, and the shell kept the focus (or the new window took
 * it and opened more): a window at each repeat.  gtkweb.c's latch, shared
 * with the Get Software windows, lets one through a press. */
static gboolean on_web_key(GtkEventControllerKey *c, guint keyval, guint keycode, GdkModifierType state, gpointer data)
{
    GdkModifierType mods = state & (GDK_CONTROL_MASK | GDK_SHIFT_MASK | GDK_ALT_MASK | GDK_SUPER_MASK);
    if ((keyval != GDK_KEY_O && keyval != GDK_KEY_o) || mods != (GDK_CONTROL_MASK | GDK_SHIFT_MASK))
        return false;
    if (bbweb_new_window_key(keyval, state, gtk_event_controller_get_current_event_time(GTK_EVENT_CONTROLLER(c)), true))
        emit(BBSHELL_ACTION, "web", 0, NULL);
    return true;
}

static void on_web_key_up(GtkEventControllerKey *c, guint keyval, guint keycode, GdkModifierType state, gpointer data)
{
    bbweb_new_window_key(keyval, state, gtk_event_controller_get_current_event_time(GTK_EVENT_CONTROLLER(c)), false);
}

/* Make Save Point and Restore Save Point, Super-Alt-Ctrl-S and -R (as the
 * windowed run keeps them, gtkhost.c's savepoint_key, and as macOS's run
 * owns them): the shell's own, forwarded to the shown running program.  A
 * held key must act once, not make save point after save point, so the
 * press acts and the release clears it, the keyval tracked as gtkhost.c
 * does with the ADB code. */
static guint host_key_held;

static gboolean on_host_key(GtkEventControllerKey *c, guint keyval, guint keycode, GdkModifierType state, gpointer data)
{
    GdkModifierType need = GDK_CONTROL_MASK | GDK_ALT_MASK | GDK_SUPER_MASK;
    if ((state & (need | GDK_SHIFT_MASK)) != need)
        return false;
    const char *action = keyval == GDK_KEY_s || keyval == GDK_KEY_S ? "savepoint"
                       : keyval == GDK_KEY_r || keyval == GDK_KEY_R ? "restore" : NULL;
    if (!action)
        return false;
    if (host_key_held != keyval) {
        host_key_held = keyval;
        emit(BBSHELL_ACTION, action, 0, NULL);
    }
    return true;
}

static void on_host_key_up(GtkEventControllerKey *c, guint keyval, guint keycode, GdkModifierType state, gpointer data)
{
    if (host_key_held && keyval == host_key_held)
        host_key_held = 0;
}

static void menu_item(GMenu *menu, const char *label, const char *action, const char *accel)
{
    GMenuItem *item = g_menu_item_new(label, action);
    if (accel)
        g_menu_item_set_attribute(item, "accel", "s", accel);
    g_menu_append_item(menu, item);
    g_object_unref(item);
}

static void on_clear(GtkButton *b, gpointer data)
{
    emit(BBSHELL_BUTTON, "clear", 0, NULL);
}

bool bbshell_open(const char *title, const char *app_id, bbshell_handler handler)
{
    if (app_id && *app_id)
        g_set_prgname(app_id);
    if (!gtk_init_check())
        return false;
    g_set_application_name(title);
    sh.handler = handler;
    sh.widgets = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    sh.rows = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    sh.monitors = g_ptr_array_new_with_free_func(g_object_unref);

    GtkCssProvider *css = gtk_css_provider_new();
    gtk_css_provider_load_from_string(css, "window.bb-shell:drop(active) { box-shadow: inset 0 0 0 3px @theme_selected_bg_color; }"
                                           ".bb-badge { color: #2ec27e; font-size: smaller; }"
                                           ".bb-statusbar { padding: 6px 10px; }");
    gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(css),
                                               GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);

    sh.win = gtk_window_new();
    gtk_widget_add_css_class(sh.win, "bb-shell");
    gtk_window_set_title(GTK_WINDOW(sh.win), title);
    /* The icon its desktop entry names: the app ID's where `bluebox
     * install --shell` put one, else the packages' bluebox (an X11 dock
     * shows the window's own icon, _NET_WM_ICON, when it matches no entry). */
    GtkIconTheme *theme = gtk_icon_theme_get_for_display(gdk_display_get_default());
    const char *icon = app_id && *app_id && gtk_icon_theme_has_icon(theme, app_id) ? app_id : "bluebox";
    gtk_window_set_default_icon_name(icon);
    gtk_window_set_icon_name(GTK_WINDOW(sh.win), icon);
    gtk_window_set_default_size(GTK_WINDOW(sh.win), 960, 640);
    g_signal_connect(sh.win, "close-request", G_CALLBACK(on_close), NULL);

    /* The menu's actions and their keys. */
    static const GActionEntry entries[] = {
        {"import", on_action, NULL, NULL, NULL, {0}},  {"refresh", on_action, NULL, NULL, NULL, {0}},
        {"launch", on_action, NULL, NULL, NULL, {0}},  {"quit", on_action, NULL, NULL, NULL, {0}},
        {"search", on_action, NULL, NULL, NULL, {0}},  {"browser", on_action, NULL, NULL, NULL, {0}},
        {"fonts", on_action, NULL, NULL, NULL, {0}},
        {"snapshots", on_action, NULL, NULL, NULL, {0}},
        {"web", on_action, NULL, NULL, NULL, {0}},
    };
    sh.actions = g_simple_action_group_new();
    g_action_map_add_action_entries(G_ACTION_MAP(sh.actions), entries, G_N_ELEMENTS(entries), NULL);
    gtk_widget_insert_action_group(sh.win, "win", G_ACTION_GROUP(sh.actions));
    GtkEventController *keys = gtk_shortcut_controller_new();
    gtk_shortcut_controller_set_scope(GTK_SHORTCUT_CONTROLLER(keys), GTK_SHORTCUT_SCOPE_GLOBAL);
    shortcut(keys, "<Control>o", "win.import");
    shortcut(keys, "<Control>r", "win.refresh");
    shortcut(keys, "<Control>Return", "win.launch");
    shortcut(keys, "<Control>q", "win.quit");
    shortcut(keys, "<Control>f", "win.search");
    shortcut(keys, "<Control>n", "win.browser");
    gtk_widget_add_controller(sh.win, keys);
    GtkEventController *web_keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(web_keys, GTK_PHASE_CAPTURE);
    g_signal_connect(web_keys, "key-pressed", G_CALLBACK(on_web_key), NULL);
    g_signal_connect(web_keys, "key-released", G_CALLBACK(on_web_key_up), NULL);
    gtk_widget_add_controller(sh.win, web_keys);
    /* Make and Restore Save Point: Super-Alt-Ctrl-S and -R, forwarded to
     * the shown running program (the run makes or goes back to the save
     * point), as macOS's run owns these keys. */
    GtkEventController *host_keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(host_keys, GTK_PHASE_CAPTURE);
    g_signal_connect(host_keys, "key-pressed", G_CALLBACK(on_host_key), NULL);
    g_signal_connect(host_keys, "key-released", G_CALLBACK(on_host_key_up), NULL);
    gtk_widget_add_controller(sh.win, host_keys);


    GtkWidget *bar = gtk_header_bar_new();
    GtkWidget *import = gtk_button_new_with_label("Import…");
    gtk_actionable_set_action_name(GTK_ACTIONABLE(import), "win.import");
    gtk_widget_set_tooltip_text(import, "Import archives, disk images or MacBinary files into the library");
    gtk_header_bar_pack_start(GTK_HEADER_BAR(bar), import);
    GMenu *menu = g_menu_new(), *first = g_menu_new(), *last = g_menu_new();
    menu_item(first, "Import…", "win.import", "<Control>o");
    menu_item(first, "Refresh Library", "win.refresh", "<Control>r");
    menu_item(first, "Launch", "win.launch", "<Control>Return");
    menu_item(first, "Search Applications", "win.search", "<Control>f");
    menu_item(first, "New Browser Window", "win.browser", "<Control>n");
    menu_item(first, "Get Software…", "win.web", "<Control><Shift>o");
    GMenu *more = g_menu_new();
    menu_item(more, "Import Fonts from Disk Image…", "win.fonts", NULL);
    menu_item(more, "Hibernated Snapshots", "win.snapshots", NULL);
    menu_item(last, "Quit", "win.quit", "<Control>q");
    g_menu_append_section(menu, NULL, G_MENU_MODEL(first));
    g_menu_append_section(menu, NULL, G_MENU_MODEL(more));
    g_menu_append_section(menu, NULL, G_MENU_MODEL(last));
    g_object_unref(more);
    GtkWidget *menu_button = gtk_menu_button_new();
    gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(menu_button), "open-menu-symbolic");
    gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(menu_button), G_MENU_MODEL(menu));
    gtk_widget_set_tooltip_text(menu_button, "Menu");
    g_object_unref(first);
    g_object_unref(last);
    g_object_unref(menu);
    gtk_header_bar_pack_end(GTK_HEADER_BAR(bar), menu_button);
    GtkWidget *refresh = gtk_button_new_from_icon_name("view-refresh-symbolic");
    gtk_actionable_set_action_name(GTK_ACTIONABLE(refresh), "win.refresh");
    gtk_widget_set_tooltip_text(refresh, "Look for changes in the library");
    gtk_header_bar_pack_end(GTK_HEADER_BAR(bar), refresh);
    gtk_window_set_titlebar(GTK_WINDOW(sh.win), bar);

    /* The sidebar. */
    GtkWidget *side = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    sh.search = gtk_search_entry_new();
    g_object_set(sh.search, "placeholder-text", "Search applications", NULL);
    gtk_widget_set_margin_start(sh.search, 6);
    gtk_widget_set_margin_end(sh.search, 6);
    gtk_widget_set_margin_top(sh.search, 6);
    gtk_widget_set_margin_bottom(sh.search, 6);
    g_signal_connect(sh.search, "search-changed", G_CALLBACK(on_search), NULL);
    gtk_box_append(GTK_BOX(side), sh.search);
    sh.side = side;
    sh.sidebar = gtk_list_box_new();
    gtk_widget_add_css_class(sh.sidebar, "navigation-sidebar");
    gtk_list_box_set_activate_on_single_click(GTK_LIST_BOX(sh.sidebar), false);
    g_signal_connect(sh.sidebar, "row-selected", G_CALLBACK(on_row_selected), NULL);
    g_signal_connect(sh.sidebar, "row-activated", G_CALLBACK(on_row_activated), NULL);
    GtkGesture *context = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(context), GDK_BUTTON_SECONDARY);
    g_signal_connect(context, "pressed", G_CALLBACK(on_sidebar_press), NULL);
    gtk_widget_add_controller(sh.sidebar, GTK_EVENT_CONTROLLER(context));
    GtkWidget *side_scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(side_scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(side_scroll), sh.sidebar);
    gtk_widget_set_vexpand(side_scroll, true);
    gtk_box_append(GTK_BOX(side), side_scroll);

    /* The page and the status bar. */
    GtkWidget *main_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    sh.page_scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sh.page_scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand(sh.page_scroll, true);
    gtk_box_append(GTK_BOX(main_box), sh.page_scroll);
    sh.status_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_add_css_class(sh.status_bar, "bb-statusbar");
    sh.status_spinner = gtk_spinner_new();
    sh.status_label = gtk_label_new(NULL);
    gtk_label_set_xalign(GTK_LABEL(sh.status_label), 0);
    gtk_label_set_wrap(GTK_LABEL(sh.status_label), true);
    gtk_label_set_lines(GTK_LABEL(sh.status_label), 2);
    gtk_label_set_ellipsize(GTK_LABEL(sh.status_label), PANGO_ELLIPSIZE_END);
    gtk_widget_set_hexpand(sh.status_label, true);
    sh.status_clear = gtk_button_new_from_icon_name("window-close-symbolic");
    gtk_widget_add_css_class(sh.status_clear, "flat");
    gtk_widget_set_tooltip_text(sh.status_clear, "Close");
    gtk_accessible_update_property(GTK_ACCESSIBLE(sh.status_clear), GTK_ACCESSIBLE_PROPERTY_LABEL, "Close", -1);
    g_signal_connect(sh.status_clear, "clicked", G_CALLBACK(on_clear), NULL);
    gtk_box_append(GTK_BOX(sh.status_bar), sh.status_spinner);
    gtk_box_append(GTK_BOX(sh.status_bar), sh.status_label);
    gtk_box_append(GTK_BOX(sh.status_bar), sh.status_clear);
    gtk_box_append(GTK_BOX(main_box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    gtk_box_append(GTK_BOX(main_box), sh.status_bar);
    gtk_widget_set_visible(sh.status_bar, false);

    GtkWidget *paned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_paned_set_start_child(GTK_PANED(paned), side);
    gtk_paned_set_end_child(GTK_PANED(paned), main_box);
    gtk_paned_set_shrink_start_child(GTK_PANED(paned), false);
    gtk_paned_set_resize_start_child(GTK_PANED(paned), false);
    gtk_paned_set_position(GTK_PANED(paned), 270);
    gtk_window_set_child(GTK_WINDOW(sh.win), paned);

    GtkDropTarget *drop = gtk_drop_target_new(GDK_TYPE_FILE_LIST, GDK_ACTION_COPY);
    g_signal_connect(drop, "drop", G_CALLBACK(on_drop), NULL);
    gtk_widget_add_controller(sh.win, GTK_EVENT_CONTROLLER(drop));
    return true;
}

void bbshell_run(void)
{
    gtk_window_present(GTK_WINDOW(sh.win));
    while (!sh.done)
        g_main_context_iteration(NULL, true);
    if (sh.menu)
        gtk_widget_unparent(sh.menu);
    sh.menu = NULL;
    gtk_window_destroy(GTK_WINDOW(sh.win));
    sh.win = NULL;
    while (g_main_context_pending(NULL))
        g_main_context_iteration(NULL, false);
}

void bbshell_quit(void)
{
    sh.done = true;
    g_main_context_wakeup(NULL);
}

#else

#include "gtkshell.h"

bool bbshell_open(const char *title, const char *app_id, bbshell_handler handler)
{
    (void)title, (void)app_id, (void)handler;
    return false;
}

#endif
