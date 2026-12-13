/*
 * Native controls on Linux (gtkcontrols.h): GTK 4 widgets drawn offscreen
 * into the machine's control rectangles.
 *
 * GTK 4 has no public call that paints a widget's look into a buffer (GTK
 * 3's gtk_render_* and GtkStyleContext are deprecated, and drew one CSS
 * node at a time, not a check button's indicator or a scroll bar's slider
 * as the theme nests them), and GtkWidgetPaintable shows only what a
 * window on the screen has drawn.  So each control is a real widget (a
 * GtkButton, a GtkCheckButton, a GtkScrollbar ...) set up for the request,
 * the child of a GtkWindow that is realized but never shown: given its size
 * (gtk_widget_size_allocate), mapped, and snapshotted by its parent
 * (gtk_widget_snapshot_child, as the window would when drawing a frame),
 * which gives the render node GTK would draw: the theme's CSS boxes,
 * borders, shadows, icons and text.  gsk_render_node_draw paints that with
 * cairo into an image the size of the control.  Its state comes from the
 * request: pressed as :active, on as :checked, disabled as insensitive.
 *
 * The window is on a display connection of its own whose settings ask for
 * the theme's light variant, as macOS's renderer asks for Aqua: classic
 * windows are white, whatever the desktop's own windows are.
 *
 * Classic controls are smaller than GTK's (a 20-pixel push button, a
 * 12-pixel check box), so the widgets carry a style class (bb-ctl) whose
 * rules take away the theme's minimum sizes and vertical padding; a title
 * that still doesn't fit is set smaller, down to 60%, as the AppKit
 * renderer takes a smaller control size; whatever is still bigger than its
 * rectangle is drawn scaled down into it.  A check box or radio button is
 * its indicator only (the Control Manager draws the title), centred.
 *
 * Images are cached by request (size, state, value, title), so redrawing
 * an unchanged control costs a lookup; the cache is emptied when the theme
 * or font changes.
 */
#ifdef __linux__

#include "gtkcontrols.h"

#include <gtk/gtk.h>
#include <math.h>
#include <string.h>

typedef struct {
    uint8_t *pixels; /* premultiplied RGBA, width*height*4 */
    int width, height;
    int knob_lo, knob_hi, slot_lo, slot_hi;
} rendered;

static struct {
    GtkWidget *root;   /* the controls' window, never shown */
    GHashTable *cache; /* key (char *) -> rendered * */
    GMutex lock;       /* the cache, read on the machine's thread */
    GThread *gtk;      /* GTK's thread */
    bool main_loop;    /* GTK's main loop runs on it */
} gc;

static void rendered_free(gpointer p)
{
    rendered *r = p;
    g_free(r->pixels);
    g_free(r);
}

/* ---- The window and its display ---- */

static void forget_all(GObject *object, GParamSpec *spec, gpointer data)
{
    (void)object, (void)spec, (void)data;
    g_mutex_lock(&gc.lock);
    g_hash_table_remove_all(gc.cache);
    g_mutex_unlock(&gc.lock);
}

/* A setting by an enumeration's nick, if this GTK has the setting. */
static void set_enum_setting(GtkSettings *s, const char *name, const char *nick)
{
    GParamSpec *ps = g_object_class_find_property(G_OBJECT_GET_CLASS(s), name);
    if (!ps || !G_IS_PARAM_SPEC_ENUM(ps))
        return;
    GEnumValue *v = g_enum_get_value_by_nick(G_PARAM_SPEC_ENUM(ps)->enum_class, nick);
    if (v)
        g_object_set(s, name, v->value, NULL);
}

/* A display like the default one whose settings want the theme light. */
static GdkDisplay *light_display(void)
{
    GdkDisplay *def = gdk_display_get_default();
    if (!def)
        return NULL;
    GdkDisplay *d = gdk_display_open(gdk_display_get_name(def));
    if (!d)
        d = def; /* its own settings changed below would be the host's: leave them */
    GtkSettings *s = gtk_settings_get_for_display(d);
    if (d != def) {
        /* GTK 4.20's colour scheme (the desktop's dark style), and before
         * it the dark variant asked for by name or setting. */
        set_enum_setting(s, "gtk-interface-color-scheme", "light");
        if (g_object_class_find_property(G_OBJECT_GET_CLASS(s), "gtk-application-prefer-dark-theme"))
            g_object_set(s, "gtk-application-prefer-dark-theme", FALSE, NULL);
        char *theme = NULL;
        g_object_get(s, "gtk-theme-name", &theme, NULL);
        if (theme && g_str_has_suffix(theme, "-dark")) {
            theme[strlen(theme) - 5] = 0;
            g_object_set(s, "gtk-theme-name", theme, NULL);
        }
        g_free(theme);
    }
    static const char *const watched[] = { "notify::gtk-theme-name", "notify::gtk-font-name",
                                           "notify::gtk-xft-dpi", "notify::gtk-xft-antialias",
                                           "notify::gtk-xft-hinting", "notify::gtk-hint-font-metrics" };
    for (size_t i = 0; i < G_N_ELEMENTS(watched); i++)
        g_signal_connect(s, watched[i], G_CALLBACK(forget_all), NULL);
    return d;
}

