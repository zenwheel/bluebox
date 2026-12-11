/*
 * The screen saver daemon's view of the desktop session (idlewatch.h): its
 * idle time from GNOME's Mutter, Wayland's ext-idle-notify-v1, X11's
 * MIT-SCREEN-SAVER or org.freedesktop.ScreenSaver, the desktop's lock and
 * inhibitors, timers and the saver's process, on GLib's main loop.
 */
#include "idlewatch.h"

#ifdef __linux__

#include <X11/Xlib.h>
#include <X11/extensions/scrnsaver.h>
#include <gio/gio.h>
#include <glib-unix.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <wayland-client.h>

static idlewatch_fn handler;
static GMainLoop *loop;
static int source = -1;

static void emit(int event, long value)
{
    if (handler)
        handler(event, value);
}

/* ---- The session bus ---- */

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

/* Whether a name is on the bus now (no service started for it). */
static bool has_owner(const char *name)
{
    GDBusConnection *c = bus();
    if (!c)
        return false;
    GVariant *r = g_dbus_connection_call_sync(c, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                                              "NameHasOwner", g_variant_new("(s)", name), G_VARIANT_TYPE("(b)"),
                                              G_DBUS_CALL_FLAGS_NONE, 1000, NULL, NULL);
    if (!r)
        return false;
    gboolean yes = false;
    g_variant_get(r, "(b)", &yes);
    g_variant_unref(r);
    return yes;
}

/* A call to a name that is there (never started for it), its answer or NULL. */
static GVariant *call(const char *name, const char *path, const char *iface, const char *method, GVariant *args,
                      const char *type)
{
    GDBusConnection *c = bus();
    if (!c || !has_owner(name)) {
        if (args)
            g_variant_unref(g_variant_ref_sink(args));
        return NULL;
    }
    return g_dbus_connection_call_sync(c, name, path, iface, method, args, type ? G_VARIANT_TYPE(type) : NULL,
                                       G_DBUS_CALL_FLAGS_NO_AUTO_START, 2000, NULL, NULL);
}

static bool call_bool(const char *name, const char *path, const char *iface, const char *method, GVariant *args,
                      bool *out)
{
    GVariant *r = call(name, path, iface, method, args, "(b)");
    if (!r)
        return false;
    gboolean b = false;
    g_variant_get(r, "(b)", &b);
    g_variant_unref(r);
    *out = b;
    return true;
}

/* ---- GNOME: org.gnome.Mutter.IdleMonitor ---- */

#define MUTTER "org.gnome.Mutter.IdleMonitor"
#define MUTTER_PATH "/org/gnome/Mutter/IdleMonitor/Core"

static struct {
    guint fired_sub, owner_sub;
    guint32 idle_id, active_id;
    unsigned ms;
} mutter;

static guint32 mutter_add(const char *method, GVariant *args)
{
    GVariant *r = call(MUTTER, MUTTER_PATH, MUTTER, method, args, "(u)");
    if (!r)
        return 0;
    guint32 id = 0;
    g_variant_get(r, "(u)", &id);
    g_variant_unref(r);
    return id;
}

static void mutter_remove(guint32 *id)
{
    if (*id) {
        GVariant *r = call(MUTTER, MUTTER_PATH, MUTTER, "RemoveWatch", g_variant_new("(u)", *id), NULL);
        if (r)
            g_variant_unref(r);
    }
    *id = 0;
}

static void mutter_fired(GDBusConnection *c, const char *sender, const char *path, const char *iface,
                         const char *signal, GVariant *params, gpointer data)
{
    (void)c, (void)sender, (void)path, (void)iface, (void)signal, (void)data;
    guint32 id = 0;
    g_variant_get(params, "(u)", &id);
    if (id && id == mutter.idle_id) {
        /* The active watch is one-shot: one for each time it went idle. */
        if (!mutter.active_id)
            mutter.active_id = mutter_add("AddUserActiveWatch", NULL);
        emit(IDLEWATCH_IDLED, 0);
    } else if (id && id == mutter.active_id) {
        mutter.active_id = 0;
        emit(IDLEWATCH_RESUMED, 0);
    }
}

