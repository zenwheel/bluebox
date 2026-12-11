/*
 * The screen saver as an xscreensaver hack (x11hack.h): the machine's
 * screen put into an X window with XPutImage.
 */
#include "x11hack.h"

#include <stdio.h>

#ifdef __linux__

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "machine.h"

static struct {
    Display *d;
    Window win;
    bool own;
    int w, h;
    Visual *visual;
    int depth;
    XImage *image;
    GC gc;
    Atom wm_delete;
    /* The Mac screen's copy for its changes, and its pixels. */
    uint8_t *shadow;
    size_t shadow_len;
    uint8_t *rgba;
    int mw, mh;
    int rshift, gshift, bshift, rbits, gbits, bbits;
    bool moved_seen;
    int px, py;
} hack;

static volatile sig_atomic_t stop_asked;

static void on_signal(int sig)
{
    (void)sig;
    stop_asked = 1;
}

/* A mask's lowest bit and its width: where a colour's bits go. */
static void mask_shift(unsigned long mask, int *shift, int *bits)
{
    *shift = 0;
    *bits = 0;
    if (!mask)
        return;
    while (!(mask & 1)) {
        mask >>= 1;
        (*shift)++;
    }
    while (mask & 1) {
        mask >>= 1;
        (*bits)++;
    }
}

static int ignore_error(Display *d, XErrorEvent *e)
{
    (void)d, (void)e;
    return 0;
}

/* The window gone while it draws (xscreensaver-settings' preview closed
 * before it ends the hack): the end, not Xlib's message and exit. */
static int window_gone(Display *d, XErrorEvent *e)
{
    (void)d;
    if (e->error_code == BadWindow || e->error_code == BadDrawable)
        stop_asked = 1;
    return 0;
}

bool x11hack_open(unsigned long window, bool root, int w, int h, const char *title, int *width, int *height, char *why,
                  size_t n)
{
    hack.d = XOpenDisplay(NULL);
    if (!hack.d) {
        snprintf(why, n, "cannot open the X display %s", getenv("DISPLAY") ? getenv("DISPLAY") : "(DISPLAY is not set)");
        return false;
    }
    int screen = DefaultScreen(hack.d);
    if (window) {
        hack.win = (Window)window;
    } else if (root) {
        hack.win = RootWindow(hack.d, screen);
    } else {
        hack.own = true;
        hack.win = XCreateSimpleWindow(hack.d, RootWindow(hack.d, screen), 0, 0, (unsigned)w, (unsigned)h, 0,
                                       BlackPixel(hack.d, screen), BlackPixel(hack.d, screen));
        XStoreName(hack.d, hack.win, title ? title : "Blue Box After Dark");
        hack.wm_delete = XInternAtom(hack.d, "WM_DELETE_WINDOW", False);
        XSetWMProtocols(hack.d, hack.win, &hack.wm_delete, 1);
        XSelectInput(hack.d, hack.win, KeyPressMask | ButtonPressMask | PointerMotionMask | StructureNotifyMask);
        XMapWindow(hack.d, hack.win);
        XSync(hack.d, False);
    }
    /* A window that isn't there (an ID mistyped, or gone) is an error the
     * X server sends back, which Xlib's own handler ends the process for. */
    XSync(hack.d, False);
    int (*was)(Display *, XErrorEvent *) = XSetErrorHandler(ignore_error);
    XWindowAttributes a;
    Status got = XGetWindowAttributes(hack.d, hack.win, &a);
    XSync(hack.d, False);
    XSetErrorHandler(was);
    if (!got) {
        snprintf(why, n, "no window 0x%lx on the display", (unsigned long)hack.win);
        return false;
    }
    if (a.visual->class != TrueColor && a.visual->class != DirectColor) {
        snprintf(why, n, "the window's visual is not TrueColor");
        return false;
    }
    hack.visual = a.visual;
    hack.depth = a.depth;
    hack.w = a.width;
    hack.h = a.height;
    *width = a.width;
    *height = a.height;
    return true;
}

/* The XImage for the window's size, its pixels its own. */
static bool make_image(void)
{
    char *data = calloc((size_t)hack.w * hack.h, 4);
    if (!data)
        return false;
    hack.image = XCreateImage(hack.d, hack.visual, (unsigned)hack.depth, ZPixmap, 0, data, (unsigned)hack.w,
                              (unsigned)hack.h, 32, 0);
    if (!hack.image) {
        free(data);
        return false;
    }
    mask_shift(hack.visual->red_mask, &hack.rshift, &hack.rbits);
    mask_shift(hack.visual->green_mask, &hack.gshift, &hack.gbits);
    mask_shift(hack.visual->blue_mask, &hack.bshift, &hack.bbits);
    hack.gc = XCreateGC(hack.d, hack.win, 0, NULL);
    return true;
}

static unsigned long pixel_of(const uint8_t *p)
{
    return ((unsigned long)(p[0] >> (8 - hack.rbits)) << hack.rshift) |
           ((unsigned long)(p[1] >> (8 - hack.gbits)) << hack.gshift) |
           ((unsigned long)(p[2] >> (8 - hack.bbits)) << hack.bshift);
}

/* The window's rows y0 to y1 from the Mac screen's pixels (each window
 * pixel the Mac pixel at shrink times its place), and put. */