static bool setup(void)
{
    if (gc.root)
        return true;
    if (!gtk_init_check())
        return false;
    GdkDisplay *d = light_display();
    if (!d)
        return false;
    GtkCssProvider *css = gtk_css_provider_new();
    gtk_css_provider_load_from_string(css,
        /* Classic sizes: no minimums, little padding. */
        "button.bb-ctl, menubutton.bb-ctl > button { min-height: 0; min-width: 0;"
        " padding: 0 6px; }"
        "menubutton.bb-ctl { min-height: 0; min-width: 0; }"
        "entry.bb-ctl { min-height: 0; min-width: 0; padding: 0; }"
        "checkbutton.bb-ctl { min-height: 0; min-width: 0; padding: 0; margin: 0; border-spacing: 0; }"
        "scrollbar.bb-ctl { min-width: 0; min-height: 0; }");
    gtk_style_context_add_provider_for_display(d, GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);
    gc.cache = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, rendered_free);
    gc.root = gtk_window_new();
    g_object_ref_sink(gc.root);
    gtk_window_set_display(GTK_WINDOW(gc.root), d);
    gtk_window_set_decorated(GTK_WINDOW(gc.root), FALSE);
    return true;
}

/* ---- The widgets ---- */

static const char *title_of(const machine_control_request *rq)
{
    return rq->title[0] ? rq->title : "";
}

/* The first descendant of w (or w) with this CSS name. */
static GtkWidget *find_named(GtkWidget *w, const char *name)
{
    if (!strcmp(gtk_widget_get_css_name(w), name))
        return w;
    for (GtkWidget *c = gtk_widget_get_first_child(w); c; c = gtk_widget_get_next_sibling(c)) {
        GtkWidget *f = find_named(c, name);
        if (f)
            return f;
    }
    return NULL;
}

static GtkLabel *find_label(GtkWidget *w)
{
    if (GTK_IS_LABEL(w))
        return GTK_LABEL(w);
    for (GtkWidget *c = gtk_widget_get_first_child(w); c; c = gtk_widget_get_next_sibling(c)) {
        GtkLabel *l = find_label(c);
        if (l)
            return l;
    }
    return NULL;
}

/* A widget's state: pressed (:active) and enabled. */
static void set_state(GtkWidget *w, bool pressed, bool disabled)
{
    if (pressed)
        gtk_widget_set_state_flags(w, GTK_STATE_FLAG_ACTIVE, FALSE);
    gtk_widget_set_sensitive(w, !disabled);
}

/* The widget for a request; *part: the descendant shown (the indicator of
 * a check box), or the widget. */
