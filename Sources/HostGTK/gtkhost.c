/*
 * The Linux host: the classic screen in a GTK 4 window, or each of the
 * program's windows in one (rootless) (gtkhost.h).
 *
 * The machine runs on a thread of its own; GTK's main loop runs on the
 * caller's.  Each frame the changed rows of what a window shows are
 * converted to RGBA (machine_screen_changed_rows, _rgba_bands) and shown as
 * a texture scaled by whole pixels without smoothing.  The pointer, its
 * buttons, the wheel and the keys go to the machine as the macOS host sends
 * them: positions in Mac pixels, keys as ADB key codes and Mac Roman
 * characters.  The classic cursor is the window's.  Text the program copies
 * goes on the host's clipboard, and the host's text becomes the program's
 * when the window is active again.
 *
 * The keyboard's modifiers, as Linux programs use them: Ctrl is Command
 * (Ctrl-Q quits, Ctrl-C copies), Alt is Option, Super (the Windows key) is
 * Control.
 */
#ifdef __linux__

#include "gtkhost.h"

#include <gtk/gtk.h>
#include <gtk/gtkunixprint.h>
#ifdef GDK_WINDOWING_X11
#include <gdk/x11/gdkx.h>
#endif
#ifdef GDK_WINDOWING_WAYLAND
#include <gdk/wayland/gdkwayland.h>
#endif
#include <limits.h>
#include <locale.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "forks.h"
#include "gamepad.h"
#include "gtkcontrols.h"
#include "machine.h"
#include "present.h"
#include "r3d.h"
#include "rawkeys.h"

/* ---- Keys ---- */

/* Linux's input event codes (linux/input-event-codes.h) to ADB key codes
 * (Inside Macintosh: Macintosh Toolbox Essentials, figure 2-10; the same as
 * macOS's virtual key codes). */
static const struct {
    uint16_t evdev;
    uint8_t adb;
} key_table[] = {
    {1, 53},    /* Esc */
    {2, 18},    {3, 19},    {4, 20},    {5, 21},    {6, 23},    {7, 22},   {8, 26},   {9, 28},
    {10, 25},   {11, 29},   /* 1 to 0 */
    {12, 27},   /* - */
    {13, 24},   /* = */
    {14, 51},   /* Backspace: Delete */
    {15, 48},   /* Tab */
    {16, 12},   {17, 13},   {18, 14},   {19, 15},   {20, 17},   {21, 16},  {22, 32},  {23, 34},
    {24, 31},   {25, 35},   /* Q W E R T Y U I O P */
    {26, 33},   {27, 30},   /* [ ] */
    {28, 36},   /* Enter: Return */
    {29, 55},   /* Left Ctrl: Command */
    {30, 0},    {31, 1},    {32, 2},    {33, 3},    {34, 5},    {35, 4},   {36, 38},  {37, 40},
    {38, 37},   /* A S D F G H J K L */
    {39, 41},   {40, 39},   {41, 50},   /* ; ' ` */
    {42, 56},   /* Left Shift */
    {43, 42},   /* \ */
    {44, 6},    {45, 7},    {46, 8},    {47, 9},    {48, 11},   {49, 45},  {50, 46},  /* Z X C V B N M */
    {51, 43},   {52, 47},   {53, 44},   /* , . / */
    {54, 56},   /* Right Shift: as the left, as programs test that one */
    {55, 67},   /* keypad * */
    {56, 58},   /* Left Alt: Option */
    {57, 49},   /* Space */
    {58, 57},   /* Caps Lock */
    {59, 122},  {60, 120},  {61, 99},   {62, 118},  {63, 96},   {64, 97},  {65, 98},  {66, 100},
    {67, 101},  {68, 109},  /* F1 to F10 */
    {69, 71},   /* Num Lock: Clear */
    {71, 89},   {72, 91},   {73, 92},   {74, 78},   {75, 86},   {76, 87},  {77, 88},  {78, 69},
    {79, 83},   {80, 84},   {81, 85},   {82, 82},   {83, 65},   /* the keypad */
    {86, 10},   /* the ISO key beside Left Shift */
    {87, 103},  {88, 111},  /* F11 F12 */
    {96, 76},   /* keypad Enter */
    {97, 55},   /* Right Ctrl: Command */
    {98, 75},   /* keypad / */
    {100, 58},  /* Right Alt: Option */
    {102, 115}, /* Home */
    {103, 126}, /* Up */
    {104, 116}, /* Page Up */
    {105, 123}, /* Left */
    {106, 124}, /* Right */
    {107, 119}, /* End */
    {108, 125}, /* Down */
    {109, 121}, /* Page Down */
    {110, 114}, /* Insert: Help */
    {111, 117}, /* Delete: forward delete */
    {117, 81},  /* keypad = */
    {125, 59},  /* Left Super: Control */
    {126, 59},  /* Right Super: Control */
    {183, 105}, {184, 107}, {185, 113}, /* F13 F14 F15 */
};

int gtkhost_adb_key(int evdev)
{
    for (size_t i = 0; i < sizeof key_table / sizeof key_table[0]; i++)
        if (key_table[i].evdev == evdev)
            return key_table[i].adb;
    return -1;
}

/* The character a key gives on a Mac keyboard where it isn't text. */
static int special_char(int adb)
{
    switch (adb) {
    case 123: return 28;  /* left */
    case 124: return 29;  /* right */
    case 126: return 30;  /* up */
    case 125: return 31;  /* down */
    case 51: return 8;    /* delete */
    case 117: return 127; /* forward delete */
    case 36: return 13;   /* return */
    case 76: return 3;    /* enter */
    case 48: return 9;    /* tab */
    case 53: return 27;   /* escape */
    case 71: return 27;   /* clear */
    case 115: return 1;   /* home */
    case 119: return 4;   /* end */
    case 116: return 11;  /* page up */
    case 121: return 12;  /* page down */
    case 114: return 5;   /* help */
    case 122: case 120: case 99: case 118: case 96: case 97: case 98: case 100:
    case 101: case 109: case 103: case 111: case 105: case 107: case 113:
        return 16;        /* function keys */
    default: return -1;
    }
}

enum { MOD_CMD = 0x100, MOD_SHIFT = 0x200, MOD_CAPS = 0x400, MOD_OPTION = 0x800, MOD_CONTROL = 0x1000 };

static unsigned mac_modifiers(GdkModifierType state)
{
    unsigned m = 0;
    if (state & GDK_CONTROL_MASK)
        m |= MOD_CMD;
    if (state & GDK_SHIFT_MASK)
        m |= MOD_SHIFT;
    if (state & GDK_LOCK_MASK)
        m |= MOD_CAPS;
    if (state & GDK_ALT_MASK)
        m |= MOD_OPTION;
    if (state & GDK_SUPER_MASK)
        m |= MOD_CONTROL;
    return m;
}

/* The modifier a key is (its bit), or 0. */
static unsigned modifier_of(int adb)
{
    switch (adb) {
    case 55: return MOD_CMD;
    case 56: return MOD_SHIFT;
    case 57: return MOD_CAPS;
    case 58: return MOD_OPTION;
    case 59: return MOD_CONTROL;
    default: return 0;
    }
}

/* ---- The host's state ---- */

/* A view of part of the Mac screen, as a texture: the whole of it (the
 * screen window) or one of the program's windows (rootless), with the
 * window's shape clear around it. */
typedef struct {
    uint32_t id; /* the program's window, rootless */
    GtkWidget *win, *bar, *view;
    int left, top, w, h; /* the part of the screen shown, Mac pixels */
    uint8_t *shadow, *shape;
    size_t shadow_len;
    /* Its pictures (view_pixels): the one being written, cur, and those
     * GTK's textures still have; frame counts the pictures shown, and the
     * rows each changed (view rows [y0, y1)) bring a stale one up to date. */
    struct view_buf *bufs[3];
    int cur;
    uint64_t frame;
    int32_t changed[8][2];
    bool force;
    bool fill; /* stretched over its widget (fullscreen), not at the scale */
    bool fit;  /* the whole screen, rootless: centred on black, as large as fits by whole pixels */
    GdkTexture *texture;
    /* Over the view while the program is suspended: Resume and Hibernate. */
    GtkWidget *panel, *resume, *hibernate;
    /* Rootless: the desktop's frame (a header bar) rather than the
     * program's, and the parts the window has (MACHINE_WINDOW_CLOSE, ...). */
    bool native;
    uint8_t parts;
    /* Resized from the desktop (a window with a grow box): the size the
     * host's window last had (Mac pixels) and since when; a size asked of
     * the program (RESIZE), and the program's size being put on the host's
     * window, each with when. */
    int seen_w, seen_h;
    gint64 seen_at;
    int base_w, base_h; /* the host's window's size when it last fitted the program's */
    int asked_w, asked_h;
    gint64 asked_at;
    gint64 applying_at;
    /* Moved from the desktop (X11; a Wayland client is never told where
     * its windows are): the view's top-left on the desktop and the Mac
     * place (structure left, top) it stood for when last in step; the
     * place last seen and since when; a move of the host's window our own
     * (the program's moves followed) still settling; a move asked of the
     * program, and when; whether the program takes one (DragWindow: the
     * desktop's frame, or a title bar of its own that it dragged). */
    bool placed, movable;
    int hx, hy, ml, mt, seen_x, seen_y;
    gint64 moved_at, placing_at, move_asked_at;
    bool paint_timed; /* its frame clock's after-paint ends the main thread's frame time */
    /* The GPU presenter's surface (gpu.on): its layer, and rootless the
     * window's kept pixels as machine_window_kept gave them. */
    present_surface *surface;
    present_gl_layer layer;
    uint8_t *kept_gpu;
    size_t kept_len;
} mac_view;

enum { MAX_MONITORS = 16 };

static struct {
    bool rootless;
    mac_view screen;     /* the screen window */
    GHashTable *windows; /* rootless: the program's windows, by id */
    uint32_t windows_seen;
    uint32_t front;      /* rootless: the program's front window */
    bool windows_shown;  /* rootless: it has shown a window */
    double scale;        /* host pixels a Mac pixel: 1, 1.5, 2 or 3 */
    int sw, sh;          /* the Mac screen */
    uint32_t cursor_seen;
    bool cursor_known;
    GdkCursor *cursor;
    GdkCursor *none;     /* no cursor: hidden, or obscured until the mouse moves */
    bool obscured;
    machine_cursor cursor_shown; /* what host.cursor shows */
    bool keys_down[256];
    bool secondary;      /* the right button is down: moves are secondary too */
    /* Rootless: the button went down in this window, here (Mac and the
     * window's surface), at this event time; a drag the program starts
     * from there is the host's move of the window. */
    bool button_down;
    uint32_t pressed;
    uint32_t release_pending; /* moved by the host: the program's button still to go up */
    int release_ticks;
    int press_x, press_y;
    double press_sx, press_sy;
    guint32 event_time;
    gint64 looked;       /* the last look at the screen (look_due) */
    gint64 frame_looked; /* ... the last on a window's refresh, not the timer */
    uint64_t look_ns;    /* BLUEBOX_PRESENT_STATS: when a look that changed a view began */
    bool gpu_drawn;      /* the GPU presenter drew a view in this look */
    double wheel_x, wheel_y; /* the scroll not yet a whole line (up and left positive) */
    int pointer_mx, pointer_my; /* where the pointer was last seen to move, in Mac pixels */
    bool done, quit_asked;
    gint64 started, quit_at;
    const char *title;
    const char *snap_path;
    double snap_after, quit_after;
    bool snapped;
    char *clipboard_ours; /* the text last put on the host's clipboard */
    bool suspended, focus_pending;
    int visibility; /* what was last told machine_set_host_visibility */
    /* Rootless: the program's menus as each window's menu bar. */
    GMenu *menubar;
    GSimpleActionGroup *actions;
    GString *menus_titles; /* the menu bar's titles, to see when it must be made again */
    GPtrArray *menus_shown; /* its menus (GMenu), changed in place */
    uint32_t menus_seen;
    bool tracking;
    /* Rootless, the program given the whole screen (whole_open): the Mac
     * screen under its menu bar in one window over the whole display, the
     * menu bar the host's; and, on Wayland, whether its windows that
     * belong together go there (gtkhost_options.together). */
    mac_view *whole;
    int together;
    bool stays_rootless;                /* gtkhost_options' */
    bool whole_start;                   /* gtkhost_options' whole */
    void (*whole_chosen)(const char *why);
    void (*whole_shown)(void);
    /* Rootless: what the program draws outside its windows (a pop-up menu). */
    GtkWidget *transient;
    mac_view transient_view;
    /* Fullscreen (the screen saver): the screen window on the first
     * monitor, these on the others; the pointer's place when it was first
     * seen, so only a real move wakes the module. */
    bool fullscreen;
    mac_view *more[MAX_MONITORS];
    int nmore;
    bool pointer_seen;
    GdkSurface *pointer_surface;
    double pointer_x, pointer_y;
    /* Suspended by the person (the shell, the overlay): the machine held
     * still, the windows inert (not the program's own Suspend events). */
    bool held, can_hibernate;
    char *held_why;
    int host_key; /* the ADB code of a key the host took: its release is the host's too */
    /* Keys pressed while suspended, GTK's (the overlay's buttons): their
     * releases are GTK's too, not the program's once it goes on. */
    bool held_keys[128];
} host;

static gtkhost_ask_fn ask_fn;

static void ask(int what)
{
    if (ask_fn)
        ask_fn(what);
}

/* The view's own widget: its texture, scaled. */
#define BB_TYPE_SCREEN (bb_screen_get_type())
G_DECLARE_FINAL_TYPE(BbScreen, bb_screen, BB, SCREEN, GtkWidget)
struct _BbScreen {
    GtkWidget parent;
    mac_view *v;
};
G_DEFINE_FINAL_TYPE(BbScreen, bb_screen, GTK_TYPE_WIDGET)

/* Where a view fitted to its widget (fit) shows the screen: as many
 * host pixels a Mac pixel as fit whole (fewer than one where it is larger
 * than the widget), centred. */
static graphene_rect_t fitted_rect(const mac_view *v, double width, double height)
{
    double s = v->w > 0 && v->h > 0 ? fmin(width / v->w, height / v->h) : 1;
    if (s >= 1)
        s = floor(s);
    double w = v->w * s, h = v->h * s;
    return GRAPHENE_RECT_INIT((float)floor((width - w) / 2), (float)floor((height - h) / 2), (float)w, (float)h);
}

static void bb_screen_snapshot(GtkWidget *widget, GtkSnapshot *snapshot)
{
    mac_view *v = BB_SCREEN(widget)->v;
    if (!v || !v->texture)
        return;
    graphene_rect_t r = GRAPHENE_RECT_INIT(0, 0, (float)(v->w * host.scale), (float)(v->h * host.scale));
    if (v->fill)
        r.size = GRAPHENE_SIZE_INIT((float)gtk_widget_get_width(widget), (float)gtk_widget_get_height(widget));
    if (v->fit) {
        int ww = gtk_widget_get_width(widget), wh = gtk_widget_get_height(widget);
        graphene_rect_t all = GRAPHENE_RECT_INIT(0, 0, (float)ww, (float)wh);
        gtk_snapshot_append_color(snapshot, &(GdkRGBA){0, 0, 0, 1}, &all);
        r = fitted_rect(v, ww, wh);
    }
    gtk_snapshot_append_scaled_texture(snapshot, v->texture, GSK_SCALING_FILTER_NEAREST, &r);
}

static void bb_screen_measure(GtkWidget *widget, GtkOrientation orientation, int for_size, int *minimum,
                              int *natural, int *minimum_baseline, int *natural_baseline)
{
    (void)for_size;
    mac_view *v = BB_SCREEN(widget)->v;
    int n = !v ? 0 : (int)ceil((orientation == GTK_ORIENTATION_HORIZONTAL ? v->w : v->h) * host.scale);
    *minimum = *natural = n;
    if (v && (v->fill || v->fit)) /* the monitor's size, whatever that is */
        *minimum = 1;
    /* A window the desktop resizes may be made smaller than it is: the
     * program's GrowWindow limits answer for its size. */
    else if (v && v->win && gtk_window_get_resizable(GTK_WINDOW(v->win)))
        *minimum = n < (int)(32 * host.scale) ? n : (int)(32 * host.scale);
    *minimum_baseline = *natural_baseline = -1;
}

static void bb_screen_class_init(BbScreenClass *klass)
{
    GtkWidgetClass *w = GTK_WIDGET_CLASS(klass);
    w->snapshot = bb_screen_snapshot;
    w->measure = bb_screen_measure;
}

static void bb_screen_init(BbScreen *self)
{
    gtk_widget_set_focusable(GTK_WIDGET(self), true);
}

static GtkWidget *bb_screen_new(mac_view *v)
{
    BbScreen *s = g_object_new(BB_TYPE_SCREEN, NULL);
    s->v = v;
    return GTK_WIDGET(s);
}

/* ---- A view's pictures ----
 *
 * The CPU path converts the changed rows into the view's picture and hands
 * GTK a texture of it.  A texture's bytes must not change while it lives
 * (GSK may upload them again), so the picture is not copied whole into a
 * new one each frame: the view keeps a few, writes one no texture has,
 * brings it up to date with the rows the frames since it was shown changed
 * (copied from the last, usually a few rows), and lends it to the next
 * texture.  With GTK 4.16 the texture also says which rows changed from the
 * last (GdkMemoryTextureBuilder's update region), so GSK repaints and
 * uploads only those. */

typedef struct view_buf {
    uint8_t *px;
    size_t len;
    bool lent;      /* a texture has it */
    bool orphan;    /* its view went or changed size: freed when let go */
    uint64_t frame; /* the view's frame it shows (0: unknown) */
} view_buf;

static void view_buf_returned(gpointer data)
{
    view_buf *b = data;
    if (b->orphan) {
        g_free(b->px);
        g_free(b);
    } else {
        b->lent = false;
    }
}

/* All of them let go of (a texture keeps its own until it is done). */
static void view_bufs_drop(mac_view *v)
{
    for (int i = 0; i < 3; i++) {
        view_buf *b = v->bufs[i];
        if (!b)
            continue;
        if (b->lent) {
            b->orphan = true;
        } else {
            g_free(b->px);
            g_free(b);
        }
        v->bufs[i] = NULL;
    }
    v->cur = 0;
    v->frame = 0;
}

static view_buf *view_buf_new(mac_view *v)
{
    view_buf *b = g_new0(view_buf, 1);
    b->len = (size_t)v->w * (size_t)v->h * 4 + 4;
    b->px = g_malloc0(b->len);
    b->frame = v->frame ? 0 : 1; /* clear is the first frame's picture */
    return b;
}

/* The picture to write: as the view last showed it, and no texture's. */
static uint8_t *view_pixels(mac_view *v)
{
    if (!v->frame)
        v->frame = 1;
    view_buf *now = v->bufs[v->cur];
    if (now && !now->lent)
        return now->px;
    int pick = -1;
    for (int i = 0; i < 3 && pick < 0; i++)
        if (v->bufs[i] && !v->bufs[i]->lent)
            pick = i;
    for (int i = 0; i < 3 && pick < 0; i++)
        if (!v->bufs[i]) {
            v->bufs[i] = view_buf_new(v);
            pick = i;
        }
    if (pick < 0) { /* all lent: the oldest goes when its texture does */
        pick = (v->cur + 1) % 3;
        v->bufs[pick]->orphan = true;
        v->bufs[pick] = view_buf_new(v);
        v->bufs[pick]->frame = 0;
    }
    view_buf *b = v->bufs[pick];
    if (now && b->frame != v->frame) {
        size_t row = (size_t)v->w * 4;
        if (b->frame && b->frame < v->frame && v->frame - b->frame < 8) {
            /* The rows the frames since it changed. */
            for (uint64_t f = b->frame + 1; f <= v->frame; f++) {
                const int32_t *c = v->changed[f % 8];
                if (c[1] > c[0])
                    memcpy(b->px + (size_t)c[0] * row, now->px + (size_t)c[0] * row, (size_t)(c[1] - c[0]) * row);
            }
        } else {
            memcpy(b->px, now->px, b->len);
        }
    }
    b->frame = v->frame;
    v->cur = pick;
    return b->px;
}

/* The picture written lent to a new texture, rows [y0, y1) of the view
 * changed since the last. */
static GdkTexture *view_texture(mac_view *v, int y0, int y1)
{
    view_buf *b = v->bufs[v->cur];
    v->frame++;
    v->changed[v->frame % 8][0] = y0;
    v->changed[v->frame % 8][1] = y1;
    b->frame = v->frame;
    b->lent = true;
    GBytes *bytes = g_bytes_new_with_free_func(b->px, (size_t)v->w * v->h * 4, view_buf_returned, b);
#if GTK_CHECK_VERSION(4, 16, 0)
    GdkMemoryTextureBuilder *mb = gdk_memory_texture_builder_new();
    gdk_memory_texture_builder_set_bytes(mb, bytes);
    gdk_memory_texture_builder_set_stride(mb, (gsize)v->w * 4);
    gdk_memory_texture_builder_set_width(mb, v->w);
    gdk_memory_texture_builder_set_height(mb, v->h);
    gdk_memory_texture_builder_set_format(mb, GDK_MEMORY_R8G8B8A8);
    cairo_region_t *region = NULL;
    if (v->texture && gdk_texture_get_width(v->texture) == v->w && gdk_texture_get_height(v->texture) == v->h &&
        y1 - y0 < v->h) {
        region = cairo_region_create_rectangle(&(cairo_rectangle_int_t){0, y0, v->w, y1 - y0});
        gdk_memory_texture_builder_set_update_texture(mb, v->texture);
        gdk_memory_texture_builder_set_update_region(mb, region);
    }
    GdkTexture *t = gdk_memory_texture_builder_build(mb);
    if (region)
        cairo_region_destroy(region);
    g_object_unref(mb);
#else
    GdkTexture *t = gdk_memory_texture_new(v->w, v->h, GDK_MEMORY_R8G8B8A8, bytes, (gsize)v->w * 4);
#endif
    g_bytes_unref(bytes);
    return t;
}

/* The view shows this part of the screen from now on. */
static void view_place(mac_view *v, int left, int top, int w, int h)
{
    if (w < 0)
        w = 0;
    if (h < 0)
        h = 0;
    bool resized = w != v->w || h != v->h;
    if (resized || left != v->left || top != v->top)
        v->force = true;
    v->left = left;
    v->top = top;
    if (resized || !v->bufs[v->cur]) {
        v->w = w;
        v->h = h;
        /* Clear: never shown (what is under a window in front is kept
         * once shown, or the program's own pixels there:
         * machine_window_mask's 2, machine_window_kept). */
        view_bufs_drop(v);
        if (v->view)
            gtk_widget_queue_resize(v->view);
    }
}

/* BLUEBOX_PRESENT_STATS: the main thread's time for a frame that showed
 * something new, from the look at the screen to the end of GTK's paint
 * (the conversion, the texture and GSK's drawing and upload of it). */
static void view_painted(GdkFrameClock *clock, gpointer data)
{
    (void)clock, (void)data;
    if (host.look_ns) {
        present_stats_main(present_now_ns() - host.look_ns);
        host.look_ns = 0;
    }
}

static void view_time_paint(mac_view *v)
{
    if (v->paint_timed || !v->view || !present_stats_on())
        return;
    GdkFrameClock *clock = gtk_widget_get_frame_clock(v->view);
    if (!clock)
        return;
    g_signal_connect_object(clock, "after-paint", G_CALLBACK(view_painted), v->view, 0);
    v->paint_timed = true;
}

/* ---- The screen on the GPU (present_gl.c) ----
 *
 * Where GSK draws with OpenGL, the views are drawn by the GPU presenter, as
 * macOS's are by Metal: the screen's changed rows go up as they are (a
 * byte a pixel at 8 bits), the GPU converts them and draws each view into
 * a texture of its own, in a GL context of GDK's that shares its textures
 * with GSK's renderer, and GSK shows that texture as it is (a
 * GdkGLTexture: no copy, no upload).  A whole scale (the view's pixels a
 * whole number of the display's) is drawn at the Mac's size and GSK scales
 * it by the nearest pixel, as the CPU's picture; any other (1.5x, a
 * fractionally scaled desktop, a stretched full screen) at the display's
 * own pixels, sharp: each Mac pixel a flat square but for a band of one
 * display pixel at its edges, as on macOS.  GSK's Vulkan renderer (GTK
 * 4.16 and later under Wayland) takes the GL texture too, as a dmabuf
 * where the driver can export one.  Decided once, at the first window
 * shown: GSK with cairo, no GL context, an OpenGL on the processor
 * (llvmpipe: there the GPU's work is the processor's too, and the
 * conversion on the CPU with partial uploads costs the process less) or
 * BLUEBOX_PRESENT_GL=0 keep the CPU path; BLUEBOX_PRESENT_GL=1 takes the
 * GPU path on a software renderer too. */

static struct {
    int state; /* -1 undecided, 0 the CPU path, 1 the GPU presenter */
    GdkGLContext *ctx;
    /* The self-test (gpu_check): done, the looks so far that couldn't
     * tell, the next due (monotonic), and whether each refresh is waited
     * for (present_gl_set_finish) since a look found black. */
    bool checked, finish;
    int unsure, blacks;
    gint64 check_at;
} gpu = {-1, NULL, false, false, 0, 0, 0};

static bool window_seen(GtkWidget *w);

static bool gpu_current(void *ctx)
{
    gdk_gl_context_make_current(ctx);
    return gdk_gl_context_get_current() == ctx;
}

static void gpu_decide(GtkWidget *w)
{
    if (gpu.state >= 0 || !w || !gtk_widget_get_realized(w))
        return;
    GskRenderer *r = gtk_native_get_renderer(gtk_widget_get_native(w));
    if (!r)
        return;
    gpu.state = 0;
    const char *e = getenv("BLUEBOX_PRESENT_GL");
    bool say = getenv("BLUEBOX_DEBUG_HOST") || present_stats_on();
    const char *type = G_OBJECT_TYPE_NAME(r);
    if (e && e[0] == '0') {
        if (say)
            fprintf(stderr, "gtkhost: the screen on the CPU (BLUEBOX_PRESENT_GL=0), GSK's %s\n", type);
        return;
    }
    bool forced = e && e[0] == '1';
    if (strstr(type, "Cairo") && !forced) {
        if (say)
            fprintf(stderr, "gtkhost: the screen on the CPU: GSK draws with %s, not the GPU\n", type);
        return;
    }
    GError *err = NULL;
    GdkGLContext *c = gdk_display_create_gl_context(gtk_widget_get_display(w), &err);
    if (!c || !gdk_gl_context_realize(c, &err)) {
        if (say)
            fprintf(stderr, "gtkhost: the screen on the CPU: no GL context (%s)\n", err ? err->message : "?");
        g_clear_error(&err);
        g_clear_object(&c);
        return;
    }
    bool es = gdk_gl_context_get_api(c) == GDK_GL_API_GLES;
    if (say) {
        int major = 0, minor = 0;
        gdk_gl_context_get_version(c, &major, &minor);
        fprintf(stderr, "gtkhost: GDK's GL context: %s %d.%d%s%s; GSK's %s\n", es ? "OpenGL ES" : "OpenGL", major, minor,
                gdk_gl_context_is_legacy(c) ? ", legacy" : "", gdk_gl_context_get_debug_enabled(c) ? ", debug" : "",
                type);
    }
    if (!present_gl_use_context(gpu_current, c, es)) {
        if (say)
            fprintf(stderr, "gtkhost: the screen on the CPU: GDK's GL context can't be made current\n");
        g_object_unref(c);
        return;
    }
    if (present_gl_software() && !forced) {
        if (say)
            fprintf(stderr, "gtkhost: the screen on the CPU: OpenGL is %s, on the processor (BLUEBOX_PRESENT_GL=1 uses it)\n",
                    present_gl_renderer());
        g_object_unref(c);
        return;
    }
    if (!present_start()) {
        g_object_unref(c);
        return;
    }
    gpu.ctx = c;
    gpu.state = 1;
    host.windows_seen = UINT32_MAX; /* rootless: the windows' shapes and kept pixels taken again for the GPU */
    if (say)
        fprintf(stderr, "gtkhost: the screen on the GPU: %s (OpenGL%s), GSK's %s; each view an RGBA8 texture, "
                        "GSK's as a GdkGLTexture, R8G8B8A8 premultiplied, with a fence\n",
                present_gl_renderer(), es ? " ES" : "", type);
}

static void gpu_release(gpointer sync) { present_gl_release_sync(sync); }

/* Before the machine runs: QuickDraw 3D's, RAVE's and OpenGL's renderer
 * (r3d_gl.c) put on GDK's EGL display, where its frames can be handed to
 * the presenter's context without reading them back once gpu_decide puts
 * the screen on the GPU (a program makes its first frames as its window
 * opens, before then).  On the CPU's way they read back as before. */
