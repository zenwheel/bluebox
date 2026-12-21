/*
 * The Blue Box Browser's windows on Linux (gtkbrowser.h): panes in tabs,
 * each a sidebar of places beside a toolbar, a path bar, the folder in one
 * of three views and a status bar.  The views share one list of items
 * (BbItem, a GObject each): the icon view draws it as cells on a GtkFixed,
 * each where the Swift side places it (IconGrid: where it was dragged, or
 * the grid's next free place), with its own selection by click, rubber band
 * and arrow keys; GtkColumnView as a list sorted by any column, over a
 * GtkTreeListModel so its folders open in place; the column view is a row
 * of GtkListViews, a folder each.  Every cell takes a right-click (the context menu), starts a
 * drag of the selection (text/uri-list: the files, with their sidecars) and,
 * a folder's, takes drops; so do the views' backgrounds (into the folder
 * shown) and the sidebar's places.  What is shown, and what each action
 * does, is the Swift side's (BrowserGTK.swift).
 */
#ifdef __linux__

#include "gtkbrowser.h"
#include "gtkweb.h"
#include "forks.h"

#include <gtk/gtk.h>
#include <glib/gstdio.h>
#ifdef GDK_WINDOWING_X11
#include <gdk/x11/gdkx.h>
#endif
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <math.h>
#include <sys/stat.h>

/* ---- An item ---- */

#define BB_TYPE_ITEM (bb_item_get_type())
G_DECLARE_FINAL_TYPE(BbItem, bb_item, BB, ITEM, GObject)
struct _BbItem {
    GObject parent;
    char *path, *name, *kind, *size_text, *date_text, *icon_name, *sort_key;
    gint64 size, modified;
    bool folder, alias;
    int label;
    GIcon *gicon;        /* the desktop's icon for a host file, read when first drawn */
    GtkWidget *cell[3];  /* where it is drawn in the icons, list and columns views */
};
G_DEFINE_FINAL_TYPE(BbItem, bb_item, G_TYPE_OBJECT)

static guint icon_changed_signal;

static void bb_item_finalize(GObject *o)
{
    BbItem *it = BB_ITEM(o);
    g_free(it->path);
    g_free(it->name);
    g_free(it->kind);
    g_free(it->size_text);
    g_free(it->date_text);
    g_free(it->icon_name);
    g_free(it->sort_key);
    g_clear_object(&it->gicon);
    G_OBJECT_CLASS(bb_item_parent_class)->finalize(o);
}

static void bb_item_class_init(BbItemClass *klass)
{
    G_OBJECT_CLASS(klass)->finalize = bb_item_finalize;
    icon_changed_signal = g_signal_new("icon-changed", BB_TYPE_ITEM, G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                                       G_TYPE_NONE, 0);
}

static void bb_item_init(BbItem *self) { (void)self; }

static BbItem *item_new(const bbbrowser_item *i)
{
    BbItem *it = g_object_new(BB_TYPE_ITEM, NULL);
    it->path = g_strdup(i->path);
    it->name = g_strdup(i->name ? i->name : "");
    it->kind = g_strdup(i->kind ? i->kind : "");
    it->size_text = g_strdup(i->size_text ? i->size_text : "");
    it->date_text = g_strdup(i->date_text ? i->date_text : "");
    it->icon_name = g_strdup(i->icon_name);
    it->sort_key = g_utf8_collate_key_for_filename(it->name, -1);
    it->size = i->size;
    it->modified = i->modified;
    it->folder = i->folder;
    it->alias = i->alias;
    it->label = i->label;
    return it;
}

/* ---- Windows and panes ---- */

typedef struct pane pane;

/* A folder's items as a view shows them: the view's own (column -1), or a
 * column of the column view.  A preview column has no store. */
typedef struct {
    GListStore *store;
    GtkSelectionModel *sel;
    GtkWidget *widget;   /* what goes in the row of columns */
    GtkWidget *view;     /* its GtkListView */
    GHashTable *by_path; /* path -> BbItem (the store holds them) */
} bb_list;

typedef struct {
    GtkWidget *win, *notebook, *title;
    int panes;
} bb_window;

/* What a cell's controllers and a factory need to know. */
typedef struct {
    pane *p;
    int column; /* -1 the view's */
    int view;   /* 0 icons, 1 list, 2 columns */
} cell_ctx;

struct pane {
    int id;
    bb_window *w;
    GtkWidget *root;
    GtkWidget *tab_label;
    GtkWidget *sidebar;
    GHashTable *rows;
    GtkWidget *back, *forward, *view_buttons[3], *search;
    GtkWidget *path_box;
    GtkWidget *stack;
    GtkWidget *list, *columns_box, *columns_scroll;
    bb_list main;
    GtkSelectionModel *list_sel; /* the list view's, over its sorted model */
    GPtrArray *columns;          /* bb_list *, the column view's */
    GtkWidget *status;
    GFileMonitor *monitor;
    char *location, *title;
    int mode;
    int building;
    int adding;                  /* the column items_begin named (-1 the view's) */
    GPtrArray *added;
    GtkWidget *menu_widget;
    double menu_x, menu_y;
    guint32 cell_click_time;
    GtkWidget *rename_popover, *rename_entry;
    char *rename_path;
    bool rename_done;
    /* The list's tree: the folder's items, and those of its folders opened
     * in place (kids: path -> BbItem, owned; monitors: their folders). */
    GtkTreeListModel *tree;
    GListStore *filling;          /* the children BBB_EXPAND is filling */
    GHashTable *kids, *kid_monitors;
    /* The icon view: cells on canvas (icon_cells: path -> cell), the
     * rubber band drawn on band. */
    GtkWidget *icons_scroll, *canvas, *band;
    GHashTable *icon_cells;
    bool icons_dirty;
    int icons_width;
    guint icons_layout_source;
    guint icon_anchor;
    int icon_click_pending;       /* a selected icon clicked: alone selected on release, unless dragged */
    bool banding;
    double band_x0, band_y0, band_x1, band_y1;
    GtkBitset *band_before;
    double drag_x, drag_y;        /* where an icon drag began, in the canvas */
    bool drag_inside;             /* a drag is over the pane (spring-loading) */
    bool test_drag;               /* ... as a test says, no button held */
};

static struct {
    bbbrowser_handler handler;
    GHashTable *panes;   /* id -> pane */
    GHashTable *infos;   /* id -> info window */
    GHashTable *icons;   /* path -> bb_icon */
    pane *drag_pane;     /* the pane whose icon view a drag began in, */
    char *drag_folder;   /* showing this folder */
    char *drag_paths;    /* the dragged items' own paths (a drop in our own
                          * browser moves these, not the MacBinary copies) */
    char *drag_tmp;      /* a temp folder holding the drag's MacBinary files,
                          * kept until the next drag so a drop can read them */
    GtkWidget *preview, *preview_box;
    int preview_pane;
    int next_id;
    int windows;
    bool ready, done;
    /* The context menu being built. */
    GMenu *menu, *section, *submenu, *sub_section;
    char *submenu_label;
} br;

typedef struct {
    GdkTexture *large, *small;
} bb_icon;

static bool emit(int event, int pane_id, const char *id, int index, const char *text)
{
    return br.handler ? br.handler(event, pane_id, id, index, text) : true;
}

static pane *pane_of(int id) { return br.panes ? g_hash_table_lookup(br.panes, GINT_TO_POINTER(id)) : NULL; }

static pane *current_pane(bb_window *w)
{
    int n = gtk_notebook_get_current_page(GTK_NOTEBOOK(w->notebook));
    GtkWidget *page = n >= 0 ? gtk_notebook_get_nth_page(GTK_NOTEBOOK(w->notebook), n) : NULL;
    return page ? g_object_get_data(G_OBJECT(page), "bb-pane") : NULL;
}

static void icon_free(gpointer data)
{
    bb_icon *i = data;
    g_clear_object(&i->large);
    g_clear_object(&i->small);
    g_free(i);
}

static GdkTexture *texture(const uint8_t *rgba, int size)
{
    if (!rgba || size <= 0)
        return NULL;
    GBytes *bytes = g_bytes_new(rgba, (gsize)size * size * 4);
    GdkTexture *t = gdk_memory_texture_new(size, size, GDK_MEMORY_R8G8B8A8, bytes, (gsize)size * 4);
    g_bytes_unref(bytes);
    return t;
}

/* ---- Selections ---- */

/* The item at a position of a view's model (in the list, its tree's row's). */
static BbItem *item_at(GListModel *m, guint pos)
{
    gpointer o = g_list_model_get_item(m, pos);
    if (o && GTK_IS_TREE_LIST_ROW(o)) {
        gpointer it = gtk_tree_list_row_get_item(o);
        g_object_unref(o);
        return it;
    }
    return o;
}

static bb_list *list_of(pane *p, int column)
{
    if (column < 0)
        return &p->main;
    return column < (int)p->columns->len ? g_ptr_array_index(p->columns, column) : NULL;
}

static GtkSelectionModel *selection_of(pane *p, int column)
{
    if (column < 0)
        return p->mode == 1 ? p->list_sel : p->main.sel;
    bb_list *l = list_of(p, column);
    return l ? l->sel : NULL;
}

static char *selected_paths(GtkSelectionModel *sel)
{
    GString *s = g_string_new(NULL);
    if (sel) {
        GtkBitset *set = gtk_selection_model_get_selection(sel);
        GtkBitsetIter iter;
        guint pos;
        for (bool ok = gtk_bitset_iter_init_first(&iter, set, &pos); ok; ok = gtk_bitset_iter_next(&iter, &pos)) {
            BbItem *it = item_at(G_LIST_MODEL(sel), pos);
            if (it) {
                g_string_append_printf(s, "%s\n", it->path);
                g_object_unref(it);
            }
        }
        gtk_bitset_unref(set);
    }
    return g_string_free(s, false);
}

static guint position_of(GtkSelectionModel *sel, BbItem *item)
{
    guint n = g_list_model_get_n_items(G_LIST_MODEL(sel));
    for (guint i = 0; i < n; i++) {
        BbItem *it = item_at(G_LIST_MODEL(sel), i);
        bool same = it == item;
        g_object_unref(it);
        if (same)
            return i;
    }
    return GTK_INVALID_LIST_POSITION;
}

/* The paths given (one a line) selected, the rest not. */
static void select_paths(GtkSelectionModel *sel, const char *paths)
{
    if (!sel)
        return;
    gtk_selection_model_unselect_all(sel);
    if (!paths || !*paths)
        return;
    GHashTable *want = g_hash_table_new(g_str_hash, g_str_equal);
    char **lines = g_strsplit(paths, "\n", -1);
    for (char **l = lines; *l; l++)
        if (**l)
            g_hash_table_add(want, *l);
    guint n = g_list_model_get_n_items(G_LIST_MODEL(sel));
    guint first = GTK_INVALID_LIST_POSITION;
    for (guint i = 0; i < n; i++) {
        BbItem *it = item_at(G_LIST_MODEL(sel), i);
        if (g_hash_table_contains(want, it->path)) {
            gtk_selection_model_select_item(sel, i, false);
            if (first == GTK_INVALID_LIST_POSITION)
                first = i;
        }
        g_object_unref(it);
    }
    g_strfreev(lines);
    g_hash_table_destroy(want);
}

static int column_of_selection(pane *p, GtkSelectionModel *sel)
{
    for (guint i = 0; i < p->columns->len; i++)
        if (((bb_list *)g_ptr_array_index(p->columns, i))->sel == sel)
            return (int)i;
    return -1;
}

static void on_selection(GtkSelectionModel *sel, guint position, guint n, gpointer data)
{
    pane *p = data;
    if (p->building)
        return;
    int column = column_of_selection(p, sel);
    if (column < 0 && sel != selection_of(p, -1))
        return; /* the view not shown */
    char *paths = selected_paths(sel);
    emit(BBB_SELECTION, p->id, NULL, column, paths);
    g_free(paths);
}

/* Opened: the selection, or the item alone when it isn't in it. */
static void activate_at(pane *p, int column, guint position)
{
    GtkSelectionModel *sel = selection_of(p, column);
    if (!sel)
        return;
    char *paths;
    if (gtk_selection_model_is_selected(sel, position)) {
        paths = selected_paths(sel);
    } else {
        BbItem *it = item_at(G_LIST_MODEL(sel), position);
        paths = g_strdup_printf("%s\n", it ? it->path : "");
        if (it)
            g_object_unref(it);
    }
    emit(BBB_ACTIVATE, p->id, NULL, column, paths);
    g_free(paths);
}

static void on_list_activate(GtkColumnView *v, guint position, gpointer data) { activate_at(data, -1, position); }

static void on_column_activate(GtkListView *v, guint position, gpointer data)
{
    pane *p = data;
    GtkSelectionModel *sel = gtk_list_view_get_model(v);
    activate_at(p, column_of_selection(p, sel), position);
}

/* ---- Cells: drawn, right-clicked, dragged, dropped on ---- */

static void item_image(BbItem *it, GtkImage *img, bool large)
{
    bb_icon *c = br.icons ? g_hash_table_lookup(br.icons, it->path) : NULL;
    GdkTexture *t = c ? (large ? (c->large ? c->large : c->small) : (c->small ? c->small : c->large)) : NULL;
    if (t) {
        gtk_image_set_from_paintable(img, GDK_PAINTABLE(t));
        return;
    }
    if (it->icon_name) {
        gtk_image_set_from_icon_name(img, it->icon_name);
        return;
    }
    if (!it->gicon) {
        GFile *f = g_file_new_for_path(it->path);
        GFileInfo *info = g_file_query_info(f, G_FILE_ATTRIBUTE_STANDARD_ICON, G_FILE_QUERY_INFO_NONE, NULL, NULL);
        if (info) {
            GIcon *icon = g_file_info_get_icon(info);
            if (icon)
                it->gicon = g_object_ref(icon);
            g_object_unref(info);
        }
        g_object_unref(f);
        if (!it->gicon)
            it->gicon = g_themed_icon_new(it->folder ? "folder" : "text-x-generic");
    }
    gtk_image_set_from_gicon(img, it->gicon);
}

static void draw_label(GtkDrawingArea *area, cairo_t *cr, int width, int height, gpointer data)
{
    int rgb = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(area), "bb-label")) - 1;
    if (rgb < 0)
        return;
    cairo_set_source_rgb(cr, ((rgb >> 16) & 255) / 255.0, ((rgb >> 8) & 255) / 255.0, (rgb & 255) / 255.0);
    double r = MIN(width, height) / 2.0 - 1;
    cairo_arc(cr, width / 2.0, height / 2.0, r, 0, 2 * G_PI);
    cairo_fill(cr);
}

static GtkWidget *label_dot(void)
{
    GtkWidget *d = gtk_drawing_area_new();
    gtk_drawing_area_set_content_width(GTK_DRAWING_AREA(d), 10);
    gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(d), 10);
    gtk_widget_set_valign(d, GTK_ALIGN_CENTER);
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(d), draw_label, NULL, NULL);
    return d;
}

static void set_dot(GtkWidget *dot, int label)
{
    g_object_set_data(G_OBJECT(dot), "bb-label", GINT_TO_POINTER(label));
    gtk_widget_set_visible(dot, label > 0);
    gtk_widget_queue_draw(dot);
}

static void set_name(GtkWidget *l, BbItem *it)
{
    gtk_label_set_text(GTK_LABEL(l), it->name);
    /* An alias's name in italics, as the Finder drew it. */
    if (it->alias)
        gtk_widget_add_css_class(l, "bb-alias");
    else
        gtk_widget_remove_css_class(l, "bb-alias");
}

static BbItem *cell_item(GtkWidget *cell) { return g_object_get_data(G_OBJECT(cell), "bb-item"); }

/* A list item's item (the list's tree row's), and its cell (inside the
 * list's expander). */
static BbItem *bound_item(GtkListItem *li)
{
    gpointer o = gtk_list_item_get_item(li);
    if (o && GTK_IS_TREE_LIST_ROW(o)) {
        BbItem *it = gtk_tree_list_row_get_item(o);
        g_object_unref(it); /* the row holds it */
        return it;
    }
    return o;
}

static GtkWidget *cell_of(GtkListItem *li)
{
    GtkWidget *child = gtk_list_item_get_child(li);
    return child && GTK_IS_TREE_EXPANDER(child) ? gtk_tree_expander_get_child(GTK_TREE_EXPANDER(child)) : child;
}

/* The view a cell is in, and a point of the cell in its coordinates. */
static GtkWidget *view_widget(cell_ctx *c)
{
    if (c->view == 0)
        return c->p->canvas;
    if (c->view == 1)
        return c->p->list;
    bb_list *l = list_of(c->p, c->column);
    return l ? l->view : c->p->columns_box;
}

static void on_cell_menu(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    cell_ctx *c = data;
    pane *p = c->p;
    GtkWidget *cell = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g));
    BbItem *it = cell_item(cell);
    if (!it)
        return;
    gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_CLAIMED);
    p->cell_click_time = gtk_event_controller_get_current_event_time(GTK_EVENT_CONTROLLER(g));
    GtkSelectionModel *sel = selection_of(p, c->column);
    guint pos = sel ? position_of(sel, it) : GTK_INVALID_LIST_POSITION;
    if (pos != GTK_INVALID_LIST_POSITION && !gtk_selection_model_is_selected(sel, pos))
        gtk_selection_model_select_item(sel, pos, true);
    GtkWidget *view = view_widget(c);
    graphene_point_t in = GRAPHENE_POINT_INIT((float)x, (float)y), out;
    if (!gtk_widget_compute_point(cell, view, &in, &out))
        out = in;
    p->menu_widget = view;
    p->menu_x = out.x;
    p->menu_y = out.y;
    char *paths = selected_paths(sel);
    emit(BBB_MENU, p->id, NULL, c->column, paths);
    g_free(paths);
}

/* A right-click on a view's background: the folder's menu. */
static void on_background_menu(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    cell_ctx *c = data;
    pane *p = c->p;
    if (gtk_event_controller_get_current_event_time(GTK_EVENT_CONTROLLER(g)) == p->cell_click_time)
        return;
    GtkSelectionModel *sel = selection_of(p, c->column);
    if (sel)
        gtk_selection_model_unselect_all(sel);
    p->menu_widget = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g));
    p->menu_x = x;
    p->menu_y = y;
    emit(BBB_MENU, p->id, NULL, c->column, "");
}

/* The folder holding a drag's MacBinary files, emptied and removed; kept
 * until the next drag so a drop just finished can still read from it. */
static void clear_drag_tmp(void)
{
    if (!br.drag_tmp)
        return;
    GDir *d = g_dir_open(br.drag_tmp, 0, NULL);
    if (d) {
        const char *name;
        while ((name = g_dir_read_name(d))) {
            char *p = g_build_filename(br.drag_tmp, name, NULL);
            g_unlink(p);
            g_free(p);
        }
        g_dir_close(d);
    }
    g_rmdir(br.drag_tmp);
    g_free(br.drag_tmp);
    br.drag_tmp = NULL;
}

/* What a drag of these items carries, for a drop outside Blue Box (a drop
 * in our own browser moves the originals instead: br.drag_paths): a classic
 * file goes as one MacBinary file, so the host sees a single file rather
 * than a data fork and a "._" resource file; a host file or folder goes as
 * itself (a folder with any sidecar beside it).  A drop in the file manager
 * reads the MacBinary files from a temp folder kept for the drag. */