static GtkWidget *make(const machine_control_request *rq, GtkWidget **part)
{
    GtkWidget *w;
    *part = NULL;
    switch (rq->kind) {
    case MACHINE_CONTROL_BUTTON:
        w = gtk_button_new_with_label(title_of(rq));
        set_state(w, rq->pressed, rq->disabled);
        break;
    case MACHINE_CONTROL_CHECKBOX:
    case MACHINE_CONTROL_RADIO:
        w = gtk_check_button_new();
        if (rq->kind == MACHINE_CONTROL_RADIO) {
            /* In a group, a check button is a radio button. */
            GtkWidget *other = gtk_check_button_new();
            gtk_check_button_set_group(GTK_CHECK_BUTTON(w), GTK_CHECK_BUTTON(other));
            g_object_ref_sink(other);
            g_object_unref(other);
        }
        gtk_check_button_set_active(GTK_CHECK_BUTTON(w), rq->on);
        set_state(w, rq->pressed, rq->disabled);
        *part = find_named(w, rq->kind == MACHINE_CONTROL_RADIO ? "radio" : "check");
        break;
    case MACHINE_CONTROL_POPUP:
        /* GtkDropDown's button: a toggle button with the item and an arrow. */
        w = gtk_menu_button_new();
        gtk_menu_button_set_label(GTK_MENU_BUTTON(w), title_of(rq));
        gtk_menu_button_set_always_show_arrow(GTK_MENU_BUTTON(w), TRUE);
        gtk_widget_add_css_class(w, "dropdown");
        {
            GtkWidget *b = find_named(w, "button");
            if (b)
                set_state(b, rq->pressed, false);
        }
        gtk_widget_set_sensitive(w, !rq->disabled);
        break;
    case MACHINE_CONTROL_EDITFRAME:
        /* The frame alone: the classic text is drawn inside it. */
        w = gtk_entry_new();
        for (GtkWidget *c = gtk_widget_get_first_child(w); c; c = gtk_widget_get_next_sibling(c))
            gtk_widget_set_visible(c, FALSE);
        if (rq->on)
            gtk_widget_set_state_flags(w, GTK_STATE_FLAG_FOCUSED | GTK_STATE_FLAG_FOCUS_VISIBLE |
                                          GTK_STATE_FLAG_FOCUS_WITHIN, FALSE);
        break;
    case MACHINE_CONTROL_SCROLLBAR: {
        bool enabled = !rq->disabled && rq->proportion > 0;
        double page = enabled ? rq->proportion : 1, value = enabled ? rq->position * (1 - page) : 0;
        GtkAdjustment *adj = gtk_adjustment_new(value, 0, 1, page / 8, page, page);
        w = gtk_scrollbar_new(rq->vertical ? GTK_ORIENTATION_VERTICAL : GTK_ORIENTATION_HORIZONTAL, adj);
        gtk_widget_set_sensitive(w, enabled);
        GtkWidget *slider = find_named(w, "slider");
        if (slider && !enabled)
            gtk_widget_set_opacity(slider, 0); /* nothing to scroll: the trough */
        else if (slider && rq->pressed_part == 129) /* the knob held, as Adwaita shows a dragged one */
            gtk_widget_set_state_flags(slider, GTK_STATE_FLAG_ACTIVE | GTK_STATE_FLAG_PRELIGHT, FALSE);
        break;
    }
    default:
        return NULL;
    }
    gtk_widget_add_css_class(w, "bb-ctl");
    if (!*part)
        *part = w;
    return w;
}

static void measure(GtkWidget *w, int *minw, int *natw, int *minh, int *nath)
{
    gtk_widget_measure(w, GTK_ORIENTATION_HORIZONTAL, -1, minw, natw, NULL, NULL);
    gtk_widget_measure(w, GTK_ORIENTATION_VERTICAL, -1, minh, nath, NULL, NULL);
}

/* A title that doesn't fit, set smaller until it does (or 60%). */
static void fit_title(GtkWidget *w, int width, int height)
{
    GtkLabel *l = find_label(w);
    if (!l)
        return;
    for (int pct = 100; pct >= 60; pct -= 5) {
        if (pct < 100) {
            PangoAttrList *a = pango_attr_list_new();
            pango_attr_list_insert(a, pango_attr_scale_new(pct / 100.0));
            gtk_label_set_attributes(l, a);
            pango_attr_list_unref(a);
        }
        int minw, natw, minh, nath;
        measure(w, &minw, &natw, &minh, &nath);
        if (natw <= width && minh <= height)
            return;
    }
}

static void allocate(GtkWidget *w, int width, int height)
{
    gtk_widget_size_allocate(w, &(GtkAllocation){ 0, 0, width, height }, -1);
}

/* Where part is along w (its top or left edge to its bottom or right). */
static void span(GtkWidget *part, GtkWidget *w, bool vertical, double *lo, double *hi)
{
    graphene_rect_t b;
    if (!gtk_widget_compute_bounds(part, w, &b)) {
        *lo = *hi = 0;
        return;
    }
    *lo = vertical ? b.origin.y : b.origin.x;
    *hi = *lo + (vertical ? b.size.height : b.size.width);
}

/* A scroll bar as drawn for rq at another position: the size it is
 * given and where its slider is along it.  (A fresh bar each time: a range
 * moves its slider for a new value only at a layout its window asks for.) */
static bool slider_at(const machine_control_request *rq, double position, int *aw, int *ah, double *lo, double *hi)
{
    machine_control_request at = *rq;
    at.position = position;
    at.pressed_part = 0;
    GtkWidget *part, *w = make(&at, &part);
    if (!w)
        return false;
    gtk_window_set_child(GTK_WINDOW(gc.root), w);
    int minw, natw, minh, nath;
    measure(w, &minw, &natw, &minh, &nath);
    *aw = MAX(rq->width, minw);
    *ah = MAX(rq->height, minh);
    allocate(w, *aw, *ah);
    GtkWidget *slider = find_named(w, "slider");
    bool ok = slider != NULL;
    if (ok)
        span(slider, w, rq->vertical, lo, hi);
    gtk_window_set_child(GTK_WINDOW(gc.root), NULL);
    return ok;
}

