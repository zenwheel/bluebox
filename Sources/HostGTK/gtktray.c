/*
 * The shell's tray icon on Linux (gtkshell.h): what macOS's status item is,
 * as a StatusNotifierItem on the session bus.  GTK 4 has no tray of its
 * own; the desktops that show icons in a panel (KDE Plasma, Xfce,
 * Cinnamon, MATE, LXQt, Budgie, and GNOME with the AppIndicator extension)
 * read this one: its icon and title (org.kde.StatusNotifierItem at
 * /StatusNotifierItem, under the name org.kde.StatusNotifierItem-PID-1,
 * entered with org.kde.StatusNotifierWatcher), and its menu
 * (com.canonical.dbusmenu at /MenuBar), built by the Swift side as it is
 * about to show.  Where no watcher is (GNOME as it comes), it is there on
 * the bus and nobody shows it: harmless.
 *
 * The menu is flat: items numbered 1 to n under the root (0), separators
 * and dimmed items (the headers) among them.
 */
#include "gtkshell.h"

#ifdef __linux__

#include <gtk/gtk.h>
#include <string.h>
#include <unistd.h>

static const char sni_xml[] =
    "<node><interface name='org.kde.StatusNotifierItem'>"
    "<property name='Category' type='s' access='read'/>"
    "<property name='Id' type='s' access='read'/>"
    "<property name='Title' type='s' access='read'/>"
    "<property name='Status' type='s' access='read'/>"
    "<property name='WindowId' type='i' access='read'/>"
    "<property name='IconName' type='s' access='read'/>"
    "<property name='IconPixmap' type='a(iiay)' access='read'/>"
    "<property name='OverlayIconName' type='s' access='read'/>"
    "<property name='AttentionIconName' type='s' access='read'/>"
    "<property name='ToolTip' type='(sa(iiay)ss)' access='read'/>"
    "<property name='ItemIsMenu' type='b' access='read'/>"
    "<property name='Menu' type='o' access='read'/>"
    "<property name='IconThemePath' type='s' access='read'/>"
    "<method name='ContextMenu'><arg name='x' type='i' direction='in'/><arg name='y' type='i' direction='in'/></method>"
    "<method name='Activate'><arg name='x' type='i' direction='in'/><arg name='y' type='i' direction='in'/></method>"
    "<method name='SecondaryActivate'><arg name='x' type='i' direction='in'/><arg name='y' type='i' "
    "direction='in'/></method>"
    "<method name='Scroll'><arg name='delta' type='i' direction='in'/><arg name='orientation' type='s' "
    "direction='in'/></method>"
    "<method name='ProvideXdgActivationToken'><arg name='token' type='s' direction='in'/></method>"
    "<signal name='NewTitle'/><signal name='NewIcon'/><signal name='NewAttentionIcon'/>"
    "<signal name='NewOverlayIcon'/><signal name='NewToolTip'/>"
    "<signal name='NewStatus'><arg name='status' type='s'/></signal>"
    "</interface></node>";

static const char menu_xml[] =
    "<node><interface name='com.canonical.dbusmenu'>"
    "<property name='Version' type='u' access='read'/>"
    "<property name='TextDirection' type='s' access='read'/>"
    "<property name='Status' type='s' access='read'/>"
    "<property name='IconThemePath' type='as' access='read'/>"
    "<method name='GetLayout'><arg type='i' name='parentId' direction='in'/>"
    "<arg type='i' name='recursionDepth' direction='in'/><arg type='as' name='propertyNames' direction='in'/>"
    "<arg type='u' name='revision' direction='out'/><arg type='(ia{sv}av)' name='layout' direction='out'/></method>"
    "<method name='GetGroupProperties'><arg type='ai' name='ids' direction='in'/>"
    "<arg type='as' name='propertyNames' direction='in'/>"
    "<arg type='a(ia{sv})' name='properties' direction='out'/></method>"
    "<method name='GetProperty'><arg type='i' name='id' direction='in'/><arg type='s' name='name' direction='in'/>"
    "<arg type='v' name='value' direction='out'/></method>"
    "<method name='Event'><arg type='i' name='id' direction='in'/><arg type='s' name='eventId' direction='in'/>"
    "<arg type='v' name='data' direction='in'/><arg type='u' name='timestamp' direction='in'/></method>"
    "<method name='EventGroup'><arg type='a(isvu)' name='events' direction='in'/>"
    "<arg type='ai' name='idErrors' direction='out'/></method>"
    "<method name='AboutToShow'><arg type='i' name='id' direction='in'/>"
    "<arg type='b' name='needUpdate' direction='out'/></method>"
    "<method name='AboutToShowGroup'><arg type='ai' name='ids' direction='in'/>"
    "<arg type='ai' name='updatesNeeded' direction='out'/><arg type='ai' name='idErrors' direction='out'/></method>"
    "<signal name='ItemsPropertiesUpdated'><arg type='a(ia{sv})' name='updatedProps'/>"
    "<arg type='a(ias)' name='removedProps'/></signal>"
    "<signal name='LayoutUpdated'><arg type='u' name='revision'/><arg type='i' name='parent'/></signal>"
    "<signal name='ItemActivationRequested'><arg type='i' name='id'/><arg type='u' name='timestamp'/></signal>"
    "</interface></node>";