static GdkContentProvider *files_content(const char *paths)
{
    clear_drag_tmp();
    br.drag_tmp = g_dir_make_tmp("bluebox-drag-XXXXXX", NULL); /* NULL if it fails */
    GSList *files = NULL;
    GString *text = g_string_new(NULL);
    char **lines = g_strsplit(paths, "\n", -1);
    for (char **l = lines; *l; l++) {
        if (!**l)
            continue;
        char *base = g_path_get_basename(*l);
        struct stat st;
        bool is_dir = stat(*l, &st) == 0 && S_ISDIR(st.st_mode);
        char *bin = NULL;
        if (!is_dir && br.drag_tmp) {
            char *name = g_strconcat(base, ".bin", NULL);
            char *out = g_build_filename(br.drag_tmp, name, NULL);
            char err[256];
            if (macbinary_write(*l, out, err, sizeof err))
                bin = out;
            else
                g_free(out);
            g_free(name);
        }
        if (bin) {
            files = g_slist_append(files, g_file_new_for_path(bin));
            g_string_append_printf(text, "%s%s", text->len ? "\n" : "", bin);
            g_free(bin);
        } else {
            files = g_slist_append(files, g_file_new_for_path(*l));
            g_string_append_printf(text, "%s%s", text->len ? "\n" : "", *l);
            char *dir = g_path_get_dirname(*l);
            char *side = g_strdup_printf("%s/._%s", dir, base);
            if (lstat(side, &st) == 0)
                files = g_slist_append(files, g_file_new_for_path(side));
            g_free(side);
            g_free(dir);
        }
        g_free(base);
    }
    g_strfreev(lines);
    GdkFileList *list = gdk_file_list_new_from_list(files);
    g_slist_free_full(files, g_object_unref);
    GValue v = G_VALUE_INIT;
    g_value_init(&v, GDK_TYPE_FILE_LIST);
    g_value_take_boxed(&v, list);
    GBytes *bytes = g_bytes_new(text->str, text->len);
    GdkContentProvider *parts[] = {
        gdk_content_provider_new_for_value(&v),
        gdk_content_provider_new_for_bytes("text/plain;charset=utf-8", bytes),
    };
    g_bytes_unref(bytes);
    g_value_unset(&v);
    g_string_free(text, true);
    return gdk_content_provider_new_union(parts, G_N_ELEMENTS(parts));
}

static GdkContentProvider *on_drag_prepare(GtkDragSource *src, double x, double y, gpointer data)
{
    cell_ctx *c = data;
    GtkWidget *cell = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(src));
    BbItem *it = cell_item(cell);
    if (!it)
        return NULL;
    GtkSelectionModel *sel = selection_of(c->p, c->column);
    guint pos = sel ? position_of(sel, it) : GTK_INVALID_LIST_POSITION;
    if (pos != GTK_INVALID_LIST_POSITION && !gtk_selection_model_is_selected(sel, pos))
        gtk_selection_model_select_item(sel, pos, true);
    char *paths = sel ? selected_paths(sel) : g_strdup_printf("%s\n", it->path);
    /* A drop back in our own browser moves these originals, not the
     * MacBinary copies the content offers an outside drop (drop_paths). */
    g_free(br.drag_paths);
    br.drag_paths = g_strdup(paths);
    GdkContentProvider *content = files_content(paths);
    g_free(paths);
    /* From the icon view: dropped back on its background, the icons move. */
    graphene_point_t in = GRAPHENE_POINT_INIT((float)x, (float)y), out;
    if (c->view == 0 && gtk_widget_compute_point(cell, c->p->canvas, &in, &out)) {
        br.drag_pane = c->p;
        g_free(br.drag_folder);
        br.drag_folder = g_strdup(c->p->location);
        c->p->drag_x = out.x;
        c->p->drag_y = out.y;
        c->p->icon_click_pending = -1;
    }
    GdkPaintable *icon = gtk_widget_paintable_new(cell);
    gtk_drag_source_set_icon(src, icon, (int)x, (int)y);
    g_object_unref(icon);
    return content;
}

static void on_drag_end(GtkDragSource *src, GdkDrag *drag, gboolean delete_data, gpointer data)
{
    br.drag_pane = NULL;
    g_free(br.drag_paths);
    br.drag_paths = NULL;
    /* br.drag_tmp is left for the next drag: a file manager that copies the
     * dropped MacBinary file after the drag ends can still read it. */
}

static char *file_list_paths(const GValue *value)
{
    GString *s = g_string_new(NULL);
    if (value && G_VALUE_HOLDS(value, GDK_TYPE_FILE_LIST)) {
        GSList *files = gdk_file_list_get_files(g_value_get_boxed(value));
        for (GSList *l = files; l; l = l->next) {
            char *p = g_file_get_path(l->data);
            if (p)
                g_string_append_printf(s, "%s\n", p);
            g_free(p);
        }
        g_slist_free(files);
    }
    return g_string_free(s, false);
}

/* The paths a drop carries.  Our own browser's drag offers MacBinary copies
 * to the file list (for drops outside Blue Box), but a drop back in the
 * browser moves the originals: gdk_drop_get_drag is set only for a drag in
 * this process, which is always the browser's, so br.drag_paths holds them. */
static char *drop_paths(GdkDrop *drop, const GValue *value)
{
    if (drop && gdk_drop_get_drag(drop) && br.drag_paths)
        return g_strdup(br.drag_paths);
    return file_list_paths(value);
}

/* The folder a drop target puts things in: its cell's folder, else the
 * folder its pane shows, else the sidebar row's place. */
static const char *drop_folder(GtkDropTarget *t, pane *p)
{
    GtkWidget *w = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(t));
    const char *place = g_object_get_data(G_OBJECT(w), "bb-place");
    if (place)
        return place;
    BbItem *it = cell_item(w);
    if (it)
        return it->folder ? it->path : NULL;
    return p->location;
}

/* Whether the drop moves, as the Swift side decides (a modifier key held
 * chooses for it: Shift moves, Control copies). */
static bool drop_moves(pane *p, const char *folder, GdkDragAction actions, const char *paths)
{
    if (actions == GDK_ACTION_MOVE)
        return true;
    if (!(actions & GDK_ACTION_MOVE))
        return false;
    return emit(BBB_DROP_ASK, p->id, folder, (int)actions, paths);
}

/* A drag of icons from this pane's icon view over the view's background,
 * the folder they are in still shown (not another sprung open): dropped,
 * they move within it. */
static bool icons_moving(GtkDropTarget *t, pane *p)
{
    GtkWidget *w = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(t));
    return br.drag_pane == p && p->mode == 0 && w == p->icons_scroll && br.drag_folder && p->location &&
           !strcmp(br.drag_folder, p->location);
}

/* A drag entering or leaving a folder, for spring-loading (none: a view's
 * background, which is the folder shown). */
static void hover(GtkDropTarget *t, pane *p, bool over)
{
    GtkWidget *w = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(t));
    const char *folder = g_object_get_data(G_OBJECT(w), "bb-background") ? NULL : drop_folder(t, p);
    char *f = g_strdup(folder);
    emit(BBB_HOVER, p->id, f, over, NULL);
    g_free(f);
}

static gboolean on_drop_accept(GtkDropTarget *t, GdkDrop *drop, gpointer data)
{
    pane *p = data;
    if (!drop_folder(t, p))
        return false;
    return gdk_content_formats_contain_gtype(gdk_drop_get_formats(drop), GDK_TYPE_FILE_LIST);
}

static GdkDragAction on_drop_motion(GtkDropTarget *t, double x, double y, gpointer data)
{
    pane *p = data;
    if (icons_moving(t, p))
        return GDK_ACTION_MOVE;
    GdkDragAction cached = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(t), "bb-action"));
    if (cached)
        return cached;
    const GValue *value = gtk_drop_target_get_value(t);
    GdkDrop *drop = gtk_drop_target_get_current_drop(t);
    const char *folder = drop_folder(t, p);
    if (!value || !drop || !folder)
        return GDK_ACTION_COPY;
    char *paths = drop_paths(drop, value);
    GdkDragAction a = drop_moves(p, folder, gdk_drop_get_actions(drop), paths) ? GDK_ACTION_MOVE : GDK_ACTION_COPY;
    g_free(paths);
    g_object_set_data(G_OBJECT(t), "bb-action", GINT_TO_POINTER(a));
    return a;
}

static GdkDragAction on_drop_enter(GtkDropTarget *t, double x, double y, gpointer data)
{
    hover(t, data, true);
    return on_drop_motion(t, x, y, data);
}

static void on_drop_leave(GtkDropTarget *t, gpointer data)
{
    g_object_set_data(G_OBJECT(t), "bb-action", NULL);
    hover(t, data, false);
}

static void dropped(pane *p, const char *folder, GdkDragAction actions, const char *paths)
{
    if (!*paths)
        return;
    bool move = drop_moves(p, folder, actions, paths);
    emit(BBB_DROP, p->id, folder, move, paths);
}

static gboolean on_drop(GtkDropTarget *t, const GValue *value, double x, double y, gpointer data)
{
    pane *p = data;
    const char *folder = drop_folder(t, p);
    GdkDrop *drop = gtk_drop_target_get_current_drop(t);
    if (!folder || !drop)
        return false;
    if (icons_moving(t, p)) {
        graphene_point_t in = GRAPHENE_POINT_INIT((float)x, (float)y), out;
        if (!gtk_widget_compute_point(p->icons_scroll, p->canvas, &in, &out))
            return false;
        char *paths = drop_paths(drop, value), *by = g_strdup_printf("%d %d", (int)(out.x - p->drag_x), (int)(out.y - p->drag_y));
        emit(BBB_ICONS_MOVED, p->id, by, 0, paths);
        g_free(by);
        g_free(paths);
        return true;
    }
    char *paths = drop_paths(drop, value);
    char *where = g_strdup(folder); /* the handler may rebuild the cell */
    dropped(p, where, gdk_drop_get_actions(drop), paths);
    g_free(where);
    g_free(paths);
    g_object_set_data(G_OBJECT(t), "bb-action", NULL);
    return true;
}

static void add_drop_target(GtkWidget *w, pane *p)
{
    GtkDropTarget *t = gtk_drop_target_new(GDK_TYPE_FILE_LIST, GDK_ACTION_COPY | GDK_ACTION_MOVE);
    gtk_drop_target_set_preload(t, true);
    g_signal_connect(t, "accept", G_CALLBACK(on_drop_accept), p);
    g_signal_connect(t, "enter", G_CALLBACK(on_drop_enter), p);
    g_signal_connect(t, "motion", G_CALLBACK(on_drop_motion), p);
    g_signal_connect(t, "leave", G_CALLBACK(on_drop_leave), p);
    g_signal_connect(t, "drop", G_CALLBACK(on_drop), p);
    gtk_widget_add_controller(w, GTK_EVENT_CONTROLLER(t));
}

static void cell_controllers(GtkWidget *cell, cell_ctx *c)
{
    gtk_widget_add_css_class(cell, "bb-cell");
    GtkGesture *menu = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(menu), GDK_BUTTON_SECONDARY);
    g_signal_connect(menu, "pressed", G_CALLBACK(on_cell_menu), c);
    gtk_widget_add_controller(cell, GTK_EVENT_CONTROLLER(menu));
    GtkDragSource *src = gtk_drag_source_new();
    gtk_drag_source_set_actions(src, GDK_ACTION_COPY | GDK_ACTION_MOVE);
    g_signal_connect(src, "prepare", G_CALLBACK(on_drag_prepare), c);
    g_signal_connect(src, "drag-end", G_CALLBACK(on_drag_end), c);
    gtk_widget_add_controller(cell, GTK_EVENT_CONTROLLER(src));
    add_drop_target(cell, c->p);
}

static void background_controllers(GtkWidget *w, cell_ctx *c)
{
    GtkGesture *menu = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(menu), GDK_BUTTON_SECONDARY);
    g_signal_connect(menu, "pressed", G_CALLBACK(on_background_menu), c);
    gtk_widget_add_controller(w, GTK_EVENT_CONTROLLER(menu));
    g_object_set_data(G_OBJECT(w), "bb-background", GINT_TO_POINTER(1));
    add_drop_target(w, c->p);
}

/* The cell's icon drawn again when the item's own is read. */
static void on_icon_changed(BbItem *it, gpointer cell)
{
    GtkWidget *img = g_object_get_data(G_OBJECT(cell), "bb-image");
    bool large = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(cell), "bb-large"));
    if (img)
        item_image(it, GTK_IMAGE(img), large);
}

static void bind_common(GtkWidget *cell, BbItem *it, int view)
{
    g_object_set_data(G_OBJECT(cell), "bb-item", it);
    it->cell[view] = cell;
    gulong id = g_signal_connect(it, "icon-changed", G_CALLBACK(on_icon_changed), cell);
    g_object_set_data(G_OBJECT(cell), "bb-handler", GSIZE_TO_POINTER(id));
    on_icon_changed(it, cell);
}

static void unbind_common(GtkListItemFactory *f, GtkListItem *li, gpointer data)
{
    cell_ctx *c = data;
    GtkWidget *child = gtk_list_item_get_child(li);
    if (child && GTK_IS_TREE_EXPANDER(child))
        gtk_tree_expander_set_list_row(GTK_TREE_EXPANDER(child), NULL);
    GtkWidget *cell = cell_of(li);
    BbItem *it = cell ? cell_item(cell) : NULL;
    if (!it)
        return;
    gulong id = GPOINTER_TO_SIZE(g_object_get_data(G_OBJECT(cell), "bb-handler"));
    if (id)
        g_signal_handler_disconnect(it, id);
    if (it->cell[c->view] == cell)
        it->cell[c->view] = NULL;
    g_object_set_data(G_OBJECT(cell), "bb-item", NULL);
    g_object_set_data(G_OBJECT(cell), "bb-handler", NULL);
}

/* Icons: the icon over its name, a cell of the icon view. */
static GtkWidget *icon_cell_new(cell_ctx *ctx)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_set_size_request(box, 104, 112);
    gtk_widget_add_css_class(box, "bb-icon");
    GtkWidget *img = gtk_image_new();
    gtk_image_set_pixel_size(GTK_IMAGE(img), 64);
    gtk_widget_set_margin_top(img, 6);
    gtk_box_append(GTK_BOX(box), img);
    GtkWidget *line = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_widget_set_halign(line, GTK_ALIGN_CENTER);
    GtkWidget *dot = label_dot();
    gtk_box_append(GTK_BOX(line), dot);
    GtkWidget *name = gtk_label_new(NULL);
    gtk_label_set_wrap(GTK_LABEL(name), true);
    gtk_label_set_wrap_mode(GTK_LABEL(name), PANGO_WRAP_WORD_CHAR);
    /* A wrapping label limited to two lines asks for half its width; give
       it the cell's, so names break only where they must. */
    gtk_widget_set_size_request(name, 88, -1);
    gtk_label_set_lines(GTK_LABEL(name), 2);
    gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_justify(GTK_LABEL(name), GTK_JUSTIFY_CENTER);
    gtk_label_set_max_width_chars(GTK_LABEL(name), 14);
    gtk_widget_add_css_class(name, "bb-name");
    gtk_box_append(GTK_BOX(line), name);
    gtk_box_append(GTK_BOX(box), line);
    g_object_set_data(G_OBJECT(box), "bb-image", img);
    g_object_set_data(G_OBJECT(box), "bb-large", GINT_TO_POINTER(1));
    g_object_set_data(G_OBJECT(box), "bb-name", name);
    g_object_set_data(G_OBJECT(box), "bb-dot", dot);
    cell_controllers(box, ctx);
    return box;
}

static void name_bind(GtkListItemFactory *f, GtkListItem *li, gpointer data)
{
    cell_ctx *c = data;
    GtkWidget *child = gtk_list_item_get_child(li);
    if (GTK_IS_TREE_EXPANDER(child))
        gtk_tree_expander_set_list_row(GTK_TREE_EXPANDER(child), gtk_list_item_get_item(li));
    GtkWidget *cell = cell_of(li);
    BbItem *it = bound_item(li);
    set_name(g_object_get_data(G_OBJECT(cell), "bb-name"), it);
    set_dot(g_object_get_data(G_OBJECT(cell), "bb-dot"), it->label);
    GtkWidget *arrow = g_object_get_data(G_OBJECT(cell), "bb-arrow");
    if (arrow)
        gtk_widget_set_visible(arrow, it->folder);
    gtk_widget_set_tooltip_text(cell, it->name);
    bind_common(cell, it, c->view);
}

/* A row's name: the small icon, the name, its label; a column's row has
 * an arrow for a folder. */
static void name_setup(GtkListItemFactory *f, GtkListItem *li, gpointer data)
{
    cell_ctx *c = data;
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *img = gtk_image_new();
    gtk_image_set_pixel_size(GTK_IMAGE(img), 16);
    gtk_box_append(GTK_BOX(box), img);
    GtkWidget *name = gtk_label_new(NULL);
    gtk_label_set_xalign(GTK_LABEL(name), 0);
    gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_MIDDLE);
    gtk_widget_set_hexpand(name, true);
    gtk_box_append(GTK_BOX(box), name);
    GtkWidget *dot = label_dot();
    gtk_box_append(GTK_BOX(box), dot);
    if (c->view == 2) {
        GtkWidget *arrow = gtk_image_new_from_icon_name("go-next-symbolic");
        gtk_widget_add_css_class(arrow, "dim-label");
        gtk_box_append(GTK_BOX(box), arrow);
        g_object_set_data(G_OBJECT(box), "bb-arrow", arrow);
    }
    g_object_set_data(G_OBJECT(box), "bb-image", img);
    g_object_set_data(G_OBJECT(box), "bb-name", name);
    g_object_set_data(G_OBJECT(box), "bb-dot", dot);
    cell_controllers(box, c);
    if (c->view == 1) {
        /* The list's folders open in place: the disclosure triangle. */
        GtkWidget *expander = gtk_tree_expander_new();
        gtk_tree_expander_set_indent_for_icon(GTK_TREE_EXPANDER(expander), true);
        gtk_tree_expander_set_child(GTK_TREE_EXPANDER(expander), box);
        gtk_list_item_set_child(li, expander);
    } else {
        gtk_list_item_set_child(li, box);
    }
}

/* The list's other columns: a line of text each. */
enum { TEXT_DATE, TEXT_SIZE, TEXT_KIND };

typedef struct {
    cell_ctx c;
    int which;
} text_ctx;

static void text_setup(GtkListItemFactory *f, GtkListItem *li, gpointer data)
{
    text_ctx *t = data;
    GtkWidget *l = gtk_label_new(NULL);
    gtk_label_set_xalign(GTK_LABEL(l), t->which == TEXT_SIZE ? 1 : 0);
    gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
    gtk_widget_add_css_class(l, "dim-label");
    cell_controllers(l, &t->c);
    gtk_list_item_set_child(li, l);
}

static void text_bind(GtkListItemFactory *f, GtkListItem *li, gpointer data)
{
    text_ctx *t = data;
    GtkWidget *l = gtk_list_item_get_child(li);
    BbItem *it = bound_item(li);
    gtk_label_set_text(GTK_LABEL(l), t->which == TEXT_DATE ? it->date_text : t->which == TEXT_SIZE ? it->size_text : it->kind);
    g_object_set_data(G_OBJECT(l), "bb-item", it);
}

static void text_unbind(GtkListItemFactory *f, GtkListItem *li, gpointer data)
{
    g_object_set_data(G_OBJECT(gtk_list_item_get_child(li)), "bb-item", NULL);
}