static void put_rows(int y0, int y1, int shrink)
{
    if (y1 > hack.h)
        y1 = hack.h;
    int w = hack.w;
    bool fast = hack.image->bits_per_pixel == 32 && hack.image->byte_order == LSBFirst && hack.rbits == 8 &&
                hack.gbits == 8 && hack.bbits == 8;
    for (int y = y0; y < y1; y++) {
        int sy = y * shrink;
        if (sy >= hack.mh)
            break;
        const uint8_t *src = hack.rgba + (size_t)sy * hack.mw * 4;
        uint32_t *row = (uint32_t *)(hack.image->data + (size_t)y * hack.image->bytes_per_line);
        for (int x = 0; x < w; x++) {
            int sx = x * shrink;
            if (sx >= hack.mw) {
                if (fast)
                    row[x] = 0;
                else
                    XPutPixel(hack.image, x, y, 0);
                continue;
            }
            const uint8_t *p = src + (size_t)sx * 4;
            if (fast)
                row[x] = (uint32_t)p[0] << hack.rshift | (uint32_t)p[1] << hack.gshift | (uint32_t)p[2] << hack.bshift;
            else
                XPutPixel(hack.image, x, y, pixel_of(p));
        }
    }
    if (y1 > y0)
        XPutImage(hack.d, hack.win, hack.gc, hack.image, 0, y0, 0, y0, (unsigned)w, (unsigned)(y1 - y0));
}

/* The screen's changes since the last frame, put. */
static void frame(int shrink)
{
    int mw = 0, mh = 0;
    machine_screen_size(&mw, &mh);
    if (mw <= 0 || mh <= 0)
        return;
    bool all = false;
    if (mw != hack.mw || mh != hack.mh) {
        hack.mw = mw;
        hack.mh = mh;
        hack.rgba = realloc(hack.rgba, (size_t)mw * mh * 4);
        all = true;
    }
    size_t len = machine_screen_shadow_size(0, 0, mw, mh);
    if (len != hack.shadow_len || !hack.shadow) {
        hack.shadow = realloc(hack.shadow, len ? len : 1);
        memset(hack.shadow, 0, len);
        hack.shadow_len = len;
        all = true;
    }
    int32_t bands[64];
    int nb = machine_screen_changed_rows(0, 0, mw, mh, hack.shadow, hack.shadow_len, bands, 32);
    if (all) {
        bands[0] = 0;
        bands[1] = mh;
        nb = 1;
    }
    if (nb <= 0 || !hack.rgba)
        return;
    machine_screen_rgba_bands(0, 0, mw, mh, bands, nb, NULL, false, hack.rgba);
    for (int i = 0; i < nb; i++)
        put_rows(bands[i * 2] / shrink, (bands[i * 2 + 1] + shrink - 1) / shrink, shrink);
    XFlush(hack.d);
}

/* In a window of its own, what wakes it, as the full-screen saver's
 * window: a key, a click, the pointer moved more than a few pixels from
 * where it was first seen, or the window closed. */
static bool events(void)
{
    while (XPending(hack.d)) {
        XEvent e;
        XNextEvent(hack.d, &e);
        if (!hack.own)
            continue;
        switch (e.type) {
        case KeyPress:
        case ButtonPress:
            return true;
        case MotionNotify:
            if (!hack.moved_seen) {
                hack.moved_seen = true;
                hack.px = e.xmotion.x;
                hack.py = e.xmotion.y;
            } else if (abs(e.xmotion.x - hack.px) + abs(e.xmotion.y - hack.py) > 8) {
                return true;
            }
            break;
        case ClientMessage:
            if ((Atom)e.xclient.data.l[0] == hack.wm_delete)
                return true;
            break;
        default:
            break;
        }
    }
    return false;
}

static void *machine_loop(void *arg)
{
    (void)arg;
    while (!machine_halted() && !stop_asked)
        machine_run(1000000);
    return NULL;
}

int x11hack_run(int shrink)
{
    if (shrink < 1)
        shrink = 1;
    if (!hack.d || !make_image())
        return 1;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    XSetErrorHandler(window_gone);
    /* Black where the Mac screen doesn't reach, until it draws. */
    XSetForeground(hack.d, hack.gc, BlackPixel(hack.d, DefaultScreen(hack.d)));
    XFillRectangle(hack.d, hack.win, hack.gc, 0, 0, (unsigned)hack.w, (unsigned)hack.h);
    pthread_t thread;
    pthread_create(&thread, NULL, machine_loop, NULL);
    struct pollfd p = {ConnectionNumber(hack.d), POLLIN, 0};
    while (!stop_asked && !machine_halted()) {
        frame(shrink);
        if (events())
            break;
        poll(&p, 1, 16);
    }
    /* A last look before going: the module's final frame (or its message). */
    if (!stop_asked)
        frame(shrink);
    XSync(hack.d, False);
    return 0;
}

#else

bool x11hack_open(unsigned long window, bool root, int w, int h, const char *title, int *width, int *height, char *why,
                  size_t n)
{
    (void)window, (void)root, (void)w, (void)h, (void)title, (void)width, (void)height;
    if (why && n)
        snprintf(why, n, "the xscreensaver hack is Linux's");
    return false;
}
int x11hack_run(int shrink)
{
    (void)shrink;
    return 1;
}

#endif