static void gpu_3d_display(void)
{
    const char *e = getenv("BLUEBOX_PRESENT_GL"), *e3 = getenv("BLUEBOX_PRESENT_GL_3D"), *gd = getenv("GALLIUM_DRIVER");
    if ((e && e[0] == '0') || (e3 && e3[0] == '0') || (gd && !strcmp(gd, "virpipe")))
        return; /* (virgl's vtest: see present_gl.c's setup_3d) */
    GdkDisplay *d = gdk_display_get_default();
    GError *err = NULL;
    if (!d || !gdk_display_prepare_gl(d, &err)) {
        g_clear_error(&err);
        return;
    }
    void *egl = NULL;
#ifdef GDK_WINDOWING_X11
    G_GNUC_BEGIN_IGNORE_DEPRECATIONS /* (GTK 4.18 on: all of GDK's X11 calls) */
    if (GDK_IS_X11_DISPLAY(d))
        egl = gdk_x11_display_get_egl_display(d);
    G_GNUC_END_IGNORE_DEPRECATIONS
#endif
#ifdef GDK_WINDOWING_WAYLAND
    if (GDK_IS_WAYLAND_DISPLAY(d))
        egl = gdk_wayland_display_get_egl_display(d);
#endif
    if (egl)
        r3dh_use_display(egl);
}

/* The presenter drew v's texture (rect of it new): GSK is handed it. */
static void gpu_drawn(void *ctx, unsigned texture, int w, int h, const int32_t rect[4], void *sync)
{
    mac_view *v = ctx;
    GdkGLTextureBuilder *b = gdk_gl_texture_builder_new();
    gdk_gl_texture_builder_set_context(b, gpu.ctx);
    gdk_gl_texture_builder_set_id(b, texture);
    gdk_gl_texture_builder_set_width(b, w);
    gdk_gl_texture_builder_set_height(b, h);
    gdk_gl_texture_builder_set_format(b, GDK_MEMORY_R8G8B8A8_PREMULTIPLIED);
    gdk_gl_texture_builder_set_sync(b, sync);
    cairo_region_t *region = NULL;
    if (v->texture && GDK_IS_GL_TEXTURE(v->texture) && gdk_texture_get_width(v->texture) == w &&
        gdk_texture_get_height(v->texture) == h && (rect[2] < w || rect[3] < h)) {
        region = cairo_region_create_rectangle(&(cairo_rectangle_int_t){rect[0], rect[1], rect[2], rect[3]});
        gdk_gl_texture_builder_set_update_texture(b, v->texture);
        gdk_gl_texture_builder_set_update_region(b, region);
    }
    GdkTexture *t = gdk_gl_texture_builder_build(b, gpu_release, sync);
    if (region)
        cairo_region_destroy(region);
    g_object_unref(b);
    if (v->texture)
        g_object_unref(v->texture);
    v->texture = t;
    if (v->view)
        gtk_widget_queue_draw(v->view);
    host.gpu_drawn = true;
    if (present_stats_on())
        view_time_paint(v);
}

/* The display pixels v's picture covers, if they are not a whole number
 * of Mac pixels each (then drawn at that size, sharp), else the Mac size. */
static graphene_rect_t fitted_rect(const mac_view *v, double width, double height);

static void gpu_size(mac_view *v, int *pw, int *ph)
{
    *pw = v->w, *ph = v->h;
    if (!v->view || !gtk_widget_get_realized(v->view))
        return;
    double lw = v->w * host.scale, lh = v->h * host.scale;
    if (v->fill) {
        lw = gtk_widget_get_width(v->view);
        lh = gtk_widget_get_height(v->view);
    } else if (v->fit) {
        graphene_rect_t f = fitted_rect(v, gtk_widget_get_width(v->view), gtk_widget_get_height(v->view));
        lw = f.size.width, lh = f.size.height;
    }
    GdkSurface *s = gtk_native_get_surface(gtk_widget_get_native(v->view));
#if GTK_CHECK_VERSION(4, 12, 0)
    double ds = s ? gdk_surface_get_scale(s) : 1;
#else
    double ds = s ? gdk_surface_get_scale_factor(s) : 1;
#endif
    double dw = lw * ds, dh = lh * ds, kx = dw / v->w, ky = dh / v->h;
    if (kx >= 1 && ky >= 1 && fabs(kx - round(kx)) < 1e-3 && fabs(ky - round(ky)) < 1e-3)
        return;
    *pw = (int)lround(dw), *ph = (int)lround(dh);
}

/* v's surface told what it shows, made if it has none. */
static void gpu_set(mac_view *v)
{
    if (!v->surface) {
        v->layer.drawn = gpu_drawn;
        v->layer.ctx = v;
        v->surface = present_surface_new(&v->layer);
        if (!v->surface)
            return;
        if (v->shape)
            present_surface_set_shape(v->surface, v->shape, v->w, v->h);
    }
    int pw, ph;
    gpu_size(v, &pw, &ph);
    present_surface_set(v->surface, v->left, v->top, v->w, v->h, pw, ph);
    present_surface_set_visible(v->surface, v->view && gtk_widget_get_mapped(v->view) && window_seen(v->win));
}

/* Rootless: the window's shape and kept pixels (machine_window_mask's and
 * _kept's) for its surface. */
static void gpu_shape(mac_view *v, uint32_t id)
{
    gpu_set(v);
    if (!v->surface)
        return;
    present_surface_set_shape(v->surface, v->shape, v->w, v->h);
    size_t len = (size_t)v->w * (size_t)v->h * 4;
    if (v->kept_len != len) {
        v->kept_gpu = g_realloc(v->kept_gpu, len ? len : 4);
        v->kept_len = len;
    }
    memset(v->kept_gpu, 0, len);
    bool any = machine_window_kept(id, v->kept_gpu, v->w, v->h);
    present_surface_set_kept(v->surface, any ? v->kept_gpu : NULL, v->w, v->h);
}

/* ---- The GPU's picture checked ----
 *
 * A driver may draw the GPU's picture where GSK can't see it: under
 * UTM's virgl (virtio-gpu, the host's GL on ANGLE on Metal) every window
 * was black on the GPU path while the presenter reported drawing.  So
 * until one look settles it, a view's new picture is drawn by GSK itself
 * (its renderer, its context: what the display shows) and compared with
 * the CPU's conversion of the same Mac pixels, at each Mac pixel's centre.
 * Black where the CPU has colour: the presenter's own context reads the
 * texture back (logged, to tell a drawing that failed from one GSK can't
 * see), each refresh is waited for from then on (a pixel read back, so the
 * drawing is done before GSK's context looks), and if GSK still sees black
 * the screen goes to the CPU for the rest of the run.  Each black look is
 * believed only when the views drawn again whole look black too.  The looks find out
 * nothing while the screen is black on the CPU too, so they go on (four
 * a second) until one can tell, for up to a minute. */

enum { CHECK_RIGHT, CHECK_BLACK, CHECK_UNSURE };

/* Every view there is: the screen window, the full screen's others,
 * rootless the program's windows and the pop-up's. */
static int all_views(mac_view **out, int max)
{
    int n = 0;
    if (n < max)
        out[n++] = &host.screen;
    for (int i = 0; i < host.nmore && n < max; i++)
        out[n++] = host.more[i];
    if (host.windows) {
        GHashTableIter it;
        gpointer key, value;
        g_hash_table_iter_init(&it, host.windows);
        while (g_hash_table_iter_next(&it, &key, &value) && n < max)
            out[n++] = value;
    }
    if (host.whole && n < max)
        out[n++] = host.whole;
    if (n < max)
        out[n++] = &host.transient_view;
    return n;
}

/* rgba (tw x th, the GPU's picture of v; premultiplied, bgra: GDK's
 * download order, else RGBA) against cpu (v's Mac pixels as
 * machine_screen_rgba makes them): the counts said in what. */
static int check_pixels(const mac_view *v, const uint8_t *rgba, bool bgra, int tw, int th, const uint8_t *cpu, char *what,
                        size_t len)
{
    long considered = 0, dark = 0, lit = 0, lit_right = 0, right = 0;
    for (int my = 0; my < v->h; my++) {
        int ty = (int)floor((my + 0.5) * th / v->h);
        for (int mx = 0; mx < v->w; mx++) {
            if (v->shape && v->shape[(size_t)my * v->w + mx] != 1)
                continue; /* outside the window, or another's in front */
            int tx = (int)floor((mx + 0.5) * tw / v->w);
            const uint8_t *g = rgba + ((size_t)ty * tw + tx) * 4, *c = cpu + ((size_t)my * v->w + mx) * 4;
            int r = g[bgra ? 2 : 0], gr = g[1], b = g[bgra ? 0 : 2];
            bool is_lit = c[0] > 8 || c[1] > 8 || c[2] > 8;
            bool same = g[3] >= 250 && abs(r - c[0]) <= 3 && abs(gr - c[1]) <= 3 && abs(b - c[2]) <= 3;
            considered++;
            dark += r < 4 && gr < 4 && b < 4;
            lit += is_lit;
            lit_right += is_lit && same;
            right += same;
        }
    }
    snprintf(what, len, "%ld of %ld Mac pixels as the CPU's, %ld of %ld lit ones, %ld black", right, considered, lit_right,
             lit, dark);
    /* Too little lit to tell black from right (a black screen, or one
     * changing all over between the drawing and the look). */
    if (lit < 64 && lit * 50 < considered)
        return CHECK_UNSURE;
    if (lit_right * 2 >= lit)
        return CHECK_RIGHT;
    if (lit_right * 10 < lit && dark * 10 >= considered * 9)
        return CHECK_BLACK;
    return CHECK_UNSURE;
}

/* v's picture as GSK draws it (CHECK_RIGHT ...); own: as the presenter's
 * context reads it back instead. */
static int gpu_check_view(mac_view *v, bool own, char *what, size_t len)
{
    GdkTexture *t = v->texture;
    GskRenderer *renderer = v->view ? gtk_native_get_renderer(gtk_widget_get_native(v->view)) : NULL;
    if (!t || !GDK_IS_GL_TEXTURE(t) || !renderer || v->w <= 0 || v->h <= 0) {
        snprintf(what, len, "nothing to look at");
        return CHECK_UNSURE;
    }
    int tw = gdk_texture_get_width(t), th = gdk_texture_get_height(t);
    uint8_t *gpu_px = g_malloc((size_t)tw * th * 4), *cpu = g_malloc((size_t)v->w * v->h * 4);
    bool got = false;
    if (own) {
        got = present_surface_read(v->surface, tw, th, gpu_px);
    } else {
        GskRenderNode *node = gsk_texture_node_new(t, &GRAPHENE_RECT_INIT(0, 0, (float)tw, (float)th));
        GdkTexture *drawn = gsk_renderer_render_texture(renderer, node, NULL);
        gsk_render_node_unref(node);
        if (drawn && gdk_texture_get_width(drawn) == tw && gdk_texture_get_height(drawn) == th) {
            gdk_texture_download(drawn, gpu_px, (gsize)tw * 4);
            got = true;
        }
        g_clear_object(&drawn);
    }
    int r = CHECK_UNSURE;
    if (got) {
        machine_screen_rgba(v->left, v->top, v->w, v->h, cpu);
        r = check_pixels(v, gpu_px, !own, tw, th, cpu, what, len);
    } else {
        snprintf(what, len, "couldn't read the picture back");
    }
    g_free(gpu_px);
    g_free(cpu);
    return r;
}

/* The CPU path from now on, why said. */
static void gpu_fall_back(const char *why)
{
    fprintf(stderr, "gtkhost: the screen on the CPU from now on: %s\n", why);
    mac_view *views[256];
    int n = all_views(views, 256);
    for (int i = 0; i < n; i++) {
        mac_view *v = views[i];
        present_surface_free(v->surface);
        v->surface = NULL;
        g_clear_object(&v->texture);
        v->force = true;
        if (v->view)
            gtk_widget_queue_draw(v->view);
    }
    present_gl_stop();
    gpu.state = 0;
    gpu.checked = true;
    host.windows_seen = UINT32_MAX; /* rootless: the windows' kept pixels taken again for the CPU */
}

/* After a refresh that drew: a look, when one is due. */
static void gpu_check(void)
{
    if (gpu.state != 1 || gpu.checked)
        return;
    gint64 now = g_get_monotonic_time();
    if (now < gpu.check_at)
        return;
    bool say = getenv("BLUEBOX_DEBUG_HOST") || present_stats_on();
    mac_view *views[256];
    int n = all_views(views, 256), result = CHECK_UNSURE;
    char what[200] = "no view drawn";
    mac_view *v = NULL;
    for (int i = 0; i < n && result == CHECK_UNSURE; i++)
        if (views[i]->surface && views[i]->texture && GDK_IS_GL_TEXTURE(views[i]->texture)) {
            v = views[i];
            result = gpu_check_view(v, false, what, sizeof what);
        }
    if (result == CHECK_RIGHT) {
        gpu.checked = true;
        if (say)
            fprintf(stderr, "gtkhost: GSK shows the GPU's picture%s, the shader's %s form: %s\n",
                    gpu.finish ? " (each refresh waited for)" : "", present_gl_shader_name(), what);
        return;
    }
    if (result == CHECK_UNSURE) {
        gpu.check_at = now + G_USEC_PER_SEC / 4;
        if (++gpu.unsure >= 240) {
            gpu.checked = true;
            if (say)
                fprintf(stderr, "gtkhost: the GPU's picture not checked: the screen stayed too dark to tell (%s)\n", what);
        }
        return;
    }
    /* Black once may be a screen that lit up between the drawing and the
     * look: believed when all drawn again looks black too. */
    if (++gpu.blacks < 2) {
        for (int i = 0; i < n; i++)
            views[i]->force = true;
        gpu.check_at = now;
        if (say)
            fprintf(stderr, "gtkhost: GSK shows the GPU's picture black (%s): drawn again to look again\n", what);
        return;
    }
    gpu.blacks = 0;
    char own[200] = "";
    int mine = gpu_check_view(v, true, own, sizeof own);
    fprintf(stderr, "gtkhost: GSK shows the GPU's picture black%s (%s); the presenter reads it back %s (%s)\n",
            gpu.finish ? " though each refresh was waited for" : "", what,
            mine == CHECK_RIGHT ? "right" : mine == CHECK_BLACK ? "black" : "unsure", own);
    /* The drawing itself black: the shader's other form, if there is one
     * (a driver translating for another GPU may drop one silently), and
     * looked at again; else the CPU. */
    if (mine == CHECK_BLACK && present_gl_other_shader()) {
        fprintf(stderr, "gtkhost: the GPU's drawing came out black: drawn with the shader's %s form instead, "
                        "and looked at again\n", present_gl_shader_name());
        gpu.unsure = 0;
        for (int i = 0; i < n; i++)
            views[i]->force = true;
        gpu.check_at = now;
        return;
    }
    if (gpu.finish || mine == CHECK_BLACK) {
        gpu_fall_back(mine == CHECK_BLACK ? "the GPU's drawing came out black" : "GSK can't see the GPU's drawing");
        return;
    }
    /* Drawn but not seen by GSK's context: each refresh waited for, all
     * drawn again, and looked at again. */
    gpu.finish = true;
    present_gl_set_finish(true);
    for (int i = 0; i < n; i++)
        views[i]->force = true;
    gpu.check_at = now;
    fprintf(stderr, "gtkhost: each GPU refresh waited for from now on, and looked at again\n");
}

/* A refresh on the GPU, the views told what they show (view_convert):
 * whether any was drawn.  The presenter paces programs by it. */
static bool gpu_look(void)
{
    if (gpu.state != 1)
        return false;
    host.gpu_drawn = false;
    present_vsync(60);
    bool drawn = host.gpu_drawn;
    if (drawn)
        gpu_check();
    return drawn;
}

/* Its pixels, where they changed (all of them when forced): whether any did. */
static bool view_convert(mac_view *v)
{
    if (v->w <= 0 || v->h <= 0)
        return false;
    if (gpu.state < 0)
        gpu_decide(v->view);
    if (gpu.state == 1) { /* drawn at the refresh (gpu_look); now if it moved or changed */
        gpu_set(v);
        if (v->force && v->surface) {
            v->force = false;
            host.gpu_drawn = false;
            present_surface_draw_now(v->surface);
            bool drawn = host.gpu_drawn;
            if (drawn)
                gpu_check();
            if (gpu.state == 1 || !drawn)
                return drawn;
            /* (given up: converted on the CPU below) */
        } else {
            return false;
        }
    }
    size_t len = machine_screen_shadow_size(v->left, v->top, v->w, v->h);
    if (len != v->shadow_len || !v->shadow) {
        v->shadow = g_realloc(v->shadow, len ? len : 1);
        memset(v->shadow, 0, len);
        v->shadow_len = len;
        v->force = true;
    }
    int32_t bands[64];
    int n = machine_screen_changed_rows(v->left, v->top, v->w, v->h, v->shadow, v->shadow_len, bands, 32);
    if (v->force) {
        bands[0] = v->top;
        bands[1] = v->top + v->h;
        n = 1;
        v->force = false;
    }
    if (n <= 0)
        return false;
    machine_screen_rgba_bands(v->left, v->top, v->w, v->h, bands, n, v->shape, false, view_pixels(v));
    /* The view's rows that changed, for the texture's update region. */
    int y0 = v->h, y1 = 0, rows = 0;
    for (int i = 0; i < n; i++) {
        int a = (bands[i * 2] > v->top ? bands[i * 2] : v->top) - v->top;
        int b = (bands[i * 2 + 1] < v->top + v->h ? bands[i * 2 + 1] : v->top + v->h) - v->top;
        if (b <= a)
            continue;
        rows += b - a;
        y0 = a < y0 ? a : y0;
        y1 = b > y1 ? b : y1;
    }
    if (present_stats_on()) {
        present_stats_cpu_frame(rows, v->w);
        view_time_paint(v);
    }
    GdkTexture *t = view_texture(v, y0 < y1 ? y0 : 0, y0 < y1 ? y1 : 0);
    if (v->texture)
        g_object_unref(v->texture);
    v->texture = t;
    if (v->view)
        gtk_widget_queue_draw(v->view);
    return true;
}

static void view_free(mac_view *v)
{
    if (v->win)
        gtk_window_destroy(GTK_WINDOW(v->win));
    if (v->texture)
        g_object_unref(v->texture);
    present_surface_free(v->surface);
    g_free(v->kept_gpu);
    view_bufs_drop(v);
    g_free(v->shadow);
    g_free(v->shape);
    g_free(v);
}

/* The window dialogs belong to: the screen window, or the program's front one. */
static GtkWindow *host_parent(void)
{
    if (!host.rootless)
        return host.screen.win ? GTK_WINDOW(host.screen.win) : NULL;
    mac_view *front = host.windows ? g_hash_table_lookup(host.windows, GUINT_TO_POINTER(host.front)) : NULL;
    return front && front->win ? GTK_WINDOW(front->win) : NULL;
}

/* A point of an event on a view's window, in the Mac's global pixels (kept
 * on the screen). */
static void mac_point_at(mac_view *v, double ex, double ey, int *x, int *y)
{
    GtkNative *native = gtk_widget_get_native(v->view);
    double tx = 0, ty = 0;
    gtk_native_get_surface_transform(native, &tx, &ty);
    graphene_rect_t b;
    if (!gtk_widget_compute_bounds(v->view, GTK_WIDGET(native), &b))
        graphene_rect_init(&b, 0, 0, 0, 0);
    double px = (ex - tx - b.origin.x) / host.scale, py = (ey - ty - b.origin.y) / host.scale;
    if (v->fill && b.size.width > 0 && b.size.height > 0) {
        px = (ex - tx - b.origin.x) * v->w / b.size.width;
        py = (ey - ty - b.origin.y) * v->h / b.size.height;
    }
    if (v->fit) {
        graphene_rect_t f = fitted_rect(v, b.size.width, b.size.height);
        if (f.size.width > 0 && f.size.height > 0) {
            px = (ex - tx - b.origin.x - f.origin.x) * v->w / f.size.width;
            py = (ey - ty - b.origin.y - f.origin.y) * v->h / f.size.height;
        }
    }
    int mx = v->left + (int)floor(px), my = v->top + (int)floor(py);
    if (mx < 0)
        mx = 0;
    if (my < 0)
        my = 0;
    if (mx >= host.sw)
        mx = host.sw - 1;
    if (my >= host.sh)
        my = host.sh - 1;
    *x = mx;
    *y = my;
    static int debug = -1;
    if (debug < 0)
        debug = getenv("BLUEBOX_DEBUG_POINTER") != NULL;
    if (debug) /* the hit tests' (scripts/linux/pointer-test.sh) */
        fprintf(stderr, "gtkhost: pointer %.2f,%.2f of the view -> Mac %d,%d\n", ex - tx - b.origin.x, ey - ty - b.origin.y,
                mx, my);
}

static void mac_point(GdkEvent *event, mac_view *v, int *x, int *y)
{
    double ex = 0, ey = 0;
    gdk_event_get_position(event, &ex, &ey);
    mac_point_at(v, ex, ey, x, y);
}

static void post_mouse(int x, int y, int button)
{
    if (host.secondary)
        machine_post_mouse_secondary(x, y, button);
    else
        machine_post_mouse(x, y, button);
}

static void key_event(GdkEvent *event, bool down)
{
    int evdev = (int)gdk_key_event_get_keycode(event) - 8;
    machine_log_keys(down ? "gtk-press" : "gtk-release", evdev, NULL);
    int adb = gtkhost_adb_key(evdev);
    if (adb < 0)
        return;
    unsigned mods = mac_modifiers(gdk_event_get_modifier_state(event));
    unsigned bit = modifier_of(adb);
    if (bit) {
        /* The state is from before this key: brought up to date. */
        if (bit == MOD_CAPS)
            mods = down ? mods ^ MOD_CAPS : mods;
        else
            mods = down ? mods | bit : mods & ~bit;
        rawkeys_gtk_key(evdev, down, false);
        machine_post_key(-1, adb, mods, down, 0);
        return;
    }
    int ch = special_char(adb);
    if (ch < 0) {
        guint keyval = gdk_key_event_get_keyval(event);
        gunichar u = gdk_keyval_to_unicode(keyval);
        if (u) {
            char utf8[8];
            int n = g_unichar_to_utf8(u, utf8);
            utf8[n] = 0;
            uint8_t mac[8];
            if (utf8_to_macroman(utf8, mac, sizeof mac) == 1)
                ch = mac[0];
        }
    }
    bool repeat = down && host.keys_down[adb];
    host.keys_down[adb] = down;
    rawkeys_gtk_key(evdev, down, repeat);
    machine_post_key(ch, adb, mods, down, repeat);
}

/* The keyboard read on a thread of the host's (rawkeys.h), so that the
 * keys down reach the machine at once however busy this thread is. */
static void keyboard_reader_start(void)
{
    GdkDisplay *d = gdk_display_get_default();
    bool ok = false;
#ifdef GDK_WINDOWING_WAYLAND
    if (GDK_IS_WAYLAND_DISPLAY(d))
        ok = rawkeys_start(gdk_wayland_display_get_wl_display(d), NULL);
#endif
#ifdef GDK_WINDOWING_X11
    if (GDK_IS_X11_DISPLAY(d))
        ok = rawkeys_start(NULL, gdk_display_get_name(d));
#endif
    if (getenv("BLUEBOX_DEBUG_HOST"))
        fprintf(stderr, "gtkhost: the keyboard is read %s\n", ok ? "on a thread of its own" : "from GTK's events");
}

/* A window of the program's as the reader knows it (rawkeys_window):
 * its Wayland wl_surface or X11 window, while it is shown. */
static void *keys_window_id(GtkWidget *win)
{
    GdkSurface *s = gtk_native_get_surface(GTK_NATIVE(win));
    if (!s)
        return NULL;
#ifdef GDK_WINDOWING_WAYLAND
    if (GDK_IS_WAYLAND_SURFACE(s))
        return gdk_wayland_surface_get_wl_surface(s);
#endif
#ifdef GDK_WINDOWING_X11
    G_GNUC_BEGIN_IGNORE_DEPRECATIONS
    if (GDK_IS_X11_SURFACE(s))
        return (void *)(uintptr_t)gdk_x11_surface_get_xid(s);
    G_GNUC_END_IGNORE_DEPRECATIONS
#endif
    return NULL;
}

static void keys_window_mapped(GtkWidget *win, gpointer data)
{
    (void)data;
    void *id = keys_window_id(win);
    g_object_set_data(G_OBJECT(win), "bb-keys-window", id);
    rawkeys_window(id, true);
}

static void keys_window_unmapped(GtkWidget *win, gpointer data)
{
    (void)data;
    rawkeys_window(g_object_get_data(G_OBJECT(win), "bb-keys-window"), false);
    g_object_set_data(G_OBJECT(win), "bb-keys-window", NULL);
}

/* Fullscreen: whether the pointer has really moved, a few pixels from
 * where it was first seen (the window appearing under it, or a jiggle,
 * is no move): until then the module isn't woken by it. */
static bool fullscreen_moved(GdkEvent *event)
{
    double x = 0, y = 0;
    gdk_event_get_position(event, &x, &y);
    /* GTK 4 gives places in a window's surface, not the desktop: on
     * another monitor's window, it has moved. */
    GdkSurface *surface = gdk_event_get_surface(event);
    if (!host.pointer_seen) {
        host.pointer_seen = true;
        host.pointer_surface = surface;
        host.pointer_x = x;
        host.pointer_y = y;
        return false;
    }
    return surface != host.pointer_surface || fabs(x - host.pointer_x) + fabs(y - host.pointer_y) > 8;
}

/* Hibernate's and the debugger's keys, the host's always (as macOS's
 * Control-Option-Command-H and -D): Super-Alt-Ctrl-H and -D. */
static bool host_key(GdkEvent *event)
{
    GdkModifierType need = GDK_CONTROL_MASK | GDK_ALT_MASK | GDK_SUPER_MASK;
    GdkModifierType mods = gdk_event_get_modifier_state(event) & (need | GDK_SHIFT_MASK);
    if (mods != need)
        return false;
    int adb = gtkhost_adb_key((int)gdk_key_event_get_keycode(event) - 8);
    int what = adb == 4 ? GTKHOST_ASK_HIBERNATE : adb == 2 ? GTKHOST_ASK_DEBUGGER : -1; /* H, D */
    if (what < 0 || (what == GTKHOST_ASK_DEBUGGER && !gtkhost_debugger_enabled()))
        return false;
    if (host.host_key != adb)
        ask(what);
    host.host_key = adb;
    return true;
}

/* ---- Save points ----
 *
 * Make Save Point and Restore Save Point, Super-Alt-Ctrl-S and -R (macOS's
 * Control-Option-Command-S and -R; Super is Control here), and the scripted
 * steps: once the pointer's button is up (a drag or a menu held would be
 * let go of for the program), the machine stopped (machine_pause; parked at
 * a safe point, or after six seconds where it is), then the host's handler
 * (HostGTK.swift) on this thread, which saves or goes back and lets the
 * machine go on.  Not while the program waits in an alert or dialog of the
 * host's: the drain would close it. */

static gint requests_open; /* the program waits in an alert or dialog of the host's */
static gtkhost_savepoint_fn savepoint_fn;
static struct {
    int action;
    bool busy, paused;
    gint64 started;
    int key; /* the ADB code of the key that asked: its release is the host's too */
} savepoint;

void gtkhost_set_savepoint_handler(gtkhost_savepoint_fn fn) { savepoint_fn = fn; }

static gboolean toast_gone(gpointer data)
{
    GtkWidget *p = data;
    gtk_popover_popdown(GTK_POPOVER(p));
    gtk_widget_unparent(p);
    g_object_unref(p);
    return G_SOURCE_REMOVE;
}

/* A popover over the front window's view that takes no focus (keys stay
 * the program's), gone after a moment. */
static gboolean toast_show(gpointer data)
{
    char *text = data;
    mac_view *front = host.rootless && host.windows ? g_hash_table_lookup(host.windows, GUINT_TO_POINTER(host.front))
                                                    : &host.screen;
    if (front && front->view) {
        GtkWidget *p = gtk_popover_new();
        gtk_popover_set_autohide(GTK_POPOVER(p), false);
        gtk_popover_set_has_arrow(GTK_POPOVER(p), false);
        GtkWidget *label = gtk_label_new(text);
        gtk_widget_set_margin_top(label, 6);
        gtk_widget_set_margin_bottom(label, 6);
        gtk_widget_set_margin_start(label, 12);
        gtk_widget_set_margin_end(label, 12);
        gtk_popover_set_child(GTK_POPOVER(p), label);
        gtk_widget_set_parent(p, front->view);
        g_object_ref(p);
        gtk_popover_popup(GTK_POPOVER(p));
        g_timeout_add(1600, toast_gone, p);
    }
    g_free(text);
    return G_SOURCE_REMOVE;
}

void gtkhost_toast(const char *text) { g_idle_add(toast_show, g_strdup(text)); }