typedef struct {
    char *id, *label;
    bool enabled, separator;
} tray_item;

static struct {
    GDBusConnection *bus;
    char *name, *id, *title, *icon;
    guint owner, watch, host_signal;
    GPtrArray *items;    /* the menu's, item n at index n - 1 */
    GPtrArray *building; /* between begin and end */
    guint revision;
    bool shown;
    char *token;
} tray;

static void item_free(gpointer p)
{
    tray_item *it = p;
    g_free(it->id);
    g_free(it->label);
    g_free(it);
}

/* The shell hears it on the main loop, after the bus's call has returned. */
typedef struct {
    int index;
    char *id;
} tray_note;

static gboolean tell_idle(gpointer data)
{
    tray_note *n = data;
    bbshell_tray_emit(n->index, n->id);
    g_free(n->id);
    g_free(n);
    return G_SOURCE_REMOVE;
}

static void tell(int index, const char *id)
{
    tray_note *n = g_new0(tray_note, 1);
    n->index = index;
    n->id = g_strdup(id);
    g_idle_add(tell_idle, n);
}

/* ---- The menu (com.canonical.dbusmenu) ---- */

static GVariant *item_properties(int n)
{
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
    if (n == 0) {
        g_variant_builder_add(&b, "{sv}", "children-display", g_variant_new_string("submenu"));
    } else if (tray.items && n <= (int)tray.items->len) {
        tray_item *it = g_ptr_array_index(tray.items, n - 1);
        if (it->separator) {
            g_variant_builder_add(&b, "{sv}", "type", g_variant_new_string("separator"));
        } else {
            /* An underscore is dbusmenu's mnemonic mark: doubled, it is one. */
            GString *label = g_string_new(NULL);
            for (const char *c = it->label; *c; c++) {
                if (*c == '_')
                    g_string_append_c(label, '_');
                g_string_append_c(label, *c);
            }
            g_variant_builder_add(&b, "{sv}", "label", g_variant_new_string(label->str));
            g_string_free(label, true);
            g_variant_builder_add(&b, "{sv}", "enabled", g_variant_new_boolean(it->enabled));
        }
    }
    return g_variant_builder_end(&b);
}

static GVariant *layout(int n)
{
    GVariantBuilder children;
    g_variant_builder_init(&children, G_VARIANT_TYPE("av"));
    if (n == 0 && tray.items)
        for (guint i = 0; i < tray.items->len; i++)
            g_variant_builder_add(&children, "v", layout((int)i + 1));
    return g_variant_new("(i@a{sv}av)", n, item_properties(n), &children);
}

static bool item_exists(int n) { return n == 0 || (tray.items && n > 0 && n <= (int)tray.items->len); }

/* The menu about to show: built again by the Swift side, now. */
static void rebuild(void)
{
    bbshell_tray_emit(0, NULL);
}

static void event(int n, const char *what)
{
    if (strcmp(what, "clicked") || n <= 0 || !tray.items || n > (int)tray.items->len)
        return;
    tray_item *it = g_ptr_array_index(tray.items, n - 1);
    if (it->enabled && !it->separator)
        tell(2, it->id);
}