static GtkListItemFactory *factory(GCallback setup, GCallback bind, GCallback unbind, gpointer data)
{
    GtkListItemFactory *f = gtk_signal_list_item_factory_new();
    g_signal_connect(f, "setup", setup, data);
    g_signal_connect(f, "bind", bind, data);
    g_signal_connect(f, "unbind", unbind, data);
    return f;
}

/* The list's order, by each column. */
static int by_name(gconstpointer a, gconstpointer b, gpointer data)
{
    return strcmp(((const BbItem *)a)->sort_key, ((const BbItem *)b)->sort_key);
}

static int by_date(gconstpointer a, gconstpointer b, gpointer data)
{
    gint64 x = ((const BbItem *)a)->modified, y = ((const BbItem *)b)->modified;
    return x < y ? -1 : x > y ? 1 : by_name(a, b, data);
}

static int by_size(gconstpointer a, gconstpointer b, gpointer data)
{
    gint64 x = ((const BbItem *)a)->size, y = ((const BbItem *)b)->size;
    return x < y ? -1 : x > y ? 1 : by_name(a, b, data);
}

static int by_kind(gconstpointer a, gconstpointer b, gpointer data)
{
    int k = g_utf8_collate(((const BbItem *)a)->kind, ((const BbItem *)b)->kind);
    return k ? k : by_name(a, b, data);
}

static GtkColumnViewColumn *list_column(pane *p, const char *title, int which, GCompareDataFunc compare, bool expand)
{
    GtkListItemFactory *f;
    if (which < 0) {
        cell_ctx *c = g_new0(cell_ctx, 1);
        *c = (cell_ctx){p, -1, 1};
        f = factory(G_CALLBACK(name_setup), G_CALLBACK(name_bind), G_CALLBACK(unbind_common), c);
    } else {
        text_ctx *t = g_new0(text_ctx, 1);
        *t = (text_ctx){{p, -1, 1}, which};
        f = factory(G_CALLBACK(text_setup), G_CALLBACK(text_bind), G_CALLBACK(text_unbind), t);
    }
    GtkColumnViewColumn *col = gtk_column_view_column_new(title, f);
    GtkSorter *s = GTK_SORTER(gtk_custom_sorter_new(compare, NULL, NULL));
    gtk_column_view_column_set_sorter(col, s);
    g_object_unref(s);
    gtk_column_view_column_set_resizable(col, true);
    gtk_column_view_column_set_expand(col, expand);
    gtk_column_view_append_column(GTK_COLUMN_VIEW(p->list), col);
    return col;
}

/* ---- Folders' items ---- */

static void list_init(bb_list *l)
{
    l->store = g_list_store_new(BB_TYPE_ITEM);
    l->by_path = g_hash_table_new(g_str_hash, g_str_equal);
}

static void list_free(bb_list *l)
{
    if (l->widget) {
        GtkWidget *parent = gtk_widget_get_parent(l->widget);
        GtkWidget *sep = g_object_get_data(G_OBJECT(l->widget), "bb-separator");
        if (sep)
            gtk_box_remove(GTK_BOX(parent), sep);
        gtk_box_remove(GTK_BOX(parent), l->widget);
    }
    g_clear_object(&l->sel);
    g_clear_object(&l->store);
    if (l->by_path)
        g_hash_table_destroy(l->by_path);
    g_free(l);
}

void bbbrowser_columns_trim(int pane_id, int column)
{
    pane *p = pane_of(pane_id);
    if (!p)
        return;
    while ((int)p->columns->len > column && p->columns->len > 0) {
        bb_list *l = g_ptr_array_steal_index(p->columns, p->columns->len - 1);
        list_free(l);
    }
}

static gboolean scroll_to_end(gpointer data)
{
    pane *p = pane_of(GPOINTER_TO_INT(data));
    if (p) {
        GtkAdjustment *a = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(p->columns_scroll));
        gtk_adjustment_set_value(a, gtk_adjustment_get_upper(a) - gtk_adjustment_get_page_size(a));
    }
    return G_SOURCE_REMOVE;
}

static void column_append(pane *p, bb_list *l)
{
    if (p->columns->len > 0) {
        GtkWidget *sep = gtk_separator_new(GTK_ORIENTATION_VERTICAL);
        gtk_box_append(GTK_BOX(p->columns_box), sep);
        g_object_set_data(G_OBJECT(l->widget), "bb-separator", sep);
    }
    gtk_box_append(GTK_BOX(p->columns_box), l->widget);
    g_ptr_array_add(p->columns, l);
    g_timeout_add(50, scroll_to_end, GINT_TO_POINTER(p->id));
}

static bb_list *column_new(pane *p, int column)
{
    bb_list *l = g_new0(bb_list, 1);
    list_init(l);
    l->sel = GTK_SELECTION_MODEL(gtk_multi_selection_new(G_LIST_MODEL(g_object_ref(l->store))));
    g_signal_connect(l->sel, "selection-changed", G_CALLBACK(on_selection), p);
    cell_ctx *c = g_new0(cell_ctx, 1);
    *c = (cell_ctx){p, column, 2};
    GtkListItemFactory *f = factory(G_CALLBACK(name_setup), G_CALLBACK(name_bind), G_CALLBACK(unbind_common), c);
    l->view = gtk_list_view_new(g_object_ref(l->sel), f);
    gtk_widget_add_css_class(l->view, "navigation-sidebar");
    g_signal_connect(l->view, "activate", G_CALLBACK(on_column_activate), p);
    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), l->view);
    gtk_widget_set_size_request(scroll, 230, -1);
    g_object_set_data_full(G_OBJECT(scroll), "bb-ctx", c, g_free);
    background_controllers(scroll, c);
    l->widget = scroll;
    column_append(p, l);
    return l;
}

void bbbrowser_items_begin(int pane_id, int column)
{
    pane *p = pane_of(pane_id);
    if (!p)
        return;
    p->adding = column;
    if (p->added)
        g_ptr_array_unref(p->added);
    p->added = g_ptr_array_new_with_free_func(g_object_unref);
}

void bbbrowser_items_add(int pane_id, const bbbrowser_item *item)
{
    pane *p = pane_of(pane_id);
    if (p && p->added && item && item->path)
        g_ptr_array_add(p->added, item_new(item));
}

/* The paths of the list's folders open in place. */
static GHashTable *expanded_paths(pane *p)
{
    GHashTable *open = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    GListModel *m = G_LIST_MODEL(p->tree);
    guint n = g_list_model_get_n_items(m);
    for (guint i = 0; i < n; i++) {
        GtkTreeListRow *row = g_list_model_get_item(m, i);
        if (gtk_tree_list_row_get_expanded(row)) {
            BbItem *it = gtk_tree_list_row_get_item(row);
            g_hash_table_add(open, g_strdup(it->path));
            g_object_unref(it);
        }
        g_object_unref(row);
    }
    return open;
}

/* Those folders opened again (their items read again), outermost first. */
static void expand_again(pane *p, GHashTable *open)
{
    GListModel *m = G_LIST_MODEL(p->tree);
    for (guint i = 0; g_hash_table_size(open) && i < g_list_model_get_n_items(m); i++) {
        GtkTreeListRow *row = g_list_model_get_item(m, i);
        BbItem *it = gtk_tree_list_row_get_item(row);
        if (g_hash_table_remove(open, it->path))
            gtk_tree_list_row_set_expanded(row, true);
        g_object_unref(it);
        g_object_unref(row);
    }
}

static void on_kid_folder_changed(GFileMonitor *m, GFile *file, GFile *other, GFileMonitorEvent event, gpointer data);
static void icons_rebuild(pane *p);
static void icons_show_selection(pane *p);
static void icons_scroll_to(pane *p, GtkWidget *cell);

/* A folder of the list opened in place: its items, as the Swift side
 * lists them (BBB_EXPAND, then items_begin with column -2). */
static GListModel *tree_children(gpointer item, gpointer data)
{
    pane *p = data;
    BbItem *it = item;
    if (!it->folder)
        return NULL;
    GListStore *kids = g_list_store_new(BB_TYPE_ITEM);
    GListStore *was = p->filling;
    GPtrArray *added = p->added;
    int adding = p->adding;
    p->filling = kids;
    p->added = NULL;
    emit(BBB_EXPAND, p->id, it->path, 0, NULL);
    if (p->added)
        g_ptr_array_unref(p->added);
    p->filling = was;
    p->added = added;
    p->adding = adding;
    /* Watched while open, as the folder shown is. */
    if (!g_hash_table_contains(p->kid_monitors, it->path)) {
        GFile *f = g_file_new_for_path(it->path);
        GFileMonitor *mon = g_file_monitor_directory(f, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);
        g_object_unref(f);
        if (mon) {
            g_signal_connect(mon, "changed", G_CALLBACK(on_kid_folder_changed), GINT_TO_POINTER(p->id));
            g_hash_table_replace(p->kid_monitors, g_strdup(it->path), mon);
        }
    }
    return G_LIST_MODEL(kids);
}

void bbbrowser_items_end(int pane_id, const char *selected)
{
    pane *p = pane_of(pane_id);
    if (!p || !p->added)
        return;
    if (p->adding == -2) {
        /* A folder's items, opened in place in the list. */
        if (p->filling) {
            for (guint i = 0; i < p->added->len; i++) {
                BbItem *it = g_ptr_array_index(p->added, i);
                g_hash_table_replace(p->kids, it->path, g_object_ref(it));
            }
            g_list_store_splice(p->filling, 0, g_list_model_get_n_items(G_LIST_MODEL(p->filling)), p->added->pdata,
                                p->added->len);
        }
        g_ptr_array_unref(p->added);
        p->added = NULL;
        return;
    }
    bb_list *l;
    GHashTable *open = NULL;
    if (p->adding < 0) {
        l = &p->main;
    } else {
        bbbrowser_columns_trim(pane_id, p->adding);
        l = column_new(p, p->adding);
    }
    p->building++;
    g_hash_table_remove_all(l->by_path);
    for (guint i = 0; i < p->added->len; i++) {
        BbItem *it = g_ptr_array_index(p->added, i);
        g_hash_table_replace(l->by_path, it->path, it);
    }
    if (p->adding < 0)
        open = expanded_paths(p);
    guint old = g_list_model_get_n_items(G_LIST_MODEL(l->store));
    g_list_store_splice(l->store, 0, old, p->added->pdata, p->added->len);
    g_ptr_array_unref(p->added);
    p->added = NULL;
    if (open) {
        /* The folders opened in place stay open, read again. */
        g_hash_table_remove_all(p->kids);
        g_hash_table_remove_all(p->kid_monitors);
        expand_again(p, open);
        g_hash_table_destroy(open);
        p->icons_dirty = true;
        if (p->mode == 0)
            icons_rebuild(p);
    }
    GtkSelectionModel *sel = p->adding < 0 ? selection_of(p, -1) : l->sel;
    select_paths(sel, selected);
    if (p->adding < 0) {
        /* Both views of the folder agree on what is selected. */
        GtkSelectionModel *other = sel == p->main.sel ? p->list_sel : p->main.sel;
        select_paths(other, selected);
        icons_show_selection(p);
    }
    p->building--;
}

void bbbrowser_select(int pane_id, const char *paths)
{
    pane *p = pane_of(pane_id);
    if (!p)
        return;
    int column = p->mode == 2 ? (int)p->columns->len - 1 : -1;
    /* A preview column has no list: the one before it. */
    while (column >= 0 && !list_of(p, column)->sel)
        column--;
    select_paths(selection_of(p, p->mode == 2 ? column : -1), paths);
    if (p->mode == 0 && paths && *paths) {
        /* The last named in sight (the arrow keys' move). */
        char **lines = g_strsplit(paths, "\n", -1);
        GtkWidget *cell = NULL;
        for (char **l = lines; *l; l++)
            if (**l && g_hash_table_lookup(p->icon_cells, *l))
                cell = g_hash_table_lookup(p->icon_cells, *l);
        g_strfreev(lines);
        icons_scroll_to(p, cell);
    }
}

static GtkWidget *preview_fact(const char *label, const char *value)
{
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *l = gtk_label_new(label);
    gtk_widget_add_css_class(l, "dim-label");
    gtk_label_set_xalign(GTK_LABEL(l), 1);
    gtk_label_set_width_chars(GTK_LABEL(l), 9);
    GtkWidget *v = gtk_label_new(value);
    gtk_label_set_xalign(GTK_LABEL(v), 0);
    gtk_label_set_wrap(GTK_LABEL(v), true);
    gtk_label_set_selectable(GTK_LABEL(v), true);
    gtk_box_append(GTK_BOX(row), l);
    gtk_box_append(GTK_BOX(row), v);
    return row;
}

void bbbrowser_columns_preview(int pane_id, int column, const uint8_t *rgba, int size, const char *icon_name,
                               const char *title, const char *facts)
{
    pane *p = pane_of(pane_id);
    if (!p)
        return;
    bbbrowser_columns_trim(pane_id, column);
    bb_list *l = g_new0(bb_list, 1);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_size_request(box, 280, -1);
    gtk_widget_set_margin_start(box, 12);
    gtk_widget_set_margin_end(box, 12);
    gtk_widget_set_margin_top(box, 18);
    GdkTexture *t = texture(rgba, size);
    GtkWidget *img = t ? gtk_image_new_from_paintable(GDK_PAINTABLE(t)) : gtk_image_new_from_icon_name(icon_name ? icon_name : "text-x-generic");
    if (t)
        g_object_unref(t);
    gtk_image_set_pixel_size(GTK_IMAGE(img), 128);
    gtk_box_append(GTK_BOX(box), img);
    GtkWidget *name = gtk_label_new(title);
    gtk_widget_add_css_class(name, "title-4");
    gtk_label_set_wrap(GTK_LABEL(name), true);
    gtk_label_set_justify(GTK_LABEL(name), GTK_JUSTIFY_CENTER);
    gtk_box_append(GTK_BOX(box), name);
    char **lines = g_strsplit(facts ? facts : "", "\n", -1);
    for (char **line = lines; *line; line++) {
        char *tab = strchr(*line, '\t');
        if (!tab)
            continue;
        *tab = 0;
        gtk_box_append(GTK_BOX(box), preview_fact(*line, tab + 1));
    }
    g_strfreev(lines);
    l->widget = box;
    column_append(p, l);
}

/* ---- The icon view ---- */

static GtkWidget *canvas_cell_at(pane *p, double x, double y)
{
    GtkWidget *w = gtk_widget_pick(p->canvas, x, y, GTK_PICK_DEFAULT);
    while (w && w != p->canvas && gtk_widget_get_parent(w) != p->canvas)
        w = gtk_widget_get_parent(w);
    return w && w != p->canvas && cell_item(w) ? w : NULL;
}

static void on_icon_cell_destroy(GtkWidget *cell, gpointer data)
{
    BbItem *it = cell_item(cell);
    if (it && it->cell[0] == cell)
        it->cell[0] = NULL;
}

/* Clicks on an icon: select it (Control: toggle, Shift: the range from the
 * last clicked), open it on a double-click.  A click on an icon already
 * selected keeps the others until the button comes up without a drag, so
 * they can be dragged together. */
static void on_icon_pressed(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    pane *p = data;
    GtkWidget *cell = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g));
    BbItem *it = cell_item(cell);
    if (!it)
        return;
    gtk_widget_grab_focus(p->canvas);
    guint pos = position_of(p->main.sel, it);
    if (pos == GTK_INVALID_LIST_POSITION)
        return;
    GdkModifierType state = gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(g));
    p->icon_click_pending = -1;
    if (n == 2) {
        activate_at(p, -1, pos);
        return;
    }
    if (state & GDK_CONTROL_MASK) {
        if (gtk_selection_model_is_selected(p->main.sel, pos))
            gtk_selection_model_unselect_item(p->main.sel, pos);
        else
            gtk_selection_model_select_item(p->main.sel, pos, false);
    } else if ((state & GDK_SHIFT_MASK) && p->icon_anchor != GTK_INVALID_LIST_POSITION) {
        guint a = MIN(p->icon_anchor, pos), b = MAX(p->icon_anchor, pos);
        gtk_selection_model_select_range(p->main.sel, a, b - a + 1, true);
        return;
    } else if (!gtk_selection_model_is_selected(p->main.sel, pos)) {
        gtk_selection_model_select_item(p->main.sel, pos, true);
    } else {
        p->icon_click_pending = (int)pos;
    }
    p->icon_anchor = pos;
}

static void on_icon_released(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    pane *p = data;
    if (p->icon_click_pending >= 0)
        gtk_selection_model_select_item(p->main.sel, (guint)p->icon_click_pending, true);
    p->icon_click_pending = -1;
}

static void icon_cell_bind(pane *p, GtkWidget *cell, BbItem *it)
{
    g_object_set_data_full(G_OBJECT(cell), "bb-item-ref", g_object_ref(it), g_object_unref);
    g_object_set_data(G_OBJECT(cell), "bb-item", it);
    it->cell[0] = cell;
    set_name(g_object_get_data(G_OBJECT(cell), "bb-name"), it);
    set_dot(g_object_get_data(G_OBJECT(cell), "bb-dot"), it->label);
    gtk_widget_set_tooltip_text(cell, it->name);
    g_signal_connect_object(it, "icon-changed", G_CALLBACK(on_icon_changed), cell, 0);
    g_signal_connect(cell, "destroy", G_CALLBACK(on_icon_cell_destroy), NULL);
    on_icon_changed(it, cell);
    GtkGesture *click = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), GDK_BUTTON_PRIMARY);
    g_signal_connect(click, "pressed", G_CALLBACK(on_icon_pressed), p);
    g_signal_connect(click, "released", G_CALLBACK(on_icon_released), p);
    gtk_widget_add_controller(cell, GTK_EVENT_CONTROLLER(click));
}

static gboolean icons_layout_now(gpointer data)
{
    pane *p = pane_of(GPOINTER_TO_INT(data));
    if (!p)
        return G_SOURCE_REMOVE;
    p->icons_layout_source = 0;
    int width = gtk_widget_get_width(p->icons_scroll);
    p->icons_width = width > 0 ? width : 800;
    emit(BBB_LAYOUT, p->id, NULL, p->icons_width, NULL);
    return G_SOURCE_REMOVE;
}

/* The icons placed again (the Swift side asked: BBB_LAYOUT), soon. */
static void icons_layout(pane *p)
{
    if (!p->icons_layout_source)
        p->icons_layout_source = g_idle_add(icons_layout_now, GINT_TO_POINTER(p->id));
}

static void on_icons_width(GtkAdjustment *a, GParamSpec *spec, gpointer data)
{
    pane *p = data;
    int width = gtk_widget_get_width(p->icons_scroll);
    if (p->mode == 0 && width > 0 && width != p->icons_width)
        icons_layout(p);
}

/* The cells made again for the folder's items (each where it was until
 * placed). */
static void icons_rebuild(pane *p)
{
    GtkWidget *child;
    while ((child = gtk_widget_get_first_child(p->canvas)))
        gtk_fixed_remove(GTK_FIXED(p->canvas), child);
    g_hash_table_remove_all(p->icon_cells);
    cell_ctx *ctx = g_object_get_data(G_OBJECT(p->icons_scroll), "bb-ctx");
    guint n = g_list_model_get_n_items(G_LIST_MODEL(p->main.store));
    for (guint i = 0; i < n; i++) {
        BbItem *it = g_list_model_get_item(G_LIST_MODEL(p->main.store), i);
        GtkWidget *cell = icon_cell_new(ctx);
        icon_cell_bind(p, cell, it);
        gtk_widget_set_visible(cell, false); /* until placed */
        gtk_fixed_put(GTK_FIXED(p->canvas), cell, 0, 0);
        g_hash_table_replace(p->icon_cells, it->path, cell);
        g_object_unref(it);
    }
    p->icons_dirty = false;
    p->icon_anchor = GTK_INVALID_LIST_POSITION;
    icons_show_selection(p);
    icons_layout(p);
}