static gboolean savepoint_poll(gpointer data)
{
    (void)data;
    gint64 now = g_get_monotonic_time();
    if (!savepoint.paused) {
        if (host.button_down)
            return G_SOURCE_CONTINUE;
        machine_pause(); /* the clock stands still from here */
        savepoint.paused = true;
        savepoint.started = now;
    }
    bool parked = machine_pause_parked();
    if (!parked && now - savepoint.started < 6 * G_USEC_PER_SEC)
        return G_SOURCE_CONTINUE;
    savepoint.busy = false;
    if (savepoint_fn)
        savepoint_fn(savepoint.action, parked);
    else
        machine_unpause();
    return G_SOURCE_REMOVE;
}

static gboolean savepoint_start(gpointer data)
{
    int action = GPOINTER_TO_INT(data);
    if (savepoint.busy || !savepoint_fn || machine_halted())
        return G_SOURCE_REMOVE;
    if (g_atomic_int_get(&requests_open)) {
        gtkhost_toast(action == MACHINE_SAVEPOINT_SAVE ? "No save point: close the dialog first"
                                                       : "Not gone back: close the dialog first");
        return G_SOURCE_REMOVE;
    }
    savepoint.busy = true;
    savepoint.paused = false;
    savepoint.action = action;
    g_timeout_add(10, savepoint_poll, NULL);
    return G_SOURCE_REMOVE;
}

void gtkhost_savepoint(int action) { g_idle_add(savepoint_start, GINT_TO_POINTER(action)); }

/* Super-Alt-Ctrl-S or -R: the host's (its release too), not the program's. */
static bool savepoint_key(GdkEvent *event, bool down)
{
    int adb = gtkhost_adb_key((int)gdk_key_event_get_keycode(event) - 8);
    if (!down) {
        if (!savepoint.key || adb != savepoint.key)
            return false;
        savepoint.key = 0;
        return true;
    }
    GdkModifierType need = GDK_CONTROL_MASK | GDK_ALT_MASK | GDK_SUPER_MASK;
    if ((gdk_event_get_modifier_state(event) & (need | GDK_SHIFT_MASK)) != need || (adb != 1 && adb != 15))
        return false; /* S, R */
    if (savepoint.key != adb)
        gtkhost_savepoint(adb == 1 ? MACHINE_SAVEPOINT_SAVE : MACHINE_SAVEPOINT_RESTORE);
    savepoint.key = adb;
    return true;
}

static void cursor_moved(void);
static gboolean rootless_view_tick(GtkWidget *widget, GdkFrameClock *clock, gpointer data);

/* Suspended: the keys are GTK's, for the overlay's buttons (Tab and
 * Shift-Tab between them, Space or Return the one with the focus,
 * Resume's at first); Escape is Resume, wherever the focus is.  The
 * program sees none of them, nor, once it goes on, their releases. */
static gboolean held_key(GdkEvent *event, bool down)
{
    int adb = gtkhost_adb_key((int)gdk_key_event_get_keycode(event) - 8);
    if (adb >= 0 && adb < 128)
        host.held_keys[adb] = down;
    if (down && host.held && gdk_key_event_get_keyval(event) == GDK_KEY_Escape) {
        ask(GTKHOST_ASK_RESUME);
        return true;
    }
    return false;
}

/* The release of a key pressed while suspended (Return on Resume). */
static bool held_key_release(GdkEvent *event)
{
    int adb = gtkhost_adb_key((int)gdk_key_event_get_keycode(event) - 8);
    return adb >= 0 && adb < 128 && host.held_keys[adb];
}

/* Every event of a view's window (taken before GTK's own handling, so the
 * menu bar's keys are the program's too). */
static gboolean on_event(GtkEventControllerLegacy *controller, GdkEvent *event, gpointer data)
{
    (void)controller;
    mac_view *v = data;
    int x, y;
    guint32 t = gdk_event_get_time(event);
    if (t)
        host.event_time = t;
    /* Suspended: the pointer is GTK's alone (the overlay's buttons). */
    GdkEventType type = gdk_event_get_event_type(event);
    if (host.held && type != GDK_KEY_PRESS && type != GDK_KEY_RELEASE)
        return false;
    switch (type) {
    case GDK_MOTION_NOTIFY:
        if (host.release_pending)
            return false;
        if (host.fullscreen && !fullscreen_moved(event))
            return false;
        cursor_moved();
        mac_point(event, v, &x, &y);
        host.pointer_mx = x;
        host.pointer_my = y;
        post_mouse(x, y, -1);
        return false;
    case GDK_BUTTON_PRESS:
    case GDK_BUTTON_RELEASE: {
        bool down = gdk_event_get_event_type(event) == GDK_BUTTON_PRESS;
        guint button = gdk_button_event_get_button(event);
        if (button != 1 && button != 3)
            return false;
        /* A press on the menu bar is the menu bar's. */
        if (v->bar && down) {
            double ex = 0, ey = 0;
            gdk_event_get_position(event, &ex, &ey);
            graphene_rect_t b;
            GtkNative *native = gtk_widget_get_native(v->view);
            double tx = 0, ty = 0;
            gtk_native_get_surface_transform(native, &tx, &ty);
            if (gtk_widget_compute_bounds(v->view, GTK_WIDGET(native), &b) && ey - ty < b.origin.y)
                return false;
        }
        mac_point(event, v, &x, &y);
        if (down) {
            host.secondary = button == 3;
            host.button_down = true;
            host.pressed = v->id;
            host.press_x = x;
            host.press_y = y;
            gdk_event_get_position(event, &host.press_sx, &host.press_sy);
        } else if (!host.button_down) {
            return false; /* the host moved the window: the program had its release */
        }
        post_mouse(x, y, down);
        if (!down) {
            host.secondary = false;
            host.button_down = false;
        }
        if (down)
            gtk_widget_grab_focus(v->view);
        /* On to GTK as well, which keeps its own account of the press. */
        return false;
    }
    case GDK_SCROLL: {
        /* A touchpad's, or a wheel's in notches (or parts of one); one
         * a wheel makes as well for programs that know no smooth
         * scrolling is left out, not counted twice. */
        if (gdk_event_get_pointer_emulated(event))
            return true;
        double dx = 0, dy = 0;
        bool pixels = false;
        switch (gdk_scroll_event_get_direction(event)) {
        case GDK_SCROLL_UP: dy = -1; break;
        case GDK_SCROLL_DOWN: dy = 1; break;
        case GDK_SCROLL_LEFT: dx = -1; break;
        case GDK_SCROLL_RIGHT: dx = 1; break;
        case GDK_SCROLL_SMOOTH:
            gdk_scroll_event_get_deltas(event, &dx, &dy);
            pixels = gdk_scroll_event_get_unit(event) == GDK_SCROLL_UNIT_SURFACE;
            if (gdk_scroll_event_is_stop(event)) /* a touchpad let go: what was left of a line is dropped */
                host.wheel_x = host.wheel_y = 0;
            break;
        default: break;
        }
        int lx, ly;
        gtkhost_wheel_lines(dx, dy, pixels, &host.wheel_x, &host.wheel_y, &lx, &ly);
        if (lx || ly) {
            /* GTK 4's scroll events carry no place: the pointer's in the
             * surface, which X11 and Wayland both keep (the seat's
             * pointer: X11 refuses the event's own device, a physical one). */
            double ex = 0, ey = 0;
            GdkSurface *surface = gdk_event_get_surface(event);
            GdkSeat *seat = surface ? gdk_display_get_default_seat(gdk_surface_get_display(surface)) : NULL;
            GdkDevice *pointer = seat ? gdk_seat_get_pointer(seat) : NULL;
            if (pointer && gdk_surface_get_device_position(surface, pointer, &ex, &ey, NULL)) {
                mac_point_at(v, ex, ey, &x, &y);
            } else {
                x = host.pointer_mx;
                y = host.pointer_my;
            }
            machine_post_wheel(x, y, lx, ly);
        }
        return true;
    }
    case GDK_KEY_PRESS:
        if (host_key(event) || savepoint_key(event, true))
            return true;
        if (host.held)
            return held_key(event, true);
        key_event(event, true);
        return true;
    case GDK_KEY_RELEASE:
        if (host.host_key && gtkhost_adb_key((int)gdk_key_event_get_keycode(event) - 8) == host.host_key) {
            host.host_key = 0;
            return true;
        }
        if (savepoint_key(event, false))
            return true;
        if (host.held || held_key_release(event))
            return held_key(event, false);
        key_event(event, false);
        return true;
    default:
        return false;
    }
}

/* ---- The cursor ----
 *
 * As the macOS host shows NSCursor's: the arrow and the System's own
 * cursors (the I-beam, the crosshair, the plus, the watch) are the
 * desktop's, by name (Wayland's cursor-shape protocol, X11's theme), so
 * they show at its size and scale as every other window's do; only a
 * program's own image is drawn, at the display's scale, with the arrow to
 * fall back on.  A cursor is set again only when it changes: programs
 * call SetCursor at every turn of their loop.  ObscureCursor hides it
 * until the mouse moves. */

static void set_cursor_on(mac_view *v)
{
    if (v && v->view)
        gtk_widget_set_cursor(v->view, host.obscured ? host.none : host.cursor);
}

static void set_cursor_all(void)
{
    set_cursor_on(&host.screen);
    for (int i = 0; i < host.nmore; i++)
        set_cursor_on(host.more[i]);
    if (host.windows) {
        GHashTableIter it;
        gpointer key, value;
        g_hash_table_iter_init(&it, host.windows);
        while (g_hash_table_iter_next(&it, &key, &value))
            set_cursor_on(value);
    }
}

typedef struct {
    machine_cursor c;
    double scale; /* the host's: a Mac pixel is this many of the desktop's */
} cursor_image;

static GdkTexture *cursor_texture_at(const cursor_image *ci, int n)
{
    uint8_t *px = g_malloc((size_t)n * n * 4);
    gtkhost_cursor_pixels(&ci->c, n, px);
    GBytes *bytes = g_bytes_new_take(px, (size_t)n * n * 4);
    GdkTexture *t = gdk_memory_texture_new(n, n, GDK_MEMORY_R8G8B8A8, bytes, (gsize)n * 4);
    g_bytes_unref(bytes);
    return t;
}

#if GTK_CHECK_VERSION(4, 16, 0)
/* The image at the display's scale when GTK asks for it (a HiDPI or
 * fractionally scaled monitor gets whole pixels of its own). */
static GdkTexture *cursor_texture(GdkCursor *cursor, int size, double scale, int *width, int *height,
                                  int *hot_x, int *hot_y, gpointer data)
{
    (void)cursor, (void)size;
    const cursor_image *ci = data;
    int logical = (int)lround(16 * ci->scale);
    int n = (int)ceil(logical * (scale > 1 ? scale : 1));
    *width = *height = logical;
    *hot_x = (int)floor(ci->c.hot_h * ci->scale);
    *hot_y = (int)floor(ci->c.hot_v * ci->scale);
    return cursor_texture_at(ci, n);
}
#endif

static GdkCursor *program_cursor(const machine_cursor *c)
{
    cursor_image *ci = g_new(cursor_image, 1);
    ci->c = *c;
    ci->scale = host.scale > 0 ? host.scale : 1;
    GdkCursor *fallback = gdk_cursor_new_from_name("default", NULL);
#if GTK_CHECK_VERSION(4, 16, 0)
    GdkCursor *cursor = gdk_cursor_new_from_callback(cursor_texture, ci, g_free, fallback);
#else
    GdkTexture *t = cursor_texture_at(ci, (int)lround(16 * ci->scale));
    GdkCursor *cursor = gdk_cursor_new_from_texture(t, (int)floor(c->hot_h * ci->scale), (int)floor(c->hot_v * ci->scale),
                                                    fallback);
    g_object_unref(t);
    g_free(ci);
#endif
    g_object_unref(fallback);
    return cursor;
}

/* Whether a and b show alike (the image matters only for the program's own). */
static bool same_cursor(const machine_cursor *a, const machine_cursor *b)
{
    if (a->hidden != b->hidden || a->kind != b->kind)
        return false;
    if (a->hidden || gtkhost_cursor_name(a->kind))
        return true;
    return a->hot_h == b->hot_h && a->hot_v == b->hot_v && a->color == b->color &&
           !memcmp(a->data, b->data, sizeof a->data) && !memcmp(a->mask, b->mask, sizeof a->mask) &&
           (!a->color || !memcmp(a->rgba, b->rgba, sizeof a->rgba));
}

static void update_cursor(void)
{
    machine_cursor c, shown = host.cursor_shown;
    uint32_t version = machine_cursor_state(&c);
    if (host.cursor_known && version == host.cursor_seen)
        return;
    bool known = host.cursor_known;
    host.cursor_known = true;
    host.cursor_seen = version;
    if (!host.none)
        host.none = gdk_cursor_new_from_name("none", NULL);
    if (host.fullscreen) /* a screen saver shows none */
        c.hidden = true;
    bool obscure = known && c.obscures != shown.obscures && !c.hidden;
    if (known && same_cursor(&c, &shown) && !obscure) {
        host.cursor_shown.obscures = c.obscures;
        return;
    }
    if (!known || !same_cursor(&c, &shown)) {
        if (host.cursor)
            g_object_unref(host.cursor);
        const char *name = gtkhost_cursor_name(c.kind);
        if (c.hidden)
            host.cursor = g_object_ref(host.none);
        else if (name)
            host.cursor = gdk_cursor_new_from_name(name, NULL);
        else
            host.cursor = program_cursor(&c);
    }
    host.cursor_shown = c;
    if (obscure)
        host.obscured = true;
    set_cursor_all();
}

/* The mouse moved: an obscured cursor shows again. */
static void cursor_moved(void)
{
    if (!host.obscured)
        return;
    host.obscured = false;
    set_cursor_all();
}

/* ---- The clipboard, and the program's turns in front ---- */

static GdkClipboard *host_clipboard(void) { return gdk_display_get_clipboard(gdk_display_get_default()); }

static gboolean set_host_clipboard(gpointer text)
{
    g_free(host.clipboard_ours);
    host.clipboard_ours = g_strdup(text);
    gdk_clipboard_set_text(host_clipboard(), text);
    g_free(text);
    return G_SOURCE_REMOVE;
}

/* On the emulator's thread: to the main loop. */
static void program_clipboard(const char *utf8, void *ctx)
{
    (void)ctx;
    if (utf8)
        g_idle_add(set_host_clipboard, g_strdup(utf8));
}

static void host_clipboard_read(GObject *source, GAsyncResult *result, gpointer data)
{
    (void)data;
    char *text = gdk_clipboard_read_text_finish(GDK_CLIPBOARD(source), result, NULL);
    bool changed = text && (!host.clipboard_ours || strcmp(text, host.clipboard_ours));
    if (changed) {
        machine_set_clipboard_text(text);
        g_free(host.clipboard_ours);
        host.clipboard_ours = g_strdup(text);
    }
    if (host.suspended) {
        host.suspended = false;
        machine_post_suspend_resume(true, changed);
    }
    g_free(text);
}

/* Whether any of the host's windows (the program's, its alerts and dialogs)
 * is active: the program is in front.  Looked at once the window system has
 * moved the focus, so going from one of its windows to another is no turn. */
static gboolean focus_check(gpointer data)
{
    (void)data;
    host.focus_pending = false;
    bool active = false;
    GListModel *tops = gtk_window_get_toplevels();
    for (guint i = 0; i < g_list_model_get_n_items(tops); i++) {
        GtkWindow *w = g_list_model_get_item(tops, i);
        if (gtk_window_is_active(w))
            active = true;
        g_object_unref(w);
    }
    if (active && host.suspended) {
        GdkClipboard *cb = host_clipboard();
        if (gdk_clipboard_is_local(cb)) {
            host.suspended = false;
            machine_post_suspend_resume(true, false);
        } else {
            gdk_clipboard_read_text_async(cb, NULL, host_clipboard_read, NULL);
        }
    } else if (!active && !host.suspended) {
        memset(host.keys_down, 0, sizeof host.keys_down);
        rawkeys_release_all();
        host.suspended = true;
        machine_post_suspend_resume(false, false);
    }
    return G_SOURCE_REMOVE;
}

static void on_active(GObject *window, GParamSpec *spec, gpointer data)
{
    (void)window, (void)spec, (void)data;
    /* The keyboard's reader on X11 counts keys while a window is active;
     * told at once, not after the moment focus_check waits. */
    bool active = false;
    GListModel *tops = gtk_window_get_toplevels();
    for (guint i = 0; i < g_list_model_get_n_items(tops) && !active; i++) {
        GtkWindow *w = g_list_model_get_item(tops, i);
        active = gtk_window_is_active(w);
        g_object_unref(w);
    }
    rawkeys_focus(active);
    if (!host.focus_pending) {
        host.focus_pending = true;
        g_timeout_add(50, focus_check, NULL);
    }
}

/* ---- What the desktop shows of the program ----
 *
 * As macOS's host does (noteHostVisibility), the machine is told how much
 * of it is seen (machine_set_host_visibility): with none of its windows
 * shown (minimized, or suspended: a Wayland compositor's word for covered
 * or on another workspace) it uses a tenth of the host, behind another
 * application's windows half; the clock, sound and the Time Manager go on.
 * A window unseen isn't converted meanwhile: the rows that changed are
 * when it shows again. */

static bool window_seen(GtkWidget *w)
{
    if (!w || !gtk_widget_get_visible(w) || !gtk_widget_get_mapped(w))
        return false;
    GdkSurface *s = gtk_native_get_surface(GTK_NATIVE(w));
    if (!s || !gdk_surface_get_mapped(s))
        return false;
    if (!GDK_IS_TOPLEVEL(s))
        return true;
    GdkToplevelState hidden = GDK_TOPLEVEL_STATE_MINIMIZED;
#if GTK_CHECK_VERSION(4, 12, 0)
    hidden |= GDK_TOPLEVEL_STATE_SUSPENDED;
#endif
    return !(gdk_toplevel_get_state(GDK_TOPLEVEL(s)) & hidden);
}

int gtkhost_visibility(bool shown, bool active, bool rootless)
{
    /* Rootless and in front: its menu bar is up, its first window may be
     * yet to come. */
    if (active && rootless)
        return 0;
    return shown ? (active ? 0 : 1) : 2;
}

/* For trying the keyboard against a slow desktop without one
 * (scripts/linux/keys-test.sh): BLUEBOX_GTK_BUSY=MS keeps this thread busy
 * that long in each refresh of each window's frame clock, as a frame drawn
 * in software does. */
static gboolean busy_tick(GtkWidget *widget, GdkFrameClock *clock, gpointer data)
{
    (void)widget, (void)clock;
    g_usleep((gulong)GPOINTER_TO_UINT(data) * 1000);
    return G_SOURCE_CONTINUE;
}

static void busy_add(GtkWidget *win)
{
    const char *busy = getenv("BLUEBOX_GTK_BUSY");
    if (busy && atoi(busy) > 0)
        gtk_widget_add_tick_callback(win, busy_tick, GUINT_TO_POINTER((guint)atoi(busy)), NULL);
}

static gboolean visibility_tick(gpointer data)
{
    (void)data;
    if (machine_halted()) {
        host.done = true; /* the frame clock of a minimized window has stopped */
        g_main_context_wakeup(NULL);
        return G_SOURCE_REMOVE;
    }
    bool shown = false, active = false;
    GListModel *tops = gtk_window_get_toplevels();
    for (guint i = 0; i < g_list_model_get_n_items(tops); i++) {
        GtkWindow *w = g_list_model_get_item(tops, i);
        active = active || gtk_window_is_active(w);
        shown = shown || window_seen(GTK_WIDGET(w));
        g_object_unref(w);
    }
    int level = gtkhost_visibility(shown, active, host.rootless);
    if (level != host.visibility && getenv("BLUEBOX_DEBUG_HOST"))
        fprintf(stderr, "bluebox: host visibility %d (shown %d, active %d)\n", level, shown, active);
    host.visibility = level;
    machine_set_host_visibility(level);
    return G_SOURCE_CONTINUE;
}

/* ---- Alerts and Standard File ----
 *
 * Asked for on the emulator's thread, which waits while the main loop shows
 * GTK's dialog (as the macOS host's alerts and panels do). */

typedef struct host_request {
    GMutex lock;
    GCond cond;
    bool done;
    const machine_alert *alert;
    int item;
    const machine_file_request *file;
    char *path;
    guint idle;
    /* A printed job's PDF (gtkhost_print_pdf). */
    const char *pdf, *pdf_title;
    bool printed;
    /* An alert of the host's own (no thread waits): called with it
     * answered, in place of request_done. */
    void (*answered)(struct host_request *r);
    void *data;
} host_request;

static void request_wait(host_request *r, GSourceFunc show)
{
    g_atomic_int_inc(&requests_open);
    g_mutex_init(&r->lock);
    g_cond_init(&r->cond);
    /* An idle source, always run by the main loop's thread (invoking could
     * run it here, should this thread get the context between iterations). */
    g_idle_add(show, r);
    g_mutex_lock(&r->lock);
    while (!r->done)
        g_cond_wait(&r->cond, &r->lock);
    g_mutex_unlock(&r->lock);
    g_mutex_clear(&r->lock);
    g_cond_clear(&r->cond);
    g_atomic_int_dec_and_test(&requests_open);
}

static void request_done(host_request *r)
{
    g_mutex_lock(&r->lock);
    r->done = true;
    g_cond_signal(&r->cond);
    g_mutex_unlock(&r->lock);
}

/* Mac Roman text as UTF-8, CRs as line ends (g_free it). */
static char *utf8_of(const char *mac)
{
    size_t n = strlen(mac);
    char *out = g_malloc(n * 3 + 1);
    macroman_to_utf8((const uint8_t *)mac, n, out, n * 3 + 1);
    for (char *p = out; *p; p++)
        if (*p == '\r')
            *p = '\n';
    return out;
}

/* The alert as a window of its own (not GtkAlertDialog: its keys are GTK's,
 * and its contents came up empty on X without a compositor): the message and
 * its detail beside the alert's icon (its own, or the kind's), the
 * program's picture under them, the buttons on the right in the Mac's order,
 * the default last.  Return presses the default, Escape and Ctrl-period the
 * cancel button, and a dialog's own keys theirs. */
typedef struct {
    host_request *request;
    GtkWidget *window;
    GtkWidget *buttons[8];
    int items[8];
    int n, def, cancel;
    char keys[8];
    bool key_command[8];
    bool from_dialog;
} alert_view;

static void alert_answer(alert_view *v, int i)
{
    v->request->item = i >= 0 && i < v->n ? v->items[i] : 0;
    host_request *r = v->request;
    gtk_window_destroy(GTK_WINDOW(v->window));
    g_free(v);
    if (r->answered)
        r->answered(r);
    else
        request_done(r);
}

static void alert_clicked(GtkButton *button, gpointer data)
{
    alert_view *v = data;
    for (int i = 0; i < v->n; i++)
        if (v->buttons[i] == GTK_WIDGET(button)) {
            alert_answer(v, i);
            return;
        }
}

static gboolean alert_key(GtkEventControllerKey *c, guint keyval, guint keycode, GdkModifierType state,
                          gpointer data)
{
    (void)c, (void)keycode;
    alert_view *v = data;
    bool command = state & GDK_CONTROL_MASK;
    if ((keyval == GDK_KEY_Return || keyval == GDK_KEY_KP_Enter) && !command) {
        if (v->def >= 0)
            alert_answer(v, v->def);
        return true; /* a dialog without a default: Return does nothing */
    }
    if (keyval == GDK_KEY_Escape || (command && keyval == GDK_KEY_period)) {
        if (v->cancel >= 0)
            alert_answer(v, v->cancel);
        return true;
    }
    gunichar u = gdk_keyval_to_unicode(gdk_keyval_to_lower(keyval));
    for (int i = 0; i < v->n; i++)
        if (v->keys[i] && u == (gunichar)(unsigned char)v->keys[i] && v->key_command[i] == command) {
            alert_answer(v, i);
            return true;
        }
    return false;
}

static gboolean alert_close(GtkWindow *window, gpointer data)
{
    (void)window;
    alert_view *v = data;
    if (v->cancel >= 0)
        alert_answer(v, v->cancel);
    return true; /* an alert without Cancel stays until answered */
}

/* RGBA (white clear already) as a texture, or NULL. */
static GdkTexture *rgba_texture(const uint8_t *rgba, int w, int h)
{
    if (!rgba || w <= 0 || h <= 0)
        return NULL;
    GBytes *b = g_bytes_new(rgba, (size_t)w * h * 4);
    GdkTexture *t = gdk_memory_texture_new(w, h, GDK_MEMORY_R8G8B8A8, b, (gsize)w * 4);
    g_bytes_unref(b);
    return t;
}

static gboolean show_alert(gpointer data)
{
    host_request *r = data;
    const machine_alert *a = r->alert;
    if (getenv("BLUEBOX_DEBUG_HOST"))
        fprintf(stderr, "gtkhost: alert \"%s\", %d buttons\n", a->message, a->nbuttons);
    alert_view *v = g_new0(alert_view, 1);
    v->request = r;
    v->from_dialog = a->from_dialog;
    v->def = v->cancel = -1;

    GtkWidget *win = gtk_window_new();
    v->window = win;
    gtk_window_set_title(GTK_WINDOW(win), "");
    gtk_window_set_resizable(GTK_WINDOW(win), false);
    gtk_window_set_modal(GTK_WINDOW(win), true);
    if (host_parent())
        gtk_window_set_transient_for(GTK_WINDOW(win), host_parent());

    GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_margin_top(outer, 18);
    gtk_widget_set_margin_bottom(outer, 14);
    gtk_widget_set_margin_start(outer, 18);
    gtk_widget_set_margin_end(outer, 18);
    GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
    GtkWidget *icon;
    GdkTexture *own = rgba_texture(a->icon, a->icon_width, a->icon_height);
    if (own) {
        icon = gtk_image_new_from_paintable(GDK_PAINTABLE(own));
        g_object_unref(own);
    } else {
        const char *name = a->kind == MACHINE_ALERT_STOP      ? "dialog-error"
                           : a->kind == MACHINE_ALERT_CAUTION ? "dialog-warning"
                                                              : "dialog-information";
        icon = gtk_image_new_from_icon_name(name);
    }
    gtk_image_set_pixel_size(GTK_IMAGE(icon), 32);
    gtk_widget_set_valign(icon, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(top), icon);

    char *text = utf8_of(a->message);
    char *detail = strstr(text, "\n\n"); /* the first paragraph is the message */
    if (detail) {
        *detail = 0;
        detail += 2;
    }
    GtkWidget *texts = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    GtkWidget *msg = gtk_label_new(NULL);
    char *escaped = g_markup_escape_text(text, -1), *bold = g_strdup_printf("<b>%s</b>", escaped);
    gtk_label_set_markup(GTK_LABEL(msg), bold);
    g_free(bold);
    g_free(escaped);
    gtk_label_set_wrap(GTK_LABEL(msg), true);
    gtk_label_set_max_width_chars(GTK_LABEL(msg), 50);
    gtk_label_set_xalign(GTK_LABEL(msg), 0);
    gtk_box_append(GTK_BOX(texts), msg);
    if (detail && *detail) {
        GtkWidget *more = gtk_label_new(detail);
        gtk_label_set_wrap(GTK_LABEL(more), true);
        gtk_label_set_max_width_chars(GTK_LABEL(more), 50);
        gtk_label_set_xalign(GTK_LABEL(more), 0);
        gtk_box_append(GTK_BOX(texts), more);
    }
    g_free(text);
    gtk_box_append(GTK_BOX(top), texts);
    gtk_box_append(GTK_BOX(outer), top);

    GdkTexture *picture = rgba_texture(a->picture, a->picture_width, a->picture_height);
    if (picture) {
        GtkWidget *p = gtk_picture_new_for_paintable(GDK_PAINTABLE(picture));
        gtk_picture_set_can_shrink(GTK_PICTURE(p), false);
        gtk_box_append(GTK_BOX(outer), p);
        g_object_unref(picture);
    }

    /* The Mac's order: the alert gives the default first, then right to
     * left; shown left to right, the default last. */
    int n = a->nbuttons > 8 ? 8 : a->nbuttons, k = 0;
    const machine_alert_button *order[8];
    for (int i = 0; i < n; i++)
        if (a->buttons[i].is_default)
            order[k++] = &a->buttons[i];
    for (int i = 0; i < n; i++)
        if (!a->buttons[i].is_default)
            order[k++] = &a->buttons[i];
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_halign(row, GTK_ALIGN_END);
    for (int i = 0; i < n || (n == 0 && i == 0); i++) {
        const machine_alert_button *b = n ? order[n - 1 - i] : NULL;
        char *title = b ? utf8_of(b->title) : g_strdup("OK");
        GtkWidget *button = gtk_button_new_with_label(title);
        g_free(title);
        gtk_widget_set_size_request(button, 72, -1);
        v->buttons[i] = button;
        v->items[i] = b ? b->item : 0;
        v->keys[i] = b ? b->key : 0;
        v->key_command[i] = b && b->key_command;
        if (!b || b->is_default) {
            v->def = i;
            gtk_widget_add_css_class(button, "suggested-action");
        }
        if (b && b->is_cancel)
            v->cancel = i;
        g_signal_connect(button, "clicked", G_CALLBACK(alert_clicked), v);
        gtk_box_append(GTK_BOX(row), button);
        v->n = i + 1;
    }
    /* A plain alert's Cancel is pressed by Escape too, as on a Mac. */
    if (v->cancel < 0 && !v->from_dialog)
        for (int i = 0; i < v->n; i++) {
            const char *label = gtk_button_get_label(GTK_BUTTON(v->buttons[i]));
            if (label && !strcmp(label, "Cancel"))
                v->cancel = i;
        }
    gtk_box_append(GTK_BOX(outer), row);
    gtk_window_set_child(GTK_WINDOW(win), outer);

    GtkEventController *keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect(keys, "key-pressed", G_CALLBACK(alert_key), v);
    gtk_widget_add_controller(win, keys);
    g_signal_connect(win, "close-request", G_CALLBACK(alert_close), v);
    gtk_window_present(GTK_WINDOW(win));
    return G_SOURCE_REMOVE;
}

