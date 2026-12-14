/*
 * The GTK host's keyboard read apart from GTK's key events (rawkeys.h).
 */
#include "rawkeys.h"

#ifdef __linux__

#include <X11/Xlib.h>
#include <X11/extensions/XInput2.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wayland-client.h>

#include "gtkhost.h"
#include "machine.h"

enum { NKEYS = 256, BY_READER = 1, BY_GTK = 2 };

/* All under the lock: the reader's thread and GTK's main thread both tell. */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static uint8_t by[NKEYS];              /* who told the machine the key is down */
static bool phys[NKEYS];               /* down as the reader last saw it */
static uint32_t seen[NKEYS], told[NKEYS]; /* presses the reader told; GTK's presses */
static bool focused, held, wayland;
static void (*sink)(int adb, int down);

static void post(int adb, int down)
{
    if (sink)
        sink(adb, down);
    else
        machine_post_key_state(adb, down);
}

/* Whether another key of the same Mac key (the other Shift) is down. */
static bool twin_down(int evdev, int adb)
{
    for (int i = 0; i < NKEYS; i++)
        if (i != evdev && by[i] && gtkhost_adb_key(i) == adb)
            return true;
    return false;
}

static void key_down(int evdev, int from)
{
    int adb = gtkhost_adb_key(evdev);
    by[evdev] = (uint8_t)from;
    if (!twin_down(evdev, adb))
        post(adb, 1);
}

static void key_up(int evdev)
{
    int adb = gtkhost_adb_key(evdev);
    by[evdev] = 0;
    if (!twin_down(evdev, adb))
        post(adb, 0);
}

static bool is_modifier(int evdev)
{
    switch (evdev) {
    case 29: case 97:   /* Ctrl */
    case 42: case 54:   /* Shift */
    case 56: case 100:  /* Alt */
    case 58:            /* Caps Lock */
    case 125: case 126: /* Super */
        return true;
    default:
        return false;
    }
}

/* Super-Alt-Ctrl held: the keys with them are the host's (hibernate, the
 * debugger, save points), as host_key and savepoint_key take them. */
static bool host_chord(void)
{
    return (phys[29] || phys[97]) && (phys[56] || phys[100]) && (phys[125] || phys[126]);
}

void rawkeys_key(int evdev, bool down)
{
    machine_log_keys(down ? "reader-press" : "reader-release", evdev, NULL);
    if (evdev < 0 || evdev >= NKEYS || gtkhost_adb_key(evdev) < 0)
        return;
    pthread_mutex_lock(&lock);
    phys[evdev] = down;
    if (!down) {
        if (by[evdev])
            key_up(evdev);
    } else if (!by[evdev] && focused && !held && (is_modifier(evdev) || !host_chord())) {
        seen[evdev]++;
        key_down(evdev, BY_READER);
    }
    pthread_mutex_unlock(&lock);
}

/* The keyboard came to one of the host's windows (again: from one of its
 * own, in a rootless run): what is no longer down is let go of. */
void rawkeys_enter(const int *evdev, int n)
{
    machine_log_keys("reader-focus", n, NULL);
    pthread_mutex_lock(&lock);
    focused = true;
    bool now[NKEYS] = {false};
    for (int i = 0; i < n; i++)
        if (evdev[i] >= 0 && evdev[i] < NKEYS)
            now[evdev[i]] = true;
    memcpy(phys, now, sizeof phys);
    for (int i = 0; i < NKEYS; i++)
        if (by[i] && !now[i])
            key_up(i);
    pthread_mutex_unlock(&lock);
}

/* Gone (perhaps only to another of the host's windows, whose enter
 * follows): the keys held stay until then, or until GTK says the host
 * lost the keyboard (rawkeys_release_all). */
void rawkeys_leave(void)
{
    machine_log_keys("reader-unfocus", 0, NULL);
    pthread_mutex_lock(&lock);
    focused = false;
    pthread_mutex_unlock(&lock);
}

void rawkeys_focus(bool on)
{
    pthread_mutex_lock(&lock);
    if (!wayland)
        focused = on;
    pthread_mutex_unlock(&lock);
}

void rawkeys_hold(bool on)
{
    pthread_mutex_lock(&lock);
    held = on;
    pthread_mutex_unlock(&lock);
}

void rawkeys_release_all(void)
{
    pthread_mutex_lock(&lock);
    for (int i = 0; i < NKEYS; i++) {
        if (sink && by[i])
            key_up(i);
        by[i] = 0;
        told[i] = seen[i];
    }
    if (!sink)
        machine_release_keys();
    pthread_mutex_unlock(&lock);
}

/* GTK's event for a key, which comes after the reader's: a press the
 * reader told already (counted) is passed over, one it didn't see (the
 * focus not known to it yet) is told now, and let go of with GTK's
 * release.  A release of a press the reader told is the reader's to give:
 * GTK's may be behind a later press. */