/* A scroll bar's knob as drawn, and its slot: where the knob's leading
 * edge is at the first value to where its trailing edge is at the last;
 * scaled and moved as the image is drawn (k, along its length by off). */
static void knob_geometry(const machine_control_request *rq, rendered *out)
{
    if (rq->disabled || rq->proportion <= 0)
        return;
    int aw, ah;
    double lo, hi, first, last, dummy;
    if (!slider_at(rq, 0, &aw, &ah, &first, &dummy) || !slider_at(rq, 1, &aw, &ah, &dummy, &last) ||
        !slider_at(rq, rq->position, &aw, &ah, &lo, &hi))
        return;
    double k = MIN(1.0, MIN(rq->width / (double)aw, rq->height / (double)ah));
    double off = rq->vertical ? floor((rq->height - ah * k) / 2) : floor((rq->width - aw * k) / 2);
    /* Within the bar (Adwaita's slider reaches a pixel past its trough). */
    int len = rq->vertical ? rq->height : rq->width;
    out->knob_lo = CLAMP((int)lround(off + lo * k), 0, len);
    out->knob_hi = CLAMP((int)lround(off + hi * k), 0, len);
    out->slot_lo = CLAMP((int)lround(off + first * k), 0, len);
    out->slot_hi = CLAMP((int)lround(off + last * k), 0, len);
    if (out->knob_hi <= out->knob_lo || out->slot_hi <= out->slot_lo)
        out->knob_lo = out->knob_hi = out->slot_lo = out->slot_hi = 0;
}

/* Draw a request on GTK's thread. */
static rendered *draw(const machine_control_request *rq)
{
    int W = rq->width, H = rq->height;
    if (W <= 0 || H <= 0 || !setup())
        return NULL;
    rendered *out = g_new0(rendered, 1);
    out->width = W;
    out->height = H;
    if (rq->kind == MACHINE_CONTROL_SCROLLBAR)
        knob_geometry(rq, out);
    GtkWidget *part, *w = make(rq, &part);
    if (!w) {
        g_free(out);
        return NULL;
    }
    gtk_window_set_child(GTK_WINDOW(gc.root), w);
    bool indicator = part != w;
    if (rq->kind == MACHINE_CONTROL_BUTTON || rq->kind == MACHINE_CONTROL_POPUP)
        fit_title(w, W, H);
    int minw, natw, minh, nath;
    measure(w, &minw, &natw, &minh, &nath);
    /* The control at its rectangle's size, or the least the theme allows;
     * an indicator at its own size. */
    int aw = indicator ? natw : MAX(W, minw), ah = indicator ? nath : MAX(H, minh);
    allocate(w, aw, ah);
    gtk_widget_map(w);
    graphene_rect_t src = GRAPHENE_RECT_INIT(0, 0, (float)aw, (float)ah);
    if (indicator && !gtk_widget_compute_bounds(part, w, &src))
        src = GRAPHENE_RECT_INIT(0, 0, (float)aw, (float)ah);
    double k = MIN(1.0, MIN(W / (double)src.size.width, H / (double)src.size.height));
    double dx = floor((W - src.size.width * k) / 2), dy = floor((H - src.size.height * k) / 2);

    GtkSnapshot *s = gtk_snapshot_new();
    gtk_widget_snapshot_child(gc.root, w, s);
    GskRenderNode *node = gtk_snapshot_free_to_node(s);
    cairo_surface_t *img = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, W, H);
    if (node) {
        cairo_t *cr = cairo_create(img);
        cairo_translate(cr, dx, dy);
        cairo_scale(cr, k, k);
        cairo_translate(cr, -src.origin.x, -src.origin.y);
        gsk_render_node_draw(node, cr);
        cairo_destroy(cr);
        gsk_render_node_unref(node);
    }
    cairo_surface_flush(img);
    /* Cairo's native-endian ARGB words as RGBA bytes, both premultiplied. */
    out->pixels = g_malloc((size_t)W * (size_t)H * 4);
    const uint8_t *data = cairo_image_surface_get_data(img);
    int stride = cairo_image_surface_get_stride(img);
    for (int y = 0; y < H; y++) {
        const uint32_t *row = (const uint32_t *)(const void *)(data + (size_t)y * (size_t)stride);
        uint8_t *o = out->pixels + (size_t)y * (size_t)W * 4;
        for (int x = 0; x < W; x++, o += 4) {
            uint32_t v = row[x];
            o[0] = (uint8_t)(v >> 16);
            o[1] = (uint8_t)(v >> 8);
            o[2] = (uint8_t)v;
            o[3] = (uint8_t)(v >> 24);
        }
    }
    cairo_surface_destroy(img);
    gtk_widget_unmap(w);
    gtk_window_set_child(GTK_WINDOW(gc.root), NULL);
    return out;
}