/* GNOME Shell restarted (X11's Alt-F2 r): its watches went with it. */
static void mutter_owner(GDBusConnection *c, const char *sender, const char *path, const char *iface,
                         const char *signal, GVariant *params, gpointer data)
{
    (void)c, (void)sender, (void)path, (void)iface, (void)signal, (void)data;
    const char *name = NULL, *old = NULL, *now = NULL;
    g_variant_get(params, "(&s&s&s)", &name, &old, &now);
    mutter.idle_id = mutter.active_id = 0;
    if (now && *now && mutter.ms)
        idlewatch_arm(mutter.ms);
}

static bool mutter_open(char *why, size_t n)
{
    GVariant *r = call(MUTTER, MUTTER_PATH, MUTTER, "GetIdletime", NULL, "(t)");
    if (!r) {
        snprintf(why, n, "no %s on the session bus (not GNOME)", MUTTER);
        return false;
    }
    g_variant_unref(r);
    mutter.fired_sub = g_dbus_connection_signal_subscribe(bus(), MUTTER, MUTTER, "WatchFired", MUTTER_PATH, NULL,
                                                          G_DBUS_SIGNAL_FLAGS_NONE, mutter_fired, NULL, NULL);
    mutter.owner_sub = g_dbus_connection_signal_subscribe(bus(), "org.freedesktop.DBus", "org.freedesktop.DBus",
                                                          "NameOwnerChanged", "/org/freedesktop/DBus", MUTTER,
                                                          G_DBUS_SIGNAL_FLAGS_NONE, mutter_owner, NULL, NULL);
    return true;
}

static void mutter_close(void)
{
    mutter_remove(&mutter.idle_id);
    mutter_remove(&mutter.active_id);
    if (mutter.fired_sub)
        g_dbus_connection_signal_unsubscribe(bus(), mutter.fired_sub);
    if (mutter.owner_sub)
        g_dbus_connection_signal_unsubscribe(bus(), mutter.owner_sub);
    memset(&mutter, 0, sizeof mutter);
}

static bool mutter_arm(unsigned ms)
{
    mutter_remove(&mutter.idle_id);
    mutter_remove(&mutter.active_id);
    mutter.ms = ms;
    mutter.idle_id = mutter_add("AddIdleWatch", g_variant_new("(t)", (guint64)ms));
    return mutter.idle_id != 0;
}

/* ---- Wayland: ext-idle-notify-v1 ----
 *
 * The protocol's interfaces as wayland-scanner would write them from
 * wayland-protocols' staging/ext-idle-notify/ext-idle-notify-v1.xml
 * (version 1's requests: destroy, get_idle_notification(new_id, uint
 * timeout in ms, object wl_seat); events idled and resumed). */

extern const struct wl_interface ext_idle_notification_v1_interface;
static const struct wl_interface *idle_types[] = {
    NULL,
    &ext_idle_notification_v1_interface,
    NULL,
    &wl_seat_interface,
};
static const struct wl_message notifier_requests[] = {
    {"destroy", "", idle_types},
    {"get_idle_notification", "nuo", idle_types + 1},
};
const struct wl_interface ext_idle_notifier_v1_interface = {
    "ext_idle_notifier_v1", 1, 2, notifier_requests, 0, NULL,
};
static const struct wl_message notification_requests[] = {
    {"destroy", "", idle_types},
};
static const struct wl_message notification_events[] = {
    {"idled", "", idle_types},
    {"resumed", "", idle_types},
};
const struct wl_interface ext_idle_notification_v1_interface = {
    "ext_idle_notification_v1", 1, 1, notification_requests, 2, notification_events,
};

static struct {
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_proxy *notifier, *notification;
    struct wl_seat *seat;
    guint watch;
} wl;