static void menu_call(GDBusConnection *c, const char *sender, const char *path, const char *iface,
                      const char *method, GVariant *params, GDBusMethodInvocation *inv, gpointer data)
{
    (void)c, (void)sender, (void)path, (void)iface, (void)data;
    if (!strcmp(method, "GetLayout")) {
        gint32 parent, depth;
        g_variant_get(params, "(ii^a&s)", &parent, &depth, NULL);
        if (!item_exists(parent)) {
            g_dbus_method_invocation_return_dbus_error(inv, "com.canonical.dbusmenu.Error", "no such item");
            return;
        }
        g_dbus_method_invocation_return_value(inv, g_variant_new("(u@(ia{sv}av))", tray.revision, layout(parent)));
    } else if (!strcmp(method, "GetGroupProperties")) {
        GVariantIter *ids;
        g_variant_get(params, "(ai^a&s)", &ids, NULL);
        GVariantBuilder b;
        g_variant_builder_init(&b, G_VARIANT_TYPE("a(ia{sv})"));
        gint32 n;
        while (g_variant_iter_next(ids, "i", &n))
            if (item_exists(n))
                g_variant_builder_add(&b, "(i@a{sv})", n, item_properties(n));
        g_variant_iter_free(ids);
        g_dbus_method_invocation_return_value(inv, g_variant_new("(a(ia{sv}))", &b));
    } else if (!strcmp(method, "GetProperty")) {
        gint32 n;
        const char *name;
        g_variant_get(params, "(i&s)", &n, &name);
        GVariant *props = item_properties(n);
        GVariant *v = g_variant_lookup_value(props, name, NULL);
        g_variant_unref(g_variant_ref_sink(props));
        if (!v) {
            g_dbus_method_invocation_return_dbus_error(inv, "com.canonical.dbusmenu.Error", "no such property");
            return;
        }
        g_dbus_method_invocation_return_value(inv, g_variant_new("(v)", v));
        g_variant_unref(v);
    } else if (!strcmp(method, "Event")) {
        gint32 n;
        const char *what;
        g_variant_get(params, "(i&svu)", &n, &what, NULL, NULL);
        event(n, what);
        g_dbus_method_invocation_return_value(inv, NULL);
    } else if (!strcmp(method, "EventGroup")) {
        GVariantIter *events;
        g_variant_get(params, "(a(isvu))", &events);
        gint32 n;
        const char *what;
        GVariant *v;
        guint32 t;
        while (g_variant_iter_next(events, "(i&svu)", &n, &what, &v, &t)) {
            event(n, what);
            g_variant_unref(v);
        }
        g_variant_iter_free(events);
        g_dbus_method_invocation_return_value(inv, g_variant_new("(ai)", NULL));
    } else if (!strcmp(method, "AboutToShow")) {
        gint32 n;
        g_variant_get(params, "(i)", &n);
        if (n == 0)
            rebuild();
        g_dbus_method_invocation_return_value(inv, g_variant_new("(b)", n == 0));
    } else if (!strcmp(method, "AboutToShowGroup")) {
        GVariantIter *ids;
        g_variant_get(params, "(ai)", &ids);
        gint32 n;
        bool root = false;
        while (g_variant_iter_next(ids, "i", &n))
            root = root || n == 0;
        g_variant_iter_free(ids);
        if (root)
            rebuild();
        GVariantBuilder updated;
        g_variant_builder_init(&updated, G_VARIANT_TYPE("ai"));
        if (root)
            g_variant_builder_add(&updated, "i", 0);
        g_dbus_method_invocation_return_value(inv, g_variant_new("(aiai)", &updated, NULL));
    } else {
        g_dbus_method_invocation_return_dbus_error(inv, "org.freedesktop.DBus.Error.UnknownMethod", method);
    }
}

static GVariant *menu_property(GDBusConnection *c, const char *sender, const char *path, const char *iface,
                               const char *name, GError **error, gpointer data)
{
    (void)c, (void)sender, (void)path, (void)iface, (void)error, (void)data;
    if (!strcmp(name, "Version"))
        return g_variant_new_uint32(3);
    if (!strcmp(name, "TextDirection"))
        return g_variant_new_string("ltr");
    if (!strcmp(name, "Status"))
        return g_variant_new_string("normal");
    if (!strcmp(name, "IconThemePath"))
        return g_variant_new_strv(NULL, 0);
    return NULL;
}

/* ---- The item (org.kde.StatusNotifierItem) ---- */

static void sni_call(GDBusConnection *c, const char *sender, const char *path, const char *iface,
                     const char *method, GVariant *params, GDBusMethodInvocation *inv, gpointer data)
{
    (void)c, (void)sender, (void)path, (void)iface, (void)data;
    if (!strcmp(method, "Activate")) {
        tell(1, NULL);
    } else if (!strcmp(method, "ProvideXdgActivationToken")) {
        const char *token;
        g_variant_get(params, "(&s)", &token);
        g_free(tray.token);
        tray.token = *token ? g_strdup(token) : NULL;
    }
    /* ContextMenu, SecondaryActivate and Scroll: the host shows the menu itself. */
    g_dbus_method_invocation_return_value(inv, NULL);
}