/* ---- The renderer ---- */

static char *key_of(const machine_control_request *rq)
{
    return g_strdup_printf("%d %dx%d p%d d%d o%d v%d %d %d %d %s", rq->kind, rq->width, rq->height, rq->pressed,
                           rq->disabled, rq->on, rq->vertical, (int)(rq->position * 1000),
                           (int)(rq->proportion * 1000), rq->pressed_part, rq->title);
}

static void put(const machine_control_request *rq, rendered *r)
{
    g_mutex_lock(&gc.lock);
    if (g_hash_table_size(gc.cache) > 512)
        g_hash_table_remove_all(gc.cache);
    g_hash_table_replace(gc.cache, key_of(rq), r);
    g_mutex_unlock(&gc.lock);
}

/* A request handed to GTK's main loop by the machine's thread. */
typedef struct {
    GMutex lock;
    GCond cond;
    bool done, ok;
    const machine_control_request *rq;
    rendered copy; /* what was drawn (the cache's own may go meanwhile) */
} pending;

static gboolean draw_pending(gpointer data)
{
    pending *p = data;
    rendered *r = draw(p->rq);
    if (r) {
        p->copy = *r;
        p->copy.pixels = g_memdup2(r->pixels, (gsize)r->width * (gsize)r->height * 4);
        put(p->rq, r);
    }
    g_mutex_lock(&p->lock);
    p->ok = r != NULL;
    p->done = true;
    g_cond_signal(&p->cond);
    g_mutex_unlock(&p->lock);
    return G_SOURCE_REMOVE;
}

static void give(machine_control_request *rq, uint8_t *rgba, const rendered *r)
{
    memcpy(rgba, r->pixels, (size_t)r->width * (size_t)r->height * 4);
    rq->knob_lo = r->knob_lo;
    rq->knob_hi = r->knob_hi;
    rq->slot_lo = r->slot_lo;
    rq->slot_hi = r->slot_hi;
}

static bool render(machine_control_request *rq, uint8_t *rgba, void *ctx)
{
    (void)ctx;
    char *key = key_of(rq);
    bool found = false;
    g_mutex_lock(&gc.lock);
    rendered *c = g_hash_table_lookup(gc.cache, key);
    if (c && c->width == rq->width && c->height == rq->height) {
        give(rq, rgba, c);
        found = true;
    }
    g_mutex_unlock(&gc.lock);
    g_free(key);
    if (found)
        return true;
    if (!gc.main_loop || g_thread_self() == gc.gtk) {
        rendered *r = draw(rq);
        if (!r)
            return false;
        give(rq, rgba, r);
        put(rq, r);
        return true;
    }
    /* An idle source, always run by the main loop's thread. */
    pending p = { .rq = rq };
    g_mutex_init(&p.lock);
    g_cond_init(&p.cond);
    g_idle_add_full(G_PRIORITY_HIGH_IDLE, draw_pending, &p, NULL);
    g_mutex_lock(&p.lock);
    while (!p.done)
        g_cond_wait(&p.cond, &p.lock);
    g_mutex_unlock(&p.lock);
    g_mutex_clear(&p.lock);
    g_cond_clear(&p.cond);
    if (!p.ok)
        return false;
    give(rq, rgba, &p.copy);
    g_free(p.copy.pixels);
    return true;
}

bool gtkcontrols_install(bool main_loop)
{
    if (!setup())
        return false;
    gc.gtk = g_thread_self();
    gc.main_loop = main_loop;
    machine_set_control_renderer(render, NULL);
    return true;
}

bool gtkcontrols_render(machine_control_request *rq, uint8_t *rgba)
{
    rendered *r = draw(rq);
    if (!r)
        return false;
    give(rq, rgba, r);
    rendered_free(r);
    return true;
}

#else

#include "gtkcontrols.h"

bool gtkcontrols_install(bool main_loop)
{
    (void)main_loop;
    return false;
}
bool gtkcontrols_render(machine_control_request *rq, uint8_t *rgba)
{
    (void)rq, (void)rgba;
    return false;
}

#endif