static int alert_handler(const machine_alert *alert, void *ctx)
{
    (void)ctx;
    host_request r = {.alert = alert};
    request_wait(&r, show_alert);
    return r.item;
}

static gboolean file_idle(gpointer data)
{
    (void)data;
    machine_file_idle();
    return G_SOURCE_CONTINUE;
}

static void file_chosen(GObject *source, GAsyncResult *result, gpointer data)
{
    host_request *r = data;
    GtkFileDialog *d = GTK_FILE_DIALOG(source);
    GFile *f = r->file->save      ? gtk_file_dialog_save_finish(d, result, NULL)
               : r->file->folders ? gtk_file_dialog_select_folder_finish(d, result, NULL)
                                  : gtk_file_dialog_open_finish(d, result, NULL);
    if (f) {
        r->path = g_file_get_path(f);
        g_object_unref(f);
    }
    g_source_remove(r->idle);
    g_object_unref(d);
    request_done(r);
}

/* ---- Standard File with the program's types and items ----
 *
 * GtkFileDialog filters only by name and MIME type, which a classic file's
 * type (in its sidecar) is not, and has no room for the program's own
 * items.  An open dialog, or any with the program's items, is GTK's file
 * chooser in a dialog of its own (deprecated in GTK 4.10 for GtkFileDialog,
 * but still GTK's own chooser): it shows only files of the types asked
 * for that the program's file filter keeps (as macOS's panel's
 * ClassicTypeFilter), by a filter of their names made again for each
 * folder it shows (folders are always shown); the program's items are laid
 * out under it as in its own dialog, their clicks going to its dialog hook
 * (machine_file_item_hit), which decides their states; the program's disks
 * (its mounted volumes) are among the chooser's places, as Standard File's
 * Desktop showed them. */

G_GNUC_BEGIN_IGNORE_DEPRECATIONS

typedef struct {
    host_request *request;
    GtkWidget *dialog;
    GtkFileFilter *filter;
    GFile *folder; /* what the filter was made for */
    guint poll;
    bool refreshing;
    int nitems;
    int16_t ids[16];
    GtkWidget *widgets[16];
    int kinds[16];
} chooser;

/* Whether the chooser shows a file: of a type asked for, and not hidden by
 * the program's filter. */
static bool chooser_shows(const machine_file_request *rq, const char *path)
{
    if (rq->ntypes > 0) {
        uint32_t t = machine_file_type(path);
        bool found = false;
        for (int i = 0; i < rq->ntypes && i < 16; i++)
            found = found || rq->types[i] == t;
        if (!found)
            return false;
    }
    return !machine_file_filtered(path);
}

/* A name as a pattern matching only itself. */
static void add_name(GtkFileFilter *f, const char *name)
{
    GString *p = g_string_new(NULL);
    for (const char *c = name; *c; c++)
        if (strchr("*?[\\", *c))
            g_string_append_printf(p, "[%c]", *c);
        else
            g_string_append_c(p, *c);
    gtk_file_filter_add_pattern(f, p->str);
    g_string_free(p, true);
}

/* The filter for the folder the chooser shows now. */
static void chooser_refilter(chooser *c)
{
    GFile *folder = gtk_file_chooser_get_current_folder(GTK_FILE_CHOOSER(c->dialog));
    if (!folder || (c->folder && g_file_equal(folder, c->folder))) {
        if (folder)
            g_object_unref(folder);
        return;
    }
    if (c->folder)
        g_object_unref(c->folder);
    c->folder = folder;
    const machine_file_request *rq = c->request->file;
    GtkFileFilter *f = gtk_file_filter_new();
    gtk_file_filter_set_name(f, rq->ntypes ? "Files of the kinds it opens" : "Files it opens");
    gtk_file_filter_add_pattern(f, "/"); /* (no name matches: none found yet) */
    GFileEnumerator *e = g_file_enumerate_children(folder, G_FILE_ATTRIBUTE_STANDARD_NAME "," G_FILE_ATTRIBUTE_STANDARD_TYPE,
                                                   G_FILE_QUERY_INFO_NONE, NULL, NULL);
    GFileInfo *info;
    while (e && (info = g_file_enumerator_next_file(e, NULL, NULL))) {
        const char *name = g_file_info_get_name(info);
        if (g_file_info_get_file_type(info) != G_FILE_TYPE_DIRECTORY && strncmp(name, "._", 2)) {
            GFile *child = g_file_get_child(folder, name);
            char *path = g_file_get_path(child);
            if (path && chooser_shows(rq, path))
                add_name(f, name);
            g_free(path);
            g_object_unref(child);
        }
        g_object_unref(info);
    }
    if (e)
        g_object_unref(e);
    GtkFileFilter *was = c->filter;
    c->filter = f;
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(c->dialog), f);
    gtk_file_chooser_set_filter(GTK_FILE_CHOOSER(c->dialog), f);
    if (was)
        gtk_file_chooser_remove_filter(GTK_FILE_CHOOSER(c->dialog), was);
    g_object_unref(f);
}

static gboolean chooser_tick(gpointer data)
{
    chooser *c = data;
    if (!c->request->file->save && !c->request->file->folders)
        chooser_refilter(c);
    return G_SOURCE_CONTINUE;
}

static void chooser_refresh(chooser *c);

/* The program's answer to an item's click: its states, and Open (Save) or
 * Cancel if it asked for them. */
static void chooser_after(chooser *c, int result)
{
    chooser_refresh(c);
    if (result == 1)
        gtk_dialog_response(GTK_DIALOG(c->dialog), GTK_RESPONSE_ACCEPT);
    else if (result == 2)
        gtk_dialog_response(GTK_DIALOG(c->dialog), GTK_RESPONSE_CANCEL);
}

static int16_t item_of(chooser *c, GtkWidget *w)
{
    for (int i = 0; i < c->nitems; i++)
        if (c->widgets[i] == w)
            return c->ids[i];
    return 0;
}

static void item_clicked(GtkWidget *w, gpointer data)
{
    chooser *c = data;
    if (c->refreshing)
        return;
    /* A radio button's click is the one that went on (its group's other
     * goes off too). */
    if (GTK_IS_CHECK_BUTTON(w) && g_object_get_data(G_OBJECT(w), "bb-radio") &&
        !gtk_check_button_get_active(GTK_CHECK_BUTTON(w)))
        return;
    chooser_after(c, machine_file_item_hit(item_of(c, w), NULL));
}

static void item_edited(GtkEntry *e, gpointer data)
{
    chooser *c = data;
    char *text = g_strdup(gtk_editable_get_text(GTK_EDITABLE(e)));
    chooser_after(c, machine_file_item_hit(item_of(c, GTK_WIDGET(e)), text));
    g_free(text);
}

static void item_chosen(GObject *o, GParamSpec *spec, gpointer data)
{
    (void)spec;
    chooser *c = data;
    if (c->refreshing)
        return;
    guint k = gtk_drop_down_get_selected(GTK_DROP_DOWN(o));
    chooser_after(c, machine_file_item_choose(item_of(c, GTK_WIDGET(o)), (int)k + 1));
}

/* A plain ICON (no mask): black and white, its inside found by filling the
 * clear pixels reachable from the edge, which stay clear. */
static GdkTexture *icon_texture(const uint8_t *icon)
{
    bool on[32 * 32], outside[32 * 32] = {0};
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 32; x++)
            on[y * 32 + x] = icon[y * 4 + x / 8] & (0x80 >> (x % 8));
    int stack[4096], n = 0;
    for (int i = 0; i < 32; i++) {
        stack[n++] = i;
        stack[n++] = 31 * 32 + i;
        stack[n++] = i * 32;
        stack[n++] = i * 32 + 31;
    }
    while (n > 0) {
        int p = stack[--n];
        if (on[p] || outside[p])
            continue;
        outside[p] = true;
        int x = p % 32, y = p / 32;
        if (x > 0 && n < 4096)
            stack[n++] = p - 1;
        if (x < 31 && n < 4096)
            stack[n++] = p + 1;
        if (y > 0 && n < 4096)
            stack[n++] = p - 32;
        if (y < 31 && n < 4096)
            stack[n++] = p + 32;
    }
    uint8_t rgba[32 * 32 * 4] = {0};
    for (int i = 0; i < 32 * 32; i++)
        if (!outside[i]) {
            uint8_t v = on[i] ? 0 : 255;
            rgba[i * 4] = rgba[i * 4 + 1] = rgba[i * 4 + 2] = v;
            rgba[i * 4 + 3] = 255;
        }
    return rgba_texture(rgba, 32, 32);
}

/* The program's items laid out as in its own dialog, under the chooser. */
static GtkWidget *chooser_items(chooser *c, const machine_file_request *rq)
{
    int left = INT_MAX, top = INT_MAX;
    for (int i = 0; i < rq->nitems && i < 16; i++)
        if (rq->items[i].visible) {
            left = MIN(left, rq->items[i].rect.left);
            top = MIN(top, rq->items[i].rect.top);
        }
    if (left == INT_MAX)
        return NULL;
    GtkWidget *fixed = gtk_fixed_new();
    gtk_widget_set_margin_start(fixed, 8);
    gtk_widget_set_margin_top(fixed, 8);
    gtk_widget_set_margin_bottom(fixed, 8);
    GtkCheckButton *group = NULL;
    /* Icons first, so the buttons over them get the clicks. */
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < rq->nitems && i < 16; i++) {
            const machine_file_item *it = &rq->items[i];
            if ((it->kind == MACHINE_ITEM_ICON) != (pass == 0))
                continue;
            GtkWidget *w = NULL;
            switch (it->kind) {
            case MACHINE_ITEM_CHECKBOX:
            case MACHINE_ITEM_RADIO:
                w = gtk_check_button_new_with_label(it->title);
                if (it->kind == MACHINE_ITEM_RADIO) {
                    g_object_set_data(G_OBJECT(w), "bb-radio", GINT_TO_POINTER(1));
                    if (group)
                        gtk_check_button_set_group(GTK_CHECK_BUTTON(w), group);
                    else
                        group = GTK_CHECK_BUTTON(w);
                }
                g_signal_connect(w, "toggled", G_CALLBACK(item_clicked), c);
                break;
            case MACHINE_ITEM_BUTTON:
                w = gtk_button_new_with_label(it->title);
                g_signal_connect(w, "clicked", G_CALLBACK(item_clicked), c);
                break;
            case MACHINE_ITEM_EDIT:
                w = gtk_entry_new();
                gtk_editable_set_text(GTK_EDITABLE(w), it->title);
                g_signal_connect(w, "activate", G_CALLBACK(item_edited), c);
                break;
            case MACHINE_ITEM_POPUP: {
                char **lines = g_strsplit(it->choices, "\n", -1);
                GtkWidget *menu = gtk_drop_down_new_from_strings((const char *const *)lines);
                g_strfreev(lines);
                g_signal_connect(menu, "notify::selected", G_CALLBACK(item_chosen), c);
                if (it->title[0]) {
                    w = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
                    gtk_box_append(GTK_BOX(w), gtk_label_new(it->title));
                    gtk_box_append(GTK_BOX(w), menu);
                    c->ids[c->nitems] = it->item;
                    c->widgets[c->nitems] = menu;
                    c->kinds[c->nitems++] = it->kind;
                    gtk_fixed_put(GTK_FIXED(fixed), w, it->rect.left - left, it->rect.top - top);
                    continue;
                }
                w = menu;
                break;
            }
            case MACHINE_ITEM_ICON: {
                GdkTexture *t = it->has_icon ? icon_texture(it->icon) : NULL;
                w = t ? gtk_image_new_from_paintable(GDK_PAINTABLE(t)) : gtk_image_new();
                gtk_image_set_pixel_size(GTK_IMAGE(w), 32);
                if (t)
                    g_object_unref(t);
                break;
            }
            case MACHINE_ITEM_IMAGE:
                w = gtk_picture_new();
                gtk_picture_set_can_shrink(GTK_PICTURE(w), false);
                break;
            default:
                w = gtk_label_new(it->title);
                gtk_label_set_wrap(GTK_LABEL(w), true);
                gtk_label_set_xalign(GTK_LABEL(w), 0);
                break;
            }
            int width = it->rect.right - it->rect.left;
            if (width > 0 && it->kind != MACHINE_ITEM_ICON && it->kind != MACHINE_ITEM_IMAGE)
                gtk_widget_set_size_request(w, width, -1);
            c->ids[c->nitems] = it->item;
            c->widgets[c->nitems] = w;
            c->kinds[c->nitems++] = it->kind;
            gtk_fixed_put(GTK_FIXED(fixed), w, it->rect.left - left, it->rect.top - top);
        }
    return fixed;
}

/* The states the program's hook left its items in. */
static void chooser_refresh(chooser *c)
{
    machine_file_item items[16];
    int n = machine_file_items(items, 16);
    c->refreshing = true;
    for (int i = 0; i < n; i++)
        for (int k = 0; k < c->nitems; k++) {
            if (c->ids[k] != items[i].item)
                continue;
            GtkWidget *w = c->widgets[k];
            const machine_file_item *it = &items[i];
            GtkWidget *shown = c->kinds[k] == MACHINE_ITEM_POPUP && gtk_widget_get_parent(w) &&
                                       GTK_IS_BOX(gtk_widget_get_parent(w))
                                   ? gtk_widget_get_parent(w)
                                   : w;
            gtk_widget_set_visible(shown, it->visible);
            gtk_widget_set_sensitive(w, it->enabled);
            switch (c->kinds[k]) {
            case MACHINE_ITEM_CHECKBOX:
            case MACHINE_ITEM_RADIO:
                gtk_check_button_set_active(GTK_CHECK_BUTTON(w), it->value != 0);
                if (g_strcmp0(gtk_check_button_get_label(GTK_CHECK_BUTTON(w)), it->title))
                    gtk_check_button_set_label(GTK_CHECK_BUTTON(w), it->title);
                break;
            case MACHINE_ITEM_BUTTON:
                if (g_strcmp0(gtk_button_get_label(GTK_BUTTON(w)), it->title))
                    gtk_button_set_label(GTK_BUTTON(w), it->title);
                break;
            case MACHINE_ITEM_POPUP:
                if (it->value >= 1)
                    gtk_drop_down_set_selected(GTK_DROP_DOWN(w), (guint)(it->value - 1));
                break;
            case MACHINE_ITEM_TEXT:
                gtk_label_set_text(GTK_LABEL(w), it->title);
                break;
            case MACHINE_ITEM_IMAGE: {
                GdkTexture *t = rgba_texture(it->image, it->image_width, it->image_height);
                gtk_picture_set_paintable(GTK_PICTURE(w), t ? GDK_PAINTABLE(t) : NULL);
                if (t)
                    g_object_unref(t);
                break;
            }
            default:
                break;
            }
        }
    c->refreshing = false;
}

static void chooser_answered(GtkDialog *dialog, int response, gpointer data)
{
    chooser *c = data;
    host_request *r = c->request;
    if (response == GTK_RESPONSE_ACCEPT) {
        GFile *f = gtk_file_chooser_get_file(GTK_FILE_CHOOSER(dialog));
        if (f) {
            r->path = g_file_get_path(f);
            g_object_unref(f);
        }
    }
    g_source_remove(c->poll);
    g_source_remove(r->idle);
    if (c->folder)
        g_object_unref(c->folder);
    gtk_window_destroy(GTK_WINDOW(dialog));
    g_free(c);
    request_done(r);
}

static void show_chooser(host_request *r)
{
    const machine_file_request *rq = r->file;
    chooser *c = g_new0(chooser, 1);
    c->request = r;
    GtkFileChooserAction action = rq->save      ? GTK_FILE_CHOOSER_ACTION_SAVE
                                  : rq->folders ? GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER
                                                : GTK_FILE_CHOOSER_ACTION_OPEN;
    const char *title = rq->prompt[0] ? rq->prompt : rq->save ? "Save" : "Open";
    c->dialog = gtk_file_chooser_dialog_new(title, host_parent(), action, "_Cancel", GTK_RESPONSE_CANCEL,
                                            rq->save ? "_Save" : rq->folders ? "_Choose" : "_Open",
                                            GTK_RESPONSE_ACCEPT, NULL);
    gtk_window_set_modal(GTK_WINDOW(c->dialog), true);
    gtk_dialog_set_default_response(GTK_DIALOG(c->dialog), GTK_RESPONSE_ACCEPT);
    GtkFileChooser *fc = GTK_FILE_CHOOSER(c->dialog);
    if (rq->directory[0]) {
        GFile *dir = g_file_new_for_path(rq->directory);
        gtk_file_chooser_set_current_folder(fc, dir, NULL);
        g_object_unref(dir);
    }
    if (rq->save && rq->default_name[0])
        gtk_file_chooser_set_current_name(fc, rq->default_name);
    /* The program's disks among the places. */
    for (int i = 0; i < machine_volume_count(); i++) {
        char name[256], root[1024];
        if (!machine_volume_info(i, name, sizeof name, root, sizeof root) || !root[0])
            continue;
        GFile *dir = g_file_new_for_path(root);
        gtk_file_chooser_add_shortcut_folder(fc, dir, NULL);
        g_object_unref(dir);
    }
    if (!rq->save && !rq->folders)
        chooser_refilter(c);
    GtkWidget *items = chooser_items(c, rq);
    if (items) {
        gtk_box_append(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(c->dialog))), items);
        chooser_refresh(c);
    }
    g_signal_connect(c->dialog, "response", G_CALLBACK(chooser_answered), c);
    /* The application's hook gets null events meanwhile; the filter
     * follows the folder shown. */
    r->idle = g_timeout_add(500, file_idle, NULL);
    c->poll = g_timeout_add(150, chooser_tick, c);
    gtk_window_present(GTK_WINDOW(c->dialog));
}

G_GNUC_END_IGNORE_DEPRECATIONS

/* ---- Opens through the desktop's file chooser portal ----
 *
 * A plain open (none of the program's items, no file filter of its own)
 * is GtkFileDialog, which where the desktop has a file chooser portal
 * (org.freedesktop.portal.FileChooser: GNOME's, KDE's, GTK's) is the
 * desktop's own chooser, outside the process.  The portal filters only by
 * name patterns and MIME types, so the types asked for become those: the
 * extensions that give a file each type (machine_file_type_extensions)
 * and, but for text, their MIME types, which shared-mime-info also knows
 * extensionless files by from their contents; the MIME types of the
 * classic archives and disk images (bluebox.xml's and freedesktop.org's);
 * and the names of the files of those types (their ._ sidecars say so) in
 * the folder it starts in, the folders in that and the program's disks.
 * "All Files" is the other filter.  The file chosen is checked as the
 * filtered chooser would have (chooser_shows); one of another type gets an
 * alert, and Choose Another shows the portal again in its folder.
 *
 * A portal's chooser can't be given places, so the program's disks are
 * not in its sidebar: it starts in the folder the program was last in,
 * else in its default directory (its own folder, as Standard File did).
 * The filtered chooser (above) is kept when one of its disks is in a
 * hidden folder, where the user could hardly find it (an AppleShare
 * volume's cache), when no portal answers on the session bus (GtkFileDialog
 * would be GTK's own chooser, with only that filter), and with
 * GDK_DEBUG=no-portals. */

/* Whether the session bus has a file chooser portal (asked once). */
static bool portal_available(void)
{
    static int known = -1;
    if (known >= 0)
        return known;
    known = 0;
    const char *debug = getenv("GDK_DEBUG");
    if (debug && strstr(debug, "no-portals"))
        return false;
    GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
    if (!bus)
        return false;
    GVariant *v = g_dbus_connection_call_sync(
        bus, "org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop", "org.freedesktop.DBus.Properties",
        "Get", g_variant_new("(ss)", "org.freedesktop.portal.FileChooser", "version"), G_VARIANT_TYPE("(v)"),
        G_DBUS_CALL_FLAGS_NONE, 3000, NULL, NULL);
    if (v) {
        known = 1;
        g_variant_unref(v);
    }
    g_object_unref(bus);
    if (getenv("BLUEBOX_DEBUG_HOST"))
        fprintf(stderr, "gtkhost: file chooser portal %s\n", known ? "found" : "not found");
    return known;
}

/* Whether a folder is inside a hidden one (a name starting with a dot). */
static bool in_hidden_folder(const char *path)
{
    for (const char *p = strchr(path, '/'); p; p = strchr(p + 1, '/'))
        if (p[1] == '.' && p[2] && p[2] != '/' && !(p[2] == '.' && (!p[3] || p[3] == '/')))
            return true;
    return false;
}

/* Whether a plain open can be the portal's. */
static bool portal_open_wanted(const machine_file_request *rq)
{
    if (rq->save || rq->folders || rq->nitems > 0 || machine_file_has_filter())
        return false;
    /* The program's disks (but its main one, Blue Box's own folder, where
     * the portal starts when nothing else is asked) somewhere to be found. */
    for (int i = 1; i < machine_volume_count(); i++) {
        char name[256], root[1024];
        if (machine_volume_info(i, name, sizeof name, root, sizeof root) && root[0] && in_hidden_folder(root))
            return false;
    }
    return portal_available();
}

/* The MIME types classic files of a type have by their contents where no
 * extension names them: archives and disk images, as shared-mime-info
 * (with bluebox.xml) knows them. */
static const struct {
    const char *type, *mime;
} classic_mime[] = {
    { "SIT!", "application/x-stuffit" },
    { "SITD", "application/x-stuffit" },
    { "SIT5", "application/x-stuffit" },
    { "PACT", "application/x-compactpro" },
    { "dImg", "application/x-dc42-floppy-image" },
    { "BINA", "application/x-macbinary" },
};

typedef struct {
    GtkFileFilter *filter;
    const machine_file_request *rq;
    GHashTable *names;
    int budget; /* files still to be looked at */
} portal_names;

/* The names of the files of the types asked for in a folder, and in the
 * folders in it to a depth. */
static void portal_add_names(portal_names *pn, const char *folder, int depth)
{
    GFile *dir = g_file_new_for_path(folder);
    GFileEnumerator *e = g_file_enumerate_children(dir, G_FILE_ATTRIBUTE_STANDARD_NAME "," G_FILE_ATTRIBUTE_STANDARD_TYPE,
                                                   G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, NULL);
    GFileInfo *info;
    while (e && pn->budget > 0 && (info = g_file_enumerator_next_file(e, NULL, NULL))) {
        const char *name = g_file_info_get_name(info);
        char *path = g_build_filename(folder, name, NULL);
        pn->budget--;
        if (name[0] == '.') {
            /* sidecars and hidden files */
        } else if (g_file_info_get_file_type(info) == G_FILE_TYPE_DIRECTORY) {
            if (depth > 0)
                portal_add_names(pn, path, depth - 1);
        } else if (!g_hash_table_contains(pn->names, name) && chooser_shows(pn->rq, path)) {
            g_hash_table_add(pn->names, g_strdup(name));
            add_name(pn->filter, name);
        }
        g_free(path);
        g_object_unref(info);
    }
    if (e)
        g_object_unref(e);
    g_object_unref(dir);
}

static uint32_t fourcc_of(const char *t)
{
    return (uint32_t)(uint8_t)t[0] << 24 | (uint32_t)(uint8_t)t[1] << 16 | (uint32_t)(uint8_t)t[2] << 8 |
           (uint8_t)t[3];
}

/* The filter for the types asked for (above). */
static GtkFileFilter *portal_filter(const machine_file_request *rq, const char *start)
{
    GtkFileFilter *f = gtk_file_filter_new();
    gtk_file_filter_set_name(f, "Documents It Opens");
    for (int i = 0; i < rq->ntypes && i < 16; i++) {
        const char *exts[32];
        int n = machine_file_type_extensions(rq->types[i], exts, 32);
        for (int k = 0; k < n; k++) {
            gtk_file_filter_add_suffix(f, exts[k]);
            char *name = g_strdup_printf("file.%s", exts[k]);
            char *type = g_content_type_guess(name, NULL, 0, NULL);
            char *mime = type && !g_content_type_is_unknown(type) ? g_content_type_get_mime_type(type) : NULL;
            /* Not text/plain and its kinds: every text file on the host
             * is one, and only some have a type. */
            if (mime && strncmp(mime, "text/", 5))
                gtk_file_filter_add_mime_type(f, mime);
            g_free(mime);
            g_free(type);
            g_free(name);
        }
        for (size_t k = 0; k < G_N_ELEMENTS(classic_mime); k++)
            if (fourcc_of(classic_mime[k].type) == rq->types[i])
                gtk_file_filter_add_mime_type(f, classic_mime[k].mime);
    }
    portal_names pn = {f, rq, g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL), 4000};
    if (start)
        portal_add_names(&pn, start, 1);
    for (int i = 0; i < machine_volume_count(); i++) {
        char name[256], root[1024];
        if (machine_volume_info(i, name, sizeof name, root, sizeof root) && root[0] && g_strcmp0(root, start))
            portal_add_names(&pn, root, i == 0 ? 0 : 1);
    }
    g_hash_table_unref(pn.names);
    return f;
}

static void show_portal_open(host_request *r, const char *folder);

/* The refusal's answer: Choose Another (1) shows the portal again. */
static void portal_refusal_answered(host_request *a)
{
    host_request *r = a->data;
    char *folder = g_path_get_dirname(r->path);
    g_clear_pointer(&r->path, g_free);
    if (a->item == 1) {
        show_portal_open(r, folder);
    } else {
        g_source_remove(r->idle);
        request_done(r);
    }
    g_free(folder);
    g_free((void *)a->alert);
    g_free(a);
}

/* A file the program wouldn't take: said so. */
static void portal_refuse(host_request *r)
{
    machine_alert *a = g_new0(machine_alert, 1);
    a->kind = MACHINE_ALERT_CAUTION;
    char *base = g_path_get_basename(r->path);
    char *text = g_strdup_printf("\xE2\x80\x9C%s\xE2\x80\x9D is not a kind of document this program opens.\r\r"
                                 "Choose another, or Cancel.",
                                 base);
    size_t n = utf8_to_macroman(text, (uint8_t *)a->message, sizeof a->message - 1);
    a->message[n] = 0;
    g_free(text);
    g_free(base);
    a->nbuttons = 2;
    a->buttons[0] = (machine_alert_button){.item = 1, .title = "Choose Another", .is_default = true};
    a->buttons[1] = (machine_alert_button){.item = 2, .title = "Cancel", .is_cancel = true};
    a->default_item = 1;
    host_request *ar = g_new0(host_request, 1);
    ar->alert = a;
    ar->answered = portal_refusal_answered;
    ar->data = r;
    show_alert(ar);
}

static void portal_opened(GObject *source, GAsyncResult *result, gpointer data)
{
    host_request *r = data;
    GtkFileDialog *d = GTK_FILE_DIALOG(source);
    GFile *f = gtk_file_dialog_open_finish(d, result, NULL);
    g_object_unref(d);
    if (f) {
        r->path = g_file_get_path(f);
        g_object_unref(f);
        if (r->path && !chooser_shows(r->file, r->path)) {
            if (getenv("BLUEBOX_DEBUG_HOST"))
                fprintf(stderr, "gtkhost: portal open refused %s\n", r->path);
            portal_refuse(r);
            return;
        }
    }
    g_source_remove(r->idle);
    request_done(r);
}