static GVariant *sni_property(GDBusConnection *c, const char *sender, const char *path, const char *iface,
                              const char *name, GError **error, gpointer data)
{
    (void)c, (void)sender, (void)path, (void)iface, (void)error, (void)data;
    if (!strcmp(name, "Category"))
        return g_variant_new_string("ApplicationStatus");
    if (!strcmp(name, "Id"))
        return g_variant_new_string(tray.id);
    if (!strcmp(name, "Title"))
        return g_variant_new_string(tray.title);
    if (!strcmp(name, "Status"))
        return g_variant_new_string("Active");
    if (!strcmp(name, "WindowId"))
        return g_variant_new_int32(0);
    if (!strcmp(name, "IconName"))
        return g_variant_new_string(tray.icon);
    if (!strcmp(name, "IconPixmap"))
        return g_variant_new_array(G_VARIANT_TYPE("(iiay)"), NULL, 0);
    if (!strcmp(name, "OverlayIconName") || !strcmp(name, "AttentionIconName") || !strcmp(name, "IconThemePath"))
        return g_variant_new_string("");
    if (!strcmp(name, "ToolTip"))
        return g_variant_new("(s@a(iiay)ss)", tray.icon, g_variant_new_array(G_VARIANT_TYPE("(iiay)"), NULL, 0),
                             tray.title, "");
    if (!strcmp(name, "ItemIsMenu"))
        return g_variant_new_boolean(false);
    if (!strcmp(name, "Menu"))
        return g_variant_new_object_path("/MenuBar");
    return NULL;
}

/* ---- The watcher: entered with it, and whether a host shows the items ---- */

static void set_shown(bool shown)
{
    if (shown == tray.shown)
        return;
    tray.shown = shown;
    tell(3, shown ? "1" : "0");
}

static void host_known(GObject *source, GAsyncResult *result, gpointer data)
{
    (void)data;
    GVariant *r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, NULL);
    if (!r)
        return;
    GVariant *v = NULL;
    g_variant_get(r, "(v)", &v);
    set_shown(v && g_variant_is_of_type(v, G_VARIANT_TYPE_BOOLEAN) && g_variant_get_boolean(v));
    if (v)
        g_variant_unref(v);
    g_variant_unref(r);
}

static void ask_host(void)
{
    g_dbus_connection_call(tray.bus, "org.kde.StatusNotifierWatcher", "/StatusNotifierWatcher",
                           "org.freedesktop.DBus.Properties", "Get",
                           g_variant_new("(ss)", "org.kde.StatusNotifierWatcher", "IsStatusNotifierHostRegistered"),
                           G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, 3000, NULL, host_known, NULL);
}

static void host_changed(GDBusConnection *c, const char *sender, const char *path, const char *iface,
                         const char *signal, GVariant *params, gpointer data)
{
    (void)c, (void)sender, (void)path, (void)iface, (void)params, (void)data;
    if (!strcmp(signal, "StatusNotifierHostRegistered"))
        set_shown(true);
    else
        ask_host();
}

static void registered(GObject *source, GAsyncResult *result, gpointer data)
{
    (void)data;
    GError *e = NULL;
    GVariant *r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, &e);
    if (r) {
        g_variant_unref(r);
        ask_host();
    } else {
        fprintf(stderr, "shell: the tray's watcher did not take the icon: %s\n", e ? e->message : "?");
        g_clear_error(&e);
    }
}

static void watcher_appeared(GDBusConnection *c, const char *name, const char *owner, gpointer data)
{
    (void)name, (void)owner, (void)data;
    g_dbus_connection_call(c, "org.kde.StatusNotifierWatcher", "/StatusNotifierWatcher",
                           "org.kde.StatusNotifierWatcher", "RegisterStatusNotifierItem",
                           g_variant_new("(s)", tray.name), NULL, G_DBUS_CALL_FLAGS_NONE, 5000, NULL, registered, NULL);
}

static void watcher_vanished(GDBusConnection *c, const char *name, gpointer data)
{
    (void)c, (void)name, (void)data;
    set_shown(false);
}