/* The selected icons drawn so. */
static void icons_show_selection(pane *p)
{
    if (!p->canvas || p->icons_dirty)
        return;
    guint n = g_list_model_get_n_items(G_LIST_MODEL(p->main.sel));
    for (guint i = 0; i < n; i++) {
        BbItem *it = item_at(G_LIST_MODEL(p->main.sel), i);
        GtkWidget *cell = g_hash_table_lookup(p->icon_cells, it->path);
        if (cell) {
            if (gtk_selection_model_is_selected(p->main.sel, i))
                gtk_widget_add_css_class(cell, "bb-selected");
            else
                gtk_widget_remove_css_class(cell, "bb-selected");
        }
        g_object_unref(it);
    }
}

static void on_icons_selection(GtkSelectionModel *sel, guint position, guint n, gpointer data)
{
    icons_show_selection(data);
}

/* The view scrolled so the cell shows. */
static void icons_scroll_to(pane *p, GtkWidget *cell)
{
    graphene_rect_t b;
    if (!cell || !gtk_widget_compute_bounds(cell, p->canvas, &b))
        return;
    GtkAdjustment *v = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(p->icons_scroll));
    double top = gtk_adjustment_get_value(v), page = gtk_adjustment_get_page_size(v);
    if (b.origin.y < top)
        gtk_adjustment_set_value(v, b.origin.y);
    else if (b.origin.y + b.size.height > top + page)
        gtk_adjustment_set_value(v, b.origin.y + b.size.height - page);
}

void bbbrowser_icons_place(int pane_id, const char *places, int width, int height)
{
    pane *p = pane_of(pane_id);
    if (!p || !places)
        return;
    char **lines = g_strsplit(places, "\n", -1);
    for (char **l = lines; *l; l++) {
        char *t1 = strchr(*l, '\t'), *t2 = t1 ? strchr(t1 + 1, '\t') : NULL;
        if (!t2)
            continue;
        GtkWidget *cell = g_hash_table_lookup(p->icon_cells, t2 + 1);
        if (!cell)
            continue;
        gtk_fixed_move(GTK_FIXED(p->canvas), cell, g_ascii_strtod(*l, NULL), g_ascii_strtod(t1 + 1, NULL));
        gtk_widget_set_visible(cell, true);
    }
    g_strfreev(lines);
    gtk_widget_set_size_request(p->canvas, width, height);
}

int bbbrowser_icons_width(int pane_id)
{
    pane *p = pane_of(pane_id);
    return p ? p->icons_width : 0;
}

/* The background: a click selects nothing (and takes the keys); a drag
 * from it is a rubber band selecting the icons it touches. */
static void on_canvas_pressed(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
    pane *p = data;
    gtk_widget_grab_focus(p->canvas);
    if (canvas_cell_at(p, x, y))
        return;
    GdkModifierType state = gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(g));
    if (!(state & (GDK_CONTROL_MASK | GDK_SHIFT_MASK)))
        gtk_selection_model_unselect_all(p->main.sel);
}

static void band_select(pane *p)
{
    graphene_rect_t band = GRAPHENE_RECT_INIT((float)MIN(p->band_x0, p->band_x1), (float)MIN(p->band_y0, p->band_y1),
                                              (float)fabs(p->band_x1 - p->band_x0), (float)fabs(p->band_y1 - p->band_y0));
    GtkBitset *want = p->band_before ? gtk_bitset_copy(p->band_before) : gtk_bitset_new_empty();
    guint n = g_list_model_get_n_items(G_LIST_MODEL(p->main.store));
    for (guint i = 0; i < n; i++) {
        BbItem *it = g_list_model_get_item(G_LIST_MODEL(p->main.store), i);
        GtkWidget *cell = g_hash_table_lookup(p->icon_cells, it->path);
        graphene_rect_t b;
        if (cell && gtk_widget_get_visible(cell) && gtk_widget_compute_bounds(cell, p->canvas, &b) &&
            graphene_rect_intersection(&band, &b, NULL))
            gtk_bitset_add(want, i);
        g_object_unref(it);
    }
    GtkBitset *mask = gtk_bitset_new_range(0, n);
    gtk_selection_model_set_selection(p->main.sel, want, mask);
    gtk_bitset_unref(want);
    gtk_bitset_unref(mask);
}

static void on_band_begin(GtkGestureDrag *g, double x, double y, gpointer data)
{
    pane *p = data;
    if (canvas_cell_at(p, x, y)) {
        gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_DENIED);
        return;
    }
    GdkModifierType state = gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(g));
    if (p->band_before)
        gtk_bitset_unref(p->band_before);
    p->band_before = state & (GDK_CONTROL_MASK | GDK_SHIFT_MASK) ? gtk_selection_model_get_selection(p->main.sel) : NULL;
    p->banding = true;
    p->band_x0 = p->band_x1 = x;
    p->band_y0 = p->band_y1 = y;
}

static void on_band_update(GtkGestureDrag *g, double dx, double dy, gpointer data)
{
    pane *p = data;
    if (!p->banding)
        return;
    p->band_x1 = p->band_x0 + dx;
    p->band_y1 = p->band_y0 + dy;
    band_select(p);
    gtk_widget_queue_draw(p->band);
}

static void on_band_end(GtkGestureDrag *g, double dx, double dy, gpointer data)
{
    pane *p = data;
    p->banding = false;
    if (p->band_before) {
        gtk_bitset_unref(p->band_before);
        p->band_before = NULL;
    }
    gtk_widget_queue_draw(p->band);
}

static void draw_band(GtkDrawingArea *area, cairo_t *cr, int width, int height, gpointer data)
{
    pane *p = data;
    if (!p->banding)
        return;
    double x = MIN(p->band_x0, p->band_x1), y = MIN(p->band_y0, p->band_y1);
    double w = fabs(p->band_x1 - p->band_x0), h = fabs(p->band_y1 - p->band_y0);
    cairo_set_source_rgba(cr, 0.21, 0.52, 0.89, 0.18);
    cairo_rectangle(cr, x + 0.5, y + 0.5, w, h);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, 0.21, 0.52, 0.89, 0.8);
    cairo_set_line_width(cr, 1);
    cairo_stroke(cr);
}

/* Keys: the arrows move the selection by where the icons are (the Swift
 * side knows: BBB_ARROW), Return opens it, Control-A selects all. */
static gboolean on_canvas_key(GtkEventControllerKey *c, guint keyval, guint keycode, GdkModifierType state, gpointer data)
{
    pane *p = data;
    int dir = keyval == GDK_KEY_Up || keyval == GDK_KEY_KP_Up       ? 0
              : keyval == GDK_KEY_Down || keyval == GDK_KEY_KP_Down ? 1
              : keyval == GDK_KEY_Left || keyval == GDK_KEY_KP_Left ? 2
              : keyval == GDK_KEY_Right || keyval == GDK_KEY_KP_Right ? 3
                                                                       : -1;
    if (dir >= 0 && !(state & (GDK_CONTROL_MASK | GDK_ALT_MASK))) {
        emit(BBB_ARROW, p->id, state & GDK_SHIFT_MASK ? "extend" : "", dir, NULL);
        return true;
    }
    if ((keyval == GDK_KEY_Return || keyval == GDK_KEY_KP_Enter) && !(state & (GDK_CONTROL_MASK | GDK_ALT_MASK))) {
        char *paths = selected_paths(p->main.sel);
        if (*paths)
            emit(BBB_ACTIVATE, p->id, NULL, -1, paths);
        g_free(paths);
        return true;
    }
    if (keyval == GDK_KEY_a && (state & GDK_CONTROL_MASK)) {
        gtk_selection_model_select_all(p->main.sel);
        return true;
    }
    return false;
}

/* The icon view: the canvas, the band over it, in a scrolled window. */
static GtkWidget *icons_view_new(pane *p, cell_ctx *ctx)
{
    p->canvas = gtk_fixed_new();
    gtk_widget_set_focusable(p->canvas, true);
    gtk_widget_add_css_class(p->canvas, "bb-canvas");
    p->icon_cells = g_hash_table_new(g_str_hash, g_str_equal);
    p->icon_anchor = GTK_INVALID_LIST_POSITION;
    p->icon_click_pending = -1;
    p->band = gtk_drawing_area_new();
    gtk_widget_set_can_target(p->band, false);
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(p->band), draw_band, p, NULL);
    GtkWidget *overlay = gtk_overlay_new();
    gtk_overlay_set_child(GTK_OVERLAY(overlay), p->canvas);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), p->band);
    GtkGesture *click = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), GDK_BUTTON_PRIMARY);
    g_signal_connect(click, "pressed", G_CALLBACK(on_canvas_pressed), p);
    gtk_widget_add_controller(p->canvas, GTK_EVENT_CONTROLLER(click));
    GtkGesture *band = gtk_gesture_drag_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(band), GDK_BUTTON_PRIMARY);
    g_signal_connect(band, "drag-begin", G_CALLBACK(on_band_begin), p);
    g_signal_connect(band, "drag-update", G_CALLBACK(on_band_update), p);
    g_signal_connect(band, "drag-end", G_CALLBACK(on_band_end), p);
    gtk_widget_add_controller(p->canvas, GTK_EVENT_CONTROLLER(band));
    GtkEventController *keys = gtk_event_controller_key_new();
    g_signal_connect(keys, "key-pressed", G_CALLBACK(on_canvas_key), p);
    gtk_widget_add_controller(p->canvas, keys);
    g_signal_connect(p->main.sel, "selection-changed", G_CALLBACK(on_icons_selection), p);
    p->icons_scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(p->icons_scroll), overlay);
    g_signal_connect(gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(p->icons_scroll)), "notify::page-size",
                     G_CALLBACK(on_icons_width), p);
    g_object_set_data_full(G_OBJECT(p->icons_scroll), "bb-ctx", ctx, g_free);
    background_controllers(p->icons_scroll, ctx);
    return p->icons_scroll;
}

/* ---- Icons ---- */

static void icon_changed_in(bb_list *l, const char *path)
{
    BbItem *it = l && l->by_path ? g_hash_table_lookup(l->by_path, path) : NULL;
    if (it)
        g_signal_emit(it, icon_changed_signal, 0);
}

void bbbrowser_set_icon(const char *path, const uint8_t *large, int large_size, const uint8_t *small, int small_size)
{
    if (!br.icons || !path)
        return;
    bb_icon *i = g_new0(bb_icon, 1);
    i->large = texture(large, large_size);
    i->small = texture(small, small_size);
    g_hash_table_replace(br.icons, g_strdup(path), i);
    GHashTableIter iter;
    gpointer key, value;
    g_hash_table_iter_init(&iter, br.panes);
    while (g_hash_table_iter_next(&iter, &key, &value)) {
        pane *p = value;
        icon_changed_in(&p->main, path);
        BbItem *kid = g_hash_table_lookup(p->kids, path);
        if (kid)
            g_signal_emit(kid, icon_changed_signal, 0);
        for (guint c = 0; c < p->columns->len; c++)
            icon_changed_in(g_ptr_array_index(p->columns, c), path);
    }
}

void bbbrowser_forget_icons(void)
{
    if (br.icons)
        g_hash_table_remove_all(br.icons);
}

/* ---- The toolbar, path bar, sidebar and status bar ---- */

void bbbrowser_set_title(int pane_id, const char *title)
{
    pane *p = pane_of(pane_id);
    if (!p)
        return;
    g_free(p->title);
    p->title = g_strdup(title);
    gtk_label_set_text(GTK_LABEL(p->tab_label), title);
    if (current_pane(p->w) == p)
        gtk_window_set_title(GTK_WINDOW(p->w->win), title);
}

void bbbrowser_set_location(int pane_id, const char *folder)
{
    pane *p = pane_of(pane_id);
    if (!p)
        return;
    g_free(p->location);
    p->location = g_strdup(folder);
}

void bbbrowser_set_history(int pane_id, bool back, bool forward)
{
    pane *p = pane_of(pane_id);
    if (!p)
        return;
    gtk_widget_set_sensitive(p->back, back);
    gtk_widget_set_sensitive(p->forward, forward);
}

void bbbrowser_set_view(int pane_id, int mode)
{
    pane *p = pane_of(pane_id);
    if (!p || mode < 0 || mode > 2)
        return;
    p->building++;
    if (mode != 2 && p->mode != 2 && mode != p->mode) {
        char *paths = selected_paths(selection_of(p, -1));
        p->mode = mode;
        select_paths(selection_of(p, -1), paths);
        g_free(paths);
    }
    p->mode = mode;
    if (mode == 0 && p->icons_dirty)
        icons_rebuild(p);
    else if (mode == 0)
        icons_layout(p);
    static const char *const pages[] = {"icons", "list", "columns"};
    gtk_stack_set_visible_child_name(GTK_STACK(p->stack), pages[mode]);
    for (int i = 0; i < 3; i++)
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(p->view_buttons[i]), i == mode);
    p->building--;
}

void bbbrowser_set_status(int pane_id, const char *text)
{
    pane *p = pane_of(pane_id);
    if (p)
        gtk_label_set_text(GTK_LABEL(p->status), text ? text : "");
}

void bbbrowser_set_search(int pane_id, const char *text)
{
    pane *p = pane_of(pane_id);
    if (!p)
        return;
    p->building++;
    gtk_editable_set_text(GTK_EDITABLE(p->search), text ? text : "");
    p->building--;
}

static void on_path_clicked(GtkButton *b, gpointer data)
{
    pane *p = data;
    emit(BBB_GO, p->id, NULL, 0, g_object_get_data(G_OBJECT(b), "bb-place"));
}

void bbbrowser_set_path(int pane_id, const char *parts)
{
    pane *p = pane_of(pane_id);
    if (!p)
        return;
    GtkWidget *child;
    while ((child = gtk_widget_get_first_child(p->path_box)))
        gtk_box_remove(GTK_BOX(p->path_box), child);
    char **lines = g_strsplit(parts ? parts : "", "\n", -1);
    bool first = true;
    for (char **line = lines; *line; line++) {
        char *tab = strchr(*line, '\t');
        if (!tab)
            continue;
        *tab = 0;
        if (!first) {
            GtkWidget *sep = gtk_image_new_from_icon_name("go-next-symbolic");
            gtk_widget_add_css_class(sep, "dim-label");
            gtk_box_append(GTK_BOX(p->path_box), sep);
        }
        first = false;
        GtkWidget *b = gtk_button_new_with_label(*line);
        gtk_widget_add_css_class(b, "flat");
        g_object_set_data_full(G_OBJECT(b), "bb-place", g_strdup(tab + 1), g_free);
        g_signal_connect(b, "clicked", G_CALLBACK(on_path_clicked), p);
        add_drop_target(b, p);
        gtk_box_append(GTK_BOX(p->path_box), b);
    }
    g_strfreev(lines);
}

void bbbrowser_sidebar_begin(int pane_id)
{
    pane *p = pane_of(pane_id);
    if (!p)
        return;
    p->building++;
    gtk_list_box_remove_all(GTK_LIST_BOX(p->sidebar));
    g_hash_table_remove_all(p->rows);
}

void bbbrowser_sidebar_heading(int pane_id, const char *text)
{
    pane *p = pane_of(pane_id);
    if (!p)
        return;
    GtkWidget *l = gtk_label_new(text);
    gtk_widget_add_css_class(l, "heading");
    gtk_widget_add_css_class(l, "dim-label");
    gtk_label_set_xalign(GTK_LABEL(l), 0);
    gtk_widget_set_margin_top(l, 10);
    gtk_widget_set_margin_start(l, 8);
    GtkWidget *row = gtk_list_box_row_new();
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), l);
    gtk_list_box_row_set_selectable(GTK_LIST_BOX_ROW(row), false);
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), false);
    gtk_list_box_append(GTK_LIST_BOX(p->sidebar), row);
}

void bbbrowser_sidebar_row(int pane_id, const char *path, const char *label, const char *icon_name)
{
    pane *p = pane_of(pane_id);
    if (!p)
        return;
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_margin_start(box, 8);
    gtk_widget_set_margin_top(box, 2);
    gtk_widget_set_margin_bottom(box, 2);
    gtk_box_append(GTK_BOX(box), gtk_image_new_from_icon_name(icon_name ? icon_name : "folder-symbolic"));
    GtkWidget *l = gtk_label_new(label);
    gtk_label_set_xalign(GTK_LABEL(l), 0);
    gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
    gtk_box_append(GTK_BOX(box), l);
    GtkWidget *row = gtk_list_box_row_new();
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), box);
    gtk_widget_set_tooltip_text(row, path);
    g_object_set_data_full(G_OBJECT(row), "bb-place", g_strdup(path), g_free);
    add_drop_target(row, p);
    g_hash_table_replace(p->rows, g_strdup(path), row);
    gtk_list_box_append(GTK_LIST_BOX(p->sidebar), row);
}

void bbbrowser_sidebar_end(int pane_id, const char *selected)
{
    pane *p = pane_of(pane_id);
    if (!p)
        return;
    GtkWidget *row = selected ? g_hash_table_lookup(p->rows, selected) : NULL;
    if (row)
        gtk_list_box_select_row(GTK_LIST_BOX(p->sidebar), GTK_LIST_BOX_ROW(row));
    else
        gtk_list_box_unselect_all(GTK_LIST_BOX(p->sidebar));
    p->building--;
}

static void on_place(GtkListBox *box, GtkListBoxRow *row, gpointer data)
{
    pane *p = data;
    const char *place = row ? g_object_get_data(G_OBJECT(row), "bb-place") : NULL;
    if (!p->building && place)
        emit(BBB_GO, p->id, NULL, 0, place);
}

static void on_search(GtkSearchEntry *entry, gpointer data)
{
    pane *p = data;
    if (!p->building)
        emit(BBB_SEARCH, p->id, NULL, 0, gtk_editable_get_text(GTK_EDITABLE(entry)));
}

static void on_view_toggled(GtkToggleButton *b, gpointer data)
{
    pane *p = data;
    if (p->building || !gtk_toggle_button_get_active(b))
        return;
    emit(BBB_ACTION, p->id, g_object_get_data(G_OBJECT(b), "bb-action"), 0, NULL);
}

/* ---- Folders watched, timers ---- */

static void on_folder_changed(GFileMonitor *m, GFile *file, GFile *other, GFileMonitorEvent event, gpointer data)
{
    if (event == G_FILE_MONITOR_EVENT_CREATED || event == G_FILE_MONITOR_EVENT_DELETED ||
        event == G_FILE_MONITOR_EVENT_MOVED_IN || event == G_FILE_MONITOR_EVENT_MOVED_OUT ||
        event == G_FILE_MONITOR_EVENT_RENAMED || event == G_FILE_MONITOR_EVENT_CHANGES_DONE_HINT ||
        event == G_FILE_MONITOR_EVENT_ATTRIBUTE_CHANGED)
        emit(BBB_CHANGED, GPOINTER_TO_INT(data), NULL, 0, NULL);
}

static void on_kid_folder_changed(GFileMonitor *m, GFile *file, GFile *other, GFileMonitorEvent event, gpointer data)
{
    on_folder_changed(m, file, other, event, data);
}

static void monitor_free(gpointer data)
{
    g_file_monitor_cancel(data);
    g_object_unref(data);
}