static void show_portal_open(host_request *r, const char *folder)
{
    const machine_file_request *rq = r->file;
    char start[1024] = "";
    if (folder)
        snprintf(start, sizeof start, "%s", folder);
    else if (rq->directory[0])
        snprintf(start, sizeof start, "%s", rq->directory);
    else if (!machine_default_folder(start, sizeof start))
        start[0] = 0;
    GtkFileDialog *d = gtk_file_dialog_new();
    gtk_file_dialog_set_modal(d, true);
    gtk_file_dialog_set_title(d, rq->prompt[0] ? rq->prompt : "Open");
    gtk_file_dialog_set_accept_label(d, "Open");
    if (start[0]) {
        GFile *dir = g_file_new_for_path(start);
        gtk_file_dialog_set_initial_folder(d, dir);
        g_object_unref(dir);
    }
    if (rq->ntypes > 0) {
        GListStore *filters = g_list_store_new(GTK_TYPE_FILE_FILTER);
        GtkFileFilter *kinds = portal_filter(rq, start[0] ? start : NULL);
        GtkFileFilter *all = gtk_file_filter_new();
        gtk_file_filter_set_name(all, "All Files");
        gtk_file_filter_add_pattern(all, "*");
        g_list_store_append(filters, kinds);
        g_list_store_append(filters, all);
        gtk_file_dialog_set_filters(d, G_LIST_MODEL(filters));
        gtk_file_dialog_set_default_filter(d, kinds);
        g_object_unref(kinds);
        g_object_unref(all);
        g_object_unref(filters);
    }
    if (getenv("BLUEBOX_DEBUG_HOST"))
        fprintf(stderr, "gtkhost: portal open in %s\n", start[0] ? start : "(its choice)");
    gtk_file_dialog_open(d, host_parent(), NULL, portal_opened, r);
}

static gboolean show_file(gpointer data)
{
    host_request *r = data;
    const machine_file_request *rq = r->file;
    if (getenv("BLUEBOX_DEBUG_HOST"))
        fprintf(stderr, "gtkhost: file request %s, %d types, %d items\n",
                rq->save ? "save" : rq->folders ? "folder" : "open", rq->ntypes, rq->nitems);
    /* A plain open: the portal's chooser, where there is one (above).
     * Another open, or any with the program's items: GTK's chooser,
     * filtered and with them.  Saving or choosing a folder without them:
     * GtkFileDialog (the desktop's own, through its portal where there is
     * one). */
    if (portal_open_wanted(rq)) {
        r->idle = g_timeout_add(500, file_idle, NULL);
        show_portal_open(r, NULL);
        return G_SOURCE_REMOVE;
    }
    if ((!rq->save && !rq->folders) || rq->nitems > 0) {
        show_chooser(r);
        return G_SOURCE_REMOVE;
    }
    GtkFileDialog *d = gtk_file_dialog_new();
    gtk_file_dialog_set_modal(d, true);
    gtk_file_dialog_set_title(d, rq->prompt[0] ? rq->prompt : rq->save ? "Save" : "Open");
    if (rq->directory[0]) {
        GFile *dir = g_file_new_for_path(rq->directory);
        gtk_file_dialog_set_initial_folder(d, dir);
        g_object_unref(dir);
    }
    GtkWindow *parent = host_parent();
    /* The application's hook gets null events meanwhile. */
    r->idle = g_timeout_add(500, file_idle, NULL);
    if (rq->save) {
        if (rq->default_name[0])
            gtk_file_dialog_set_initial_name(d, rq->default_name);
        gtk_file_dialog_save(d, parent, NULL, file_chosen, r);
    } else {
        gtk_file_dialog_select_folder(d, parent, NULL, file_chosen, r);
    }
    return G_SOURCE_REMOVE;
}

static bool file_handler(const machine_file_request *rq, char *path, size_t size, void *ctx)
{
    (void)ctx;
    host_request r = {.file = rq};
    request_wait(&r, show_file);
    bool ok = r.path && strlen(r.path) < size;
    if (ok)
        strcpy(path, r.path);
    g_free(r.path);
    return ok;
}

/* The session's page setup and print settings (the main loop's): Page
 * Setup's choice and the print dialog's last, each dialog starting from
 * them as macOS's start from the session's NSPrintInfo. */
static GtkPageSetup *session_setup;
static GtkPrintSettings *session_settings;

/* ---- The print panel ----
 *
 * A job the Chooser sent nowhere itself (no printer chosen there): GTK's
 * print dialog (GtkPrintOperation's, not GtkPrintDialog, which wants the
 * desktop portal), with CUPS's queues and Print to File, its pages played
 * back from the recordings the Swift side made of them, so GTK does what
 * its dialog offers (the pages chosen, copies, collating, reverse order,
 * pages a sheet, scale, PDF, PostScript or SVG for a file) as AppKit does
 * for macOS's panel.  The job dialog's Save as PDF: the PDF saved where
 * GTK's save dialog says.  Both asked for on the emulator's thread, which
 * waits as it does for an alert. */

static void pdf_saved(GObject *source, GAsyncResult *result, gpointer data)
{
    host_request *r = data;
    GtkFileDialog *d = GTK_FILE_DIALOG(source);
    GFile *to = gtk_file_dialog_save_finish(d, result, NULL);
    if (to) {
        GFile *from = g_file_new_for_path(r->pdf);
        GError *e = NULL;
        r->printed = g_file_copy(from, to, G_FILE_COPY_OVERWRITE, NULL, NULL, NULL, &e);
        if (e) {
            fprintf(stderr, "bluebox: the PDF was not saved: %s\n", e->message);
            g_error_free(e);
        }
        g_object_unref(from);
        g_object_unref(to);
    }
    g_object_unref(d);
    request_done(r);
}

static gboolean show_save_pdf(gpointer data)
{
    host_request *r = data;
    GtkFileDialog *d = gtk_file_dialog_new();
    gtk_file_dialog_set_modal(d, true);
    gtk_file_dialog_set_title(d, "Save as PDF");
    char *name = g_strconcat(r->pdf_title && *r->pdf_title ? r->pdf_title : "Untitled", ".pdf", NULL);
    gtk_file_dialog_set_initial_name(d, name);
    g_free(name);
    gtk_file_dialog_save(d, host_parent(), NULL, pdf_saved, r);
    return G_SOURCE_REMOVE;
}

bool gtkhost_print_pdf(const char *pdf, const char *title)
{
    host_request r = {.pdf = pdf, .pdf_title = title};
    request_wait(&r, show_save_pdf);
    return r.printed;
}

typedef struct {
    host_request r;
    void *const *pages;      /* cairo_surface_t *, recordings */
    int npages, copies;
    double width, height;    /* the sheet, in points */
} print_request;

static GtkPageSetup *page_for(const machine_page_setup *ps);

static void print_draw_page(GtkPrintOperation *op, GtkPrintContext *context, int n, gpointer data)
{
    (void)op;
    print_request *p = data;
    if (n < 0 || n >= p->npages)
        return;
    cairo_t *cr = gtk_print_context_get_cairo_context(context);
    cairo_set_source_surface(cr, (cairo_surface_t *)p->pages[n], 0, 0);
    cairo_paint(cr);
}

static void print_done(GtkPrintOperation *op, GtkPrintOperationResult result, gpointer data)
{
    print_request *p = data;
    if (result == GTK_PRINT_OPERATION_RESULT_ERROR) {
        GError *e = NULL;
        gtk_print_operation_get_error(op, &e);
        fprintf(stderr, "bluebox: not printed: %s\n", e ? e->message : "the print dialog failed");
        g_clear_error(&e);
    }
    p->r.printed = result == GTK_PRINT_OPERATION_RESULT_APPLY;
    if (p->r.printed) { /* the next print dialog starts from this one's choices */
        GtkPrintSettings *kept = gtk_print_settings_copy(gtk_print_operation_get_print_settings(op));
        gtk_print_settings_set_n_copies(kept, 1); /* copies are the job's, each time */
        g_clear_object(&session_settings);
        session_settings = kept;
    }
    g_object_unref(op);
    request_done(&p->r);
}

static gboolean show_print(gpointer data)
{
    print_request *p = data;
    GtkPrintOperation *op = gtk_print_operation_new();
    gtk_print_operation_set_job_name(op, p->r.pdf_title && *p->r.pdf_title ? p->r.pdf_title : "Blue Box");
    gtk_print_operation_set_n_pages(op, p->npages);
    /* The pages are laid out already, on the sheet Page Setup gave them:
     * that paper (GTK's own of that size, so the printer is asked for it by
     * name), the whole sheet theirs, in points. */
    machine_page_setup sheet = {.paper_width = p->width, .paper_height = p->height, .right = p->width,
                                .bottom = p->height, .landscape = p->width > p->height};
    GtkPageSetup *setup = page_for(&sheet);
    GtkPaperSize *paper = gtk_page_setup_get_paper_size(setup);
    double w = sheet.landscape ? p->height : p->width, h = sheet.landscape ? p->width : p->height;
    if (fabs(gtk_paper_size_get_width(paper, GTK_UNIT_POINTS) - w) >= 1
        || fabs(gtk_paper_size_get_height(paper, GTK_UNIT_POINTS) - h) >= 1) {
        GtkPaperSize *custom = gtk_paper_size_new_custom("bluebox-sheet", "Blue Box", w, h, GTK_UNIT_POINTS);
        gtk_page_setup_set_paper_size(setup, custom);
        gtk_paper_size_free(custom);
    }
    gtk_print_operation_set_default_page_setup(op, setup);
    g_object_unref(setup);
    gtk_print_operation_set_use_full_page(op, true);
    gtk_print_operation_set_unit(op, GTK_UNIT_POINTS);
    GtkPrintSettings *settings = session_settings ? gtk_print_settings_copy(session_settings) : gtk_print_settings_new();
    gtk_print_settings_set_n_copies(settings, p->copies > 1 ? p->copies : 1);
    gtk_print_settings_set_print_pages(settings, GTK_PRINT_PAGES_ALL);
    gtk_print_operation_set_print_settings(op, settings);
    g_object_unref(settings);
    gtk_print_operation_set_allow_async(op, true);
    g_signal_connect(op, "draw-page", G_CALLBACK(print_draw_page), p);
    g_signal_connect(op, "done", G_CALLBACK(print_done), p);
    /* Asynchronous, with a dialog: always in progress here, done comes when
     * the dialog is cancelled or the pages are sent. */
    gtk_print_operation_run(op, GTK_PRINT_OPERATION_ACTION_PRINT_DIALOG, host_parent(), NULL);
    return G_SOURCE_REMOVE;
}

bool gtkhost_print_pages(void *const *pages, int npages, double width, double height, const char *title, int copies)
{
    print_request p = {.r = {.pdf_title = title}, .pages = pages, .npages = npages, .copies = copies,
                       .width = width, .height = height};
    request_wait(&p.r, show_print);
    return p.r.printed;
}

/* ---- Page Setup ----
 *
 * GTK's page setup dialog standing for the macOS host's page layout panel:
 * the paper (a printer's own sizes when one is chosen in it), the
 * orientation and the scale's absence alike.  Its choice is the session's
 * (the main loop's alone), which the print dialog starts from, as
 * NSPageLayout's is NSPrintInfo's. */

static GtkPageSetup *session_page(void)
{
    if (!session_setup)
        session_setup = gtk_page_setup_new(); /* the locale's paper (LC_PAPER) */
    return session_setup;
}

/* A page setup in points, as print.c takes it: the paper as oriented, the
 * imageable rectangle within it from the top left. */
static void page_of(GtkPageSetup *s, machine_page_setup *ps)
{
    ps->paper_width = gtk_page_setup_get_paper_width(s, GTK_UNIT_POINTS);
    ps->paper_height = gtk_page_setup_get_paper_height(s, GTK_UNIT_POINTS);
    ps->left = gtk_page_setup_get_left_margin(s, GTK_UNIT_POINTS);
    ps->top = gtk_page_setup_get_top_margin(s, GTK_UNIT_POINTS);
    ps->right = ps->paper_width - gtk_page_setup_get_right_margin(s, GTK_UNIT_POINTS);
    ps->bottom = ps->paper_height - gtk_page_setup_get_bottom_margin(s, GTK_UNIT_POINTS);
    GtkPageOrientation o = gtk_page_setup_get_orientation(s);
    ps->landscape = o == GTK_PAGE_ORIENTATION_LANDSCAPE || o == GTK_PAGE_ORIENTATION_REVERSE_LANDSCAPE;
}

void gtkhost_page_defaults(machine_page_setup *ps)
{
    setlocale(LC_PAPER, ""); /* as gtk_init sets it, should this come first */
    GtkPageSetup *s = gtk_page_setup_new();
    page_of(s, ps);
    g_object_unref(s);
}

/* The session's page, with the record's paper and orientation when GTK
 * knows that paper (within a point). */
static GtkPageSetup *page_for(const machine_page_setup *ps)
{
    GtkPageSetup *s = gtk_page_setup_copy(session_page());
    double w = ps->paper_width < ps->paper_height ? ps->paper_width : ps->paper_height;
    double h = ps->paper_width < ps->paper_height ? ps->paper_height : ps->paper_width;
    GtkPaperSize *cur = gtk_page_setup_get_paper_size(s);
    bool same = fabs(gtk_paper_size_get_width(cur, GTK_UNIT_POINTS) - w) < 1
        && fabs(gtk_paper_size_get_height(cur, GTK_UNIT_POINTS) - h) < 1;
    if (!same) {
        GList *sizes = gtk_paper_size_get_paper_sizes(false);
        for (GList *l = sizes; l; l = l->next) {
            GtkPaperSize *p = l->data;
            if (fabs(gtk_paper_size_get_width(p, GTK_UNIT_POINTS) - w) < 1
                && fabs(gtk_paper_size_get_height(p, GTK_UNIT_POINTS) - h) < 1) {
                gtk_page_setup_set_paper_size_and_default_margins(s, p);
                break;
            }
        }
        g_list_free_full(sizes, (GDestroyNotify)gtk_paper_size_free);
    }
    gtk_page_setup_set_orientation(s, ps->landscape ? GTK_PAGE_ORIENTATION_LANDSCAPE : GTK_PAGE_ORIENTATION_PORTRAIT);
    return s;
}

typedef struct {
    host_request r;
    machine_page_setup *ps;
    bool ok;
} page_request;

static void page_answered(GtkWidget *dialog, int response, gpointer data)
{
    page_request *p = data;
    if (response == GTK_RESPONSE_OK) {
        GtkPageSetup *s = gtk_page_setup_unix_dialog_get_page_setup(GTK_PAGE_SETUP_UNIX_DIALOG(dialog));
        GtkPageSetup *kept = gtk_page_setup_copy(s);
        g_clear_object(&session_setup);
        session_setup = kept;
        page_of(session_setup, p->ps);
        p->ok = true;
    }
    gtk_window_destroy(GTK_WINDOW(dialog));
    request_done(&p->r);
}

/* The dialog's check buttons, depth first (its orientation radios are its
 * only ones). */
static int check_buttons(GtkWidget *w, GtkCheckButton **out, int n, int max)
{
    for (GtkWidget *c = gtk_widget_get_first_child(w); c; c = gtk_widget_get_next_sibling(c)) {
        if (GTK_IS_CHECK_BUTTON(c) && n < max)
            out[n++] = GTK_CHECK_BUTTON(c);
        n = check_buttons(c, out, n, max);
    }
    return n;
}

static gboolean show_page_setup(gpointer data)
{
    page_request *p = data;
    GtkWidget *d = gtk_page_setup_unix_dialog_new("Page Setup", host_parent());
    gtk_window_set_modal(GTK_WINDOW(d), true);
    /* GTK 4.14's dialog comes with three of its four orientation radios on
     * (its .ui sets them before their group), so setting the page's
     * orientation changes nothing and Portrait is always what it says: all
     * off first, then the page's on. */
    GtkCheckButton *radios[8];
    int nradios = check_buttons(d, radios, 0, 8), on = 0;
    for (int i = 0; i < nradios; i++)
        on += gtk_check_button_get_active(radios[i]);
    for (int i = 0; on > 1 && i < nradios; i++)
        gtk_check_button_set_active(radios[i], false);
    GtkPageSetup *s = page_for(p->ps);
    gtk_page_setup_unix_dialog_set_page_setup(GTK_PAGE_SETUP_UNIX_DIALOG(d), s);
    g_object_unref(s);
    if (session_settings)
        gtk_page_setup_unix_dialog_set_print_settings(GTK_PAGE_SETUP_UNIX_DIALOG(d), session_settings);
    g_signal_connect(d, "response", G_CALLBACK(page_answered), p);
    gtk_window_present(GTK_WINDOW(d));
    return G_SOURCE_REMOVE;
}

bool gtkhost_page_setup(machine_page_setup *ps)
{
    page_request p = {.ps = ps};
    request_wait(&p.r, show_page_setup);
    return p.ok;
}

/* ---- Frames, quitting ---- */

static void snap_window(void)
{
    host.snapped = true;
    GtkWindow *parent = host_parent();
    if (!parent)
        return;
    GtkWidget *w = GTK_WIDGET(parent);
    int width = gtk_widget_get_width(w), height = gtk_widget_get_height(w);
    GdkPaintable *paintable = gtk_widget_paintable_new(w);
    GtkSnapshot *snapshot = gtk_snapshot_new();
    gdk_paintable_snapshot(paintable, snapshot, width, height);
    GskRenderNode *node = gtk_snapshot_free_to_node(snapshot);
    GskRenderer *renderer = gtk_native_get_renderer(GTK_NATIVE(w));
    if (node && renderer) {
        GdkTexture *t = gsk_renderer_render_texture(renderer, node, NULL);
        if (!gdk_texture_save_to_png(t, host.snap_path))
            fprintf(stderr, "bluebox: could not write %s\n", host.snap_path);
        else
            fprintf(stderr, "bluebox: the window (%dx%d) in %s\n", width, height, host.snap_path);
        g_object_unref(t);
    }
    if (node)
        gsk_render_node_unref(node);
    g_object_unref(paintable);
}

static void ask_quit(void)
{
    if (host.quit_asked)
        return;
    host.quit_asked = true;
    host.quit_at = g_get_monotonic_time();
    machine_send_quit();
}

static gboolean on_close(GtkWindow *window, gpointer data)
{
    (void)window, (void)data;
    /* As a Mac's Quit: the program decides (and may ask to save); a
     * suspended one is resumed first, so that it can. */
    if (host.quit_asked)
        host.done = true;
    if (host.held)
        ask(GTKHOST_ASK_RESUME);
    ask_quit();
    return true;
}

/* What every frame does in either mode: false when the host is done. */
static bool frame_common(void)
{
    if (machine_halted()) {
        host.done = true;
        return false;
    }
    gint64 now = g_get_monotonic_time();
    if (host.quit_asked && now - host.quit_at > 3 * G_USEC_PER_SEC) {
        host.done = true; /* it didn't: the windows go anyway */
        return false;
    }
    machine_screen_size(&host.sw, &host.sh);
    update_cursor();
    double secs = (double)(now - host.started) / G_USEC_PER_SEC;
    if (host.snap_path && !host.snapped && secs >= host.snap_after)
        snap_window();
    if (host.quit_after > 0 && secs >= host.quit_after)
        ask_quit();
    return true;
}

/* ---- Files and text dropped on the program ----
 *
 * A drag from the desktop's file manager, a Blue Box Browser or any
 * program offering files or text: the program's Drag Manager handlers see
 * it come in, move and leave its windows (an 'hfs ' flavor a file, as
 * macOS's host gives them), and a drop with no handler to take it opens the
 * files as documents (machine_host_drag).  A file's sidecar dragged with it
 * goes with its file, not as a file of its own. */

static bool drag_entered;

static void drop_point(mac_view *v, double x, double y, int *mx, int *my)
{
    int px = v->left + (int)floor(x / host.scale), py = v->top + (int)floor(y / host.scale);
    if (v->fit) {
        graphene_rect_t f = fitted_rect(v, gtk_widget_get_width(v->view), gtk_widget_get_height(v->view));
        if (f.size.width > 0 && f.size.height > 0) {
            px = v->left + (int)floor((x - f.origin.x) * v->w / f.size.width);
            py = v->top + (int)floor((y - f.origin.y) * v->h / f.size.height);
        }
    }
    *mx = px < 0 ? 0 : px >= host.sw ? host.sw - 1 : px;
    *my = py < 0 ? 0 : py >= host.sh ? host.sh - 1 : py;
}

/* The drag's files (sidecars beside their files left out) or text, to the
 * program as it comes in. */
static void drag_enter(const GValue *value, int x, int y)
{
    if (G_VALUE_HOLDS(value, GDK_TYPE_FILE_LIST)) {
        GSList *files = gdk_file_list_get_files(g_value_get_boxed(value));
        GPtrArray *paths = g_ptr_array_new_with_free_func(g_free);
        GHashTable *all = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
        for (GSList *l = files; l; l = l->next) {
            char *p = g_file_get_path(l->data);
            if (p)
                g_hash_table_add(all, p);
        }
        for (GSList *l = files; l; l = l->next) {
            char *p = g_file_get_path(l->data);
            if (!p)
                continue;
            char *base = g_path_get_basename(p), *dir = g_path_get_dirname(p);
            bool sidecar = false;
            if (!strncmp(base, "._", 2)) {
                char *file = g_strdup_printf("%s/%s", dir, base + 2);
                sidecar = g_hash_table_contains(all, file);
                g_free(file);
            }
            g_free(base);
            g_free(dir);
            if (sidecar)
                g_free(p);
            else
                g_ptr_array_add(paths, p);
        }
        g_slist_free(files);
        g_hash_table_destroy(all);
        machine_host_drag(MACHINE_DRAG_ENTER, x, y, (const char *const *)paths->pdata, (int)paths->len, NULL);
        g_ptr_array_unref(paths);
    } else if (G_VALUE_HOLDS(value, G_TYPE_STRING)) {
        machine_host_drag(MACHINE_DRAG_ENTER, x, y, NULL, 0, g_value_get_string(value));
    } else {
        return;
    }
    drag_entered = true;
}

static GdkDragAction on_drag_motion(GtkDropTarget *t, double x, double y, gpointer data)
{
    int mx, my;
    drop_point(data, x, y, &mx, &my);
    const GValue *value = gtk_drop_target_get_value(t);
    if (!drag_entered && value)
        drag_enter(value, mx, my);
    else if (drag_entered)
        machine_host_drag(MACHINE_DRAG_MOVE, mx, my, NULL, 0, NULL);
    return GDK_ACTION_COPY;
}

static void on_drag_leave(GtkDropTarget *t, gpointer data)
{
    if (drag_entered)
        machine_host_drag(MACHINE_DRAG_LEAVE, 0, 0, NULL, 0, NULL);
    drag_entered = false;
}

static gboolean on_drag_drop(GtkDropTarget *t, const GValue *value, double x, double y, gpointer data)
{
    int mx, my;
    drop_point(data, x, y, &mx, &my);
    if (!drag_entered)
        drag_enter(value, mx, my);
    if (!drag_entered)
        return false;
    machine_host_drag(MACHINE_DRAG_DROP, mx, my, NULL, 0, NULL);
    drag_entered = false;
    return true;
}

static void view_drops(mac_view *v)
{
    GtkDropTarget *t = gtk_drop_target_new(G_TYPE_INVALID, GDK_ACTION_COPY | GDK_ACTION_MOVE);
    GType types[] = {GDK_TYPE_FILE_LIST, G_TYPE_STRING};
    gtk_drop_target_set_gtypes(t, types, G_N_ELEMENTS(types));
    gtk_drop_target_set_preload(t, true);
    g_signal_connect(t, "enter", G_CALLBACK(on_drag_motion), v);
    g_signal_connect(t, "motion", G_CALLBACK(on_drag_motion), v);
    g_signal_connect(t, "leave", G_CALLBACK(on_drag_leave), v);
    g_signal_connect(t, "drop", G_CALLBACK(on_drag_drop), v);
    gtk_widget_add_controller(v->view, GTK_EVENT_CONTROLLER(t));
}

/* A window of the host's for a view: its events to the machine. */
static void view_window(mac_view *v, GtkWidget *win)
{
    v->win = win;
    view_drops(v);
    GtkEventController *events = gtk_event_controller_legacy_new();
    gtk_event_controller_set_propagation_phase(events, GTK_PHASE_CAPTURE);
    g_signal_connect(events, "event", G_CALLBACK(on_event), v);
    gtk_widget_add_controller(win, events);
    g_signal_connect(win, "notify::is-active", G_CALLBACK(on_active), NULL);
    g_signal_connect(win, "map", G_CALLBACK(keys_window_mapped), NULL);
    g_signal_connect(win, "unmap", G_CALLBACK(keys_window_unmapped), NULL);
    busy_add(win);
    set_cursor_on(v);
    if (host.rootless)
        gtk_widget_add_tick_callback(v->view, rootless_view_tick, NULL, NULL);
}

/* ---- Suspended: the windows greyed, Resume and Hibernate over them ---- */

static void on_held_button(GtkButton *b, gpointer data)
{
    (void)b;
    ask(GPOINTER_TO_INT(data));
}

/* The view under an overlay that holds the panel, hidden until suspended. */
static GtkWidget *with_panel(mac_view *v)
{
    GtkWidget *overlay = gtk_overlay_new();
    /* Grey under the view, which suspended is drawn faded over it: a white
     * window greyed, as on macOS, not merely its black paler. */
    gtk_widget_add_css_class(overlay, "bb-under");
    gtk_overlay_set_child(GTK_OVERLAY(overlay), v->view);
    GtkWidget *panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_add_css_class(panel, "osd");
    gtk_widget_add_css_class(panel, "bb-held");
    gtk_widget_set_halign(panel, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(panel, GTK_ALIGN_CENTER);
    GtkWidget *label = gtk_label_new("Suspended");
    gtk_widget_add_css_class(label, "heading");
    gtk_box_append(GTK_BOX(panel), label);
    v->resume = gtk_button_new_with_label("Resume");
    gtk_widget_set_tooltip_text(v->resume, "Go on where it was (Return or Escape)");
    g_signal_connect(v->resume, "clicked", G_CALLBACK(on_held_button), GINT_TO_POINTER(GTKHOST_ASK_RESUME));
    gtk_box_append(GTK_BOX(panel), v->resume);
    v->hibernate = gtk_button_new_with_label("Hibernate");
    g_signal_connect(v->hibernate, "clicked", G_CALLBACK(on_held_button), GINT_TO_POINTER(GTKHOST_ASK_HIBERNATE));
    gtk_box_append(GTK_BOX(panel), v->hibernate);
    gtk_widget_set_visible(panel, false);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), panel);
    v->panel = panel;
    return overlay;
}

/* The view as the program's state has it: greyed while suspended, the
 * panel over it when the window has room for it (a palette is only greyed). */
static void view_held(mac_view *v)
{
    if (!v->view)
        return;
    gtk_widget_set_opacity(v->view, host.held ? 0.45 : 1.0);
    if (!v->panel)
        return;
    bool room = v->w * host.scale >= 160 && v->h * host.scale >= 130;
    bool was = gtk_widget_get_visible(v->panel);
    gtk_widget_set_visible(v->panel, host.held && room);
    gtk_widget_set_sensitive(v->hibernate, host.can_hibernate);
    /* The keyboard to the buttons while they show (the view takes none:
     * Tab goes between them), and back to the view after. */
    gtk_widget_set_focusable(v->view, !host.held);
    if (host.held && room && !was)
        gtk_widget_grab_focus(v->resume);
    else if (!host.held && was)
        gtk_widget_grab_focus(v->view);
    gtk_widget_set_tooltip_text(v->hibernate, host.can_hibernate || !host.held_why
                                                  ? "Save it to disk and quit; opening it again resumes it where it was"
                                                  : host.held_why);
}

void gtkhost_show_suspended(bool on, bool can_hibernate, const char *why)
{
    host.held = on;
    host.can_hibernate = can_hibernate;
    g_free(host.held_why);
    host.held_why = why && *why ? g_strdup(why) : NULL;
    rawkeys_hold(on);
    if (on) {
        memset(host.keys_down, 0, sizeof host.keys_down);
        rawkeys_release_all();
    }
    view_held(&host.screen);
    if (host.windows) {
        GHashTableIter it;
        gpointer key, value;
        g_hash_table_iter_init(&it, host.windows);
        while (g_hash_table_iter_next(&it, &key, &value))
            view_held(value);
    }
}

/* ---- What the shell and the Swift side ask ---- */

static gtkhost_timer_fn timer_fn;

void gtkhost_set_timer(gtkhost_timer_fn fn) { timer_fn = fn; }
void gtkhost_set_ask(gtkhost_ask_fn fn) { ask_fn = fn; }

static gboolean host_timer(gpointer data)
{
    if (timer_fn)
        timer_fn(GPOINTER_TO_INT(data));
    return G_SOURCE_REMOVE;
}

void gtkhost_after(int ms, int token)
{
    if (ms <= 0)
        g_idle_add(host_timer, GINT_TO_POINTER(token));
    else
        g_timeout_add((guint)ms, host_timer, GINT_TO_POINTER(token));
}

static void present_window(GtkWidget *win, const char *token)
{
    if (!win)
        return;
    /* The token lets the window take the focus: on Wayland it is
     * xdg-activation's, on X11 a startup ID whose time the window manager
     * weighs against the last input. */
    if (token && *token)
        gtk_window_set_startup_id(GTK_WINDOW(win), token);
    gtk_window_unminimize(GTK_WINDOW(win));
    gtk_window_present(GTK_WINDOW(win));
}