void rawkeys_gtk_key(int evdev, bool down, bool repeat)
{
    if (evdev < 0 || evdev >= NKEYS || gtkhost_adb_key(evdev) < 0 || repeat)
        return;
    pthread_mutex_lock(&lock);
    if (down) {
        if (seen[evdev] != told[evdev]) {
            told[evdev]++;
        } else if (!by[evdev]) {
            key_down(evdev, BY_GTK);
        }
    } else if (by[evdev] == BY_GTK) {
        key_up(evdev);
    }
    pthread_mutex_unlock(&lock);
}

void rawkeys_reset_for_tests(void (*fn)(int adb, int down))
{
    pthread_mutex_lock(&lock);
    memset(by, 0, sizeof by);
    memset(phys, 0, sizeof phys);
    memset(seen, 0, sizeof seen);
    memset(told, 0, sizeof told);
    focused = true;
    held = wayland = false;
    sink = fn;
    pthread_mutex_unlock(&lock);
}

/* ---- Wayland: a keyboard of the host's own ----
 *
 * On an event queue of its own, read on this thread: libwayland lets
 * several threads read one display (each prepares, the last to read
 * reads for all and each dispatches its own queue), so GTK's events go on
 * to its queue as before. */

static struct {
    struct wl_display *display;
    struct wl_event_queue *queue;
    struct wl_seat *seat;
    struct wl_keyboard *keyboard;
} wl;

static void kb_keymap(void *data, struct wl_keyboard *k, uint32_t format, int32_t fd, uint32_t size)
{
    (void)data, (void)k, (void)format, (void)size;
    close(fd); /* the codes are enough: gtkhost_adb_key */
}

static void kb_enter(void *data, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s, struct wl_array *keys)
{
    (void)data, (void)k, (void)serial, (void)s;
    int list[64], n = 0;
    const uint32_t *key = keys->data;
    for (size_t i = 0; i < keys->size / sizeof *key && n < 64; i++)
        list[n++] = (int)key[i];
    rawkeys_enter(list, n);
}

static void kb_leave(void *data, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s)
{
    (void)data, (void)k, (void)serial, (void)s;
    rawkeys_leave();
}

static void kb_key(void *data, struct wl_keyboard *k, uint32_t serial, uint32_t time, uint32_t key, uint32_t state)
{
    (void)data, (void)k, (void)serial, (void)time;
    rawkeys_key((int)key, state == WL_KEYBOARD_KEY_STATE_PRESSED);
}

static void kb_modifiers(void *data, struct wl_keyboard *k, uint32_t serial, uint32_t depressed, uint32_t latched,
                         uint32_t locked, uint32_t group)
{
    (void)data, (void)k, (void)serial, (void)depressed, (void)latched, (void)locked, (void)group;
}

static void kb_repeat_info(void *data, struct wl_keyboard *k, int32_t rate, int32_t delay)
{
    (void)data, (void)k, (void)rate, (void)delay;
}

static const struct wl_keyboard_listener keyboard_listener = {
    kb_keymap, kb_enter, kb_leave, kb_key, kb_modifiers, kb_repeat_info,
};

/* The seat's keyboard comes and goes (a compositor without a display has
 * one only once a virtual keyboard is made): while there is none, the key
 * events carry the state. */
static void seat_capabilities(void *data, struct wl_seat *seat, uint32_t caps)
{
    (void)data;
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !wl.keyboard) {
        wl.keyboard = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(wl.keyboard, &keyboard_listener, NULL);
        machine_set_key_state_apart(true);
    } else if (!(caps & WL_SEAT_CAPABILITY_KEYBOARD) && wl.keyboard) {
        if (wl_keyboard_get_version(wl.keyboard) >= WL_KEYBOARD_RELEASE_SINCE_VERSION)
            wl_keyboard_release(wl.keyboard);
        else
            wl_keyboard_destroy(wl.keyboard);
        wl.keyboard = NULL;
        rawkeys_leave();
        machine_set_key_state_apart(false);
    }
}

static void seat_name(void *data, struct wl_seat *seat, const char *name) { (void)data, (void)seat, (void)name; }

static const struct wl_seat_listener seat_listener = {seat_capabilities, seat_name};

static void registry_global(void *data, struct wl_registry *r, uint32_t name, const char *iface, uint32_t version)
{
    (void)data;
    if (!strcmp(iface, wl_seat_interface.name) && !wl.seat) { /* the first: GDK's default seat */
        wl.seat = wl_registry_bind(r, name, &wl_seat_interface, version < 5 ? version : 5);
        wl_seat_add_listener(wl.seat, &seat_listener, NULL);
    }
}

static void registry_remove(void *data, struct wl_registry *r, uint32_t name) { (void)data, (void)r, (void)name; }

static const struct wl_registry_listener registry_listener = {registry_global, registry_remove};