void bbbrowser_watch(int pane_id, const char *folder)
{
    pane *p = pane_of(pane_id);
    if (!p)
        return;
    if (p->monitor) {
        g_file_monitor_cancel(p->monitor);
        g_clear_object(&p->monitor);
    }
    GFile *f = g_file_new_for_path(folder);
    p->monitor = g_file_monitor_directory(f, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);
    g_object_unref(f);
    if (p->monitor)
        g_signal_connect(p->monitor, "changed", G_CALLBACK(on_folder_changed), GINT_TO_POINTER(p->id));
}

static gboolean timer_fire(gpointer data)
{
    emit(BBB_TIMER, 0, NULL, GPOINTER_TO_INT(data), NULL);
    return G_SOURCE_REMOVE;
}

void bbbrowser_after(int ms, int token)
{
    if (ms <= 0)
        g_idle_add(timer_fire, GINT_TO_POINTER(token));
    else
        g_timeout_add(ms, timer_fire, GINT_TO_POINTER(token));
}

/* ---- The context menu ---- */

static void menu_flush_section(void)
{
    if (br.sub_section && br.submenu) {
        if (g_menu_model_get_n_items(G_MENU_MODEL(br.sub_section)))
            g_menu_append_section(br.submenu, NULL, G_MENU_MODEL(br.sub_section));
        g_clear_object(&br.sub_section);
    }
    if (br.section && br.menu && !br.submenu) {
        if (g_menu_model_get_n_items(G_MENU_MODEL(br.section)))
            g_menu_append_section(br.menu, NULL, G_MENU_MODEL(br.section));
        g_clear_object(&br.section);
    }
}

void bbbrowser_menu_begin(void)
{
    g_clear_object(&br.menu);
    g_clear_object(&br.section);
    g_clear_object(&br.submenu);
    g_clear_object(&br.sub_section);
    br.menu = g_menu_new();
    br.section = g_menu_new();
}

void bbbrowser_menu_item(const char *label, const char *action, const char *accel)
{
    GMenu *into = br.submenu ? br.sub_section : br.section;
    if (!into)
        return;
    GMenuItem *item = g_menu_item_new(label, NULL);
    g_menu_item_set_action_and_target_value(item, "win.do", g_variant_new_string(action));
    if (accel && *accel)
        g_menu_item_set_attribute(item, "accel", "s", accel);
    g_menu_append_item(into, item);
    g_object_unref(item);
}

void bbbrowser_menu_section(void)
{
    menu_flush_section();
    if (br.submenu)
        br.sub_section = g_menu_new();
    else
        br.section = g_menu_new();
}

void bbbrowser_menu_submenu_begin(const char *label)
{
    if (!br.menu)
        return;
    g_free(br.submenu_label);
    br.submenu_label = g_strdup(label);
    br.submenu = g_menu_new();
    br.sub_section = g_menu_new();
}

void bbbrowser_menu_submenu_end(void)
{
    if (!br.submenu)
        return;
    menu_flush_section();
    g_menu_append_submenu(br.section, br.submenu_label, G_MENU_MODEL(br.submenu));
    g_clear_object(&br.submenu);
}

static void unparent(gpointer widget) { gtk_widget_unparent(widget); }

static void on_popover_closed(GtkPopover *popover, gpointer data)
{
    /* Unparented once its action has run. */
    g_idle_add_once(unparent, popover);
}

void bbbrowser_menu_show(int pane_id)
{
    pane *p = pane_of(pane_id);
    if (!p || !br.menu)
        return;
    menu_flush_section();
    GtkWidget *menu = gtk_popover_menu_new_from_model(G_MENU_MODEL(br.menu));
    g_clear_object(&br.menu);
    GtkWidget *parent = p->menu_widget ? p->menu_widget : p->stack;
    gtk_widget_set_parent(menu, parent);
    gtk_popover_set_has_arrow(GTK_POPOVER(menu), false);
    gtk_widget_set_halign(menu, GTK_ALIGN_START);
    GdkRectangle at = {(int)p->menu_x, (int)p->menu_y, 1, 1};
    gtk_popover_set_pointing_to(GTK_POPOVER(menu), &at);
    g_signal_connect(menu, "closed", G_CALLBACK(on_popover_closed), NULL);
    gtk_popover_popup(GTK_POPOVER(menu));
}

/* ---- Renaming in place ---- */

static void rename_finish(pane *p, bool keep)
{
    if (!p->rename_popover || p->rename_done)
        return;
    p->rename_done = true;
    char *path = g_strdup(p->rename_path), *text = g_strdup(gtk_editable_get_text(GTK_EDITABLE(p->rename_entry)));
    gtk_popover_popdown(GTK_POPOVER(p->rename_popover));
    if (keep)
        emit(BBB_RENAMED, p->id, path, 0, text);
    g_free(path);
    g_free(text);
}

static void on_rename_activate(GtkEntry *e, gpointer data) { rename_finish(data, true); }

static gboolean on_rename_key(GtkEventControllerKey *c, guint keyval, guint keycode, GdkModifierType state,
                              gpointer data)
{
    if (keyval == GDK_KEY_Escape) {
        rename_finish(data, false);
        return true;
    }
    return false;
}

static void on_rename_closed(GtkPopover *popover, gpointer data)
{
    pane *p = data;
    /* Left by a click elsewhere: renamed, as the Finder does. */
    rename_finish(p, true);
    p->rename_popover = NULL;
    p->rename_entry = NULL;
    g_idle_add_once(unparent, popover);
}

static gboolean rename_select(gpointer data)
{
    pane *p = pane_of(GPOINTER_TO_INT(data));
    if (p && p->rename_entry) {
        gtk_widget_grab_focus(p->rename_entry);
        int start = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(p->rename_entry), "bb-start"));
        int end = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(p->rename_entry), "bb-end"));
        gtk_editable_select_region(GTK_EDITABLE(p->rename_entry), start, end);
    }
    return G_SOURCE_REMOVE;
}

void bbbrowser_rename_begin(int pane_id, const char *path, const char *name, int start, int end)
{
    pane *p = pane_of(pane_id);
    if (!p || p->rename_popover)
        return;
    /* Over the item's name where it is drawn, else over the view. */
    GtkWidget *view = p->mode == 0 ? p->canvas : p->mode == 1 ? p->list : p->columns_box, *cell = NULL;
    if (p->mode < 2) {
        BbItem *it = g_hash_table_lookup(p->main.by_path, path);
        if (!it)
            it = g_hash_table_lookup(p->kids, path);
        cell = it ? it->cell[p->mode] : NULL;
    } else {
        for (int c = (int)p->columns->len - 1; c >= 0 && !cell; c--) {
            bb_list *l = g_ptr_array_index(p->columns, c);
            BbItem *it = l->by_path ? g_hash_table_lookup(l->by_path, path) : NULL;
            if (it && it->cell[2]) {
                cell = it->cell[2];
                view = l->view;
            }
        }
    }
    GdkRectangle at = {gtk_widget_get_width(view) / 2, 40, 1, 1};
    graphene_rect_t b;
    if (cell && gtk_widget_compute_bounds(cell, view, &b))
        at = (GdkRectangle){(int)b.origin.x, (int)b.origin.y, (int)b.size.width, (int)b.size.height};
    GtkWidget *popover = gtk_popover_new();
    GtkWidget *entry = gtk_entry_new();
    gtk_editable_set_text(GTK_EDITABLE(entry), name);
    gtk_editable_set_width_chars(GTK_EDITABLE(entry), 24);
    g_object_set_data(G_OBJECT(entry), "bb-start", GINT_TO_POINTER(start));
    g_object_set_data(G_OBJECT(entry), "bb-end", GINT_TO_POINTER(end));
    g_signal_connect(entry, "activate", G_CALLBACK(on_rename_activate), p);
    GtkEventController *keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect(keys, "key-pressed", G_CALLBACK(on_rename_key), p);
    gtk_widget_add_controller(entry, keys);
    gtk_popover_set_child(GTK_POPOVER(popover), entry);
    gtk_widget_set_parent(popover, view);
    gtk_popover_set_pointing_to(GTK_POPOVER(popover), &at);
    gtk_popover_set_position(GTK_POPOVER(popover), GTK_POS_BOTTOM);
    g_signal_connect(popover, "closed", G_CALLBACK(on_rename_closed), p);
    g_free(p->rename_path);
    p->rename_path = g_strdup(path);
    p->rename_popover = popover;
    p->rename_entry = entry;
    p->rename_done = false;
    gtk_popover_popup(GTK_POPOVER(popover));
    g_idle_add(rename_select, GINT_TO_POINTER(p->id));
}

/* ---- Questions and choices ---- */

typedef struct {
    int pane;
    char *token;
} answer_ctx;

static void answered(GObject *source, GAsyncResult *result, gpointer data)
{
    answer_ctx *a = data;
    int i = gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(source), result, NULL);
    emit(BBB_ANSWER, a->pane, a->token, i, NULL);
    g_free(a->token);
    g_free(a);
}

static GtkWindow *window_of(int pane_id)
{
    pane *p = pane_of(pane_id);
    return p ? GTK_WINDOW(p->w->win) : NULL;
}

void bbbrowser_ask(int pane_id, const char *token, const char *message, const char *detail, const char *buttons,
                   int cancel, int def)
{
    GtkAlertDialog *d = gtk_alert_dialog_new("%s", message);
    if (detail && *detail)
        gtk_alert_dialog_set_detail(d, detail);
    char **labels = g_strsplit(buttons ? buttons : "OK", "\n", -1);
    gtk_alert_dialog_set_buttons(d, (const char *const *)labels);
    g_strfreev(labels);
    gtk_alert_dialog_set_cancel_button(d, cancel);
    gtk_alert_dialog_set_default_button(d, def);
    answer_ctx *a = g_new0(answer_ctx, 1);
    a->pane = pane_id;
    a->token = g_strdup(token);
    gtk_alert_dialog_choose(d, window_of(pane_id), NULL, answered, a);
    g_object_unref(d);
}

static void chosen(GObject *source, GAsyncResult *result, gpointer data)
{
    answer_ctx *a = data;
    bool folder = GPOINTER_TO_INT(g_object_get_data(source, "bb-folder"));
    GFile *f = folder ? gtk_file_dialog_select_folder_finish(GTK_FILE_DIALOG(source), result, NULL)
                      : gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source), result, NULL);
    if (f) {
        char *path = g_file_get_path(f);
        if (path)
            emit(BBB_CHOSEN, a->pane, a->token, 0, path);
        g_free(path);
        g_object_unref(f);
    }
    g_object_unref(source);
    g_free(a->token);
    g_free(a);
}

void bbbrowser_choose(int pane_id, const char *token, const char *title, const char *accept, bool folder, const char *start)
{
    GtkFileDialog *d = gtk_file_dialog_new();
    gtk_file_dialog_set_title(d, title);
    if (accept)
        gtk_file_dialog_set_accept_label(d, accept);
    if (start) {
        GFile *f = g_file_new_for_path(start);
        gtk_file_dialog_set_initial_folder(d, f);
        g_object_unref(f);
    }
    g_object_set_data(G_OBJECT(d), "bb-folder", GINT_TO_POINTER(folder));
    answer_ctx *a = g_new0(answer_ctx, 1);
    a->pane = pane_id;
    a->token = g_strdup(token);
    if (folder)
        gtk_file_dialog_select_folder(d, window_of(pane_id), NULL, chosen, a);
    else
        gtk_file_dialog_open(d, window_of(pane_id), NULL, chosen, a);
}

/* ---- The host's own ---- */

bool bbbrowser_open_host(const char *path)
{
    GFile *f = g_file_new_for_path(path);
    char *uri = g_file_get_uri(f);
    g_object_unref(f);
    GdkAppLaunchContext *ctx = gdk_display_get_app_launch_context(gdk_display_get_default());
    GError *e = NULL;
    bool ok = g_app_info_launch_default_for_uri(uri, G_APP_LAUNCH_CONTEXT(ctx), &e);
    if (!ok) {
        fprintf(stderr, "browser: %s can't be opened: %s\n", path, e ? e->message : "no application");
        g_clear_error(&e);
    }
    g_object_unref(ctx);
    g_free(uri);
    return ok;
}

static void shown(GObject *source, GAsyncResult *result, gpointer data)
{
    GVariant *v = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, NULL);
    if (v) {
        g_variant_unref(v);
    } else {
        /* No file manager on the bus: the folder opened instead. */
        bbbrowser_open_host(data);
    }
    g_free(data);
}

void bbbrowser_show_in_files(const char *paths)
{
    char **lines = g_strsplit(paths ? paths : "", "\n", -1);
    GVariantBuilder uris;
    g_variant_builder_init(&uris, G_VARIANT_TYPE("as"));
    char *first = NULL;
    for (char **l = lines; *l; l++) {
        if (!**l)
            continue;
        GFile *f = g_file_new_for_path(*l);
        char *uri = g_file_get_uri(f);
        g_variant_builder_add(&uris, "s", uri);
        g_free(uri);
        g_object_unref(f);
        if (!first)
            first = g_path_get_dirname(*l);
    }
    g_strfreev(lines);
    GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
    if (!bus || !first) {
        GVariant *v = g_variant_builder_end(&uris);
        g_variant_unref(g_variant_ref_sink(v));
        if (first)
            bbbrowser_open_host(first);
        g_free(first);
        g_clear_object(&bus);
        return;
    }
    g_dbus_connection_call(bus, "org.freedesktop.FileManager1", "/org/freedesktop/FileManager1",
                           "org.freedesktop.FileManager1", "ShowItems", g_variant_new("(ass)", &uris, ""), NULL,
                           G_DBUS_CALL_FLAGS_NONE, 5000, NULL, shown, first);
    g_object_unref(bus);
}

void bbbrowser_copy_files(const char *paths, bool cut)
{
    GdkClipboard *cb = gdk_display_get_clipboard(gdk_display_get_default());
    /* GNOME's own form (copy or cut, then the URIs), as its file managers
     * read it, beside the plain list of files. */
    GString *gnome = g_string_new(cut ? "cut" : "copy");
    char **lines = g_strsplit(paths ? paths : "", "\n", -1);
    for (char **l = lines; *l; l++) {
        if (!**l)
            continue;
        GFile *f = g_file_new_for_path(*l);
        char *uri = g_file_get_uri(f);
        g_string_append_printf(gnome, "\n%s", uri);
        g_free(uri);
        g_object_unref(f);
    }
    g_strfreev(lines);
    GBytes *bytes = g_bytes_new(gnome->str, gnome->len);
    GdkContentProvider *parts[] = {
        files_content(paths ? paths : ""),
        gdk_content_provider_new_for_bytes("x-special/gnome-copied-files", bytes),
    };
    g_bytes_unref(bytes);
    g_string_free(gnome, true);
    GdkContentProvider *all = gdk_content_provider_new_union(parts, G_N_ELEMENTS(parts));
    gdk_clipboard_set_content(cb, all);
    g_object_unref(all);
}

static void pasted_gnome(GObject *source, GAsyncResult *result, gpointer data)
{
    int pane_id = GPOINTER_TO_INT(data);
    GInputStream *in = gdk_clipboard_read_finish(GDK_CLIPBOARD(source), result, NULL, NULL);
    if (!in)
        return;
    GByteArray *bytes = g_byte_array_new();
    guint8 buf[4096];
    gssize n;
    while ((n = g_input_stream_read(in, buf, sizeof buf, NULL, NULL)) > 0)
        g_byte_array_append(bytes, buf, (guint)n);
    g_object_unref(in);
    g_byte_array_append(bytes, (const guint8 *)"", 1);
    char **lines = g_strsplit((const char *)bytes->data, "\n", -1);
    g_byte_array_unref(bytes);
    bool cut = lines[0] && !strcmp(g_strstrip(lines[0]), "cut");
    GString *paths = g_string_new(NULL);
    for (char **l = lines[0] ? lines + 1 : lines; *l; l++) {
        char *path = g_filename_from_uri(g_strstrip(*l), NULL, NULL);
        if (path)
            g_string_append_printf(paths, "%s\n", path);
        g_free(path);
    }
    g_strfreev(lines);
    if (paths->len)
        emit(BBB_PASTE, pane_id, NULL, cut, paths->str);
    g_string_free(paths, true);
}

static void pasted_files(GObject *source, GAsyncResult *result, gpointer data)
{
    const GValue *v = gdk_clipboard_read_value_finish(GDK_CLIPBOARD(source), result, NULL);
    if (!v)
        return;
    char *paths = file_list_paths(v);
    if (*paths)
        emit(BBB_PASTE, GPOINTER_TO_INT(data), NULL, 0, paths);
    g_free(paths);
}

void bbbrowser_paste(int pane_id)
{
    GdkClipboard *cb = gdk_display_get_clipboard(gdk_display_get_default());
    GdkContentFormats *formats = gdk_clipboard_get_formats(cb);
    if (gdk_content_formats_contain_mime_type(formats, "x-special/gnome-copied-files")) {
        static const char *mimes[] = {"x-special/gnome-copied-files", NULL};
        gdk_clipboard_read_async(cb, mimes, G_PRIORITY_DEFAULT, NULL, pasted_gnome, GINT_TO_POINTER(pane_id));
    } else if (gdk_content_formats_contain_gtype(formats, GDK_TYPE_FILE_LIST)) {
        gdk_clipboard_read_value_async(cb, GDK_TYPE_FILE_LIST, G_PRIORITY_DEFAULT, NULL, pasted_files,
                                       GINT_TO_POINTER(pane_id));
    }
}

bool bbbrowser_content_kind(const char *path, char *out, size_t size)
{
    char *type = g_content_type_guess(path, NULL, 0, NULL);
    if (!type)
        return false;
    char *description = g_content_type_get_description(type);
    g_free(type);
    if (!description)
        return false;
    snprintf(out, size, "%s", description);
    g_free(description);
    return true;
}

int64_t bbbrowser_birth_time(const char *path)
{
    struct statx x;
    if (statx(AT_FDCWD, path, 0, STATX_BTIME, &x) == 0 && (x.stx_mask & STATX_BTIME))
        return x.stx_btime.tv_sec;
    return -1;
}

bool bbbrowser_mounts(char *out, size_t size)
{
    GVolumeMonitor *m = g_volume_monitor_get();
    if (!m)
        return false;
    GString *s = g_string_new(NULL);
    GList *mounts = g_volume_monitor_get_mounts(m);
    for (GList *l = mounts; l; l = l->next) {
        GMount *mount = l->data;
        if (g_mount_is_shadowed(mount))
            continue;
        GFile *root = g_mount_get_root(mount);
        char *path = g_file_get_path(root), *name = g_mount_get_name(mount);
        if (path && name)
            g_string_append_printf(s, "%s\t%s\n", name, path);
        g_free(path);
        g_free(name);
        g_object_unref(root);
    }
    g_list_free_full(mounts, g_object_unref);
    g_object_unref(m);
    snprintf(out, size, "%s", s->str);
    g_string_free(s, true);
    return true;
}

/* ---- The preview ---- */

static void preview_append(GtkWidget *w)
{
    if (br.preview_box)
        gtk_box_append(GTK_BOX(br.preview_box), w);
}

static gboolean on_preview_close(GtkWindow *win, gpointer data)
{
    int pane_id = br.preview_pane;
    br.preview = NULL;
    br.preview_box = NULL;
    br.preview_pane = 0;
    emit(BBB_PREVIEW_CLOSED, pane_id, NULL, 0, NULL);
    return false;
}

/* The preview's keys: the space bar and Escape close it, the arrows move
 * the selection in its pane (which shows the next item). */
