/*
 * The desktop's accent colour (accent.h): the settings portal's, else
 * GNOME's GSettings key, read and followed on GLib's main loop.
 */
#include "accent.h"

#include <string.h>

/* libadwaita's accent colours (AdwAccentColor), which GNOME's portal
 * answers for the names its Appearance settings store. */
static const struct {
    const char *name;
    unsigned rgb;
} named[] = {
    { "blue", 0x3584E4 },   { "teal", 0x2190A4 }, { "green", 0x3A944A },
    { "yellow", 0xC88800 }, { "orange", 0xED5B00 }, { "red", 0xE62D42 },
    { "pink", 0xD56199 },   { "purple", 0x9141AC }, { "slate", 0x6F8396 },
};

bool accent_named(const char *name, double rgb[3])
{
    for (size_t i = 0; name && i < sizeof named / sizeof named[0]; i++)
        if (!strcmp(name, named[i].name)) {
            rgb[0] = ((named[i].rgb >> 16) & 0xFF) / 255.0;
            rgb[1] = ((named[i].rgb >> 8) & 0xFF) / 255.0;
            rgb[2] = (named[i].rgb & 0xFF) / 255.0;
            return true;
        }
    return false;
}

#ifdef __linux__

#include <gio/gio.h>

#define PORTAL_NAME "org.freedesktop.portal.Desktop"
#define PORTAL_PATH "/org/freedesktop/portal/desktop"
#define SETTINGS "org.freedesktop.portal.Settings"
#define APPEARANCE "org.freedesktop.appearance"

static GDBusConnection *bus(void)
{
    static GDBusConnection *c;
    static bool tried;
    if (!tried) {
        tried = true;
        c = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
    }
    return c;
}

/* The portal's (ddd): each part in 0..1, else none chosen. */
static bool from_variant(GVariant *v, double rgb[3])
{
    while (v && g_variant_is_of_type(v, G_VARIANT_TYPE_VARIANT)) { /* Read wraps it twice */
        GVariant *in = g_variant_get_variant(v);
        g_variant_unref(v);
        v = in;
    }
    bool ok = false;
    if (v && g_variant_is_of_type(v, G_VARIANT_TYPE("(ddd)"))) {
        g_variant_get(v, "(ddd)", &rgb[0], &rgb[1], &rgb[2]);
        ok = rgb[0] >= 0 && rgb[0] <= 1 && rgb[1] >= 0 && rgb[1] <= 1 && rgb[2] >= 0 && rgb[2] <= 1;
    }
    if (v)
        g_variant_unref(v);
    return ok;
}

static bool portal_read(double rgb[3])
{
    GDBusConnection *c = bus();
    if (!c)
        return false;
    /* ReadOne (version 2), else the older Read. */
    const char *methods[] = { "ReadOne", "Read" };
    for (int i = 0; i < 2; i++) {
        GVariant *r = g_dbus_connection_call_sync(c, PORTAL_NAME, PORTAL_PATH, SETTINGS, methods[i],
                                                  g_variant_new("(ss)", APPEARANCE, "accent-color"),
                                                  G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, 1000, NULL, NULL);
        if (!r)
            continue;
        GVariant *v = NULL;
        g_variant_get(r, "(v)", &v);
        g_variant_unref(r);
        return from_variant(v, rgb);
    }
    return false;
}

/* GNOME's own key, where its schema is installed (GNOME 47 and later). */
static GSettings *gnome_settings(void)
{
    static GSettings *s;
    static bool tried;
    if (!tried) {
        tried = true;
        GSettingsSchemaSource *src = g_settings_schema_source_get_default();
        GSettingsSchema *schema = src ? g_settings_schema_source_lookup(src, "org.gnome.desktop.interface", true) : NULL;
        if (schema && g_settings_schema_has_key(schema, "accent-color"))
            s = g_settings_new("org.gnome.desktop.interface");
        if (schema)
            g_settings_schema_unref(schema);
    }
    return s;
}

static bool gnome_read(double rgb[3])
{
    GSettings *s = gnome_settings();
    if (!s)
        return false;
    char *name = g_settings_get_string(s, "accent-color");
    bool ok = accent_named(name, rgb);
    g_free(name);
    return ok;
}

bool accent_read(double rgb[3])
{
    return portal_read(rgb) || gnome_read(rgb);
}

static accent_fn follower;

static void portal_changed(GDBusConnection *c, const char *sender, const char *path, const char *iface,
                           const char *signal, GVariant *params, gpointer data)
{
    (void)c, (void)sender, (void)path, (void)iface, (void)signal, (void)data;
    const char *ns = NULL, *key = NULL;
    GVariant *v = NULL;
    g_variant_get(params, "(&s&sv)", &ns, &key, &v);
    double rgb[3];
    if (strcmp(ns, APPEARANCE) || strcmp(key, "accent-color")) {
        g_variant_unref(v);
        return;
    }
    if (from_variant(v, rgb) && follower)
        follower(rgb[0], rgb[1], rgb[2]);
}

static void gnome_changed(GSettings *s, const char *key, gpointer data)
{
    (void)s, (void)key, (void)data;
    double rgb[3];
    /* The portal answers first where it is: it says the same. */
    if (accent_read(rgb) && follower)
        follower(rgb[0], rgb[1], rgb[2]);
}

void accent_follow(accent_fn fn)
{
    if (follower)
        return;
    follower = fn;
    GDBusConnection *c = bus();
    double rgb[3];
    if (c && portal_read(rgb))
        g_dbus_connection_signal_subscribe(c, PORTAL_NAME, SETTINGS, "SettingChanged", PORTAL_PATH, APPEARANCE,
                                           G_DBUS_SIGNAL_FLAGS_NONE, portal_changed, NULL, NULL);
    else if (gnome_settings())
        g_signal_connect(gnome_settings(), "changed::accent-color", G_CALLBACK(gnome_changed), NULL);
}

#else

bool accent_read(double rgb[3])
{
    (void)rgb;
    return false;
}

void accent_follow(accent_fn fn) { (void)fn; }

#endif