void gtkhost_present(const char *token)
{
    if (!host.rootless) {
        present_window(host.screen.win, token);
        return;
    }
    if (!host.windows)
        return;
    if (host.whole) {
        present_window(host.whole->win, token);
        return;
    }
    /* Back to front, the front one last and given the focus. */
    machine_window list[64];
    int n = machine_windows(list, 64);
    for (int i = n - 1; i >= 0; i--) {
        mac_view *v = g_hash_table_lookup(host.windows, GUINT_TO_POINTER(list[i].id));
        if (v)
            present_window(v->win, i == 0 ? token : NULL);
    }
}

/* The host's own message (heading, detail, OK) as a window of ours, not
 * GtkAlertDialog: that is a GtkDialog, which GTK complains of when mapped
 * without a transient parent, and a run's stop alert often has no window
 * left to be transient for.  done, if given, is set when it is answered. */
static void message_ok(GtkButton *b, gpointer data)
{
    (void)data;
    gtk_window_destroy(GTK_WINDOW(gtk_widget_get_root(GTK_WIDGET(b))));
}

static gboolean message_key(GtkEventControllerKey *c, guint keyval, guint keycode, GdkModifierType state,
                            gpointer data)
{
    (void)keycode, (void)state, (void)data;
    if (keyval != GDK_KEY_Return && keyval != GDK_KEY_KP_Enter && keyval != GDK_KEY_Escape)
        return false;
    gtk_window_destroy(GTK_WINDOW(gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(c))));
    return true;
}

static void message_gone(GtkWidget *w, gpointer data)
{
    (void)w;
    if (data)
        *(bool *)data = true;
}

static void show_message(const char *heading, const char *body, bool *done)
{
    GtkWidget *win = gtk_window_new();
    gtk_window_set_title(GTK_WINDOW(win), host.title ? host.title : "Blue Box");
    gtk_window_set_resizable(GTK_WINDOW(win), false);
    gtk_window_set_modal(GTK_WINDOW(win), true);
    if (host_parent())
        gtk_window_set_transient_for(GTK_WINDOW(win), host_parent());
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_set_margin_top(box, 18);
    gtk_widget_set_margin_bottom(box, 14);
    gtk_widget_set_margin_start(box, 18);
    gtk_widget_set_margin_end(box, 18);
    GtkWidget *h = gtk_label_new(heading ? heading : "");
    gtk_widget_add_css_class(h, "heading");
    gtk_label_set_wrap(GTK_LABEL(h), true);
    gtk_label_set_max_width_chars(GTK_LABEL(h), 50);
    gtk_label_set_xalign(GTK_LABEL(h), 0);
    gtk_box_append(GTK_BOX(box), h);
    if (body && *body) {
        GtkWidget *d = gtk_label_new(body);
        gtk_label_set_wrap(GTK_LABEL(d), true);
        gtk_label_set_max_width_chars(GTK_LABEL(d), 50);
        gtk_label_set_xalign(GTK_LABEL(d), 0);
        gtk_box_append(GTK_BOX(box), d);
    }
    GtkWidget *ok = gtk_button_new_with_label("OK");
    gtk_widget_add_css_class(ok, "suggested-action");
    gtk_widget_set_halign(ok, GTK_ALIGN_END);
    g_signal_connect(ok, "clicked", G_CALLBACK(message_ok), NULL);
    gtk_box_append(GTK_BOX(box), ok);
    gtk_window_set_child(GTK_WINDOW(win), box);
    GtkEventController *keys = gtk_event_controller_key_new();
    g_signal_connect(keys, "key-pressed", G_CALLBACK(message_key), NULL);
    gtk_widget_add_controller(win, keys);
    g_signal_connect(win, "destroy", G_CALLBACK(message_gone), done);
    gtk_window_present(GTK_WINDOW(win));
    gtk_widget_grab_focus(ok);
}

void gtkhost_message(const char *heading, const char *body)
{
    show_message(heading, body, NULL);
}

void gtkhost_stopped(const char *heading, const char *body)
{
    if (!gtkhost_available())
        return;
    bool done = false;
    show_message(heading, body, &done);
    while (!done)
        g_main_context_iteration(NULL, true);
}

bool gtkhost_display_size(int *width, int *height)
{
    if (!gtkhost_available())
        return false;
    GListModel *monitors = gdk_display_get_monitors(gdk_display_get_default());
    if (!monitors || g_list_model_get_n_items(monitors) == 0)
        return false;
    GdkMonitor *m = g_list_model_get_item(monitors, 0);
    /* The first monitor's work area (less panels and docks), as macOS takes
     * its main screen's visibleFrame and mac_to_host centres on: the
     * rootless Mac screen is this, so a window is placed with this monitor's
     * geometry and never falls onto a second monitor.  Only X11 gives the
     * work area; Wayland has the whole monitor. */
    GdkRectangle r;
    gdk_monitor_get_geometry(m, &r);
#ifdef GDK_WINDOWING_X11
    G_GNUC_BEGIN_IGNORE_DEPRECATIONS
    if (GDK_IS_X11_MONITOR(m))
        gdk_x11_monitor_get_workarea(m, &r);
    G_GNUC_END_IGNORE_DEPRECATIONS
#endif
    g_object_unref(m);
    *width = r.width;
    *height = r.height;
    return r.width > 0 && r.height > 0;
}

/* ---- MacsBug's console ----
 *
 * The debugger is the machine's (macsbug.c): lines of text in, text out.
 * This is a window over it, as macOS's (Debugger.swift): the output as it
 * comes, a command line, the registers beside them, and buttons for what
 * is typed most.  The machine tells of each stop, output and going on on
 * its own thread; the window hears of them on the main loop. */

static struct {
    bool enabled, stopped;
    char *title;
    GtkWidget *win, *output, *registers, *entry, *status;
    GPtrArray *history;
    guint history_at;
} dbg;

typedef struct {
    int event;
    char *text;
} dbg_event;

static void dbg_append(const char *text)
{
    if (!dbg.output || !text || !*text)
        return;
    GtkTextBuffer *b = gtk_text_view_get_buffer(GTK_TEXT_VIEW(dbg.output));
    GtkTextIter end;
    gtk_text_buffer_get_end_iter(b, &end);
    char *valid = g_utf8_make_valid(text, -1);
    gtk_text_buffer_insert(b, &end, valid, -1);
    g_free(valid);
    /* Kept to the last few hundred thousand characters. */
    int count = gtk_text_buffer_get_char_count(b);
    if (count > 400000) {
        GtkTextIter start, cut;
        gtk_text_buffer_get_start_iter(b, &start);
        gtk_text_buffer_get_iter_at_offset(b, &cut, count - 300000);
        gtk_text_buffer_delete(b, &start, &cut);
    }
    gtk_text_buffer_get_end_iter(b, &end);
    GtkTextMark *mark = gtk_text_buffer_create_mark(b, NULL, &end, false);
    gtk_text_view_scroll_mark_onscreen(GTK_TEXT_VIEW(dbg.output), mark);
    gtk_text_buffer_delete_mark(b, mark);
}

static void dbg_registers(void)
{
    if (!dbg.registers)
        return;
    char buf[8192];
    machine_debug_registers(buf, sizeof buf);
    char *valid = g_utf8_make_valid(buf, -1);
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(dbg.registers)), valid, -1);
    g_free(valid);
}

static void dbg_send(const char *line)
{
    if (*line) {
        const char *last = dbg.history->len ? g_ptr_array_index(dbg.history, dbg.history->len - 1) : NULL;
        if (!last || strcmp(last, line))
            g_ptr_array_add(dbg.history, g_strdup(line));
    }
    dbg.history_at = dbg.history->len;
    /* A command typed while the machine runs stops it first. */
    if (!dbg.stopped)
        machine_debug_break();
    machine_debug_post(line);
}

static void dbg_entered(GtkEntry *e, gpointer data)
{
    (void)data;
    /* Return on an empty line repeats the last command, as in MacsBug. */
    const char *text = gtk_editable_get_text(GTK_EDITABLE(e));
    char *line = g_strdup(*text ? text : dbg.history->len ? g_ptr_array_index(dbg.history, dbg.history->len - 1) : "");
    gtk_editable_set_text(GTK_EDITABLE(e), "");
    if (*line)
        dbg_send(line);
    g_free(line);
}

/* Up and down walk the command history. */
static gboolean dbg_key(GtkEventControllerKey *c, guint keyval, guint keycode, GdkModifierType state, gpointer data)
{
    (void)c, (void)keycode, (void)state, (void)data;
    if (keyval == GDK_KEY_Up && dbg.history_at > 0) {
        dbg.history_at--;
    } else if (keyval == GDK_KEY_Down && dbg.history_at < dbg.history->len) {
        dbg.history_at++;
    } else {
        return false;
    }
    const char *s = dbg.history_at < dbg.history->len ? g_ptr_array_index(dbg.history, dbg.history_at) : "";
    gtk_editable_set_text(GTK_EDITABLE(dbg.entry), s);
    gtk_editable_set_position(GTK_EDITABLE(dbg.entry), -1);
    return true;
}

static void dbg_button(GtkButton *b, gpointer data)
{
    (void)b;
    if (data)
        dbg_send(data);
    else if (!dbg.stopped)
        machine_debug_break();
}

/* Closing it while stopped lets the machine go on; it is only hidden. */
static gboolean dbg_close(GtkWindow *w, gpointer data)
{
    (void)data;
    if (dbg.stopped)
        dbg_send("g");
    gtk_widget_set_visible(GTK_WIDGET(w), false);
    return true;
}

static GtkWidget *dbg_text(GtkWidget **view)
{
    *view = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(*view), false);
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(*view), true);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(*view), GTK_WRAP_CHAR);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(*view), 4);
    gtk_text_view_set_top_margin(GTK_TEXT_VIEW(*view), 4);
    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), *view);
    gtk_widget_set_vexpand(scroll, true);
    gtk_widget_set_hexpand(scroll, true);
    return scroll;
}

static void dbg_build(void)
{
    GtkWidget *win = gtk_window_new();
    char *title = g_strdup_printf("MacsBug — %s", dbg.title ? dbg.title : host.title);
    gtk_window_set_title(GTK_WINDOW(win), title);
    g_free(title);
    gtk_window_set_default_size(GTK_WINDOW(win), 960, 560);
    g_signal_connect(win, "close-request", G_CALLBACK(dbg_close), NULL);
    GtkWidget *bar = gtk_header_bar_new();
    static const struct {
        const char *label, *command, *tip;
    } buttons[] = {
        {"Go", "g", "g: go on"},
        {"Step", "t", "t: step over calls and traps"},
        {"Step Into", "s", "s: step into calls"},
        {"Return", "mr", "mr: go till the routine returns"},
        {"Break", NULL, "Stop the machine (Super-Alt-Ctrl-D)"},
    };
    for (size_t i = 0; i < G_N_ELEMENTS(buttons); i++) {
        GtkWidget *b = gtk_button_new_with_label(buttons[i].label);
        gtk_widget_set_tooltip_text(b, buttons[i].tip);
        g_signal_connect(b, "clicked", G_CALLBACK(dbg_button), (gpointer)buttons[i].command);
        gtk_header_bar_pack_start(GTK_HEADER_BAR(bar), b);
    }
    gtk_window_set_titlebar(GTK_WINDOW(win), bar);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    dbg.status = gtk_label_new("Running");
    gtk_label_set_xalign(GTK_LABEL(dbg.status), 0);
    gtk_label_set_ellipsize(GTK_LABEL(dbg.status), PANGO_ELLIPSIZE_END);
    gtk_widget_set_margin_start(dbg.status, 8);
    gtk_widget_set_margin_top(dbg.status, 6);
    gtk_box_append(GTK_BOX(box), dbg.status);
    GtkWidget *paned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_paned_set_start_child(GTK_PANED(paned), dbg_text(&dbg.output));
    GtkWidget *regs = dbg_text(&dbg.registers);
    gtk_widget_set_size_request(regs, 330, -1);
    gtk_paned_set_end_child(GTK_PANED(paned), regs);
    gtk_paned_set_resize_end_child(GTK_PANED(paned), false);
    gtk_widget_set_vexpand(paned, true);
    gtk_box_append(GTK_BOX(box), paned);
    dbg.entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(dbg.entry), "MacsBug command (help lists them)");
    gtk_widget_add_css_class(dbg.entry, "monospace");
    gtk_widget_set_margin_start(dbg.entry, 6);
    gtk_widget_set_margin_end(dbg.entry, 6);
    gtk_widget_set_margin_bottom(dbg.entry, 6);
    g_signal_connect(dbg.entry, "activate", G_CALLBACK(dbg_entered), NULL);
    GtkEventController *keys = gtk_event_controller_key_new();
    g_signal_connect(keys, "key-pressed", G_CALLBACK(dbg_key), NULL);
    gtk_widget_add_controller(dbg.entry, keys);
    gtk_box_append(GTK_BOX(box), dbg.entry);
    gtk_window_set_child(GTK_WINDOW(win), box);
    dbg.win = win;
    char *intro = g_strdup_printf("MacsBug for %s.  Type help for the commands; Super-Alt-Ctrl-D breaks in.\n",
                                  dbg.title ? dbg.title : host.title);
    dbg_append(intro);
    g_free(intro);
    dbg_registers();
}

static void dbg_show(void)
{
    if (!dbg.win)
        dbg_build();
    gtk_window_present(GTK_WINDOW(dbg.win));
}

static gboolean dbg_event_main(gpointer data)
{
    dbg_event *e = data;
    switch (e->event) {
    case MACHINE_DEBUG_STOP: {
        dbg.stopped = true;
        dbg_show();
        char *s = g_strdup_printf("Stopped: %s", e->text);
        gtk_label_set_text(GTK_LABEL(dbg.status), s);
        g_free(s);
        dbg_registers();
        gtk_widget_grab_focus(dbg.entry);
        break;
    }
    case MACHINE_DEBUG_OUTPUT:
        dbg_append(e->text);
        if (dbg.stopped)
            dbg_registers();
        break;
    default:
        dbg.stopped = false;
        if (dbg.status)
            gtk_label_set_text(GTK_LABEL(dbg.status), "Running");
        break;
    }
    g_free(e->text);
    g_free(e);
    return G_SOURCE_REMOVE;
}

/* On the machine's thread: to the main loop. */
static void dbg_event_fn(void *ctx, int event, const char *text)
{
    (void)ctx;
    dbg_event *e = g_new0(dbg_event, 1);
    e->event = event;
    e->text = g_strdup(text ? text : "");
    g_idle_add(dbg_event_main, e);
}

void gtkhost_debugger_enable(const char *title)
{
    dbg.enabled = true;
    g_free(dbg.title);
    dbg.title = g_strdup(title);
    if (!dbg.history)
        dbg.history = g_ptr_array_new_with_free_func(g_free);
    machine_debug_attach(dbg_event_fn, NULL, true);
}

bool gtkhost_debugger_enabled(void) { return dbg.enabled; }

void gtkhost_debugger_break(void)
{
    if (!dbg.enabled)
        return;
    dbg_show();
    if (!dbg.stopped)
        machine_debug_break();
}

/* ---- The looks at the screen, once a refresh ----
 *
 * The views take the screen's changed rows on the display's refreshes (a
 * tick of a window's frame clock, whichever window's comes first in a
 * refresh) and tell frame pacing (present.h) that the refresh has read
 * the screen, as macOS's CPU path does on its display link: a program
 * that finished a frame waits for the next refresh and goes on, so its
 * frames and the looks take turns.  Rootless, the looks were on a 16 ms
 * timer of the host's own and pacing on the wall clock's ticks: the three
 * clocks drifted, a game's frame was shown up to two refreshes after it
 * was drawn (a key's effect late: Space Junkie), some frames not at all,
 * and the timer, not the display, set the pace. */
static bool look_due(GdkFrameClock *clock)
{
    gint64 now = g_get_monotonic_time(), interval = 0, presented = 0;
    gdk_frame_clock_get_refresh_info(clock, gdk_frame_clock_get_frame_time(clock), &interval, &presented);
    if (interval <= 0)
        interval = G_USEC_PER_SEC / 60;
    if (host.looked && now - host.looked < interval / 2)
        return false; /* another window's tick in this refresh looked */
    host.looked = host.frame_looked = now;
    return true;
}

static bool view_shown(mac_view *v) { return v && v->view && gtk_widget_get_mapped(v->view); }

/* ---- The screen in a window ---- */

static gboolean screen_tick(GtkWidget *widget, GdkFrameClock *clock, gpointer data)
{
    (void)widget, (void)data;
    if (host.rootless)
        return G_SOURCE_REMOVE;
    if (!look_due(clock)) /* the screen saver's windows: one look for all */
        return G_SOURCE_CONTINUE;
    if (!frame_common())
        return G_SOURCE_REMOVE;
    if (!window_seen(host.screen.win))
        return G_SOURCE_CONTINUE;
    bool on_gpu = gpu.state == 1;
    uint64_t seq = on_gpu ? 0 : present_cpu_refresh_begin(), t0 = present_now_ns();
    bool shown = view_shown(&host.screen), changed = false;
    if (host.fullscreen) { /* each its part, as placed */
        changed = view_convert(&host.screen);
        for (int i = 0; i < host.nmore; i++) {
            changed |= view_convert(host.more[i]);
            shown |= view_shown(host.more[i]);
        }
    } else if (host.sw > 0 && host.sh > 0) {
        view_place(&host.screen, 0, 0, host.sw, host.sh);
        changed = view_convert(&host.screen);
    }
    changed |= gpu_look();
    host.look_ns = changed ? t0 : 0;
    if (!on_gpu)
        present_cpu_refresh_done(seq, shown);
    present_stats_tick();
    return G_SOURCE_CONTINUE;
}

static void screen_open(void)
{
    mac_view *v = &host.screen;
    view_place(v, 0, 0, host.sw, host.sh);
    v->force = true;
    GtkWidget *win = gtk_window_new();
    gtk_window_set_title(GTK_WINDOW(win), host.title);
    gtk_window_set_resizable(GTK_WINDOW(win), false);
    v->view = bb_screen_new(v);
    gtk_window_set_child(GTK_WINDOW(win), with_panel(v));
    view_window(v, win);
    g_signal_connect(win, "close-request", G_CALLBACK(on_close), NULL);
    gtk_widget_add_tick_callback(v->view, screen_tick, NULL, NULL);
    if (host.fullscreen) {
        gtk_window_set_decorated(GTK_WINDOW(win), false);
        gtk_window_fullscreen(GTK_WINDOW(win));
        gtk_widget_set_cursor_from_name(v->view, "none");
    }
    view_held(v);
    gtk_window_present(GTK_WINDOW(win));
    gtk_widget_grab_focus(v->view);
}

/* ---- The screen saver over the whole display ---- */

/* An undecorated window filling a monitor, showing v stretched over it. */
static void fullscreen_window(mac_view *v, GdkMonitor *monitor, bool first)
{
    v->fill = true;
    v->force = true;
    GtkWidget *win = gtk_window_new();
    gtk_window_set_title(GTK_WINDOW(win), host.title);
    gtk_window_set_decorated(GTK_WINDOW(win), false);
    v->view = bb_screen_new(v);
    gtk_window_set_child(GTK_WINDOW(win), v->view);
    view_window(v, win);
    g_signal_connect(win, "close-request", G_CALLBACK(on_close), NULL);
    if (first)
        gtk_widget_add_tick_callback(v->view, screen_tick, NULL, NULL);
    if (monitor)
        gtk_window_fullscreen_on_monitor(GTK_WINDOW(win), monitor);
    else
        gtk_window_fullscreen(GTK_WINDOW(win));
    gtk_window_present(GTK_WINDOW(win));
    if (first)
        gtk_widget_grab_focus(v->view);
}

/* The Mac screen's monitors on the host's: the n-th rectangle given on the
 * n-th monitor; with none given, or more than the host has, the whole
 * screen on the first. */
static void fullscreen_open(const int *rects, int n)
{
    GListModel *monitors = gdk_display_get_monitors(gdk_display_get_default());
    int have = (int)g_list_model_get_n_items(monitors);
    if (n > MAX_MONITORS || n > have)
        n = 0;
    for (int i = 0; i < (n ? n : 1); i++) {
        mac_view *v = i == 0 ? &host.screen : g_new0(mac_view, 1);
        if (n)
            view_place(v, rects[i * 4], rects[i * 4 + 1], rects[i * 4 + 2] - rects[i * 4], rects[i * 4 + 3] - rects[i * 4 + 1]);
        else
            view_place(v, 0, 0, host.sw, host.sh);
        if (i > 0)
            host.more[host.nmore++] = v;
        GdkMonitor *m = i < have ? g_list_model_get_item(monitors, (guint)i) : NULL;
        fullscreen_window(v, m, i == 0);
        if (m)
            g_object_unref(m);
    }
}

int gtkhost_monitors(int *rects, int max)
{
    GdkDisplay *d = gdk_display_get_default();
    if (!d)
        return 0;
    GListModel *monitors = gdk_display_get_monitors(d);
    int n = (int)g_list_model_get_n_items(monitors);
    for (int i = 0; i < n && i < max; i++) {
        GdkMonitor *m = g_list_model_get_item(monitors, (guint)i);
        GdkRectangle r;
        gdk_monitor_get_geometry(m, &r);
        rects[i * 4] = r.x;
        rects[i * 4 + 1] = r.y;
        rects[i * 4 + 2] = r.width;
        rects[i * 4 + 3] = r.height;
        g_object_unref(m);
    }
    return n;
}

/* ---- Rootless: each of the program's windows a window of the host's ----
 *
 * A window of the host's shows the program's window (its frame as the
 * program draws it, its shape clear around it) under a menu bar of the
 * program's menus.  The program's windows keep their places on the Mac's
 * screen (each window its own Mac coordinates); on X11 the host's windows
 * are put where the program has them and a move on the desktop is the
 * program's too, on Wayland the compositor places them and keeps where
 * to itself (rootless_moves).  When the program drags a window
 * (DragWindow, in its title bar), the window system moves the host's
 * window instead: the drag is let go where it began, and the window
 * system takes the pointer. */

static void menus_sync(bool now);

/* The host moves the window the program started dragging. */
static void begin_host_move(mac_view *v)
{
    GdkSurface *surface = gtk_native_get_surface(GTK_NATIVE(v->win));
    GdkDevice *pointer = gdk_seat_get_pointer(gdk_display_get_default_seat(gdk_display_get_default()));
    if (!surface || !GDK_IS_TOPLEVEL(surface) || !pointer)
        return;
    /* The program's drag ends where it began, so its window stays put:
     * the pointer back there now, the button up once the program has seen
     * it there (rootless_windows). */
    machine_post_mouse(host.press_x, host.press_y, -1);
    host.button_down = false;
    v->movable = true; /* where the desktop puts it is asked of the program */
    host.release_pending = v->id;
    host.release_ticks = 0;
    if (getenv("BLUEBOX_DEBUG_HOST"))
        fprintf(stderr, "gtkhost: window %u dragged by the program: the desktop moves it\n", v->id);
    gdk_toplevel_begin_move(GDK_TOPLEVEL(surface), pointer, 1, host.press_sx, host.press_sy, host.event_time);
}

/* ---- Rootless: the desktop's frames, and resizing from them ----
 *
 * With the native appearance the Window Manager leaves document windows'
 * frames to the host (MACHINE_WINDOW_NATIVE), as on macOS: the host's
 * window has a header bar with the window's title and the buttons for the
 * parts it has (close, zoom as maximize), and the header bar's actions
 * reach the program as the clicks it knows (machine_window_action): it
 * calls TrackGoAway, TrackBox or GrowWindow and gets the host's answer, so
 * its own code closes, zooms and sizes the window.
 *
 * A window with a grow box, framed by the desktop or by the Window Manager,
 * can be resized from the desktop (its edges, a tiling window manager, the
 * keyboard): once the host's window has kept a new size a moment, the
 * program is asked to grow its window to it, as its grow box would (its
 * GrowWindow takes the size, within its limits; its SizeWindow and update
 * events follow), and the host's window then takes the size the program
 * gave it. */

enum { SETTLE_US = 250000, ANSWER_US = 1500000 };

/* An action from the host's frame, at a point of the window the program
 * looks for it in (a grow in the grow box), as the macOS host gives it. */
static void frame_action(mac_view *v, int action, int a, int b)
{
    int16_t c[4];
    if (!machine_window_frame(v->id, c, NULL))
        return;
    bool grow = action == MACHINE_ACTION_RESIZE;
    machine_window_action(v->id, action, a, b, grow ? c[3] - 8 : c[1] + 2, grow ? c[2] - 8 : c[0] + 2);
}

static void frame_close(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)action, (void)parameter;
    frame_action(data, MACHINE_ACTION_CLOSE, 0, 0);
}

static void frame_zoom(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)action, (void)parameter;
    frame_action(data, MACHINE_ACTION_ZOOM, 0, 0);
}

/* A press on the header bar: the program's title bar clicked, which
 * brings its window to the front (DragWindow, going nowhere); the desktop
 * moves the host's window, and the program's follows where the desktop
 * says where it went (rootless_moves). */
static void frame_pressed(GtkGestureClick *gesture, int n, double x, double y, gpointer data)
{
    (void)gesture, (void)n, (void)x, (void)y;
    mac_view *v = data;
    int16_t c[4];
    if (v->id != host.front && machine_window_frame(v->id, c, NULL))
        machine_window_action(v->id, MACHINE_ACTION_MOVE, c[1], c[0], c[1] + 2, c[0] + 2);
}

/* The desktop's layout of a header bar's buttons (gtk-decoration-layout)
 * with only those the window has: maximize for a zoom box, close for a
 * close box (minimizing is the desktop's own). */
static char *decoration_layout(uint8_t parts)
{
    char *layout = NULL;
    g_object_get(gtk_settings_get_default(), "gtk-decoration-layout", &layout, NULL);
    GString *out = g_string_new(NULL);
    const char *p = layout ? layout : ":minimize,maximize,close";
    while (*p) {
        size_t n = strcspn(p, ",:");
        bool keep = !((n == 8 && !strncmp(p, "maximize", n) && !(parts & MACHINE_WINDOW_ZOOM)) ||
                      (n == 5 && !strncmp(p, "close", n) && !(parts & MACHINE_WINDOW_CLOSE)));
        if (keep && n) {
            if (out->len && out->str[out->len - 1] != ':')
                g_string_append_c(out, ',');
            g_string_append_len(out, p, (gssize)n);
        }
        p += n;
        if (*p == ':')
            g_string_append_c(out, ':');
        if (*p)
            p++;
    }
    g_free(layout);
    return g_string_free(out, false);
}

/* Closing a window of the program's: its close box, if it has one (the
 * program closes it); otherwise Quit, as the screen's window. */
static gboolean rootless_close(GtkWindow *window, gpointer data)
{
    mac_view *v = data;
    if ((v->parts & MACHINE_WINDOW_CLOSE) && !host.held) { /* suspended: resumed and asked to quit */
        frame_action(v, MACHINE_ACTION_CLOSE, 0, 0);
        return true;
    }
    return on_close(window, NULL);
}

static mac_view *rootless_open(const machine_window *mw, uint8_t parts)
{
    mac_view *v = g_new0(mac_view, 1);
    v->id = mw->id;
    v->native = mw->flags & MACHINE_WINDOW_NATIVE;
    v->movable = v->native;
    v->parts = parts;
    GtkWidget *win = gtk_window_new();
    char *title = utf8_of(mw->title);
    gtk_window_set_title(GTK_WINDOW(win), title[0] ? title : host.title);
    g_free(title);
    gtk_window_set_resizable(GTK_WINDOW(win), parts & MACHINE_WINDOW_GROW);
    if (v->native) {
        /* The header bar's close and maximize are the program's close and
         * zoom boxes: its "window" actions stand in for the window's own. */
        GtkWidget *header = gtk_header_bar_new();
        char *layout = decoration_layout(parts);
        gtk_header_bar_set_decoration_layout(GTK_HEADER_BAR(header), layout);
        g_free(layout);
        GSimpleActionGroup *frame = g_simple_action_group_new();
        GSimpleAction *a = g_simple_action_new("close", NULL);
        g_signal_connect(a, "activate", G_CALLBACK(frame_close), v);
        g_action_map_add_action(G_ACTION_MAP(frame), G_ACTION(a));
        g_object_unref(a);
        a = g_simple_action_new("toggle-maximized", NULL);
        g_signal_connect(a, "activate", G_CALLBACK(frame_zoom), v);
        g_action_map_add_action(G_ACTION_MAP(frame), G_ACTION(a));
        g_object_unref(a);
        gtk_widget_insert_action_group(header, "window", G_ACTION_GROUP(frame));
        g_object_unref(frame);
        GtkGesture *click = gtk_gesture_click_new();
        gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(click), GTK_PHASE_CAPTURE);
        g_signal_connect(click, "pressed", G_CALLBACK(frame_pressed), v);
        gtk_widget_add_controller(header, GTK_EVENT_CONTROLLER(click));
        gtk_window_set_titlebar(GTK_WINDOW(win), header);
        gtk_widget_add_css_class(win, "bb-native");
    } else {
        gtk_window_set_decorated(GTK_WINDOW(win), false);
        gtk_widget_add_css_class(win, "bb-mac");
    }
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    v->bar = gtk_popover_menu_bar_new_from_model(G_MENU_MODEL(host.menubar));
    gtk_box_append(GTK_BOX(box), v->bar);
    v->view = bb_screen_new(v);
    GtkWidget *child = with_panel(v);
    gtk_widget_set_halign(child, GTK_ALIGN_START);
    gtk_widget_set_valign(child, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(box), child);
    gtk_window_set_child(GTK_WINDOW(win), box);
    gtk_widget_insert_action_group(win, "mac", G_ACTION_GROUP(host.actions));
    view_window(v, win);
    g_signal_connect(win, "close-request", G_CALLBACK(rootless_close), v);
    view_held(v);
    return v;
}