static gboolean on_preview_key(GtkEventControllerKey *c, guint keyval, guint keycode, GdkModifierType state, gpointer data)
{
    if (keyval == GDK_KEY_space || keyval == GDK_KEY_Escape) {
        bbbrowser_preview_close();
        return true;
    }
    int dir = keyval == GDK_KEY_Up ? 0 : keyval == GDK_KEY_Down ? 1 : keyval == GDK_KEY_Left ? 2 : keyval == GDK_KEY_Right ? 3 : -1;
    if (dir < 0)
        return false;
    emit(BBB_PREVIEW_KEY, br.preview_pane, NULL, dir, NULL);
    return true;
}

void bbbrowser_preview_begin(int pane_id, const char *title, const uint8_t *rgba, int size, const char *icon_name,
                             const char *name, const char *kind)
{
    if (!br.ready)
        return;
    if (!br.preview) {
        br.preview = gtk_window_new();
        gtk_window_set_default_size(GTK_WINDOW(br.preview), 560, 640);
        g_signal_connect(br.preview, "close-request", G_CALLBACK(on_preview_close), NULL);
        GtkEventController *keys = gtk_event_controller_key_new();
        gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
        g_signal_connect(keys, "key-pressed", G_CALLBACK(on_preview_key), NULL);
        gtk_widget_add_controller(br.preview, keys);
        GtkWindow *owner = window_of(pane_id);
        if (owner)
            gtk_window_set_transient_for(GTK_WINDOW(br.preview), owner);
    }
    br.preview_pane = pane_id;
    gtk_window_set_title(GTK_WINDOW(br.preview), title);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_margin_start(box, 18);
    gtk_widget_set_margin_end(box, 18);
    gtk_widget_set_margin_top(box, 18);
    gtk_widget_set_margin_bottom(box, 18);
    GtkWidget *header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
    GdkTexture *t = texture(rgba, size);
    GtkWidget *img = t ? gtk_image_new_from_paintable(GDK_PAINTABLE(t)) : gtk_image_new_from_icon_name(icon_name ? icon_name : "text-x-generic");
    if (t)
        g_object_unref(t);
    gtk_image_set_pixel_size(GTK_IMAGE(img), 64);
    gtk_box_append(GTK_BOX(header), img);
    GtkWidget *names = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_valign(names, GTK_ALIGN_CENTER);
    GtkWidget *n = gtk_label_new(name);
    gtk_widget_add_css_class(n, "bb-preview-title");
    gtk_label_set_xalign(GTK_LABEL(n), 0);
    gtk_label_set_wrap(GTK_LABEL(n), true);
    gtk_box_append(GTK_BOX(names), n);
    GtkWidget *k = gtk_label_new(kind);
    gtk_widget_add_css_class(k, "dim-label");
    gtk_label_set_xalign(GTK_LABEL(k), 0);
    gtk_box_append(GTK_BOX(names), k);
    gtk_box_append(GTK_BOX(header), names);
    gtk_box_append(GTK_BOX(box), header);
    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), box);
    gtk_window_set_child(GTK_WINDOW(br.preview), scroll);
    br.preview_box = box;
}

void bbbrowser_preview_facts(const char *facts)
{
    if (!br.preview_box)
        return;
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
    gtk_grid_set_row_spacing(GTK_GRID(grid), 3);
    char **lines = g_strsplit(facts ? facts : "", "\n", -1);
    int row = 0;
    for (char **line = lines; *line; line++) {
        char *tab = strchr(*line, '\t');
        if (!tab)
            continue;
        *tab = 0;
        GtkWidget *l = gtk_label_new(*line);
        gtk_widget_add_css_class(l, "dim-label");
        gtk_label_set_xalign(GTK_LABEL(l), 1);
        gtk_widget_set_valign(l, GTK_ALIGN_START);
        GtkWidget *v = gtk_label_new(tab + 1);
        gtk_label_set_xalign(GTK_LABEL(v), 0);
        gtk_label_set_wrap(GTK_LABEL(v), true);
        gtk_label_set_wrap_mode(GTK_LABEL(v), PANGO_WRAP_WORD_CHAR);
        gtk_widget_set_hexpand(v, true);
        gtk_grid_attach(GTK_GRID(grid), l, 0, row, 1, 1);
        gtk_grid_attach(GTK_GRID(grid), v, 1, row, 1, 1);
        row++;
    }
    g_strfreev(lines);
    preview_append(grid);
}

void bbbrowser_preview_heading(const char *text)
{
    GtkWidget *l = gtk_label_new(text);
    gtk_widget_add_css_class(l, "bb-preview-heading");
    gtk_widget_add_css_class(l, "dim-label");
    gtk_label_set_xalign(GTK_LABEL(l), 0);
    preview_append(l);
}

void bbbrowser_preview_text(const char *text)
{
    GtkWidget *tv = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(tv), false);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(tv), false);
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(tv), true);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(tv), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(tv), 6);
    gtk_text_view_set_top_margin(GTK_TEXT_VIEW(tv), 6);
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(tv)), text ? text : "", -1);
    GtkWidget *frame = gtk_frame_new(NULL);
    gtk_frame_set_child(GTK_FRAME(frame), tv);
    preview_append(frame);
}

static void preview_figure(GdkTexture *t, const char *caption)
{
    if (!t)
        return;
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_halign(box, GTK_ALIGN_START);
    GtkWidget *pic = gtk_picture_new_for_paintable(GDK_PAINTABLE(t));
    gtk_picture_set_can_shrink(GTK_PICTURE(pic), true);
    gtk_picture_set_content_fit(GTK_PICTURE(pic), GTK_CONTENT_FIT_SCALE_DOWN);
    /* As large as it is, made smaller only to fit, as macOS's preview page
     * shows it. */
    int w = gdk_texture_get_width(t), h = gdk_texture_get_height(t);
    if (w > 500) {
        h = h * 500 / w;
        w = 500;
    }
    gtk_widget_set_size_request(pic, w, h);
    gtk_box_append(GTK_BOX(box), pic);
    if (caption && *caption) {
        GtkWidget *c = gtk_label_new(caption);
        gtk_widget_add_css_class(c, "dim-label");
        gtk_widget_add_css_class(c, "caption");
        gtk_label_set_xalign(GTK_LABEL(c), 0);
        gtk_box_append(GTK_BOX(box), c);
    }
    preview_append(box);
    g_object_unref(t);
}

void bbbrowser_preview_picture(const uint8_t *data, size_t length, const char *caption)
{
    if (!br.preview_box || !data || !length)
        return;
    GBytes *bytes = g_bytes_new(data, length);
    preview_figure(gdk_texture_new_from_bytes(bytes, NULL), caption);
    g_bytes_unref(bytes);
}

void bbbrowser_preview_picture_file(const char *path, const char *caption)
{
    if (!br.preview_box || !path)
        return;
    GFile *f = g_file_new_for_path(path);
    preview_figure(gdk_texture_new_from_file(f, NULL), caption);
    g_object_unref(f);
}

void bbbrowser_preview_sound(const char *path, const char *caption)
{
    if (!br.preview_box || !path)
        return;
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    GtkMediaStream *stream = gtk_media_file_new_for_filename(path);
    GtkWidget *controls = gtk_media_controls_new(stream);
    g_object_unref(stream);
    gtk_widget_set_size_request(controls, 320, -1);
    gtk_widget_set_halign(controls, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(box), controls);
    GtkWidget *c = gtk_label_new(caption);
    gtk_widget_add_css_class(c, "dim-label");
    gtk_widget_add_css_class(c, "caption");
    gtk_label_set_xalign(GTK_LABEL(c), 0);
    gtk_box_append(GTK_BOX(box), c);
    preview_append(box);
}

void bbbrowser_preview_table(const char *rows)
{
    if (!br.preview_box)
        return;
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(grid), 14);
    gtk_grid_set_row_spacing(GTK_GRID(grid), 2);
    char **lines = g_strsplit(rows ? rows : "", "\n", -1);
    int r = 0;
    for (char **line = lines; *line; line++) {
        if (!**line)
            continue;
        char **cells = g_strsplit(*line, "\t", -1);
        for (int c = 0; cells[c]; c++) {
            GtkWidget *l = gtk_label_new(cells[c]);
            gtk_label_set_xalign(GTK_LABEL(l), 0);
            gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
            if (r == 0)
                gtk_widget_add_css_class(l, "heading");
            if (c == 0 && r > 0)
                gtk_widget_add_css_class(l, "monospace");
            gtk_grid_attach(GTK_GRID(grid), l, c, r, 1, 1);
        }
        g_strfreev(cells);
        r++;
    }
    g_strfreev(lines);
    preview_append(grid);
}

void bbbrowser_preview_end(void)
{
    if (br.preview)
        gtk_window_present(GTK_WINDOW(br.preview));
}

bool bbbrowser_preview_shown(void) { return br.preview != NULL; }

void bbbrowser_preview_close(void)
{
    if (br.preview)
        gtk_window_close(GTK_WINDOW(br.preview));
}

/* ---- Get Info ---- */

typedef struct {
    int id;
    char *key;
    GtkWidget *win, *grid;
    int row;
    GHashTable *fields; /* field -> widget */
    bool building;
} info_window;

static info_window *info_of(int id) { return br.infos ? g_hash_table_lookup(br.infos, GINT_TO_POINTER(id)) : NULL; }

static void info_emit_text(info_window *iw, GtkWidget *w, const char *field, const char *text)
{
    const char *last = g_object_get_data(G_OBJECT(w), "bb-last");
    if (last && !strcmp(last, text))
        return;
    g_object_set_data_full(G_OBJECT(w), "bb-last", g_strdup(text), g_free);
    emit(BBB_INFO, iw->id, field, 0, text);
}

static void info_entry_done(GtkWidget *entry)
{
    info_window *iw = info_of(GPOINTER_TO_INT(g_object_get_data(G_OBJECT(entry), "bb-info")));
    if (iw && !iw->building)
        info_emit_text(iw, entry, g_object_get_data(G_OBJECT(entry), "bb-field"), gtk_editable_get_text(GTK_EDITABLE(entry)));
}

static void on_info_entry(GtkEntry *e, gpointer data) { info_entry_done(GTK_WIDGET(e)); }

static void on_info_leave(GtkEventControllerFocus *c, gpointer data)
{
    GtkWidget *w = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(c));
    if (GTK_IS_TEXT_VIEW(w)) {
        info_window *iw = info_of(GPOINTER_TO_INT(g_object_get_data(G_OBJECT(w), "bb-info")));
        GtkTextBuffer *b = gtk_text_view_get_buffer(GTK_TEXT_VIEW(w));
        GtkTextIter s, e;
        gtk_text_buffer_get_bounds(b, &s, &e);
        char *text = gtk_text_buffer_get_text(b, &s, &e, false);
        if (iw && !iw->building)
            info_emit_text(iw, w, g_object_get_data(G_OBJECT(w), "bb-field"), text);
        g_free(text);
    } else {
        info_entry_done(w);
    }
}

static void on_info_choice(GObject *dd, GParamSpec *spec, gpointer data)
{
    info_window *iw = info_of(GPOINTER_TO_INT(data));
    if (iw && !iw->building)
        emit(BBB_INFO, iw->id, g_object_get_data(dd, "bb-field"), (int)gtk_drop_down_get_selected(GTK_DROP_DOWN(dd)), NULL);
}

static void on_info_check(GtkCheckButton *b, gpointer data)
{
    info_window *iw = info_of(GPOINTER_TO_INT(data));
    if (iw && !iw->building)
        emit(BBB_INFO, iw->id, g_object_get_data(G_OBJECT(b), "bb-field"), gtk_check_button_get_active(b), NULL);
}

static gboolean on_info_close(GtkWindow *w, gpointer data)
{
    int id = GPOINTER_TO_INT(data);
    info_window *iw = info_of(id);
    if (!iw)
        return false;
    /* What is being typed is kept. */
    GHashTableIter it;
    gpointer key, value;
    g_hash_table_iter_init(&it, iw->fields);
    while (g_hash_table_iter_next(&it, &key, &value)) {
        if (GTK_IS_TEXT_VIEW(value) || GTK_IS_ENTRY(value)) {
            GtkEventController *c = g_object_get_data(G_OBJECT(value), "bb-focus");
            if (c)
                on_info_leave(GTK_EVENT_CONTROLLER_FOCUS(c), NULL);
        }
    }
    emit(BBB_INFO_CLOSED, id, NULL, 0, NULL);
    g_hash_table_remove(br.infos, GINT_TO_POINTER(id));
    return false;
}

static void info_free(gpointer data)
{
    info_window *iw = data;
    g_free(iw->key);
    g_hash_table_destroy(iw->fields);
    g_free(iw);
}

int bbbrowser_info_begin(const char *key, const char *title, const uint8_t *rgba, int size, const char *icon_name,
                         const char *name, const char *subtitle)
{
    if (!br.infos)
        return 0;
    GHashTableIter it;
    gpointer k, v;
    g_hash_table_iter_init(&it, br.infos);
    while (g_hash_table_iter_next(&it, &k, &v)) {
        info_window *iw = v;
        if (!strcmp(iw->key, key)) {
            gtk_window_present(GTK_WINDOW(iw->win));
            return 0;
        }
    }
    info_window *iw = g_new0(info_window, 1);
    iw->id = ++br.next_id;
    iw->key = g_strdup(key);
    iw->fields = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    iw->building = true;
    iw->win = gtk_window_new();
    gtk_window_set_title(GTK_WINDOW(iw->win), title);
    gtk_window_set_default_size(GTK_WINDOW(iw->win), 340, -1);
    gtk_window_set_resizable(GTK_WINDOW(iw->win), false);
    g_signal_connect(iw->win, "close-request", G_CALLBACK(on_info_close), GINT_TO_POINTER(iw->id));
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_margin_start(box, 16);
    gtk_widget_set_margin_end(box, 16);
    gtk_widget_set_margin_top(box, 16);
    gtk_widget_set_margin_bottom(box, 16);
    GtkWidget *header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GdkTexture *t = texture(rgba, size);
    GtkWidget *img = t ? gtk_image_new_from_paintable(GDK_PAINTABLE(t)) : gtk_image_new_from_icon_name(icon_name ? icon_name : "text-x-generic");
    if (t)
        g_object_unref(t);
    gtk_image_set_pixel_size(GTK_IMAGE(img), 48);
    gtk_box_append(GTK_BOX(header), img);
    GtkWidget *names = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    GtkWidget *n = gtk_label_new(name);
    gtk_widget_add_css_class(n, "heading");
    gtk_label_set_xalign(GTK_LABEL(n), 0);
    gtk_label_set_ellipsize(GTK_LABEL(n), PANGO_ELLIPSIZE_MIDDLE);
    gtk_box_append(GTK_BOX(names), n);
    GtkWidget *s = gtk_label_new(subtitle);
    gtk_widget_add_css_class(s, "dim-label");
    gtk_label_set_xalign(GTK_LABEL(s), 0);
    gtk_box_append(GTK_BOX(names), s);
    gtk_widget_set_valign(names, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(header), names);
    gtk_box_append(GTK_BOX(box), header);
    iw->grid = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(iw->grid), 8);
    gtk_grid_set_row_spacing(GTK_GRID(iw->grid), 6);
    gtk_box_append(GTK_BOX(box), iw->grid);
    gtk_window_set_child(GTK_WINDOW(iw->win), box);
    g_object_set_data(G_OBJECT(iw->win), "bb-box", box);
    g_hash_table_replace(br.infos, GINT_TO_POINTER(iw->id), iw);
    return iw->id;
}

static void info_attach(info_window *iw, const char *label, GtkWidget *value)
{
    GtkWidget *l = gtk_label_new(label);
    gtk_widget_add_css_class(l, "dim-label");
    gtk_label_set_xalign(GTK_LABEL(l), 1);
    gtk_widget_set_valign(l, GTK_ALIGN_START);
    gtk_grid_attach(GTK_GRID(iw->grid), l, 0, iw->row, 1, 1);
    gtk_widget_set_hexpand(value, true);
    gtk_grid_attach(GTK_GRID(iw->grid), value, 1, iw->row, 1, 1);
    iw->row++;
}

static void info_field(info_window *iw, GtkWidget *w, const char *field)
{
    g_object_set_data_full(G_OBJECT(w), "bb-field", g_strdup(field), g_free);
    g_object_set_data(G_OBJECT(w), "bb-info", GINT_TO_POINTER(iw->id));
    g_hash_table_replace(iw->fields, g_strdup(field), w);
}

void bbbrowser_info_row(int info, const char *label, const char *value)
{
    info_window *iw = info_of(info);
    if (!iw)
        return;
    GtkWidget *v = gtk_label_new(value);
    gtk_label_set_xalign(GTK_LABEL(v), 0);
    gtk_label_set_wrap(GTK_LABEL(v), true);
    gtk_label_set_wrap_mode(GTK_LABEL(v), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_max_width_chars(GTK_LABEL(v), 32);
    gtk_label_set_selectable(GTK_LABEL(v), true);
    info_attach(iw, label, v);
}

void bbbrowser_info_entry(int info, const char *field, const char *label, const char *value, const char *placeholder)
{
    info_window *iw = info_of(info);
    if (!iw)
        return;
    GtkWidget *e = gtk_entry_new();
    gtk_editable_set_text(GTK_EDITABLE(e), value ? value : "");
    gtk_editable_set_width_chars(GTK_EDITABLE(e), 6);
    gtk_editable_set_max_width_chars(GTK_EDITABLE(e), 6);
    gtk_widget_set_halign(e, GTK_ALIGN_START);
    if (placeholder)
        gtk_entry_set_placeholder_text(GTK_ENTRY(e), placeholder);
    g_object_set_data_full(G_OBJECT(e), "bb-last", g_strdup(value ? value : ""), g_free);
    info_field(iw, e, field);
    g_signal_connect(e, "activate", G_CALLBACK(on_info_entry), NULL);
    GtkEventController *focus = gtk_event_controller_focus_new();
    g_signal_connect(focus, "leave", G_CALLBACK(on_info_leave), NULL);
    gtk_widget_add_controller(e, focus);
    g_object_set_data(G_OBJECT(e), "bb-focus", focus);
    info_attach(iw, label, e);
}

void bbbrowser_info_choice(int info, const char *field, const char *label, const char *choices, int selected)
{
    info_window *iw = info_of(info);
    if (!iw)
        return;
    char **labels = g_strsplit(choices ? choices : "", "\n", -1);
    GtkWidget *dd = gtk_drop_down_new_from_strings((const char *const *)labels);
    g_strfreev(labels);
    gtk_drop_down_set_selected(GTK_DROP_DOWN(dd), selected >= 0 ? (guint)selected : GTK_INVALID_LIST_POSITION);
    gtk_widget_set_halign(dd, GTK_ALIGN_START);
    info_field(iw, dd, field);
    g_signal_connect(dd, "notify::selected", G_CALLBACK(on_info_choice), GINT_TO_POINTER(iw->id));
    info_attach(iw, label, dd);
}

void bbbrowser_info_check(int info, const char *field, const char *label, bool on)
{
    info_window *iw = info_of(info);
    if (!iw)
        return;
    GtkWidget *b = gtk_check_button_new_with_label(label);
    gtk_check_button_set_active(GTK_CHECK_BUTTON(b), on);
    info_field(iw, b, field);
    g_signal_connect(b, "toggled", G_CALLBACK(on_info_check), GINT_TO_POINTER(iw->id));
    info_attach(iw, "", b);
}

void bbbrowser_info_set_check(int info, const char *field, bool on)
{
    info_window *iw = info_of(info);
    GtkWidget *b = iw ? g_hash_table_lookup(iw->fields, field) : NULL;
    if (!b || !GTK_IS_CHECK_BUTTON(b))
        return;
    iw->building = true;
    gtk_check_button_set_active(GTK_CHECK_BUTTON(b), on);
    iw->building = false;
}

void bbbrowser_info_comment(int info, const char *field, const char *label, const char *text)
{
    info_window *iw = info_of(info);
    if (!iw)
        return;
    GtkWidget *box = g_object_get_data(G_OBJECT(iw->win), "bb-box");
    GtkWidget *l = gtk_label_new(label);
    gtk_widget_add_css_class(l, "dim-label");
    gtk_label_set_xalign(GTK_LABEL(l), 0);
    gtk_box_append(GTK_BOX(box), l);
    GtkWidget *tv = gtk_text_view_new();
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(tv), GTK_WRAP_WORD_CHAR);
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(tv)), text ? text : "", -1);
    g_object_set_data_full(G_OBJECT(tv), "bb-last", g_strdup(text ? text : ""), g_free);
    info_field(iw, tv, field);
    GtkEventController *focus = gtk_event_controller_focus_new();
    g_signal_connect(focus, "leave", G_CALLBACK(on_info_leave), NULL);
    gtk_widget_add_controller(tv, focus);
    g_object_set_data(G_OBJECT(tv), "bb-focus", focus);
    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), tv);
    gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(scroll), 70);
    gtk_widget_add_css_class(scroll, "frame");
    gtk_box_append(GTK_BOX(box), scroll);
}