void bbshell_tray_start(const char *id, const char *title, const char *icon_name)
{
    if (tray.bus)
        return;
    tray.bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
    if (!tray.bus)
        return; /* no session bus: no tray */
    tray.id = g_strdup(id);
    tray.title = g_strdup(title);
    /* The installed icon (bluebox install --shell, the packages), else a
     * computer, which every icon theme has. */
    GtkIconTheme *theme = gtk_icon_theme_get_for_display(gdk_display_get_default());
    tray.icon = g_strdup(icon_name && gtk_icon_theme_has_icon(theme, icon_name) ? icon_name : "computer");
    tray.items = g_ptr_array_new_with_free_func(item_free);
    tray.revision = 1;

    static const GDBusInterfaceVTable sni_vtable = {sni_call, sni_property, NULL, {0}};
    static const GDBusInterfaceVTable menu_vtable = {menu_call, menu_property, NULL, {0}};
    GDBusNodeInfo *sni = g_dbus_node_info_new_for_xml(sni_xml, NULL);
    GDBusNodeInfo *menu = g_dbus_node_info_new_for_xml(menu_xml, NULL);
    GError *e = NULL;
    if (!sni || !menu ||
        !g_dbus_connection_register_object(tray.bus, "/StatusNotifierItem", sni->interfaces[0], &sni_vtable, NULL,
                                           NULL, &e) ||
        !g_dbus_connection_register_object(tray.bus, "/MenuBar", menu->interfaces[0], &menu_vtable, NULL, NULL, &e)) {
        fprintf(stderr, "shell: no tray icon: %s\n", e ? e->message : "?");
        g_clear_error(&e);
    }
    if (sni)
        g_dbus_node_info_unref(sni);
    if (menu)
        g_dbus_node_info_unref(menu);

    tray.name = g_strdup_printf("org.kde.StatusNotifierItem-%d-1", (int)getpid());
    tray.owner = g_bus_own_name_on_connection(tray.bus, tray.name, G_BUS_NAME_OWNER_FLAGS_NONE, NULL, NULL, NULL, NULL);
    tray.host_signal = g_dbus_connection_signal_subscribe(
        tray.bus, "org.kde.StatusNotifierWatcher", "org.kde.StatusNotifierWatcher", NULL, "/StatusNotifierWatcher",
        NULL, G_DBUS_SIGNAL_FLAGS_NONE, host_changed, NULL, NULL);
    tray.watch = g_bus_watch_name_on_connection(tray.bus, "org.kde.StatusNotifierWatcher", G_BUS_NAME_WATCHER_FLAGS_NONE,
                                                watcher_appeared, watcher_vanished, NULL, NULL);
}

void bbshell_tray_begin(void)
{
    if (tray.building)
        g_ptr_array_unref(tray.building);
    tray.building = g_ptr_array_new_with_free_func(item_free);
}

static void add(const char *id, const char *label, bool enabled, bool separator)
{
    if (!tray.building)
        bbshell_tray_begin();
    tray_item *it = g_new0(tray_item, 1);
    it->id = g_strdup(id ? id : "");
    it->label = g_strdup(label ? label : "");
    it->enabled = enabled;
    it->separator = separator;
    g_ptr_array_add(tray.building, it);
}

void bbshell_tray_item(const char *id, const char *label, bool enabled) { add(id, label, enabled, false); }
void bbshell_tray_separator(void) { add(NULL, NULL, false, true); }

void bbshell_tray_end(void)
{
    if (!tray.building)
        return;
    if (tray.items)
        g_ptr_array_unref(tray.items);
    tray.items = tray.building;
    tray.building = NULL;
    tray.revision++;
    if (tray.bus)
        g_dbus_connection_emit_signal(tray.bus, NULL, "/MenuBar", "com.canonical.dbusmenu", "LayoutUpdated",
                                      g_variant_new("(ui)", tray.revision, 0), NULL);
}

bool bbshell_tray_shown(void) { return tray.shown; }

char *bbshell_tray_items(void)
{
    GString *s = g_string_new(NULL);
    for (guint i = 0; tray.items && i < tray.items->len; i++) {
        tray_item *it = g_ptr_array_index(tray.items, i);
        if (it->enabled && !it->separator)
            g_string_append_printf(s, "%s\t%s\n", it->id, it->label);
    }
    return g_string_free(s, false);
}

char *bbshell_tray_take_token(void)
{
    char *t = tray.token;
    tray.token = NULL;
    return t;
}

#endif