/* The room the host's window gives its view, in Mac pixels (the view is
 * as big as the window lets it be, less the menu bar and header bar).  The
 * box the menu bar and the view (in its overlay, with_panel) share: the
 * overlay itself is the view's size, so the menu bar taken from it made
 * the room that much shorter, and each fit (a zoom and back) that much
 * taller. */
static void view_room(mac_view *v, int *w, int *h)
{
    GtkWidget *box = gtk_widget_get_parent(v->bar);
    int bw = gtk_widget_get_width(box), bh = gtk_widget_get_height(box) - gtk_widget_get_height(v->bar);
    *w = (int)floor(bw / host.scale);
    *h = (int)floor(bh / host.scale);
}

/* The host's window made to fit the program's window as it is now. */
static void fit_to_program(mac_view *v, gint64 now)
{
    int rw, rh;
    view_room(v, &rw, &rh);
    if (rw <= 0 || rh <= 0 || gtk_window_is_maximized(GTK_WINDOW(v->win)))
        return; /* not laid out yet (it takes its size from the view), or the desktop's */
    /* The default size follows the window's (its frame, menu bar and
     * header bar beside the view's room): by as much as the view must. */
    int dw = 0, dh = 0;
    gtk_window_get_default_size(GTK_WINDOW(v->win), &dw, &dh);
    if (dw <= 0 || dh <= 0)
        return;
    int least = 0; /* the menu bar's width, if the window is narrower */
    gtk_widget_measure(gtk_widget_get_parent(v->bar), GTK_ORIENTATION_HORIZONTAL, -1, &least, NULL, NULL, NULL);
    int want = (int)ceil(v->w * host.scale) > least ? (int)ceil(v->w * host.scale) : least;
    int nw = dw + want - (int)ceil(rw * host.scale), nh = dh + (int)ceil(v->h * host.scale) - (int)ceil(rh * host.scale);
    gtk_window_set_default_size(GTK_WINDOW(v->win), nw, nh);
    if (getenv("BLUEBOX_DEBUG_HOST"))
        fprintf(stderr, "gtkhost: window %u fitted: default %dx%d, window %dx%d, room %dx%d, program %dx%d -> default %dx%d\n",
                v->id, dw, dh, gtk_widget_get_width(v->win), gtk_widget_get_height(v->win), rw, rh, v->w, v->h,
                nw, nh);
    v->applying_at = now;
}

/* Each frame: a size the desktop gave the host's window, kept a moment,
 * asked of the program; the program's answer (or none) put back on the
 * host's window.  The host's window may be wider than the program's (its
 * menu bar's room): what the desktop changes is asked for, from the size
 * the host's window had when it last fitted the program's. */
static void rootless_sizes(mac_view *v, gint64 now)
{
    if (!gtk_window_get_resizable(GTK_WINDOW(v->win)) || !gtk_widget_get_mapped(v->win))
        return;
    int rw, rh;
    view_room(v, &rw, &rh);
    if (rw <= 0 || rh <= 0)
        return;
    if (rw != v->seen_w || rh != v->seen_h) {
        v->seen_w = rw;
        v->seen_h = rh;
        v->seen_at = now;
    }
    bool settled = now - v->seen_at >= SETTLE_US;
    if (!v->base_w || v->applying_at) {
        if (!v->applying_at ? settled
                            : (settled && now - v->applying_at >= SETTLE_US) || now - v->applying_at > ANSWER_US) {
            v->applying_at = 0;
            v->base_w = rw;
            v->base_h = rh;
        }
        return;
    }
    if (rw == v->base_w && rh == v->base_h) {
        v->asked_at = 0;
        return;
    }
    if (v->asked_at) {
        /* Asked, and no answer: the program keeps the size it has (it
         * takes no grow after all, or is at its limit). */
        if (now - v->asked_at > ANSWER_US && settled) {
            v->asked_at = 0;
            fit_to_program(v, now);
            return;
        }
        if (rw == v->asked_w && rh == v->asked_h)
            return;
    }
    if (!settled)
        return;
    /* The content grows by as much as the host's window did (the frame the
     * Window Manager draws keeps its size). */
    int16_t c[4];
    if (!machine_window_frame(v->id, c, NULL))
        return;
    int cw = (c[3] - c[1]) + rw - v->base_w, ch = (c[2] - c[0]) + rh - v->base_h;
    if (cw < 1 || ch < 1)
        return;
    if (getenv("BLUEBOX_DEBUG_HOST"))
        fprintf(stderr, "gtkhost: window %u resized to %dx%d from %dx%d: content %dx%d asked\n", v->id, rw, rh,
                v->base_w, v->base_h, cw, ch);
    v->asked_w = rw;
    v->asked_h = rh;
    v->asked_at = now;
    frame_action(v, MACHINE_ACTION_RESIZE, cw, ch);
}

/* ---- Rootless: moves from the desktop ----
 *
 * The program's windows keep Mac coordinates (GetWindow's port origin,
 * global and local points, FindWindow, where it puts its next window, the
 * whole screen when it wants it), and its window moves when the host's
 * does, as macOS's windowDidMove has it: once the desktop has put the
 * host's window somewhere new and the pointer's buttons are up, the
 * program is asked to move its window as far (machine_window_action MOVE:
 * its FindWindow says inDrag, its DragWindow moves it there and brings it
 * to the front), kept on the Mac screen.  That takes a window the program
 * drags: the desktop's frame (native), or one whose own title bar it
 * dragged (the host moving it instead).  The other way, when the program
 * moves its window (MoveWindow, a zoom, or not taking the place asked),
 * the host's moves as far; and a new window is put where the program has
 * it, the Mac screen centred on the first monitor's work area as macOS
 * puts its own.
 *
 * Only X11 tells a program where its windows are (XWayland's too, under
 * GNOME on Wayland with GDK_BACKEND=x11).  A Wayland client is never told
 * where its windows are, nor can it place them, and the compositor's moves
 * (gdk_toplevel_begin_move, a header bar's drag) give it no pointer
 * motion while they last and the pointer back where it was in the window
 * when they end: the move cannot be seen, even as a difference.  There the
 * Mac coordinates are the program's own layout, as with the classic
 * frames: each window shows its part of the Mac screen wherever the
 * compositor has it, and the pointer's Mac place is from the window it is
 * in, so clicks, drags between windows and drops land where they are
 * seen. */

/* Where the desktop has a view's top-left, in its logical pixels; false
 * where a program isn't told (Wayland) or the window isn't shown. */
#ifdef GDK_WINDOWING_X11
/* GTK 4.18 marks the X11 backend's own calls deprecated; they are still
 * there and reached only on X11. */
G_GNUC_BEGIN_IGNORE_DEPRECATIONS
static Display *x11_display(void)
{
    GdkDisplay *d = gdk_display_get_default();
    return d && GDK_IS_X11_DISPLAY(d) ? gdk_x11_display_get_xdisplay(d) : NULL;
}

/* The host's window's X window and its device pixels per logical pixel. */
static Window x11_window(mac_view *v, int *sf)
{
    GdkSurface *s = v->win && gtk_widget_get_realized(v->win) ? gtk_native_get_surface(GTK_NATIVE(v->win)) : NULL;
    if (!s || !GDK_IS_X11_SURFACE(s))
        return 0;
    *sf = gdk_surface_get_scale_factor(s);
    return gdk_x11_surface_get_xid(s);
}
G_GNUC_END_IGNORE_DEPRECATIONS
#endif

static bool host_place(mac_view *v, int *x, int *y)
{
#ifdef GDK_WINDOWING_X11
    Display *d = x11_display();
    int sf = 1;
    Window w = d && gtk_widget_get_mapped(v->win) ? x11_window(v, &sf) : 0;
    int rx, ry;
    Window child;
    if (!w || !XTranslateCoordinates(d, w, DefaultRootWindow(d), 0, 0, &rx, &ry, &child))
        return false;
    GtkNative *native = GTK_NATIVE(v->win);
    double tx = 0, ty = 0;
    gtk_native_get_surface_transform(native, &tx, &ty);
    graphene_rect_t b;
    if (!gtk_widget_compute_bounds(v->view, GTK_WIDGET(native), &b) || b.size.width <= 0)
        return false; /* not laid out yet */
    *x = rx / sf + (int)lround(tx + b.origin.x);
    *y = ry / sf + (int)lround(ty + b.origin.y);
    return true;
#else
    (void)v, (void)x, (void)y;
    return false;
#endif
}

/* A pointer button is down: the desktop may be moving a window still. */
static bool host_buttons_down(void)
{
#ifdef GDK_WINDOWING_X11
    Display *d = x11_display();
    Window root, child;
    int rx, ry, wx, wy;
    unsigned mask = 0;
    if (d && XQueryPointer(d, DefaultRootWindow(d), &root, &child, &rx, &ry, &wx, &wy, &mask))
        return mask & (Button1Mask | Button2Mask | Button3Mask);
#endif
    return false;
}

/* The host's window moved by dx, dy logical pixels, by us. */
static void host_move_by(mac_view *v, int dx, int dy, gint64 now)
{
#ifdef GDK_WINDOWING_X11
    Display *d = x11_display();
    int sf = 1;
    Window w = d ? x11_window(v, &sf) : 0;
    int rx, ry;
    Window child;
    if (!w || !XTranslateCoordinates(d, w, DefaultRootWindow(d), 0, 0, &rx, &ry, &child))
        return;
    XMoveWindow(d, w, rx + dx * sf, ry + dy * sf);
    XFlush(d);
    v->placing_at = now;
    if (getenv("BLUEBOX_DEBUG_HOST"))
        fprintf(stderr, "gtkhost: window %u: the host's moved by %d,%d to the program's place\n", v->id, dx, dy);
#else
    (void)v, (void)dx, (void)dy, (void)now;
#endif
}

/* Where a Mac place (a view's top-left) is on the desktop: the Mac screen
 * centred on the first monitor's work area (on it where it is larger). */
static void mac_to_host(int left, int top, int *x, int *y)
{
    int pw = (int)ceil(host.sw * host.scale), ph = (int)ceil(host.sh * host.scale);
    GdkRectangle area = {0, 0, pw, ph};
    GListModel *monitors = gdk_display_get_monitors(gdk_display_get_default());
    GdkMonitor *m = monitors && g_list_model_get_n_items(monitors) ? g_list_model_get_item(monitors, 0) : NULL;
    if (m) {
        gdk_monitor_get_geometry(m, &area);
#ifdef GDK_WINDOWING_X11
        G_GNUC_BEGIN_IGNORE_DEPRECATIONS
        if (GDK_IS_X11_MONITOR(m))
            gdk_x11_monitor_get_workarea(m, &area);
        G_GNUC_END_IGNORE_DEPRECATIONS
#endif
        g_object_unref(m);
    }
    int ox = area.x + (area.width - pw) / 2, oy = area.y + (area.height - ph) / 2;
    *x = (ox > area.x ? ox : area.x) + (int)lround(left * host.scale);
    *y = (oy > area.y ? oy : area.y) + (int)lround(top * host.scale);
}

/* The program moved its window (MoveWindow, a zoom, an answer to the
 * desktop's move other than the place asked): the host's follows.  The
 * place asked, taken, is in step already. */
static void mac_moved(mac_view *v, int left, int top, gint64 now)
{
    if (!v->placed)
        return;
    bool asked = left == v->ml && top == v->mt;
    int dx = (int)lround((left - v->ml) * host.scale), dy = (int)lround((top - v->mt) * host.scale);
    v->ml = left;
    v->mt = top;
    v->move_asked_at = 0;
    if (asked)
        return;
    host_move_by(v, dx, dy, now);
    v->hx += dx;
    v->hy += dy;
}

/* Each frame: a window the desktop moved, once it stays, moved as far in
 * the program; the first sight of a new one, put where the program has
 * it.  Where the program can't take a move (a window it never dragged, a
 * modal dialog), the two places part. */
static void rootless_moves(mac_view *v, gint64 now)
{
    int x, y;
    if (!v->id || host.held || !host_place(v, &x, &y))
        return;
    if (!v->placed) {
        v->placed = true;
        v->ml = v->left;
        v->mt = v->top;
        v->hx = v->seen_x = x;
        v->hy = v->seen_y = y;
        v->moved_at = now;
        int px, py;
        mac_to_host(v->left, v->top, &px, &py);
        if (px != x || py != y)
            host_move_by(v, px - x, py - y, now);
        return;
    }
    if (x != v->seen_x || y != v->seen_y) {
        v->seen_x = x;
        v->seen_y = y;
        v->moved_at = now;
    }
    /* Asked, and not taken: the program keeps its window where it is. */
    if (v->move_asked_at && now - v->move_asked_at > ANSWER_US) {
        v->move_asked_at = 0;
        v->ml = v->left;
        v->mt = v->top;
    }
    bool still = now - v->moved_at >= SETTLE_US;
    if (v->placing_at) {
        /* Our own move, settled where the desktop let it go: in step there. */
        if (still && now - v->placing_at >= SETTLE_US) {
            v->placing_at = 0;
            v->hx = x;
            v->hy = y;
        }
        return;
    }
    if ((x == v->hx && y == v->hy) || !still || v->move_asked_at)
        return;
    if (gtk_window_is_maximized(GTK_WINDOW(v->win)) || gtk_window_is_fullscreen(GTK_WINDOW(v->win)))
        return; /* back where it was when the desktop gives it back */
    if (v->asked_at || host.button_down || host.release_pending || host_buttons_down())
        return; /* a resize asked first, or a drag going on */
    int16_t c[4];
    if (!v->movable || !machine_window_frame(v->id, c, NULL)) {
        v->hx = x; /* moved where the program keeps it */
        v->hy = y;
        return;
    }
    int nl, nt;
    gtkhost_moved_place(v->left, v->top, v->w, v->h, x - v->hx, y - v->hy, host.scale, host.sw, host.sh, &nl, &nt);
    if (getenv("BLUEBOX_DEBUG_HOST"))
        fprintf(stderr, "gtkhost: window %u moved by the desktop by %d,%d: (%d,%d) asked for (%d,%d)\n", v->id,
                x - v->hx, y - v->hy, nl, nt, v->left, v->top);
    v->hx = x;
    v->hy = y;
    if (nl == v->left && nt == v->top)
        return;
    v->ml = nl;
    v->mt = nt;
    v->move_asked_at = now;
    machine_window_action(v->id, MACHINE_ACTION_MOVE, c[1] + nl - v->left, c[0] + nt - v->top, c[1] + 2, c[0] + 2);
}

/* A modal dialog, alert or floating window (MACHINE_WINDOW_IN_FRONT)
 * transient for the window behind it in the program's list, so the
 * desktop keeps it above that one.  On Wayland nothing else orders a
 * client's windows: mutter puts a newly mapped window of the focused
 * program on top, and presenting another later needs an activation it
 * refuses without input, so Greg's Browser's browser window, shown just
 * after its About box, covered the box the program was modal on.  Any
 * other window is transient for none, ordered by presenting it.
 * On Wayland, one the program is modal on (MACHINE_WINDOW_MODAL) is
 * modal for the desktop too, which then gives it the focus that the
 * window behind it takes when mapped (mutter focuses a modal transient in
 * its parent's place; Greg's Browser's browser window kept the focus
 * from its About box until clicked).  GNOME then attaches it to that
 * window, as its own modal dialogs are.  It is in a window group of its
 * own, so GTK's modal grab leaves the other windows' input to the
 * program, which decides as a Mac's ModalDialog does.  X11 gives the
 * front window the focus without it (the window manager weighs the
 * windows' times), and places the dialog where the program put it. */
static bool cannot_place_windows(void);

static void keep_in_front(mac_view *v, const machine_window *list, int n, int i)
{
    GtkWindow *parent = NULL;
    for (int j = i + 1; (list[i].flags & MACHINE_WINDOW_IN_FRONT) && j < n && !parent; j++) {
        mac_view *p = g_hash_table_lookup(host.windows, GUINT_TO_POINTER(list[j].id));
        if (p && p->win)
            parent = GTK_WINDOW(p->win);
    }
    GtkWindow *win = GTK_WINDOW(v->win);
    bool modal = parent && (list[i].flags & MACHINE_WINDOW_MODAL) && cannot_place_windows();
    if (modal && !gtk_window_has_group(win)) {
        GtkWindowGroup *group = gtk_window_group_new();
        gtk_window_group_add_window(group, win);
        g_object_unref(group);
    }
    if (!modal && gtk_window_get_modal(win))
        gtk_window_set_modal(win, false);
    if (gtk_window_get_transient_for(win) != parent)
        gtk_window_set_transient_for(win, parent);
    if (modal && !gtk_window_get_modal(win))
        gtk_window_set_modal(win, true);
}

static void rootless_windows(void)
{
    uint32_t version = machine_windows_version();
    machine_window list[64];
    int n = machine_windows(list, 64);
    bool changed = version != host.windows_seen;
    host.windows_seen = version;
    /* A drag the program started in a window: the host's move. */
    for (int i = 0; i < n; i++) {
        bool dragged = list[i].drag_h || list[i].drag_v;
        if (dragged && host.button_down && host.pressed == list[i].id) {
            mac_view *v = g_hash_table_lookup(host.windows, GUINT_TO_POINTER(list[i].id));
            if (v)
                begin_host_move(v);
        } else if (host.release_pending == list[i].id && (!dragged || ++host.release_ticks > 30)) {
            machine_post_mouse(host.press_x, host.press_y, 0);
            host.release_pending = 0;
        }
    }
    if (host.release_pending) {
        bool there = false;
        for (int i = 0; i < n; i++)
            there = there || list[i].id == host.release_pending;
        if (!there) {
            machine_post_mouse(host.press_x, host.press_y, 0);
            host.release_pending = 0;
        }
    }
    gint64 now = g_get_monotonic_time();
    /* No windows (a program whose last document was closed): its menu bar
     * in a window of its own, so that its menus (New, Open, Quit) can
     * still be reached, as the Mac's menu bar always can (not while it
     * starts, before its first window). */
    if (n)
        host.windows_shown = true;
    if (!n && (host.windows_shown || now - host.started > 3 * G_USEC_PER_SEC) &&
        !g_hash_table_lookup(host.windows, GUINT_TO_POINTER(0))) {
        machine_window none = {0};
        mac_view *v = rootless_open(&none, 0);
        g_hash_table_insert(host.windows, GUINT_TO_POINTER(0), v);
        gtk_window_present(GTK_WINDOW(v->win));
        host.front = 0;
    }
    if (!changed) {
        GHashTableIter it;
        gpointer key, value;
        g_hash_table_iter_init(&it, host.windows);
        while (g_hash_table_iter_next(&it, &key, &value)) {
            rootless_sizes(value, now);
            rootless_moves(value, now);
        }
        return;
    }
    if (getenv("BLUEBOX_DEBUG_HOST"))
        for (int i = 0; i < n; i++)
            fprintf(stderr, "gtkhost: window %u (%d,%d)-(%d,%d)%s%s%s\n", list[i].id, list[i].left, list[i].top,
                    list[i].right, list[i].bottom, list[i].active ? " active" : "",
                    list[i].flags & MACHINE_WINDOW_NATIVE ? " native" : "",
                    list[i].flags & MACHINE_WINDOW_COVERED ? " covered" : "");
    /* Windows in front cover all of it on the Mac screen: not shown, as no
     * one sees it on a Mac (StuntCopter's two dialogs behind its game
     * window were blank windows of their own, the desktop putting them
     * apart or in front). */
    int shown = 0;
    for (int i = 0; i < n; i++)
        if (!(list[i].flags & MACHINE_WINDOW_COVERED))
            list[shown++] = list[i];
    n = shown;
    /* Gone, or framed another way now (the whole screen dropped the
     * desktop's frames). */
    GHashTableIter it;
    gpointer key, value;
    g_hash_table_iter_init(&it, host.windows);
    while (g_hash_table_iter_next(&it, &key, &value)) {
        bool there = !key && !n; /* the menu bar's own window, while there are none */
        for (int i = 0; i < n; i++)
            if (list[i].id == GPOINTER_TO_UINT(key))
                there = ((mac_view *)value)->native == ((list[i].flags & MACHINE_WINDOW_NATIVE) != 0);
        if (!there)
            g_hash_table_iter_remove(&it);
    }
    /* New and changed, back to front so the front one is shown last; a
     * new one behind others (opened behind, or no longer covered) has
     * those brought in front of it again. */
    int fresh_behind = 0;
    bool opened_behind = false;
    for (int i = n - 1; i >= 0; i--) {
        const machine_window *mw = &list[i];
        int16_t content[4];
        uint8_t parts = 0;
        machine_window_frame(mw->id, content, &parts);
        mac_view *v = g_hash_table_lookup(host.windows, GUINT_TO_POINTER(mw->id));
        bool fresh = !v;
        if (fresh) {
            v = rootless_open(mw, parts);
            g_hash_table_insert(host.windows, GUINT_TO_POINTER(mw->id), v);
        } else {
            char *title = utf8_of(mw->title);
            const char *shown = title[0] ? title : host.title;
            if (g_strcmp0(gtk_window_get_title(GTK_WINDOW(v->win)), shown))
                gtk_window_set_title(GTK_WINDOW(v->win), shown);
            g_free(title);
        }
        int w = mw->right - mw->left, h = mw->bottom - mw->top;
        bool resized = w != v->w || h != v->h;
        if (!fresh && (mw->left != v->left || mw->top != v->top))
            mac_moved(v, mw->left, mw->top, now);
        view_place(v, mw->left, mw->top, w, h);
        v->shape = g_realloc(v->shape, (size_t)(w > 0 ? w : 1) * (h > 0 ? h : 1));
        if (!machine_window_mask(mw->id, v->shape, w, h))
            memset(v->shape, 1, (size_t)w * h);
        /* Its own pixels where a window in front covers it (2), kept by
         * the conversion, or given to the GPU's surface. */
        if (gpu.state == 1)
            gpu_shape(v, mw->id);
        else
            machine_window_kept(mw->id, view_pixels(v), w, h);
        v->force = true;
        view_convert(v);
        keep_in_front(v, list, n, i);
        if (fresh) {
            gtk_window_present(GTK_WINDOW(v->win));
            if (i > fresh_behind)
                fresh_behind = i;
            opened_behind = opened_behind || i > 0;
        } else if (resized && gtk_window_get_resizable(GTK_WINDOW(v->win)) &&
                   !gtk_window_is_maximized(GTK_WINDOW(v->win))) {
            /* The program sized its window (its answer to a resize, its
             * zoom box, its own SizeWindow): the host's follows. */
            v->asked_at = 0;
            fit_to_program(v, now);
        }
    }
    for (int i = fresh_behind - 1; i >= 0; i--) {
        mac_view *v = g_hash_table_lookup(host.windows, GUINT_TO_POINTER(list[i].id));
        if (v)
            gtk_window_present(GTK_WINDOW(v->win));
    }
    g_hash_table_iter_init(&it, host.windows);
    while (g_hash_table_iter_next(&it, &key, &value)) {
        rootless_sizes(value, now);
        rootless_moves(value, now);
    }
    /* The program's front window in front (also when one opened behind
     * it, which the desktop may have put on top). */
    if (n > 0 && (list[0].id != host.front || opened_behind)) {
        host.front = list[0].id;
        mac_view *v = g_hash_table_lookup(host.windows, GUINT_TO_POINTER(host.front));
        if (v && (opened_behind || !gtk_window_is_active(GTK_WINDOW(v->win))))
            gtk_window_present(GTK_WINDOW(v->win));
    }
}

/* What the program draws outside its windows while it is up (a pop-up
 * menu): a popover from its front window's view, its pixels. */
static void rootless_transient(void)
{
    int16_t r[4];
    bool on = false;
    machine_transient(r, &on);
    mac_view *front = g_hash_table_lookup(host.windows, GUINT_TO_POINTER(host.front));
    if (!on || !front) {
        if (host.transient) {
            gtk_popover_popdown(GTK_POPOVER(host.transient));
            gtk_widget_unparent(host.transient);
            host.transient = NULL;
        }
        return;
    }
    mac_view *t = &host.transient_view;
    view_place(t, r[1], r[0], r[3] - r[1], r[2] - r[0]);
    if (!host.transient) {
        host.transient = gtk_popover_new();
        gtk_widget_add_css_class(host.transient, "bb-transient");
        gtk_popover_set_has_arrow(GTK_POPOVER(host.transient), false);
        gtk_popover_set_autohide(GTK_POPOVER(host.transient), false);
        gtk_popover_set_position(GTK_POPOVER(host.transient), GTK_POS_BOTTOM);
        t->view = bb_screen_new(t);
        gtk_popover_set_child(GTK_POPOVER(host.transient), t->view);
        gtk_widget_set_parent(host.transient, front->view);
        t->force = true;
    }
    GdkRectangle at = {(int)lround((t->left - front->left) * host.scale), (int)lround((t->top - front->top) * host.scale) - 1,
                       (int)lround(t->w * host.scale), 1};
    gtk_popover_set_pointing_to(GTK_POPOVER(host.transient), &at);
    view_convert(t);
    if (!gtk_widget_get_visible(host.transient))
        gtk_popover_popup(GTK_POPOVER(host.transient));
}

/* ---- Rootless: the menu bar ----
 *
 * The program's menus (machine_menus) as a GMenu each window's menu bar
 * shows; an item is the action mac.m<menu>-<item>, which chooses it.
 * Opening the menu bar is a click in the program's menu bar: it adjusts its
 * menus (machine_menu_tracking_begin), which are looked at again, until
 * the menu closes. */

static void menu_chosen(GSimpleAction *action, GVariant *parameter, gpointer data)
{
    (void)parameter, (void)data;
    int16_t id = (int16_t)GPOINTER_TO_INT(g_object_get_data(G_OBJECT(action), "menu"));
    int16_t item = (int16_t)GPOINTER_TO_INT(g_object_get_data(G_OBJECT(action), "item"));
    machine_choose_menu(id, item);
}

static GSimpleAction *menu_action(int16_t id, int item)
{
    char name[32];
    snprintf(name, sizeof name, "m%u-%d", (unsigned)(uint16_t)id, item);
    GAction *a = g_action_map_lookup_action(G_ACTION_MAP(host.actions), name);
    if (a)
        return G_SIMPLE_ACTION(a);
    GSimpleAction *s = g_simple_action_new(name, NULL);
    g_object_set_data(G_OBJECT(s), "menu", GINT_TO_POINTER(id));
    g_object_set_data(G_OBJECT(s), "item", GINT_TO_POINTER(item));
    g_signal_connect(s, "activate", G_CALLBACK(menu_chosen), NULL);
    g_action_map_add_action(G_ACTION_MAP(host.actions), G_ACTION(s));
    g_object_unref(s);
    return s;
}

/* A menu's items into menu (sections between separators); its hierarchical
 * items' menus from subs. */
static GMenu *menu_model(const machine_menu *m, const machine_menu *subs, int nsubs, int depth)
{
    GMenu *menu = g_menu_new(), *section = g_menu_new();
    for (int i = 0; i < m->nitems && i < 64; i++) {
        const machine_menu_item *it = &m->items[i];
        if (it->separator) {
            g_menu_append_section(menu, NULL, G_MENU_MODEL(section));
            g_object_unref(section);
            section = g_menu_new();
            continue;
        }
        char *text = utf8_of(it->text);
        char *label = it->mark == 0x12 ? g_strdup_printf("✓ %s", text) : g_strdup(text);
        if (it->key == 0x1B && depth < 4) { /* hierarchical: the menu whose ID is its mark */
            for (int s = 0; s < nsubs; s++)
                if (subs[s].id == it->mark) {
                    GMenu *sub = menu_model(&subs[s], subs, nsubs, depth + 1);
                    g_menu_append_submenu(section, label, G_MENU_MODEL(sub));
                    g_object_unref(sub);
                }
        } else {
            char detailed[48];
            GSimpleAction *a = menu_action(m->id, i + 1);
            snprintf(detailed, sizeof detailed, "mac.%s", g_action_get_name(G_ACTION(a)));
            GMenuItem *item = g_menu_item_new(label, detailed);
            /* Its Command key, shown (Ctrl here; the key itself goes to
             * the program, which finds it with MenuKey). */
            if (it->key > 0x20 && it->key < 0x7F && !(it->modifiers & 8)) {
                char accel[64];
                guint keyval = gdk_unicode_to_keyval(g_unichar_tolower(it->key));
                const char *name = gdk_keyval_name(keyval);
                if (name) {
                    snprintf(accel, sizeof accel, "<Control>%s%s%s%s", it->modifiers & 1 ? "<Shift>" : "",
                             it->modifiers & 2 ? "<Alt>" : "", it->modifiers & 4 ? "<Super>" : "", name);
                    g_menu_item_set_attribute(item, "accel", "s", accel);
                }
            }
            g_menu_append_item(section, item);
            g_object_unref(item);
        }
        g_free(label);
        g_free(text);
    }
    g_menu_append_section(menu, NULL, G_MENU_MODEL(section));
    g_object_unref(section);
    return menu;
}