void bbbrowser_info_note(int info, const char *text)
{
    info_window *iw = info_of(info);
    if (!iw)
        return;
    GtkWidget *box = g_object_get_data(G_OBJECT(iw->win), "bb-box");
    GtkWidget *l = gtk_label_new(text);
    gtk_widget_add_css_class(l, "dim-label");
    gtk_widget_add_css_class(l, "caption");
    gtk_label_set_xalign(GTK_LABEL(l), 0);
    gtk_label_set_wrap(GTK_LABEL(l), true);
    gtk_label_set_max_width_chars(GTK_LABEL(l), 40);
    gtk_box_append(GTK_BOX(box), l);
}

void bbbrowser_info_end(int info)
{
    info_window *iw = info_of(info);
    if (!iw)
        return;
    iw->building = false;
    gtk_window_present(GTK_WINDOW(iw->win));
}

void bbbrowser_info_close(int info)
{
    info_window *iw = info_of(info);
    if (iw)
        gtk_window_close(GTK_WINDOW(iw->win));
}

/* ---- Windows and panes ---- */

/* When its widgets are gone (the tab's page finalized). */
static void pane_free(gpointer data)
{
    pane *p = data;
    if (p->monitor) {
        g_file_monitor_cancel(p->monitor);
        g_object_unref(p->monitor);
    }
    while (p->columns->len) {
        bb_list *l = g_ptr_array_steal_index(p->columns, p->columns->len - 1);
        g_clear_object(&l->sel);
        g_clear_object(&l->store);
        if (l->by_path)
            g_hash_table_destroy(l->by_path);
        g_free(l);
    }
    g_ptr_array_unref(p->columns);
    if (p->icons_layout_source)
        g_source_remove(p->icons_layout_source);
    g_hash_table_destroy(p->icon_cells);
    if (p->band_before)
        gtk_bitset_unref(p->band_before);
    g_hash_table_destroy(p->kid_monitors);
    g_hash_table_destroy(p->kids);
    g_clear_object(&p->tree);
    if (br.drag_pane == p)
        br.drag_pane = NULL;
    g_hash_table_destroy(p->rows);
    g_hash_table_destroy(p->main.by_path);
    g_clear_object(&p->main.sel);
    g_clear_object(&p->list_sel);
    g_clear_object(&p->main.store);
    if (p->added)
        g_ptr_array_unref(p->added);
    g_free(p->location);
    g_free(p->title);
    g_free(p->rename_path);
    g_free(p);
}

static void window_gone(bb_window *w)
{
    (void)w; /* freed with its window */
    br.windows--;
    if (br.windows <= 0)
        g_main_context_wakeup(NULL);
}

/* The pane's tab taken away; its window with it, when it was the last. */
static void pane_remove(pane *p, bool closing_window)
{
    int id = p->id;
    bb_window *w = p->w;
    if (p->rename_popover)
        gtk_popover_popdown(GTK_POPOVER(p->rename_popover));
    g_hash_table_steal(br.panes, GINT_TO_POINTER(id));
    w->panes--;
    if (!closing_window) {
        int n = gtk_notebook_page_num(GTK_NOTEBOOK(w->notebook), p->root);
        if (n >= 0)
            gtk_notebook_remove_page(GTK_NOTEBOOK(w->notebook), n);
        gtk_notebook_set_show_tabs(GTK_NOTEBOOK(w->notebook), w->panes > 1);
    }
    emit(BBB_CLOSED, id, NULL, 0, NULL);
    if (!closing_window && w->panes <= 0) {
        gtk_window_destroy(GTK_WINDOW(w->win));
        window_gone(w);
    }
}

void bbbrowser_pane_close(int pane_id)
{
    pane *p = pane_of(pane_id);
    if (p)
        pane_remove(p, false);
}

static gboolean on_window_close(GtkWindow *win, gpointer data)
{
    bb_window *w = data;
    GPtrArray *mine = g_ptr_array_new();
    GHashTableIter it;
    gpointer k, v;
    g_hash_table_iter_init(&it, br.panes);
    while (g_hash_table_iter_next(&it, &k, &v))
        if (((pane *)v)->w == w)
            g_ptr_array_add(mine, v);
    for (guint i = 0; i < mine->len; i++)
        pane_remove(g_ptr_array_index(mine, i), true);
    g_ptr_array_unref(mine);
    window_gone(w);
    return false; /* destroyed by GTK */
}

static void on_switch_page(GtkNotebook *nb, GtkWidget *page, guint n, gpointer data)
{
    bb_window *w = data;
    pane *p = g_object_get_data(G_OBJECT(page), "bb-pane");
    if (p && p->title)
        gtk_window_set_title(GTK_WINDOW(w->win), p->title);
}

static void on_tab_close(GtkButton *b, gpointer data)
{
    pane *p = pane_of(GPOINTER_TO_INT(data));
    if (p)
        pane_remove(p, false);
}

/* win.do: a menu item, toolbar button or key, for the window's pane. */
static void on_do(GSimpleAction *a, GVariant *parameter, gpointer data)
{
    bb_window *w = data;
    pane *p = current_pane(w);
    const char *name = g_variant_get_string(parameter, NULL);
    if (!p)
        return;
    if (!strcmp(name, "search")) {
        gtk_widget_grab_focus(p->search);
    } else if (!strcmp(name, "close")) {
        pane_remove(p, false);
    } else {
        emit(BBB_ACTION, p->id, name, 0, NULL);
    }
}

static void shortcut(GtkEventController *c, const char *keys, const char *action)
{
    GtkShortcut *s = gtk_shortcut_new(gtk_shortcut_trigger_parse_string(keys), gtk_named_action_new("win.do"));
    gtk_shortcut_set_arguments(s, g_variant_new_string(action));
    gtk_shortcut_controller_add_shortcut(GTK_SHORTCUT_CONTROLLER(c), s);
}

static void menu_add(GMenu *menu, const char *label, const char *action, const char *accel)
{
    GMenuItem *item = g_menu_item_new(label, NULL);
    g_menu_item_set_action_and_target_value(item, "win.do", g_variant_new_string(action));
    if (accel)
        g_menu_item_set_attribute(item, "accel", "s", accel);
    g_menu_append_item(menu, item);
    g_object_unref(item);
}

/* The keys, as the menus show them. */
static const struct {
    const char *keys, *action;
} keys[] = {
    {"<Control>n", "new-window"},   {"<Control>t", "new-tab"},        {"<Control>w", "close"},
    {"<Control>q", "quit"},         {"<Control>o", "open"},           {"<Control>i", "info"},
    {"<Alt>Return", "info"},        {"F2", "rename"},                 {"<Control>d", "duplicate"},
    {"<Control>m", "alias"},        {"<Control>r", "original"},       {"Delete", "trash"},
    {"<Control>BackSpace", "trash-or-put-back"}, {"<Control><Shift>n", "new-folder"},
    {"<Control>c", "copy"},         {"<Control>x", "cut"},            {"<Control>v", "paste"},
    {"<Control>1", "view-icons"},   {"<Control>2", "view-list"},      {"<Control>3", "view-columns"},
    {"<Alt>Left", "back"},          {"<Alt>Right", "forward"},        {"<Alt>Up", "up"},
    {"<Control>bracketleft", "back"}, {"<Control>bracketright", "forward"},
    {"<Control><Shift>l", "go-library"}, {"<Control><Shift>c", "go-disk"}, {"<Control><Shift>h", "go-home"},
    {"<Control>h", "hidden"},       {"<Control><Shift>period", "hidden"}, {"<Control>f", "search"},
    {"F5", "refresh"},             {"<Control>y", "preview"},
};

/* The space bar previews the selection, as Quick Look's: wherever the keys
 * are, but in a field being typed in. */
static gboolean on_window_key(GtkEventControllerKey *c, guint keyval, guint keycode, GdkModifierType state, gpointer data)
{
    bb_window *w = data;
    if (keyval != GDK_KEY_space || (state & (GDK_CONTROL_MASK | GDK_ALT_MASK | GDK_SHIFT_MASK)))
        return false;
    GtkWidget *focus = gtk_root_get_focus(GTK_ROOT(w->win));
    for (GtkWidget *f = focus; f; f = gtk_widget_get_parent(f))
        if (GTK_IS_EDITABLE(f) || GTK_IS_TEXT_VIEW(f))
            return false;
    pane *p = current_pane(w);
    if (p)
        emit(BBB_ACTION, p->id, "preview", 0, NULL);
    return p != NULL;
}

/* Ctrl+Shift+O, Get Software, as from the shell and a Get Software window:
 * taken in the capture phase, once a press, through gtkweb.c's latch for
 * the process (a held key's repeats, here or in the window it opens, are
 * not more presses). */
static gboolean on_web_key(GtkEventControllerKey *c, guint keyval, guint keycode, GdkModifierType state, gpointer data)
{
    bb_window *w = data;
    GdkModifierType mods = state & (GDK_CONTROL_MASK | GDK_SHIFT_MASK | GDK_ALT_MASK | GDK_SUPER_MASK);
    if ((keyval != GDK_KEY_O && keyval != GDK_KEY_o) || mods != (GDK_CONTROL_MASK | GDK_SHIFT_MASK))
        return false;
    pane *p = current_pane(w);
    if (bbweb_new_window_key(keyval, state, gtk_event_controller_get_current_event_time(GTK_EVENT_CONTROLLER(c)), true))
        emit(BBB_ACTION, p ? p->id : 0, "get-software", 0, NULL);
    return true;
}

static void on_web_key_up(GtkEventControllerKey *c, guint keyval, guint keycode, GdkModifierType state, gpointer data)
{
    bbweb_new_window_key(keyval, state, gtk_event_controller_get_current_event_time(GTK_EVENT_CONTROLLER(c)), false);
}

static GMenuModel *window_menu(void)
{
    GMenu *menu = g_menu_new(), *file = g_menu_new(), *go = g_menu_new(), *view = g_menu_new(), *last = g_menu_new();
    menu_add(file, "New Window", "new-window", "<Control>n");
    menu_add(file, "New Tab", "new-tab", "<Control>t");
    menu_add(file, "New Folder", "new-folder", "<Control><Shift>n");
    menu_add(file, "Close Tab", "close", "<Control>w");
    menu_add(file, "Get Software…", "get-software", "<Control><Shift>o");
    menu_add(go, "Back", "back", "<Alt>Left");
    menu_add(go, "Forward", "forward", "<Alt>Right");
    menu_add(go, "Enclosing Folder", "up", "<Alt>Up");
    menu_add(go, "Library", "go-library", "<Control><Shift>l");
    menu_add(go, "Macintosh HD", "go-disk", "<Control><Shift>c");
    menu_add(go, "Home", "go-home", "<Control><Shift>h");
    menu_add(go, "Trash", "go-trash", NULL);
    menu_add(view, "as Icons", "view-icons", "<Control>1");
    menu_add(view, "as List", "view-list", "<Control>2");
    menu_add(view, "as Columns", "view-columns", "<Control>3");
    menu_add(view, "Clean Up", "clean-up", NULL);
    menu_add(view, "Clean Up By Name", "clean-up-name", NULL);
    menu_add(view, "Preview", "preview", "<Control>y");
    menu_add(view, "Show or Hide Hidden Files", "hidden", "<Control>h");
    menu_add(view, "Refresh", "refresh", "F5");
    menu_add(last, "Close All Browser Windows", "quit", "<Control>q");
    g_menu_append_section(menu, NULL, G_MENU_MODEL(file));
    g_menu_append_submenu(menu, "Go", G_MENU_MODEL(go));
    g_menu_append_submenu(menu, "View", G_MENU_MODEL(view));
    g_menu_append_section(menu, NULL, G_MENU_MODEL(last));
    g_object_unref(file);
    g_object_unref(go);
    g_object_unref(view);
    g_object_unref(last);
    return G_MENU_MODEL(menu);
}

static bb_window *window_new(void)
{
    bb_window *w = g_new0(bb_window, 1);
    w->win = gtk_window_new();
    g_object_set_data_full(G_OBJECT(w->win), "bb-window", w, g_free);
    gtk_widget_add_css_class(w->win, "bb-browser");
    gtk_window_set_title(GTK_WINDOW(w->win), "Blue Box Browser");
    gtk_window_set_default_size(GTK_WINDOW(w->win), 1000, 640);
    g_signal_connect(w->win, "close-request", G_CALLBACK(on_window_close), w);
    GSimpleActionGroup *actions = g_simple_action_group_new();
    GSimpleAction *a = g_simple_action_new("do", G_VARIANT_TYPE_STRING);
    g_signal_connect(a, "activate", G_CALLBACK(on_do), w);
    g_action_map_add_action(G_ACTION_MAP(actions), G_ACTION(a));
    g_object_unref(a);
    gtk_widget_insert_action_group(w->win, "win", G_ACTION_GROUP(actions));
    g_object_unref(actions);
    GtkEventController *c = gtk_shortcut_controller_new();
    for (size_t i = 0; i < G_N_ELEMENTS(keys); i++)
        shortcut(c, keys[i].keys, keys[i].action);
    gtk_widget_add_controller(w->win, c);
    GtkEventController *space = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(space, GTK_PHASE_CAPTURE);
    g_signal_connect(space, "key-pressed", G_CALLBACK(on_window_key), w);
    gtk_widget_add_controller(w->win, space);
    GtkEventController *web = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(web, GTK_PHASE_CAPTURE);
    g_signal_connect(web, "key-pressed", G_CALLBACK(on_web_key), w);
    g_signal_connect(web, "key-released", G_CALLBACK(on_web_key_up), NULL);
    gtk_widget_add_controller(w->win, web);

    GtkWidget *bar = gtk_header_bar_new();
    GtkWidget *tab = gtk_button_new_from_icon_name("tab-new-symbolic");
    gtk_actionable_set_detailed_action_name(GTK_ACTIONABLE(tab), "win.do::new-tab");
    gtk_widget_set_tooltip_text(tab, "New Tab (Ctrl+T)");
    GtkWidget *menu_button = gtk_menu_button_new();
    gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(menu_button), "open-menu-symbolic");
    GMenuModel *model = window_menu();
    gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(menu_button), model);
    g_object_unref(model);
    gtk_widget_set_tooltip_text(menu_button, "Menu");
    gtk_header_bar_pack_end(GTK_HEADER_BAR(bar), menu_button);
    gtk_header_bar_pack_end(GTK_HEADER_BAR(bar), tab);
    gtk_window_set_titlebar(GTK_WINDOW(w->win), bar);

    w->notebook = gtk_notebook_new();
    gtk_notebook_set_show_border(GTK_NOTEBOOK(w->notebook), false);
    gtk_notebook_set_show_tabs(GTK_NOTEBOOK(w->notebook), false);
    gtk_notebook_set_scrollable(GTK_NOTEBOOK(w->notebook), true);
    g_signal_connect(w->notebook, "switch-page", G_CALLBACK(on_switch_page), w);
    gtk_window_set_child(GTK_WINDOW(w->win), w->notebook);
    br.windows++;
    return w;
}

static GtkWidget *tool_button(const char *icon, const char *action, const char *tip)
{
    GtkWidget *b = gtk_button_new_from_icon_name(icon);
    char *detailed = g_strdup_printf("win.do::%s", action);
    gtk_actionable_set_detailed_action_name(GTK_ACTIONABLE(b), detailed);
    g_free(detailed);
    gtk_widget_set_tooltip_text(b, tip);
    return b;
}

static GMenuModel *action_menu(void)
{
    GMenu *menu = g_menu_new(), *a = g_menu_new(), *b = g_menu_new(), *c = g_menu_new();
    menu_add(a, "Open", "open", "<Control>o");
    menu_add(a, "Get Info", "info", "<Control>i");
    menu_add(a, "Preview", "preview", "<Control>y");
    menu_add(a, "Rename", "rename", "F2");
    menu_add(a, "Duplicate", "duplicate", "<Control>d");
    menu_add(a, "Make Alias", "alias", "<Control>m");
    menu_add(a, "Show Original", "original", "<Control>r");
    menu_add(a, "Move to Trash", "trash", "Delete");
    menu_add(b, "Copy", "copy", "<Control>c");
    menu_add(b, "Cut", "cut", "<Control>x");
    menu_add(b, "Paste", "paste", "<Control>v");
    menu_add(b, "New Folder", "new-folder", "<Control><Shift>n");
    menu_add(c, "Show in Files", "show-in-files", NULL);
    menu_add(c, "Empty Trash…", "empty-trash", NULL);
    g_menu_append_section(menu, NULL, G_MENU_MODEL(a));
    g_menu_append_section(menu, NULL, G_MENU_MODEL(b));
    g_menu_append_section(menu, NULL, G_MENU_MODEL(c));
    g_object_unref(a);
    g_object_unref(b);
    g_object_unref(c);
    return G_MENU_MODEL(menu);
}

/* The list's Right and Left arrows open and close the folders selected in
 * place, as the Finder's (Left on an item inside one: its folder). */