static void *wl_reader(void *arg)
{
    (void)arg;
    struct wl_display *d = wl.display;
    for (;;) {
        while (wl_display_prepare_read_queue(d, wl.queue) != 0)
            if (wl_display_dispatch_queue_pending(d, wl.queue) < 0)
                return NULL;
        wl_display_flush(d);
        struct pollfd p = {wl_display_get_fd(d), POLLIN, 0};
        if (poll(&p, 1, -1) < 0) {
            wl_display_cancel_read(d);
            if (errno == EINTR)
                continue;
            return NULL;
        }
        if (p.revents & (POLLERR | POLLHUP)) {
            wl_display_cancel_read(d);
            return NULL;
        }
        if (wl_display_read_events(d) < 0 || wl_display_dispatch_queue_pending(d, wl.queue) < 0)
            return NULL;
    }
}

static bool wl_start(struct wl_display *d)
{
    wl.display = d;
    wl.queue = wl_display_create_queue(d);
    struct wl_display *wrapped = wl_proxy_create_wrapper(d);
    wl_proxy_set_queue((struct wl_proxy *)wrapped, wl.queue);
    struct wl_registry *registry = wl_display_get_registry(wrapped);
    wl_proxy_wrapper_destroy(wrapped);
    wl_registry_add_listener(registry, &registry_listener, NULL);
    /* The seat, then its capabilities (the keyboard asked for), then the
     * keyboard's first events. */
    for (int i = 0; i < 3; i++)
        if (wl_display_roundtrip_queue(d, wl.queue) < 0)
            return false;
    if (!wl.seat) {
        wl_registry_destroy(registry);
        wl_event_queue_destroy(wl.queue);
        return false;
    }
    pthread_mutex_lock(&lock);
    wayland = true;
    pthread_mutex_unlock(&lock);
    pthread_t t;
    if (pthread_create(&t, NULL, wl_reader, NULL))
        return false;
    pthread_detach(t);
    return true;
}

/* ---- X11: XInput 2's raw key events ---- */

static int xi_opcode;

static void *x11_reader(void *arg)
{
    Display *x = arg;
    for (;;) {
        XEvent e;
        XNextEvent(x, &e);
        XGenericEventCookie *c = &e.xcookie;
        if (c->type != GenericEvent || c->extension != xi_opcode || !XGetEventData(x, c))
            continue;
        if (c->evtype == XI_RawKeyPress || c->evtype == XI_RawKeyRelease) {
            const XIRawEvent *r = c->data;
            bool down = c->evtype == XI_RawKeyPress;
            if (!(down && (r->flags & XIKeyRepeat)))
                rawkeys_key(r->detail - 8, down);
        }
        XFreeEventData(x, c);
    }
    return NULL;
}

static bool x11_start(const char *name)
{
    Display *x = XOpenDisplay(name);
    if (!x)
        return false;
    int event, error, major = 2, minor = 0;
    if (!XQueryExtension(x, "XInputExtension", &xi_opcode, &event, &error) ||
        XIQueryVersion(x, &major, &minor) != Success) {
        XCloseDisplay(x);
        return false;
    }
    unsigned char bits[XIMaskLen(XI_LASTEVENT)] = {0};
    XISetMask(bits, XI_RawKeyPress);
    XISetMask(bits, XI_RawKeyRelease);
    XIEventMask mask = {XIAllMasterDevices, (int)sizeof bits, bits};
    XISelectEvents(x, DefaultRootWindow(x), &mask, 1);
    XSync(x, False);
    pthread_t t;
    if (pthread_create(&t, NULL, x11_reader, x)) {
        XCloseDisplay(x);
        return false;
    }
    pthread_detach(t);
    return true;
}

bool rawkeys_start(void *wl_display, const char *x11_name)
{
    static bool started;
    if (started)
        return true;
    const char *e = getenv("BLUEBOX_RAW_KEYS");
    if (e && e[0] == '0')
        return false;
    /* (Wayland's reader tells the machine itself once the seat has a
     * keyboard.) */
    if (wl_display) {
        if (!wl_start(wl_display))
            return false;
    } else if (x11_name && x11_start(x11_name)) {
        machine_set_key_state_apart(true);
    } else {
        return false;
    }
    started = true;
    return true;
}

#else

bool rawkeys_start(void *wl_display, const char *x11_name)
{
    (void)wl_display, (void)x11_name;
    return false;
}
void rawkeys_hold(bool held) { (void)held; }
void rawkeys_focus(bool focused) { (void)focused; }
void rawkeys_release_all(void) {}
void rawkeys_gtk_key(int evdev, bool down, bool repeat) { (void)evdev, (void)down, (void)repeat; }
void rawkeys_key(int evdev, bool down) { (void)evdev, (void)down; }
void rawkeys_enter(const int *evdev, int n) { (void)evdev, (void)n; }
void rawkeys_leave(void) {}
void rawkeys_reset_for_tests(void (*sink)(int adb, int down)) { (void)sink; }

#endif