static void menus_enable(const machine_menu *menus, int n, const machine_menu *subs, int nsubs)
{
    for (int k = 0; k < 2; k++) {
        const machine_menu *list = k ? subs : menus;
        int count = k ? nsubs : n;
        for (int j = 0; j < count; j++)
            for (int i = 0; i < list[j].nitems && i < 64; i++)
                if (!list[j].items[i].separator && list[j].items[i].key != 0x1B)
                    g_simple_action_set_enabled(menu_action(list[j].id, i + 1),
                                                list[j].enabled && list[j].items[i].enabled);
    }
}

static gboolean tracking_check(gpointer data);

static void popover_closed(GtkPopover *popover, gpointer data)
{
    (void)popover, (void)data;
    /* After the item chosen, if any, has been delivered. */
    g_timeout_add(100, tracking_check, NULL);
}

static bool any_popover_open(GtkWidget *w)
{
    for (GtkWidget *c = gtk_widget_get_first_child(w); c; c = gtk_widget_get_next_sibling(c)) {
        if (GTK_IS_POPOVER(c) && gtk_widget_get_visible(c))
            return true;
        if (any_popover_open(c))
            return true;
    }
    return false;
}

/* A menu of a menu bar shown or gone: while one is, its keys are GTK's
 * and the program sees none down (GetKeys, the KeyMap), as on macOS
 * while an NSMenu is tracking. */
static void menu_shown(GtkWidget *popover, gpointer data)
{
    (void)popover, (void)data;
    bool open = false;
    if (host.windows) {
        GHashTableIter it;
        gpointer key, value;
        g_hash_table_iter_init(&it, host.windows);
        while (!open && g_hash_table_iter_next(&it, &key, &value))
            open = ((mac_view *)value)->bar && any_popover_open(((mac_view *)value)->bar);
    }
    rawkeys_away(open);
}

static void watch_popovers(GtkWidget *w)
{
    for (GtkWidget *c = gtk_widget_get_first_child(w); c; c = gtk_widget_get_next_sibling(c)) {
        if (GTK_IS_POPOVER(c) && !g_object_get_data(G_OBJECT(c), "bb-watched")) {
            g_object_set_data(G_OBJECT(c), "bb-watched", GINT_TO_POINTER(1));
            g_signal_connect(c, "closed", G_CALLBACK(popover_closed), NULL);
            g_signal_connect(c, "map", G_CALLBACK(menu_shown), NULL);
            g_signal_connect_after(c, "unmap", G_CALLBACK(menu_shown), NULL);
        }
        watch_popovers(c);
    }
}

/* An item of a menu model as text: its attributes and what it links to
 * (a submenu's items, a section's), to see whether it changed. */
static void item_text(GMenuModel *m, int i, GString *out)
{
    GMenuAttributeIter *ai = g_menu_model_iterate_item_attributes(m, i);
    const char *name;
    GVariant *value;
    while (g_menu_attribute_iter_get_next(ai, &name, &value)) {
        char *text = g_variant_print(value, false);
        g_string_append_printf(out, "%s=%s,", name, text);
        g_free(text);
        g_variant_unref(value);
    }
    g_object_unref(ai);
    GMenuLinkIter *li = g_menu_model_iterate_item_links(m, i);
    GMenuModel *link;
    while (g_menu_link_iter_get_next(li, &name, &link)) {
        g_string_append_printf(out, "<%s:", name);
        for (int k = 0; k < g_menu_model_get_n_items(link); k++) {
            item_text(link, k, out);
            g_string_append_c(out, ';');
        }
        g_string_append_c(out, '>');
        g_object_unref(link);
    }
    g_object_unref(li);
}

static bool item_same(GMenuModel *a, int i, GMenuModel *b, int k)
{
    GString *x = g_string_new(NULL), *y = g_string_new(NULL);
    item_text(a, i, x);
    item_text(b, k, y);
    bool same = g_string_equal(x, y);
    g_string_free(x, true);
    g_string_free(y, true);
    return same;
}

/* A menu shown (its items in sections) made what fresh is, in place: only
 * the items that changed are put in again, so a menu that is open stays
 * open and shows the program's new text, marks and keys at once.  How many
 * items (or sections) were put in again. */
static int menu_update(GMenu *shown, GMenuModel *fresh)
{
    int changed = 0;
    int n = g_menu_model_get_n_items(G_MENU_MODEL(shown)), m = g_menu_model_get_n_items(fresh);
    for (int k = 0; k < m || k < n; k++) {
        if (k >= m) {
            g_menu_remove(shown, m);
            changed++;
            continue;
        }
        GMenuModel *had = k < n ? g_menu_model_get_item_link(G_MENU_MODEL(shown), k, G_MENU_LINK_SECTION) : NULL;
        GMenuModel *has = g_menu_model_get_item_link(fresh, k, G_MENU_LINK_SECTION);
        if (had && has && G_IS_MENU(had) && g_menu_model_get_n_items(had) == g_menu_model_get_n_items(has)) {
            /* The same items: each that changed in again. */
            for (int i = 0; i < g_menu_model_get_n_items(has); i++)
                if (!item_same(had, i, has, i)) {
                    GMenuItem *item = g_menu_item_new_from_model(has, i);
                    g_menu_remove(G_MENU(had), i);
                    g_menu_insert_item(G_MENU(had), i, item);
                    g_object_unref(item);
                    changed++;
                }
        } else if (!had || !has || !item_same(G_MENU_MODEL(shown), k, fresh, k)) {
            /* Items added or taken away: the section in again. */
            GMenuItem *item = g_menu_item_new_from_model(fresh, k);
            if (k < n)
                g_menu_remove(shown, k);
            g_menu_insert_item(shown, k, item);
            g_object_unref(item);
            changed++;
        }
        if (had)
            g_object_unref(had);
        if (has)
            g_object_unref(has);
    }
    return changed;
}

static void menus_sync(bool now)
{
    uint32_t version = machine_menus_version();
    if (version == host.menus_seen && !now)
        return;
    host.menus_seen = version;
    static machine_menu menus[32], subs[32];
    int n = machine_menus(menus, 32), nsubs = machine_submenus(subs, 32);
    GString *titles = g_string_new(NULL);
    GPtrArray *fresh = g_ptr_array_new_with_free_func(g_object_unref);
    GMenu *bar = g_menu_new();
    for (int j = 0; j < n; j++) {
        char *title = utf8_of(menus[j].title);
        /* The Apple menu, titled with the program's name. */
        const char *label = j == 0 && (!title[0] || (unsigned char)menus[j].title[0] == 0x14) ? host.title : title;
        g_string_append_printf(titles, "{%s}", label);
        GMenu *m = menu_model(&menus[j], subs, nsubs, 0);
        g_menu_append_submenu(bar, label, G_MENU_MODEL(m));
        g_ptr_array_add(fresh, m);
        g_free(title);
    }
    menus_enable(menus, n, subs, nsubs);
    if (host.menus_titles && g_string_equal(host.menus_titles, titles)) {
        /* The same menus: their items changed where they did, an open
         * menu with them. */
        for (guint j = 0; j < fresh->len; j++)
            menu_update(g_ptr_array_index(host.menus_shown, j), g_ptr_array_index(fresh, j));
        g_string_free(titles, true);
        g_ptr_array_unref(fresh);
        g_object_unref(bar);
        return;
    }
    if (host.tracking) {
        /* Menus added or taken away while one is open: the menu bar is
         * made again (which closes it) once it closes. */
        host.menus_seen = version - 1;
        g_string_free(titles, true);
        g_ptr_array_unref(fresh);
        g_object_unref(bar);
        return;
    }
    /* Made again: each window's menu bar shows the new one. */
    if (host.menus_titles)
        g_string_free(host.menus_titles, true);
    host.menus_titles = titles;
    if (host.menus_shown)
        g_ptr_array_unref(host.menus_shown);
    host.menus_shown = fresh;
    if (host.menubar)
        g_object_unref(host.menubar);
    host.menubar = bar;
    GHashTableIter it;
    gpointer key, value;
    g_hash_table_iter_init(&it, host.windows);
    while (g_hash_table_iter_next(&it, &key, &value)) {
        mac_view *v = value;
        gtk_popover_menu_bar_set_menu_model(GTK_POPOVER_MENU_BAR(v->bar), G_MENU_MODEL(bar));
    }
}

int gtkhost_menus_update_count(const machine_menu *was, int nwas, const machine_menu *now, int nnow)
{
    if (!host.actions)
        host.actions = g_simple_action_group_new();
    int replaced = 0;
    bool same = nwas == nnow;
    for (int j = 0; j < nwas && j < nnow; j++) {
        GMenu *shown = menu_model(&was[j], NULL, 0, 0), *fresh = menu_model(&now[j], NULL, 0, 0);
        replaced += menu_update(shown, G_MENU_MODEL(fresh));
        GString *a = g_string_new(NULL), *b = g_string_new(NULL);
        for (int k = 0; k < g_menu_model_get_n_items(G_MENU_MODEL(shown)); k++)
            item_text(G_MENU_MODEL(shown), k, a);
        for (int k = 0; k < g_menu_model_get_n_items(G_MENU_MODEL(fresh)); k++)
            item_text(G_MENU_MODEL(fresh), k, b);
        same = same && g_string_equal(a, b);
        g_string_free(a, true);
        g_string_free(b, true);
        g_object_unref(shown);
        g_object_unref(fresh);
    }
    return same ? replaced : -1;
}

static gboolean tracking_check(gpointer data)
{
    (void)data;
    if (!host.tracking)
        return G_SOURCE_REMOVE;
    GHashTableIter it;
    gpointer key, value;
    g_hash_table_iter_init(&it, host.windows);
    while (g_hash_table_iter_next(&it, &key, &value))
        if (any_popover_open(((mac_view *)value)->bar))
            return G_SOURCE_REMOVE; /* moved to another menu */
    host.tracking = false;
    machine_menu_tracking_end();
    return G_SOURCE_REMOVE;
}

/* A press on a menu bar: the program's menu bar clicked. */
static void bar_pressed(GtkGestureClick *gesture, int n, double x, double y, gpointer data)
{
    (void)gesture, (void)n, (void)x, (void)y, (void)data;
    if (host.tracking)
        return;
    host.tracking = true;
    machine_menu_tracking_begin();
    menus_sync(true);
}

static void rootless_tick_menus(void)
{
    menus_sync(false);
    /* Every menu bar's presses and popovers watched. */
    GHashTableIter it;
    gpointer key, value;
    g_hash_table_iter_init(&it, host.windows);
    while (g_hash_table_iter_next(&it, &key, &value)) {
        mac_view *v = value;
        if (!g_object_get_data(G_OBJECT(v->bar), "bb-pressed")) {
            g_object_set_data(G_OBJECT(v->bar), "bb-pressed", GINT_TO_POINTER(1));
            GtkGesture *click = gtk_gesture_click_new();
            gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(click), GTK_PHASE_CAPTURE);
            g_signal_connect(click, "pressed", G_CALLBACK(bar_pressed), NULL);
            gtk_widget_add_controller(v->bar, GTK_EVENT_CONTROLLER(click));
        }
        watch_popovers(v->bar);
    }
}

static void rootless_close_all(void)
{
    if (host.transient) {
        gtk_widget_unparent(host.transient);
        host.transient = NULL;
    }
    if (host.windows)
        g_hash_table_remove_all(host.windows);
    host.whole = NULL;
}

/* ---- Rootless: the whole screen ----
 *
 * A program that wants the whole screen (a game: it draws on the screen
 * outside its windows, hides the menu bar, changes the depth, or opens a
 * window covering the screen; machine_rootless_whole_screen, as the macOS
 * host decides) is shown as macOS's rootless host shows it: the Mac screen
 * in one window over the whole display, its menu bar the host's (the
 * program's menus, as each rootless window had them) and the classic menu
 * bar's strip left out, as on macOS it is under the host's menu bar.  The
 * screen is as large as fits by whole pixels, centred on black.  On
 * Wayland, where the program's windows can't be put where it put them, a
 * program whose windows belong together (machine_windows_together) goes
 * there too. */

enum { WHOLE_ID = UINT32_MAX };

static void whole_place(mac_view *v)
{
    int top = machine_menu_bar_shown();
    if (top >= host.sh)
        top = 0;
    view_place(v, 0, top, host.sw, host.sh - top);
    gtk_widget_set_visible(v->bar, top > 0);
}

static void whole_open(const char *why)
{
    fprintf(stderr, "bluebox: the whole screen: %s\n", why);
    rootless_close_all();
    machine_set_live_window_drag(false);
    machine_drop_native_frames(); /* the Window Manager draws them again */
    mac_view *v = g_new0(mac_view, 1);
    v->id = WHOLE_ID;
    v->fit = true;
    GtkWidget *win = gtk_window_new();
    gtk_window_set_title(GTK_WINDOW(win), host.title);
    gtk_widget_add_css_class(win, "bb-whole");
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    v->bar = gtk_popover_menu_bar_new_from_model(G_MENU_MODEL(host.menubar));
    gtk_box_append(GTK_BOX(box), v->bar);
    v->view = bb_screen_new(v);
    GtkWidget *child = with_panel(v);
    gtk_widget_set_hexpand(child, true);
    gtk_widget_set_vexpand(child, true);
    gtk_box_append(GTK_BOX(box), child);
    gtk_window_set_child(GTK_WINDOW(win), box);
    gtk_widget_insert_action_group(win, "mac", G_ACTION_GROUP(host.actions));
    view_window(v, win);
    g_signal_connect(win, "close-request", G_CALLBACK(on_close), NULL);
    whole_place(v);
    view_held(v);
    gtk_window_fullscreen(GTK_WINDOW(win));
    gtk_window_present(GTK_WINDOW(win));
    gtk_widget_grab_focus(v->view);
    g_hash_table_insert(host.windows, GUINT_TO_POINTER(WHOLE_ID), v);
    host.front = WHOLE_ID;
    host.whole = v;
    if (host.whole_shown)
        host.whole_shown();
}

/* Whether the windows can't be placed, nor their moves followed: Wayland's. */
static bool cannot_place_windows(void)
{
#ifdef GDK_WINDOWING_WAYLAND
    return GDK_IS_WAYLAND_DISPLAY(gdk_display_get_default());
#else
    return false;
#endif
}

/* For trying it without a person: BLUEBOX_GTK_ZOOM=S1,S2,... clicks the
 * front window's maximize (its zoom box) that many seconds in. */
static void zoom_script(void)
{
    static const char *next;
    static bool read;
    if (!read) {
        read = true;
        next = getenv("BLUEBOX_GTK_ZOOM");
    }
    if (!next || !*next)
        return;
    double secs = (double)(g_get_monotonic_time() - host.started) / G_USEC_PER_SEC;
    char *end;
    double at = g_ascii_strtod(next, &end);
    if (secs < at)
        return;
    next = *end == ',' ? end + 1 : NULL;
    mac_view *v = g_hash_table_lookup(host.windows, GUINT_TO_POINTER(host.front));
    GtkWidget *bar = v && v->win ? gtk_window_get_titlebar(GTK_WINDOW(v->win)) : NULL;
    if (getenv("BLUEBOX_DEBUG_HOST") && v && v->win)
        fprintf(stderr, "gtkhost: zoom clicked at %.1fs: window %u is %dx%d\n", secs, v->id,
                gtk_widget_get_width(v->win), gtk_widget_get_height(v->win));
    if (bar)
        gtk_widget_activate_action(bar, "window.toggle-maximized", NULL);
}

/* The program's windows (or the whole screen) take what changed. */
static void rootless_look(void)
{
    bool on_gpu = gpu.state == 1;
    uint64_t seq = on_gpu ? 0 : present_cpu_refresh_begin(), t0 = present_now_ns();
    bool shown = false, changed = false;
    if (host.whole) {
        whole_place(host.whole);
        if (window_seen(host.whole->win)) {
            changed = view_convert(host.whole);
            shown = view_shown(host.whole);
        }
    } else {
        GHashTableIter it;
        gpointer key, value;
        g_hash_table_iter_init(&it, host.windows);
        while (g_hash_table_iter_next(&it, &key, &value))
            if (window_seen(((mac_view *)value)->win)) {
                changed |= view_convert(value);
                shown |= view_shown(value);
            } else if (((mac_view *)value)->surface) {
                present_surface_set_visible(((mac_view *)value)->surface, false); /* minimized, hidden: not drawn */
            }
    }
    changed |= gpu_look();
    host.look_ns = changed ? t0 : 0;
    if (!on_gpu)
        present_cpu_refresh_done(seq, shown);
    present_stats_tick();
}

static gboolean rootless_view_tick(GtkWidget *widget, GdkFrameClock *clock, gpointer data)
{
    (void)widget, (void)data;
    if (!host.rootless)
        return G_SOURCE_REMOVE;
    if (look_due(clock))
        rootless_look();
    return G_SOURCE_CONTINUE;
}

static gboolean rootless_tick(gpointer data)
{
    (void)data;
    if (!host.rootless)
        return G_SOURCE_REMOVE;
    if (!frame_common())
        return G_SOURCE_REMOVE;
    zoom_script();
    if (!host.whole) {
        machine_window list[64];
        int n = machine_windows(list, 64);
        const char *why = host.stays_rootless ? NULL : machine_rootless_whole_screen(list, n);
        if (why && host.whole_chosen)
            host.whole_chosen(why);
        if (!why && host.together >= 0 && cannot_place_windows()) {
            why = machine_windows_together(list, n);
            if (why)
                fprintf(stderr,
                        "bluebox: on Wayland its windows can't be put where it places them; `bluebox set \"%s\" "
                        "placed-windows screen` shows it so from the start, `rootless` keeps it rootless\n",
                        host.title);
        }
        if (why)
            whole_open(why);
    }
    rootless_tick_menus();
    if (!host.whole)
        rootless_windows();
    /* The windows' refreshes look (rootless_view_tick); with none lately
     * (hidden, or not shown yet), this timer does. */
    gint64 now = g_get_monotonic_time();
    if (now - host.frame_looked > 50000) {
        host.looked = now;
        rootless_look();
    }
    if (!host.whole)
        rootless_transient();
    return G_SOURCE_CONTINUE;
}

static void rootless_open_all(void)
{
    host.windows = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, (GDestroyNotify)view_free);
    host.windows_seen = UINT32_MAX;
    host.menus_seen = UINT32_MAX;
    host.actions = g_simple_action_group_new();
    host.menubar = g_menu_new();
    menus_sync(true);
    machine_set_live_window_drag(true);
    /* Set to (display whole, as it was remembered), or known (or set) to
     * keep its windows together on Wayland: the whole screen from the start. */
    if (host.whole_start)
        whole_open("from the start, as its display setting (whole) or its snapshot says");
    else if (host.together > 0 && cannot_place_windows())
        whole_open("its windows belong together (its placed-windows setting)");
    g_timeout_add(16, rootless_tick, NULL);
}

/* ---- The machine's thread ---- */

static void *machine_thread(void *arg)
{
    (void)arg;
    while (!machine_halted())
        machine_run(1000000);
    g_main_context_wakeup(NULL);
    return NULL;
}

/* The windows' Wayland app ID and X11 WM_CLASS: a launcher's own
 * (BLUEBOX_APP_ID, which bluebox install's desktop entries set, so the
 * dock shows the windows as that launcher's), else bluebox, the packages'
 * bluebox.desktop (StartupWMClass=bluebox).  Without one GTK says "GTK
 * Application", which no entry names, and the dock shows a stock icon.
 * Set before GTK starts, which reads it. */
static void set_app_id(void)
{
    const char *id = getenv("BLUEBOX_APP_ID");
    if (id && *id)
        g_set_prgname(id);
    else if (!g_get_prgname())
        g_set_prgname("bluebox");
}

bool gtkhost_available(void)
{
    const char *x = getenv("DISPLAY"), *wl = getenv("WAYLAND_DISPLAY");
    if (!(x && *x) && !(wl && *wl))
        return false;
    set_app_id();
    return gtk_init_check();
}

int gtkhost_run(const gtkhost_options *o)
{
    set_app_id();
    if (!gtk_init_check()) {
        fprintf(stderr, "bluebox: GTK could not open the display\n");
        return 1;
    }
    host.scale = o->scale >= 1 && o->scale <= 4 ? o->scale : 1;
    host.title = o->title ? o->title : "Blue Box";
    g_set_application_name(host.title);
    /* The windows' own icon (X11's _NET_WM_ICON, for a dock that matches
     * them to no entry): the launcher's where it has one, else Blue Box's. */
    const char *icon = g_get_prgname();
    if (!icon || !gtk_icon_theme_has_icon(gtk_icon_theme_get_for_display(gdk_display_get_default()), icon))
        icon = "bluebox";
    gtk_window_set_default_icon_name(icon);
    host.snap_path = o->snap_path;
    host.snap_after = o->snap_after;
    host.quit_after = o->quit_after;
    host.started = g_get_monotonic_time();
    host.rootless = o->rootless && !o->fullscreen;
    host.fullscreen = o->fullscreen;
    host.together = o->together;
    host.stays_rootless = o->stays_rootless;
    host.whole_start = o->whole;
    host.whole_chosen = o->whole_chosen;
    host.whole_shown = o->whole_shown;
    machine_screen_size(&host.sw, &host.sh);

    /* The program's windows clear around their shapes; a pop-up menu's
     * popover only its pixels. */
    GtkCssProvider *css = gtk_css_provider_new();
    gtk_css_provider_load_from_string(css, "window.bb-mac { background: none; }"
                                           "window.bb-native { background-color: white; }"
                                           "window.bb-mac menubar { background-color: @theme_bg_color; }"
                                           "window.bb-whole { background-color: black; }"
                                           "window.bb-whole menubar { background-color: @theme_bg_color; }"
                                           ".bb-held { padding: 12px 16px; border-radius: 10px; }"
                                           ".bb-under { background-color: #707070; }"
                                           "popover.bb-transient > contents { padding: 0; margin: 0;"
                                           " border-radius: 0; box-shadow: none; border: none; background: none; }");
    gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(css),
                                               GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);

    machine_set_clipboard_handler(program_clipboard, NULL);
    keyboard_reader_start();
    /* Game controllers for InputSprocket, as the macOS host's windows have them. */
    gtkhost_gamepads_start();
    machine_set_alert_handler(alert_handler, NULL);
    machine_set_file_handler(file_handler, NULL);
    machine_set_file_panel(true); /* a person works the classic Standard File dialog too */
    /* The native appearance's controls in the GTK theme (gtkcontrols.h),
     * drawn by this thread's main loop. */
    gtkcontrols_install(true);
    if (host.rootless)
        rootless_open_all();
    else if (host.fullscreen)
        fullscreen_open(o->monitors, o->nmonitors);
    else
        screen_open();

    gpu_3d_display();
    g_timeout_add(100, visibility_tick, NULL);
    pthread_t thread;
    pthread_create(&thread, NULL, machine_thread, NULL);
    while (!host.done)
        g_main_context_iteration(NULL, true);
    rootless_close_all();
    if (host.screen.win)
        gtk_window_destroy(GTK_WINDOW(host.screen.win));
    host.screen.win = NULL;
    for (int i = 0; i < host.nmore; i++)
        view_free(host.more[i]);
    host.nmore = 0;
    while (g_main_context_pending(NULL))
        g_main_context_iteration(NULL, false);
    return 0;
}

#else

#include "gtkhost.h"

bool gtkhost_available(void) { return false; }
int gtkhost_run(const gtkhost_options *options)
{
    (void)options;
    return 1;
}
int gtkhost_adb_key(int evdev)
{
    (void)evdev;
    return -1;
}
bool gtkhost_print_pdf(const char *pdf, const char *title)
{
    (void)pdf, (void)title;
    return false;
}
bool gtkhost_print_pages(void *const *pages, int npages, double width, double height, const char *title, int copies)
{
    (void)pages, (void)npages, (void)width, (void)height, (void)title, (void)copies;
    return false;
}
bool gtkhost_page_setup(machine_page_setup *ps)
{
    (void)ps;
    return false;
}
void gtkhost_page_defaults(machine_page_setup *ps) { (void)ps; }
int gtkhost_monitors(int *rects, int max)
{
    (void)rects, (void)max;
    return 0;
}
bool gtkhost_display_size(int *width, int *height)
{
    (void)width, (void)height;
    return false;
}
void gtkhost_set_timer(gtkhost_timer_fn fn) { (void)fn; }
void gtkhost_after(int ms, int token) { (void)ms, (void)token; }
void gtkhost_set_ask(gtkhost_ask_fn fn) { (void)fn; }
void gtkhost_present(const char *token) { (void)token; }
void gtkhost_show_suspended(bool on, bool can_hibernate, const char *why) { (void)on, (void)can_hibernate, (void)why; }
void gtkhost_message(const char *heading, const char *body) { (void)heading, (void)body; }
void gtkhost_stopped(const char *heading, const char *body) { (void)heading, (void)body; }
void gtkhost_debugger_enable(const char *title) { (void)title; }
bool gtkhost_debugger_enabled(void) { return false; }
void gtkhost_debugger_break(void) {}
int gtkhost_menus_update_count(const machine_menu *was, int nwas, const machine_menu *now, int nnow)
{
    (void)was, (void)nwas, (void)now, (void)nnow;
    return -1;
}
void gtkhost_set_savepoint_handler(gtkhost_savepoint_fn fn) { (void)fn; }
void gtkhost_savepoint(int action) { (void)action; }
void gtkhost_toast(const char *text) { (void)text; }
int gtkhost_visibility(bool shown, bool active, bool rootless)
{
    if (active && rootless)
        return 0;
    return shown ? (active ? 0 : 1) : 2;
}

#endif

/* Shared by both (the tests call it anywhere). */
#include <math.h>
#include <string.h>

void gtkhost_moved_place(int left, int top, int w, int h, int dx, int dy, double scale, int sw, int sh, int *nl,
                         int *nt)
{
    if (scale < 1)
        scale = 1;
    int l = left + (int)lround((double)dx / scale), t = top + (int)lround((double)dy / scale);
    /* On the screen, its top under the menu bar: whole where it fits,
     * else from its top left; never pushed further out than it was. */
    int lo_l = left < 0 ? left : 0, lo_t = top < 20 ? top : 20;
    int hi_l = sw - w > lo_l ? sw - w : lo_l, hi_t = sh - h > lo_t ? sh - h : lo_t;
    if (hi_l < left)
        hi_l = left;
    if (hi_t < top)
        hi_t = top;
    *nl = l < lo_l ? lo_l : l > hi_l ? hi_l : l;
    *nt = t < lo_t ? lo_t : t > hi_t ? hi_t : t;
}

const char *gtkhost_cursor_name(int kind)
{
    switch (kind) {
    case MACHINE_CURSOR_ARROW: return "default";
    case MACHINE_CURSOR_IBEAM: return "text";
    case MACHINE_CURSOR_CROSS: return "crosshair";
    case MACHINE_CURSOR_PLUS: return "cell";
    case MACHINE_CURSOR_WATCH: return "wait";
    default: return NULL;
    }
}

void gtkhost_cursor_pixels(const machine_cursor *c, int n, uint8_t *out)
{
    for (int y = 0; y < n; y++)
        for (int x = 0; x < n; x++) {
            int cx = x * 16 / n, cy = y * 16 / n;
            uint8_t *o = out + ((size_t)y * n + x) * 4;
            if (c->color) {
                memcpy(o, c->rgba + (cy * 16 + cx) * 4, 4);
                continue;
            }
            int bit = 0x80 >> (cx & 7), i = cy * 2 + (cx >> 3);
            bool dark = c->data[i] & bit, mask = c->mask[i] & bit;
            /* Black or white; outside the mask a set bit inverts, shown black. */
            o[0] = o[1] = o[2] = dark ? 0 : 255;
            o[3] = dark || mask ? 255 : 0;
        }
}

void gtkhost_wheel_lines(double dx, double dy, bool pixels, double *left_x, double *left_y, int *lx, int *ly)
{
    *left_x -= pixels ? dx / 12 : dx * 3;
    *left_y -= pixels ? dy / 12 : dy * 3;
    *lx = (int)trunc(*left_x);
    *ly = (int)trunc(*left_y);
    *left_x -= *lx;
    *left_y -= *ly;
}
