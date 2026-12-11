/*
 * Game controllers on Linux, from evdev (gamepad.h).
 *
 * The mapping follows the kernel's gamepad interface and, where drivers
 * differ, SDL's own reading of evdev pads (its Linux joystick driver's
 * default gamepad mapping): the face buttons by position (BTN_SOUTH is A,
 * BTN_EAST B) except that Xbox-style drivers report the left button as
 * BTN_X and the top one as BTN_Y while Sony's report BTN_WEST and
 * BTN_NORTH, which are the same codes the other way round; the right stick
 * on ABS_RX/ABS_RY with the triggers on ABS_Z/ABS_RZ, or (older
 * PlayStation drivers and many USB pads) the right stick on ABS_Z/ABS_RZ
 * with the triggers on ABS_RX/ABS_RY; the d-pad as buttons or as the
 * first hat.  A joystick (BTN_TRIGGER and on) is a pad too, its buttons in
 * order as A, B, X, Y and the shoulders, as InputSprocket's games take a
 * joystick's.  Sticks are -1 to 1 with up positive (evdev's Y grows
 * down), inside the device's flat area 0; triggers 0 to 1, pressed past
 * half way as GameController.framework's are.
 */
#ifdef __linux__

#include "gamepad.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <unistd.h>

enum { SONY = 0x054C };

/* Where each of the pad's axes comes from (-1: none). */
enum { A_LX, A_LY, A_RX, A_RY, A_LT, A_RT, A_HX, A_HY, A_COUNT };

struct gtkhost_pad {
    char name[64];
    struct {
        int code;
        int32_t minimum, maximum, flat;
        int32_t value;
    } axis[A_COUNT];
    /* Key codes to MACHINE_PAD_* bits. */
    struct {
        uint16_t code;
        uint32_t bit;
    } keys[32];
    int nkeys;
    uint32_t down;     /* the buttons held, by key */
    uint32_t digital;  /* L2/R2 as keys: their trigger axes follow when there are none */
    machine_gamepad shown;
};

static bool has_key(const uint16_t *keys, int n, uint16_t code)
{
    for (int i = 0; i < n; i++)
        if (keys[i] == code)
            return true;
    return false;
}

static const gtkhost_pad_axis *find_axis(const gtkhost_pad_axis *axes, int n, uint16_t code)
{
    for (int i = 0; i < n; i++)
        if (axes[i].code == code && axes[i].maximum > axes[i].minimum)
            return &axes[i];
    return NULL;
}

static void use_axis(gtkhost_pad *p, int which, const gtkhost_pad_axis *a)
{
    if (!a)
        return;
    p->axis[which].code = a->code;
    p->axis[which].minimum = a->minimum;
    p->axis[which].maximum = a->maximum;
    p->axis[which].flat = a->flat;
    /* At rest until told: a stick in the middle, a trigger up. */
    p->axis[which].value = which == A_LT || which == A_RT ? a->minimum : (a->minimum + a->maximum) / 2;
}

static void map_key(gtkhost_pad *p, const uint16_t *keys, int n, uint16_t code, uint32_t bit)
{
    if (has_key(keys, n, code) && p->nkeys < 32) {
        p->keys[p->nkeys].code = code;
        p->keys[p->nkeys++].bit = bit;
    }
}