static void wl_global(void *data, struct wl_registry *registry, uint32_t name, const char *iface, uint32_t version)
{
    (void)data, (void)version;
    if (!strcmp(iface, ext_idle_notifier_v1_interface.name) && !wl.notifier)
        wl.notifier = wl_registry_bind(registry, name, &ext_idle_notifier_v1_interface, 1);
    else if (!strcmp(iface, wl_seat_interface.name) && !wl.seat)
        wl.seat = wl_registry_bind(registry, name, &wl_seat_interface, 1);
}

static void wl_global_remove(void *data, struct wl_registry *registry, uint32_t name)
{
    (void)data, (void)registry, (void)name;
}

static const struct wl_registry_listener registry_listener = {wl_global, wl_global_remove};

static void wl_idled(void *data, struct wl_proxy *n)
{
    (void)data, (void)n;
    emit(IDLEWATCH_IDLED, 0);
}

static void wl_resumed(void *data, struct wl_proxy *n)
{
    (void)data, (void)n;
    emit(IDLEWATCH_RESUMED, 0);
}

static const struct {
    void (*idled)(void *, struct wl_proxy *);
    void (*resumed)(void *, struct wl_proxy *);
} notification_listener = {wl_idled, wl_resumed};

static gboolean wl_readable(int fd, GIOCondition cond, gpointer data)
{
    (void)fd, (void)data;
    if ((cond & (G_IO_HUP | G_IO_ERR)) || wl_display_dispatch(wl.display) < 0) {
        wl.watch = 0;
        emit(IDLEWATCH_LOST, 0);
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

static void wl_close(void)
{
    if (wl.watch)
        g_source_remove(wl.watch);
    if (wl.notification)
        wl_proxy_marshal_flags(wl.notification, 0, NULL, wl_proxy_get_version(wl.notification),
                               WL_MARSHAL_FLAG_DESTROY);
    if (wl.notifier)
        wl_proxy_marshal_flags(wl.notifier, 0, NULL, wl_proxy_get_version(wl.notifier), WL_MARSHAL_FLAG_DESTROY);
    if (wl.seat)
        wl_proxy_destroy((struct wl_proxy *)wl.seat);
    if (wl.registry)
        wl_registry_destroy(wl.registry);
    if (wl.display)
        wl_display_disconnect(wl.display);
    memset(&wl, 0, sizeof wl);
}

static bool wl_open(char *why, size_t n)
{
    const char *name = getenv("WAYLAND_DISPLAY");
    if (!name || !*name) {
        snprintf(why, n, "no Wayland display (WAYLAND_DISPLAY)");
        return false;
    }
    wl.display = wl_display_connect(NULL);
    if (!wl.display) {
        snprintf(why, n, "cannot connect to the Wayland display %s", name);
        return false;
    }
    wl.registry = wl_display_get_registry(wl.display);
    wl_registry_add_listener(wl.registry, &registry_listener, NULL);
    wl_display_roundtrip(wl.display);
    if (!wl.notifier || !wl.seat) {
        snprintf(why, n, "the compositor has no %s", wl.seat ? "ext-idle-notify-v1" : "seat");
        wl_close();
        return false;
    }
    wl.watch = g_unix_fd_add(wl_display_get_fd(wl.display), G_IO_IN | G_IO_HUP | G_IO_ERR, wl_readable, NULL);
    return true;
}

static bool wl_arm(unsigned ms)
{
    if (wl.notification)
        wl_proxy_marshal_flags(wl.notification, 0, NULL, wl_proxy_get_version(wl.notification),
                               WL_MARSHAL_FLAG_DESTROY);
    wl.notification = wl_proxy_marshal_flags(wl.notifier, 1, &ext_idle_notification_v1_interface,
                                             wl_proxy_get_version(wl.notifier), 0, NULL, (uint32_t)ms, wl.seat);
    if (!wl.notification)
        return false;
    wl_proxy_add_listener(wl.notification, (void (**)(void))&notification_listener, NULL);
    return wl_display_flush(wl.display) >= 0;
}

/* ---- X11: MIT-SCREEN-SAVER ---- */

static struct {
    Display *display;
    XScreenSaverInfo *info;
} x11;

static int x11_lost(Display *d)
{
    (void)d;
    /* Xlib ends the process once this returns: the session has ended. */
    emit(IDLEWATCH_LOST, 0);
    return 0;
}

static void x11_close(void)
{
    if (x11.info)
        XFree(x11.info);
    if (x11.display)
        XCloseDisplay(x11.display);
    memset(&x11, 0, sizeof x11);
}

static bool x11_open(bool forced, char *why, size_t n)
{
    const char *name = getenv("DISPLAY");
    const char *wayland = getenv("WAYLAND_DISPLAY");
    if (!name || !*name) {
        snprintf(why, n, "no X display (DISPLAY)");
        return false;
    }
    if (!forced && wayland && *wayland) {
        snprintf(why, n, "a Wayland session (Xwayland's idle time counts only its own windows' input)");
        return false;
    }
    x11.display = XOpenDisplay(NULL);
    if (!x11.display) {
        snprintf(why, n, "cannot open the X display %s", name);
        return false;
    }
    int event, error;
    if (!XScreenSaverQueryExtension(x11.display, &event, &error)) {
        snprintf(why, n, "the X server has no MIT-SCREEN-SAVER extension");
        x11_close();
        return false;
    }
    x11.info = XScreenSaverAllocInfo();
    XSetIOErrorHandler(x11_lost);
    return true;
}

static long x11_idle(void)
{
    if (!x11.display || !XScreenSaverQueryInfo(x11.display, DefaultRootWindow(x11.display), x11.info))
        return -1;
    return (long)x11.info->idle;
}

/* ---- org.freedesktop.ScreenSaver ---- */

#define FDO "org.freedesktop.ScreenSaver"

static long fdo_idle(void)
{
    GVariant *r = call(FDO, "/org/freedesktop/ScreenSaver", FDO, "GetSessionIdleTime", NULL, "(u)");
    if (!r)
        r = call(FDO, "/ScreenSaver", FDO, "GetSessionIdleTime", NULL, "(u)");
    if (!r)
        return -1;
    guint32 t = 0;
    g_variant_get(r, "(u)", &t);
    g_variant_unref(r);
    return (long)t;
}

static bool fdo_open(char *why, size_t n)
{
    if (!has_owner(FDO)) {
        snprintf(why, n, "no %s on the session bus", FDO);
        return false;
    }
    if (fdo_idle() < 0) {
        snprintf(why, n, "%s has no GetSessionIdleTime here", FDO);
        return false;
    }
    return true;
}

/* ---- The lock ---- */

static guint lock_subs[2];

static void lock_changed(GDBusConnection *c, const char *sender, const char *path, const char *iface,
                         const char *signal, GVariant *params, gpointer data)
{
    (void)c, (void)sender, (void)path, (void)iface, (void)signal, (void)data;
    if (!g_variant_is_of_type(params, G_VARIANT_TYPE("(b)")))
        return;
    gboolean on = false;
    g_variant_get(params, "(b)", &on);
    emit(IDLEWATCH_LOCKED, on);
}

static void lock_watch(void)
{
    if (!bus() || lock_subs[0])
        return;
    lock_subs[0] = g_dbus_connection_signal_subscribe(bus(), NULL, "org.gnome.ScreenSaver", "ActiveChanged", NULL,
                                                      NULL, G_DBUS_SIGNAL_FLAGS_NONE, lock_changed, NULL, NULL);
    lock_subs[1] = g_dbus_connection_signal_subscribe(bus(), NULL, FDO, "ActiveChanged", NULL, NULL,
                                                      G_DBUS_SIGNAL_FLAGS_NONE, lock_changed, NULL, NULL);
}

bool idlewatch_locked(void)
{
    bool on = false;
    if (call_bool("org.gnome.ScreenSaver", "/org/gnome/ScreenSaver", "org.gnome.ScreenSaver", "GetActive", NULL, &on))
        return on;
    if (call_bool(FDO, "/org/freedesktop/ScreenSaver", FDO, "GetActive", NULL, &on))
        return on;
    return false;
}

bool idlewatch_inhibited(void)
{
    bool on = false;
    if (call_bool("org.gnome.SessionManager", "/org/gnome/SessionManager", "org.gnome.SessionManager", "IsInhibited",
                  g_variant_new("(u)", 8u), &on) && on)
        return true;
    if (call_bool("org.freedesktop.PowerManagement.Inhibit", "/org/freedesktop/PowerManagement/Inhibit",
                  "org.freedesktop.PowerManagement.Inhibit", "HasInhibit", NULL, &on) && on)
        return true;
    return false;
}

/* ---- Choosing a source ---- */

const char *idlewatch_name(int s)
{
    static const char *const names[] = {"gnome", "wayland", "x11", "freedesktop"};
    return s >= 0 && s < 4 ? names[s] : "none";
}

static bool open_one(int s, bool forced, char *why, size_t n)
{
    switch (s) {
    case IDLEWATCH_GNOME: return mutter_open(why, n);
    case IDLEWATCH_WAYLAND: return wl_open(why, n);
    case IDLEWATCH_X11: return x11_open(forced, why, n);
    case IDLEWATCH_FREEDESKTOP: return fdo_open(why, n);
    default: snprintf(why, n, "no such source"); return false;
    }
}

static void close_one(int s)
{
    switch (s) {
    case IDLEWATCH_GNOME: mutter_close(); break;
    case IDLEWATCH_WAYLAND: wl_close(); break;
    case IDLEWATCH_X11: x11_close(); break;
    default: break;
    }
}

int idlewatch_open(int wanted, idlewatch_fn fn, char *why, size_t n)
{
    handler = fn;
    if (why && n)
        why[0] = 0;
    char one[256];
    if (wanted >= 0) {
        if (!open_one(wanted, true, one, sizeof one)) {
            snprintf(why, n, "%s: %s", idlewatch_name(wanted), one);
            return -1;
        }
        source = wanted;
    } else {
        for (int s = 0; s < 4 && source < 0; s++) {
            if (open_one(s, false, one, sizeof one))
                source = s;
            else if (why && n)
                snprintf(why + strlen(why), n - strlen(why), "%s%s: %s", why[0] ? "; " : "", idlewatch_name(s), one);
        }
        if (source < 0)
            return -1;
    }
    lock_watch();
    return source;
}

unsigned idlewatch_available(void)
{
    unsigned bits = 0;
    char why[256];
    for (int s = 0; s < 4; s++) {
        if (s == source) {
            bits |= 1u << s;
            continue;
        }
        if (open_one(s, false, why, sizeof why)) {
            bits |= 1u << s;
            close_one(s);
        }
    }
    return bits;
}

bool idlewatch_tells(void) { return source == IDLEWATCH_GNOME || source == IDLEWATCH_WAYLAND; }

bool idlewatch_arm(unsigned ms)
{
    if (source == IDLEWATCH_GNOME)
        return mutter_arm(ms);
    if (source == IDLEWATCH_WAYLAND)
        return wl_arm(ms);
    return false;
}

long idlewatch_idle(void)
{
    if (source == IDLEWATCH_X11)
        return x11_idle();
    if (source == IDLEWATCH_FREEDESKTOP)
        return fdo_idle();
    return -1;
}

/* ---- Timers, the saver's process, signals, the loop ---- */

static gboolean timer_fired(gpointer data)
{
    emit(IDLEWATCH_TIMER, (long)(intptr_t)data);
    return G_SOURCE_REMOVE;
}

void idlewatch_after(int ms, long token)
{
    g_timeout_add((guint)(ms < 0 ? 0 : ms), timer_fired, (gpointer)(intptr_t)token);
}

/* The saver's processes still there (not yet reaped). */
#define MAX_CHILDREN 8
static GPid children[MAX_CHILDREN];

static bool child_alive(GPid pid)
{
    for (int i = 0; i < MAX_CHILDREN; i++)
        if (children[i] == pid)
            return pid > 0;
    return false;
}

static void child_gone(GPid pid, gint status, gpointer data)
{
    (void)status, (void)data;
    for (int i = 0; i < MAX_CHILDREN; i++)
        if (children[i] == pid)
            children[i] = 0;
    g_spawn_close_pid(pid);
    emit(IDLEWATCH_CHILD, (long)pid);
}

/* The saver goes when the daemon does, however it ends. */
static void child_setup(gpointer data)
{
    (void)data;
    prctl(PR_SET_PDEATHSIG, SIGTERM);
}

long idlewatch_spawn(const char *const *argv)
{
    GPid pid = 0;
    GError *e = NULL;
    if (!g_spawn_async(NULL, (char **)argv, NULL, G_SPAWN_DO_NOT_REAP_CHILD, child_setup, NULL, &pid, &e)) {
        fprintf(stderr, "bluebox: cannot start %s: %s\n", argv[0], e ? e->message : "?");
        g_clear_error(&e);
        return -1;
    }
    g_child_watch_add(pid, child_gone, NULL);
    for (int i = 0; i < MAX_CHILDREN; i++)
        if (!children[i]) {
            children[i] = pid;
            break;
        }
    return (long)pid;
}

/* Not gone three seconds after SIGTERM (it came as the run was starting,
 * before it listens for it): killed. */
static gboolean stop_hard(gpointer data)
{
    GPid pid = (GPid)(intptr_t)data;
    if (child_alive(pid))
        kill(pid, SIGKILL);
    return G_SOURCE_REMOVE;
}

void idlewatch_stop(long pid)
{
    if (pid <= 0 || !child_alive((GPid)pid))
        return;
    kill((pid_t)pid, SIGTERM);
    g_timeout_add_seconds(3, stop_hard, (gpointer)(intptr_t)pid);
}

void idlewatch_stop_now(long pid)
{
    if (pid <= 0 || !child_alive((GPid)pid))
        return;
    kill((pid_t)pid, SIGTERM);
    for (int i = 0; i < 30; i++) {
        if (waitpid((pid_t)pid, NULL, WNOHANG) == (pid_t)pid)
            return;
        g_usleep(100000);
    }
    kill((pid_t)pid, SIGKILL);
    waitpid((pid_t)pid, NULL, 0);
}

static gboolean on_signal(gpointer data)
{
    emit(IDLEWATCH_SIGNAL, (long)(intptr_t)data);
    return G_SOURCE_CONTINUE;
}

void idlewatch_run(void)
{
    if (!loop) {
        loop = g_main_loop_new(NULL, false);
        g_unix_signal_add(SIGTERM, on_signal, GINT_TO_POINTER(SIGTERM));
        g_unix_signal_add(SIGINT, on_signal, GINT_TO_POINTER(SIGINT));
        g_unix_signal_add(SIGHUP, on_signal, GINT_TO_POINTER(SIGHUP));
    }
    g_main_loop_run(loop);
}

void idlewatch_quit(void)
{
    if (loop)
        g_main_loop_quit(loop);
}

#else

int idlewatch_open(int wanted, idlewatch_fn fn, char *why, size_t n)
{
    (void)wanted, (void)fn;
    if (why && n)
        why[0] = 0;
    return -1;
}
unsigned idlewatch_available(void) { return 0; }
const char *idlewatch_name(int source)
{
    (void)source;
    return "none";
}
bool idlewatch_tells(void) { return false; }
bool idlewatch_arm(unsigned ms)
{
    (void)ms;
    return false;
}
long idlewatch_idle(void) { return -1; }
bool idlewatch_locked(void) { return false; }
bool idlewatch_inhibited(void) { return false; }
void idlewatch_after(int ms, long token) { (void)ms, (void)token; }
long idlewatch_spawn(const char *const *argv)
{
    (void)argv;
    return -1;
}
void idlewatch_stop(long pid) { (void)pid; }
void idlewatch_stop_now(long pid) { (void)pid; }
void idlewatch_run(void) {}
void idlewatch_quit(void) {}

#endif