static gboolean on_list_key(GtkEventControllerKey *c, guint keyval, guint keycode, GdkModifierType state, gpointer data)
{
    pane *p = data;
    bool right = keyval == GDK_KEY_Right || keyval == GDK_KEY_KP_Right;
    bool left = keyval == GDK_KEY_Left || keyval == GDK_KEY_KP_Left;
    if ((!right && !left) || (state & (GDK_CONTROL_MASK | GDK_SHIFT_MASK)))
        return false;
    GListModel *m = G_LIST_MODEL(p->list_sel);
    GtkBitset *set = gtk_selection_model_get_selection(p->list_sel);
    GPtrArray *rows = g_ptr_array_new_with_free_func(g_object_unref);
    GtkBitsetIter iter;
    guint pos;
    for (bool ok = gtk_bitset_iter_init_first(&iter, set, &pos); ok; ok = gtk_bitset_iter_next(&iter, &pos))
        g_ptr_array_add(rows, g_list_model_get_item(m, pos));
    gtk_bitset_unref(set);
    bool done = false;
    GtkTreeListRow *parent = NULL;
    for (guint i = 0; i < rows->len; i++) {
        GtkTreeListRow *row = g_ptr_array_index(rows, i);
        if (right && gtk_tree_list_row_is_expandable(row) && !gtk_tree_list_row_get_expanded(row)) {
            gtk_tree_list_row_set_expanded(row, true);
            done = true;
        } else if (left && gtk_tree_list_row_get_expanded(row)) {
            gtk_tree_list_row_set_expanded(row, false);
            done = true;
        } else if (left && rows->len == 1 && !parent) {
            parent = gtk_tree_list_row_get_parent(row);
        }
    }
    g_ptr_array_unref(rows);
    if (parent) {
        BbItem *it = gtk_tree_list_row_get_item(parent);
        guint at = position_of(p->list_sel, it);
        if (at != GTK_INVALID_LIST_POSITION)
            gtk_selection_model_select_item(p->list_sel, at, true);
        g_object_unref(it);
        g_object_unref(parent);
        done = true;
    }
    return done;
}

static void on_drag_enter_pane(GtkDropControllerMotion *c, double x, double y, gpointer data)
{
    pane *p = data;
    p->drag_inside = true;
    p->test_drag = false;
}

static void on_drag_leave_pane(GtkDropControllerMotion *c, gpointer data)
{
    pane *p = data;
    p->drag_inside = false;
    emit(BBB_DRAG_LEFT, p->id, NULL, 0, NULL);
}

/* A drag still over the pane: the drop controller saw it come and not go,
 * and, where the window system says (X11, whose drags cancelled or dropped
 * elsewhere may say nothing to the window), the button is still down with
 * the pointer in the window. */
bool bbbrowser_drag_inside(int pane_id)
{
    pane *p = pane_of(pane_id);
    if (!p || !p->drag_inside)
        return false;
    if (p->test_drag)
        return true;
#ifdef GDK_WINDOWING_X11
    GdkDisplay *d = gtk_widget_get_display(p->w->win);
    GdkSurface *s = gtk_native_get_surface(GTK_NATIVE(p->w->win));
    GdkSeat *seat = GDK_IS_X11_DISPLAY(d) ? gdk_display_get_default_seat(d) : NULL;
    GdkDevice *pointer = seat ? gdk_seat_get_pointer(seat) : NULL;
    double x, y;
    GdkModifierType mask;
    if (s && pointer && gdk_surface_get_device_position(s, pointer, &x, &y, &mask)) {
        bool in = x >= 0 && y >= 0 && x < gdk_surface_get_width(s) && y < gdk_surface_get_height(s);
        if (!(mask & GDK_BUTTON1_MASK) || !in)
            return false;
    }
#endif
    return true;
}

int bbbrowser_pane_new(int beside)
{
    if (!br.ready)
        return 0;
    pane *other = beside ? pane_of(beside) : NULL;
    bb_window *w = other ? other->w : window_new();
    pane *p = g_new0(pane, 1);
    p->id = ++br.next_id;
    p->w = w;
    p->rows = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    p->columns = g_ptr_array_new();
    p->adding = -1;
    p->kids = g_hash_table_new_full(g_str_hash, g_str_equal, NULL, g_object_unref);
    p->kid_monitors = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, monitor_free);
    list_init(&p->main);
    g_hash_table_replace(br.panes, GINT_TO_POINTER(p->id), p);

    /* The toolbar. */
    GtkWidget *tools = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_add_css_class(tools, "toolbar");
    GtkWidget *history = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(history, "linked");
    p->back = tool_button("go-previous-symbolic", "back", "Back (Alt+Left)");
    p->forward = tool_button("go-next-symbolic", "forward", "Forward (Alt+Right)");
    gtk_box_append(GTK_BOX(history), p->back);
    gtk_box_append(GTK_BOX(history), p->forward);
    gtk_box_append(GTK_BOX(tools), history);
    GtkWidget *views = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(views, "linked");
    static const char *const icons[] = {"view-grid-symbolic", "view-list-symbolic", "view-dual-symbolic"};
    static const char *const tips[] = {"as Icons (Ctrl+1)", "as List (Ctrl+2)", "as Columns (Ctrl+3)"};
    static const char *const view_actions[] = {"view-icons", "view-list", "view-columns"};
    for (int i = 0; i < 3; i++) {
        GtkWidget *b = gtk_toggle_button_new();
        gtk_button_set_icon_name(GTK_BUTTON(b), icons[i]);
        gtk_widget_set_tooltip_text(b, tips[i]);
        g_object_set_data(G_OBJECT(b), "bb-action", (gpointer)view_actions[i]);
        if (i)
            gtk_toggle_button_set_group(GTK_TOGGLE_BUTTON(b), GTK_TOGGLE_BUTTON(p->view_buttons[0]));
        g_signal_connect(b, "toggled", G_CALLBACK(on_view_toggled), p);
        gtk_box_append(GTK_BOX(views), b);
        p->view_buttons[i] = b;
    }
    gtk_box_append(GTK_BOX(tools), views);
    GtkWidget *more = gtk_menu_button_new();
    gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(more), "view-more-symbolic");
    GMenuModel *model = action_menu();
    gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(more), model);
    g_object_unref(model);
    gtk_widget_set_tooltip_text(more, "Action");
    gtk_box_append(GTK_BOX(tools), more);
    GtkWidget *spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(spacer, true);
    gtk_box_append(GTK_BOX(tools), spacer);
    p->search = gtk_search_entry_new();
    g_object_set(p->search, "placeholder-text", "Search", NULL);
    g_signal_connect(p->search, "search-changed", G_CALLBACK(on_search), p);
    gtk_box_append(GTK_BOX(tools), p->search);
    gtk_widget_set_margin_start(tools, 6);
    gtk_widget_set_margin_end(tools, 6);
    gtk_widget_set_margin_top(tools, 6);
    gtk_widget_set_margin_bottom(tools, 6);

    /* The views. */
    cell_ctx *grid_ctx = g_new0(cell_ctx, 1);
    *grid_ctx = (cell_ctx){p, -1, 0};
    p->main.sel = GTK_SELECTION_MODEL(gtk_multi_selection_new(G_LIST_MODEL(g_object_ref(p->main.store))));
    g_signal_connect(p->main.sel, "selection-changed", G_CALLBACK(on_selection), p);
    GtkWidget *grid_scroll = icons_view_new(p, grid_ctx);

    p->list = gtk_column_view_new(NULL);
    gtk_column_view_set_enable_rubberband(GTK_COLUMN_VIEW(p->list), true);
    gtk_widget_add_css_class(p->list, "data-table");
    GtkColumnViewColumn *name = list_column(p, "Name", -1, by_name, true);
    list_column(p, "Date Modified", TEXT_DATE, by_date, false);
    list_column(p, "Size", TEXT_SIZE, by_size, false);
    list_column(p, "Kind", TEXT_KIND, by_kind, false);
    /* A tree of the folder, sorted by the column chosen within each
     * folder opened in place. */
    p->tree = gtk_tree_list_model_new(G_LIST_MODEL(g_object_ref(p->main.store)), false, false, tree_children, p, NULL);
    GtkSorter *sorter = gtk_column_view_get_sorter(GTK_COLUMN_VIEW(p->list));
    GtkTreeListRowSorter *rows = gtk_tree_list_row_sorter_new(sorter ? g_object_ref(sorter) : NULL);
    GtkSortListModel *sorted = gtk_sort_list_model_new(G_LIST_MODEL(g_object_ref(p->tree)), GTK_SORTER(rows));
    p->list_sel = GTK_SELECTION_MODEL(gtk_multi_selection_new(G_LIST_MODEL(sorted)));
    g_signal_connect(p->list_sel, "selection-changed", G_CALLBACK(on_selection), p);
    gtk_column_view_set_model(GTK_COLUMN_VIEW(p->list), p->list_sel);
    gtk_column_view_sort_by_column(GTK_COLUMN_VIEW(p->list), name, GTK_SORT_ASCENDING);
    g_signal_connect(p->list, "activate", G_CALLBACK(on_list_activate), p);
    GtkEventController *list_keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(list_keys, GTK_PHASE_CAPTURE);
    g_signal_connect(list_keys, "key-pressed", G_CALLBACK(on_list_key), p);
    gtk_widget_add_controller(p->list, list_keys);
    GtkWidget *list_scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(list_scroll), p->list);
    cell_ctx *list_ctx = g_new0(cell_ctx, 1);
    *list_ctx = (cell_ctx){p, -1, 1};
    g_object_set_data_full(G_OBJECT(list_scroll), "bb-ctx", list_ctx, g_free);
    background_controllers(list_scroll, list_ctx);

    p->columns_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    p->columns_scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(p->columns_scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(p->columns_scroll), p->columns_box);

    p->stack = gtk_stack_new();
    gtk_stack_add_named(GTK_STACK(p->stack), grid_scroll, "icons");
    gtk_stack_add_named(GTK_STACK(p->stack), list_scroll, "list");
    gtk_stack_add_named(GTK_STACK(p->stack), p->columns_scroll, "columns");
    gtk_widget_set_vexpand(p->stack, true);
    gtk_widget_set_hexpand(p->stack, true);

    p->path_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(p->path_box, "bb-pathbar");
    GtkWidget *path_scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(path_scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(path_scroll), p->path_box);
    p->status = gtk_label_new(NULL);
    gtk_label_set_xalign(GTK_LABEL(p->status), 0.5);
    gtk_label_set_ellipsize(GTK_LABEL(p->status), PANGO_ELLIPSIZE_END);
    gtk_widget_add_css_class(p->status, "bb-statusbar");
    gtk_widget_add_css_class(p->status, "dim-label");

    GtkWidget *main_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_append(GTK_BOX(main_box), p->stack);
    gtk_box_append(GTK_BOX(main_box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    gtk_box_append(GTK_BOX(main_box), path_scroll);
    gtk_box_append(GTK_BOX(main_box), p->status);

    /* The sidebar. */
    p->sidebar = gtk_list_box_new();
    gtk_widget_add_css_class(p->sidebar, "navigation-sidebar");
    g_signal_connect(p->sidebar, "row-selected", G_CALLBACK(on_place), p);
    GtkWidget *side = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(side), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(side), p->sidebar);
    GtkWidget *paned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_paned_set_start_child(GTK_PANED(paned), side);
    gtk_paned_set_end_child(GTK_PANED(paned), main_box);
    gtk_paned_set_shrink_start_child(GTK_PANED(paned), false);
    gtk_paned_set_resize_start_child(GTK_PANED(paned), false);
    gtk_paned_set_position(GTK_PANED(paned), 190);
    gtk_widget_set_vexpand(paned, true);

    p->root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_append(GTK_BOX(p->root), tools);
    gtk_box_append(GTK_BOX(p->root), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    gtk_box_append(GTK_BOX(p->root), paned);
    g_object_set_data_full(G_OBJECT(p->root), "bb-pane", p, pane_free);
    /* Whether a drag is over the pane, for spring-loading. */
    GtkEventController *drags = gtk_drop_controller_motion_new();
    g_signal_connect(drags, "enter", G_CALLBACK(on_drag_enter_pane), p);
    g_signal_connect(drags, "leave", G_CALLBACK(on_drag_leave_pane), p);
    gtk_widget_add_controller(p->root, drags);

    GtkWidget *tab = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    p->tab_label = gtk_label_new("");
    gtk_label_set_ellipsize(GTK_LABEL(p->tab_label), PANGO_ELLIPSIZE_END);
    gtk_label_set_width_chars(GTK_LABEL(p->tab_label), 12);
    gtk_box_append(GTK_BOX(tab), p->tab_label);
    GtkWidget *close = gtk_button_new_from_icon_name("window-close-symbolic");
    gtk_widget_add_css_class(close, "flat");
    g_signal_connect(close, "clicked", G_CALLBACK(on_tab_close), GINT_TO_POINTER(p->id));
    gtk_box_append(GTK_BOX(tab), close);
    int n = gtk_notebook_append_page(GTK_NOTEBOOK(w->notebook), p->root, tab);
    gtk_notebook_set_tab_reorderable(GTK_NOTEBOOK(w->notebook), p->root, true);
    w->panes++;
    gtk_notebook_set_show_tabs(GTK_NOTEBOOK(w->notebook), w->panes > 1);
    gtk_notebook_set_current_page(GTK_NOTEBOOK(w->notebook), n);
    bbbrowser_set_view(p->id, 0);
    gtk_window_present(GTK_WINDOW(w->win));
    return p->id;
}

bool bbbrowser_init(const char *app_id, bbbrowser_handler handler)
{
    if (br.ready) {
        br.handler = handler;
        return true;
    }
    if (app_id && *app_id && !g_get_prgname())
        g_set_prgname(app_id);
    if (!gtk_init_check())
        return false;
    if (!g_get_application_name())
        g_set_application_name("Blue Box Browser");
    br.handler = handler;
    br.panes = g_hash_table_new(g_direct_hash, g_direct_equal);
    br.infos = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, info_free);
    br.icons = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, icon_free);
    GtkCssProvider *css = gtk_css_provider_new();
    gtk_css_provider_load_from_string(css, ".bb-cell:drop(active) { box-shadow: inset 0 0 0 2px @accent_bg_color;"
                                           " border-radius: 6px; }"
                                           ".bb-browser row:drop(active) { box-shadow: inset 0 0 0 2px @accent_bg_color; }"
                                           ".bb-alias { font-style: italic; }"
                                           ".bb-statusbar { padding: 4px 10px; font-size: smaller; }"
                                           ".bb-pathbar button { padding: 2px 6px; min-height: 0; }"
                                           ".bb-canvas { background: @view_bg_color; }"
                                           ".bb-icon image { padding: 4px; border-radius: 6px; }"
                                           ".bb-icon .bb-name { padding: 0 3px; border-radius: 4px; }"
                                           ".bb-icon.bb-selected image { background: alpha(@accent_bg_color, 0.22); }"
                                           ".bb-icon.bb-selected .bb-name { background: @accent_bg_color; color: @accent_fg_color; }"
                                           ".bb-preview-title { font-weight: bold; font-size: larger; }"
                                           ".bb-preview-heading { font-weight: bold; font-size: smaller; margin-top: 12px; }");
    gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(css),
                                               GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);
    br.ready = true;
    return true;
}

int bbbrowser_window_count(void) { return br.windows; }

void bbbrowser_run(void)
{
    br.done = false;
    while (!br.done && br.windows > 0)
        g_main_context_iteration(NULL, true);
    while (g_main_context_pending(NULL))
        g_main_context_iteration(NULL, false);
}

void bbbrowser_quit(void)
{
    br.done = true;
    g_main_context_wakeup(NULL);
}

/* ---- For the tests ---- */

void bbbrowser_test_drop(int pane_id, const char *folder, const char *paths, int actions)
{
    pane *p = pane_of(pane_id);
    if (p && folder && paths)
        dropped(p, folder, (GdkDragAction)actions, paths);
}

bool bbbrowser_test_rename(int pane_id, const char *text)
{
    pane *p = pane_of(pane_id);
    if (!p || !p->rename_entry)
        return false;
    gtk_editable_set_text(GTK_EDITABLE(p->rename_entry), text);
    g_signal_emit_by_name(p->rename_entry, "activate");
    return true;
}

bool bbbrowser_test_activate(int pane_id)
{
    pane *p = pane_of(pane_id);
    if (!p)
        return false;
    int column = p->mode == 2 ? (int)p->columns->len - 1 : -1;
    while (column >= 0 && !list_of(p, column)->sel)
        column--;
    GtkSelectionModel *sel = selection_of(p, p->mode == 2 ? column : -1);
    if (!sel)
        return false;
    char *paths = selected_paths(sel);
    bool any = *paths != 0;
    if (any)
        emit(BBB_ACTIVATE, p->id, NULL, p->mode == 2 ? column : -1, paths);
    g_free(paths);
    return any;
}

bool bbbrowser_test_expand(int pane_id, const char *path, bool open)
{
    pane *p = pane_of(pane_id);
    if (!p || !path)
        return false;
    GListModel *m = G_LIST_MODEL(p->tree);
    for (guint i = 0; i < g_list_model_get_n_items(m); i++) {
        GtkTreeListRow *row = g_list_model_get_item(m, i);
        BbItem *it = gtk_tree_list_row_get_item(row);
        bool found = !strcmp(it->path, path) && gtk_tree_list_row_is_expandable(row);
        if (found)
            gtk_tree_list_row_set_expanded(row, open);
        g_object_unref(it);
        g_object_unref(row);
        if (found)
            return true;
    }
    return false;
}

void bbbrowser_test_drag(int pane_id, bool inside)
{
    pane *p = pane_of(pane_id);
    if (p)
        p->drag_inside = p->test_drag = inside;
}

bool bbbrowser_test_icon_at(int pane_id, const char *path, int *x, int *y)
{
    pane *p = pane_of(pane_id);
    GtkWidget *cell = p && path ? g_hash_table_lookup(p->icon_cells, path) : NULL;
    double cx, cy;
    if (!cell || !gtk_widget_get_visible(cell))
        return false;
    gtk_fixed_get_child_position(GTK_FIXED(p->canvas), cell, &cx, &cy);
    *x = (int)cx;
    *y = (int)cy;
    return true;
}

bool bbbrowser_test_cell_point(int pane_id, const char *path, int *x, int *y)
{
    pane *p = pane_of(pane_id);
    if (!p || !path || p->mode > 1)
        return false;
    BbItem *it = g_hash_table_lookup(p->main.by_path, path);
    if (!it)
        it = g_hash_table_lookup(p->kids, path);
    GtkWidget *cell = it ? it->cell[p->mode] : NULL;
    graphene_rect_t b;
    if (!cell || !gtk_widget_compute_bounds(cell, p->w->win, &b))
        return false;
    *x = (int)(b.origin.x + b.size.width / 2);
    *y = (int)(b.origin.y + MIN(b.size.height / 2, 30));
    return true;
}

bool bbbrowser_snap(int pane_id, const char *path)
{
    pane *p = pane_of(pane_id);
    GtkWidget *w = p ? p->w->win : NULL;
    if (!w)
        return false;
    int width = gtk_widget_get_width(w), height = gtk_widget_get_height(w);
    if (width <= 0 || height <= 0) {
        fprintf(stderr, "browser: the window is %dx%d\n", width, height);
        return false;
    }
    GdkPaintable *paintable = gtk_widget_paintable_new(w);
    GtkSnapshot *snapshot = gtk_snapshot_new();
    gdk_paintable_snapshot(paintable, snapshot, width, height);
    GskRenderNode *node = gtk_snapshot_free_to_node(snapshot);
    GskRenderer *renderer = gtk_native_get_renderer(GTK_NATIVE(w));
    bool ok = false;
    if (node && renderer) {
        GdkTexture *t = gsk_renderer_render_texture(renderer, node, NULL);
        ok = t && gdk_texture_save_to_png(t, path);
        if (t)
            g_object_unref(t);
    } else {
        fprintf(stderr, "browser: the window drew %s\n", node ? "with no renderer" : "nothing");
    }
    if (node)
        gsk_render_node_unref(node);
    g_object_unref(paintable);
    return ok;
}

#else

#include "gtkbrowser.h"

int64_t bbbrowser_birth_time(const char *path)
{
    (void)path;
    return -1;
}

bool bbbrowser_init(const char *app_id, bbbrowser_handler handler)
{
    (void)app_id, (void)handler;
    return false;
}

#endif