gtkhost_pad *gtkhost_pad_new(uint16_t vendor, const char *name, const uint16_t *keys, int nkeys,
                             const gtkhost_pad_axis *axes, int naxes)
{
    bool gamepad = has_key(keys, nkeys, BTN_SOUTH), joystick = has_key(keys, nkeys, BTN_TRIGGER);
    const gtkhost_pad_axis *x = find_axis(axes, naxes, ABS_X), *y = find_axis(axes, naxes, ABS_Y);
    const gtkhost_pad_axis *hx = find_axis(axes, naxes, ABS_HAT0X), *hy = find_axis(axes, naxes, ABS_HAT0Y);
    bool dpad = has_key(keys, nkeys, BTN_DPAD_UP) || (hx && hy);
    /* A controller: its buttons, and a stick or a d-pad (not a keyboard,
     * a mouse, a touchpad or a pad's motion sensors). */
    if (!(gamepad || joystick) || !((x && y) || dpad) || has_key(keys, nkeys, KEY_A) ||
        has_key(keys, nkeys, BTN_LEFT) || find_axis(axes, naxes, ABS_MT_POSITION_X))
        return NULL;
    gtkhost_pad *p = calloc(1, sizeof *p);
    if (!p)
        return NULL;
    snprintf(p->name, sizeof p->name, "%s", name && *name ? name : "Game controller");
    for (int i = 0; i < A_COUNT; i++)
        p->axis[i].code = -1;
    use_axis(p, A_LX, x);
    use_axis(p, A_LY, y);
    const gtkhost_pad_axis *rx = find_axis(axes, naxes, ABS_RX), *ry = find_axis(axes, naxes, ABS_RY);
    const gtkhost_pad_axis *z = find_axis(axes, naxes, ABS_Z), *rz = find_axis(axes, naxes, ABS_RZ);
    if (rx && ry) {
        use_axis(p, A_RX, rx);
        use_axis(p, A_RY, ry);
        use_axis(p, A_LT, z);
        use_axis(p, A_RT, rz);
    } else if (z && rz) {
        use_axis(p, A_RX, z);
        use_axis(p, A_RY, rz);
    }
    if (p->axis[A_LT].code < 0)
        use_axis(p, A_LT, find_axis(axes, naxes, ABS_BRAKE));
    if (p->axis[A_RT].code < 0)
        use_axis(p, A_RT, find_axis(axes, naxes, ABS_GAS));
    use_axis(p, A_HX, hx);
    use_axis(p, A_HY, hy);
    if (gamepad) {
        map_key(p, keys, nkeys, BTN_SOUTH, MACHINE_PAD_A);
        map_key(p, keys, nkeys, BTN_EAST, MACHINE_PAD_B);
        map_key(p, keys, nkeys, vendor == SONY ? BTN_WEST : BTN_X, MACHINE_PAD_X);
        map_key(p, keys, nkeys, vendor == SONY ? BTN_NORTH : BTN_Y, MACHINE_PAD_Y);
        map_key(p, keys, nkeys, BTN_TL, MACHINE_PAD_L1);
        map_key(p, keys, nkeys, BTN_TR, MACHINE_PAD_R1);
        map_key(p, keys, nkeys, BTN_TL2, MACHINE_PAD_L2);
        map_key(p, keys, nkeys, BTN_TR2, MACHINE_PAD_R2);
        map_key(p, keys, nkeys, BTN_THUMBL, MACHINE_PAD_L3);
        map_key(p, keys, nkeys, BTN_THUMBR, MACHINE_PAD_R3);
        map_key(p, keys, nkeys, BTN_START, MACHINE_PAD_MENU);
        map_key(p, keys, nkeys, BTN_SELECT, MACHINE_PAD_OPTIONS);
    } else {
        static const uint32_t order[] = {MACHINE_PAD_A,  MACHINE_PAD_B,  MACHINE_PAD_X,       MACHINE_PAD_Y,
                                         MACHINE_PAD_L1, MACHINE_PAD_R1, MACHINE_PAD_L2,      MACHINE_PAD_R2,
                                         MACHINE_PAD_L3, MACHINE_PAD_R3, MACHINE_PAD_OPTIONS, MACHINE_PAD_MENU};
        for (int i = 0; i < 12; i++)
            map_key(p, keys, nkeys, (uint16_t)(BTN_TRIGGER + i), order[i]);
    }
    map_key(p, keys, nkeys, BTN_DPAD_UP, MACHINE_PAD_UP);
    map_key(p, keys, nkeys, BTN_DPAD_DOWN, MACHINE_PAD_DOWN);
    map_key(p, keys, nkeys, BTN_DPAD_LEFT, MACHINE_PAD_LEFT);
    map_key(p, keys, nkeys, BTN_DPAD_RIGHT, MACHINE_PAD_RIGHT);
    gtkhost_pad_state(p, &p->shown);
    return p;
}

static float stick(const gtkhost_pad *p, int which, bool up)
{
    if (p->axis[which].code < 0)
        return 0;
    double lo = p->axis[which].minimum, hi = p->axis[which].maximum, v = p->axis[which].value;
    double mid = (lo + hi) / 2, half = (hi - lo) / 2;
    if (v - mid <= p->axis[which].flat && mid - v <= p->axis[which].flat)
        return 0;
    double f = (v - mid) / half;
    f = f < -1 ? -1 : f > 1 ? 1 : f;
    return (float)(up ? -f : f);
}

static float trigger(const gtkhost_pad *p, int which)
{
    double lo = p->axis[which].minimum, hi = p->axis[which].maximum, v = p->axis[which].value;
    double f = (v - lo) / (hi - lo);
    return (float)(f < 0 ? 0 : f > 1 ? 1 : f);
}

void gtkhost_pad_state(const gtkhost_pad *p, machine_gamepad *out)
{
    memset(out, 0, sizeof *out);
    out->connected = true;
    snprintf(out->name, sizeof out->name, "%s", p->name);
    uint32_t b = 0;
    for (int i = 0; i < p->nkeys; i++)
        if (p->down & (1u << i))
            b |= p->keys[i].bit;
    out->axes[MACHINE_PAD_LX] = stick(p, A_LX, false);
    out->axes[MACHINE_PAD_LY] = stick(p, A_LY, true);
    out->axes[MACHINE_PAD_RX] = stick(p, A_RX, false);
    out->axes[MACHINE_PAD_RY] = stick(p, A_RY, true);
    /* Triggers: the axis, or the key's all or nothing; pressed past half way. */
    static const struct {
        int axis, out;
        uint32_t bit;
    } triggers[] = {{A_LT, MACHINE_PAD_LT, MACHINE_PAD_L2}, {A_RT, MACHINE_PAD_RT, MACHINE_PAD_R2}};
    for (int i = 0; i < 2; i++) {
        float f = p->axis[triggers[i].axis].code >= 0 ? trigger(p, triggers[i].axis) : 0;
        if (b & triggers[i].bit && f == 0)
            f = 1;
        if (f > 0.5f)
            b |= triggers[i].bit;
        out->axes[triggers[i].out] = f;
    }
    /* The hat's d-pad. */
    if (p->axis[A_HX].code >= 0) {
        float hx = stick(p, A_HX, false), hy = stick(p, A_HY, false);
        if (hx < -0.5f)
            b |= MACHINE_PAD_LEFT;
        if (hx > 0.5f)
            b |= MACHINE_PAD_RIGHT;
        if (hy < -0.5f)
            b |= MACHINE_PAD_UP;
        if (hy > 0.5f)
            b |= MACHINE_PAD_DOWN;
    }
    out->buttons = b;
}

bool gtkhost_pad_event(gtkhost_pad *p, uint16_t type, uint16_t code, int32_t value)
{
    if (type == EV_KEY) {
        for (int i = 0; i < p->nkeys; i++)
            if (p->keys[i].code == code) {
                if (value)
                    p->down |= 1u << i;
                else
                    p->down &= ~(1u << i);
            }
    } else if (type == EV_ABS) {
        for (int i = 0; i < A_COUNT; i++)
            if (p->axis[i].code == code)
                p->axis[i].value = value;
    } else if (type == EV_SYN && code == SYN_REPORT) {
        machine_gamepad now;
        gtkhost_pad_state(p, &now);
        bool changed = memcmp(&now, &p->shown, sizeof now) != 0;
        p->shown = now;
        return changed;
    }
    return false;
}

void gtkhost_pad_free(gtkhost_pad *p) { free(p); }

/* ---- The devices ---- */

static struct {
    int fd;
    char path[64];
    gtkhost_pad *pad;
} slots[MACHINE_PADS];

static void set_slot(int i)
{
    if (slots[i].pad) {
        machine_set_gamepad(i, &slots[i].pad->shown);
    } else {
        machine_gamepad none = {0};
        machine_set_gamepad(i, &none);
    }
}

static bool bit(const uint8_t *bits, int n)
{
    return bits[n / 8] & (1 << (n % 8));
}

/* The pad's state read from the device as it is now (on opening, and when
 * the kernel dropped events). */
static void read_state(int i)
{
    gtkhost_pad *p = slots[i].pad;
    uint8_t keys[KEY_MAX / 8 + 1] = {0};
    if (ioctl(slots[i].fd, EVIOCGKEY(sizeof keys), keys) >= 0)
        for (int k = 0; k < p->nkeys; k++)
            gtkhost_pad_event(p, EV_KEY, p->keys[k].code, bit(keys, p->keys[k].code));
    for (int a = 0; a < A_COUNT; a++) {
        struct input_absinfo info;
        if (p->axis[a].code >= 0 && ioctl(slots[i].fd, EVIOCGABS(p->axis[a].code), &info) >= 0)
            p->axis[a].value = info.value;
    }
    gtkhost_pad_event(p, EV_SYN, SYN_REPORT, 0);
}

static void try_open(const char *path)
{
    int free_slot = -1;
    for (int i = MACHINE_PADS - 1; i >= 0; i--) {
        if (slots[i].pad && !strcmp(slots[i].path, path))
            return;
        if (!slots[i].pad)
            free_slot = i;
    }
    if (free_slot < 0)
        return;
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return; /* (not ours to read, or not yet: udev gives access after) */
    uint8_t keybits[KEY_MAX / 8 + 1] = {0}, absbits[ABS_MAX / 8 + 1] = {0};
    uint16_t keys[KEY_MAX + 1];
    gtkhost_pad_axis axes[ABS_MAX + 1];
    int nkeys = 0, naxes = 0;
    struct input_id id = {0};
    char name[64] = "";
    ioctl(fd, EVIOCGID, &id);
    ioctl(fd, EVIOCGNAME(sizeof name - 1), name);
    if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof keybits), keybits) >= 0)
        for (int k = 0; k <= KEY_MAX; k++)
            if (bit(keybits, k))
                keys[nkeys++] = (uint16_t)k;
    if (ioctl(fd, EVIOCGBIT(EV_ABS, sizeof absbits), absbits) >= 0)
        for (int a = 0; a <= ABS_MAX; a++) {
            struct input_absinfo info;
            if (bit(absbits, a) && ioctl(fd, EVIOCGABS(a), &info) >= 0)
                axes[naxes++] = (gtkhost_pad_axis){(uint16_t)a, info.minimum, info.maximum, info.flat};
        }
    gtkhost_pad *pad = gtkhost_pad_new(id.vendor, name, keys, nkeys, axes, naxes);
    if (!pad) {
        close(fd);
        return;
    }
    slots[free_slot].fd = fd;
    snprintf(slots[free_slot].path, sizeof slots[free_slot].path, "%s", path);
    slots[free_slot].pad = pad;
    if (getenv("BLUEBOX_DEBUG_HOST"))
        fprintf(stderr, "gamepad: %s (%s, %04x:%04x) is player %d\n", pad->name, path, id.vendor, id.product,
                free_slot + 1);
    read_state(free_slot);
    set_slot(free_slot);
}

static void close_slot(int i)
{
    close(slots[i].fd);
    gtkhost_pad_free(slots[i].pad);
    slots[i].pad = NULL;
    slots[i].path[0] = 0;
    set_slot(i);
}

static void scan(void)
{
    DIR *d = opendir("/dev/input");
    if (!d)
        return;
    struct dirent *e;
    while ((e = readdir(d)))
        if (!strncmp(e->d_name, "event", 5)) {
            char path[64];
            snprintf(path, sizeof path, "/dev/input/%s", e->d_name);
            try_open(path);
        }
    closedir(d);
}

static void *pads_thread(void *arg)
{
    (void)arg;
    int watch = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (watch >= 0 && inotify_add_watch(watch, "/dev/input", IN_CREATE | IN_ATTRIB) < 0) {
        close(watch);
        watch = -1;
    }
    scan();
    for (;;) {
        struct pollfd fds[MACHINE_PADS + 1];
        int which[MACHINE_PADS + 1], n = 0;
        if (watch >= 0) {
            fds[n] = (struct pollfd){watch, POLLIN, 0};
            which[n++] = -1;
        }
        for (int i = 0; i < MACHINE_PADS; i++)
            if (slots[i].pad) {
                fds[n] = (struct pollfd){slots[i].fd, POLLIN, 0};
                which[n++] = i;
            }
        /* Without inotify, a look for new pads every few seconds. */
        if (poll(fds, (nfds_t)n, watch >= 0 ? -1 : 3000) <= 0) {
            if (watch < 0)
                scan();
            continue;
        }
        for (int k = 0; k < n; k++) {
            if (!fds[k].revents)
                continue;
            if (which[k] < 0) {
                char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
                ssize_t len;
                bool any = false;
                while ((len = read(watch, buf, sizeof buf)) > 0) {
                    for (char *p = buf; p < buf + len;) {
                        struct inotify_event *ev = (struct inotify_event *)p;
                        if (ev->len && !strncmp(ev->name, "event", 5))
                            any = true;
                        p += sizeof *ev + ev->len;
                    }
                }
                if (any)
                    scan();
                continue;
            }
            int i = which[k];
            struct input_event ev[64];
            ssize_t len;
            while ((len = read(slots[i].fd, ev, sizeof ev)) > 0) {
                for (size_t e = 0; e < (size_t)len / sizeof ev[0]; e++) {
                    if (ev[e].type == EV_SYN && ev[e].code == SYN_DROPPED) {
                        read_state(i);
                        set_slot(i);
                    } else if (gtkhost_pad_event(slots[i].pad, ev[e].type, ev[e].code, ev[e].value)) {
                        set_slot(i);
                    }
                }
            }
            if (len < 0 && errno != EAGAIN && errno != EINTR) {
                if (getenv("BLUEBOX_DEBUG_HOST"))
                    fprintf(stderr, "gamepad: player %d's %s gone\n", i + 1, slots[i].pad->name);
                close_slot(i); /* unplugged (ENODEV) */
            } else if (fds[k].revents & (POLLHUP | POLLERR)) {
                close_slot(i);
            }
        }
    }
    return NULL;
}

static void start_thread(void)
{
    pthread_t t;
    if (pthread_create(&t, NULL, pads_thread, NULL) == 0)
        pthread_detach(t);
}

void gtkhost_gamepads_start(void)
{
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, start_thread);
}

#else

#include "gamepad.h"

void gtkhost_gamepads_start(void) {}
gtkhost_pad *gtkhost_pad_new(uint16_t vendor, const char *name, const uint16_t *keys, int nkeys,
                             const gtkhost_pad_axis *axes, int naxes)
{
    (void)vendor, (void)name, (void)keys, (void)nkeys, (void)axes, (void)naxes;
    return 0;
}
bool gtkhost_pad_event(gtkhost_pad *pad, uint16_t type, uint16_t code, int32_t value)
{
    (void)pad, (void)type, (void)code, (void)value;
    return false;
}
void gtkhost_pad_state(const gtkhost_pad *pad, machine_gamepad *out)
{
    (void)pad, (void)out;
}
void gtkhost_pad_free(gtkhost_pad *pad) { (void)pad; }

#endif
