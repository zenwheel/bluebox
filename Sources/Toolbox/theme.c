/*
 * Themes: Kaleidoscope 2 schemes (Mac OS 8 Appearance-style resources).
 *
 * A scheme draws each kind of window by slicing a sample picture (a cicn)
 * of that window.  Its 'wnd#' names the part rectangles in the sample
 * (content, close, zoom and collapse boxes, title) and cuts each side of
 * the frame into segments: fixed ones, ones that tile to fill the length
 * (8), and the title's (5), which takes the title's width.  Controls are
 * cicns too, sliced by the corner size in their 'cinf'.
 *
 * The scheme is read on the host before boot; images are decoded to RGBA
 * and drawn into the current port at any depth, through its clip.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "forks.h"
#include "machine.h"
#include "qd_internal.h"
#include "tb_internal.h"
#include "thme.h"

typedef struct {
    int16_t id;
    bool small; /* an 'ics8', not a 'cicn' */
    int w, h;
    uint8_t *rgba; /* alpha 0 or 255 */
} image;

typedef struct {
    int type, pos;
} seg_entry;

typedef struct {
    bool valid;
    qrect part[5];          /* 0 content, 1 close, 2 zoom, 3 collapse, 4 title */
    bool has_part[5];
    seg_entry side[4][24];  /* top, bottom, left, right */
    int nside[4];
} wnd_desc;

typedef struct {
    int corner, thickness, tile;
    int text_y, text_x;
    bool valid;
} cinf_desc;

#define MAX_IMAGES 400
static image images[MAX_IMAGES];
static int nimages;
static uint8_t *scheme_fork;
static size_t scheme_len;
static rsrc_index scheme_idx;
static bool loaded;
static bool k1; /* a Kaleidoscope 1.x scheme: classic geometry, scheme stripes and colours */
static char scheme_name[64];

/* ---------------------------------------------------------------------- */
/* Reading the scheme */

static const uint8_t *find_res(uint32_t type, int16_t id, uint32_t *len)
{
    for (size_t i = 0; i < scheme_idx.count; i++) {
        rsrc_entry *e = &scheme_idx.entries[i];
        if (e->type == type && e->id == id) {
            *len = e->data_len;
            return rsrc_data(scheme_fork, &scheme_idx, e);
        }
    }
    return NULL;
}

static uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static bool decode_cicn(const uint8_t *d, uint32_t len, image *out)
{
    if (len < 82)
        return false;
    int rb = be16(d + 4) & 0x3FFF;
    int top = (int16_t)be16(d + 6), left = (int16_t)be16(d + 8), bottom = (int16_t)be16(d + 10),
        right = (int16_t)be16(d + 12);
    int psize = (int16_t)be16(d + 32);
    int mrb = be16(d + 50 + 4), brb = be16(d + 64 + 4);
    int h = bottom - top, w = right - left;
    if (w <= 0 || h <= 0 || w > 2048 || h > 2048 || (psize != 1 && psize != 2 && psize != 4 && psize != 8))
        return false;
    uint32_t o = 82;
    const uint8_t *mask = d + o;
    o += (uint32_t)(mrb * h);
    o += (uint32_t)(brb * h);
    if (o + 8 > len)
        return false;
    uint16_t flags = be16(d + o + 4);
    int n = (int16_t)be16(d + o + 6) + 1;
    uint8_t ctab[256][3];
    memset(ctab, 0, sizeof ctab);
    const uint8_t *e = d + o + 8;
    for (int i = 0; i < n && i < 256; i++) {
        int v = (flags & 0x8000) ? i : be16(e + i * 8);
        if (v >= 0 && v < 256) {
            ctab[v][0] = e[i * 8 + 2];
            ctab[v][1] = e[i * 8 + 4];
            ctab[v][2] = e[i * 8 + 6];
        }
    }
    o += 8 + (uint32_t)n * 8;
    if (o + (uint32_t)(rb * h) > len)
        return false;
    const uint8_t *pix = d + o;
    out->w = w;
    out->h = h;
    out->rgba = bb_malloc((size_t)w * (size_t)h * 4, BB_BYTES);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int bit = x * psize;
            int v = (pix[y * rb + bit / 8] >> (8 - psize - bit % 8)) & ((1 << psize) - 1);
            int m = mrb ? (mask[y * mrb + x / 8] >> (7 - x % 8)) & 1 : 1;
            uint8_t *p = out->rgba + ((size_t)y * (size_t)w + (size_t)x) * 4;
            p[0] = ctab[v][0];
            p[1] = ctab[v][1];
            p[2] = ctab[v][2];
            p[3] = m ? 255 : 0;
        }
    return true;
}

static const image *img(int16_t id)
{
    for (int i = 0; i < nimages; i++)
        if (images[i].id == id && !images[i].small)
            return images[i].rgba ? &images[i] : NULL;
    if (!loaded || nimages >= MAX_IMAGES)
        return NULL;
    image *im = &images[nimages++];
    memset(im, 0, sizeof *im);
    im->id = id;
    uint32_t len;
    const uint8_t *d = find_res(fourcc("cicn"), id, &len);
    if (!d || !decode_cicn(d, len, im))
        im->rgba = NULL;
    return im->rgba ? im : NULL;
}

/* A small icon: an 'ics8' (the standard 256 colours) in its 'ics#' mask.
 * A Kaleidoscope 1.x scheme's widgets are these: the title bars' boxes,
 * check boxes, radio buttons and scroll arrows. */
static const image *ics(int16_t id)
{
    for (int i = 0; i < nimages; i++)
        if (images[i].id == id && images[i].small)
            return images[i].rgba ? &images[i] : NULL;
    if (!loaded || nimages >= MAX_IMAGES)
        return NULL;
    image *im = &images[nimages++];
    memset(im, 0, sizeof *im);
    im->id = id;
    im->small = true;
    uint32_t len, mlen;
    const uint8_t *d = find_res(fourcc("ics8"), id, &len), *m = find_res(fourcc("ics#"), id, &mlen);
    if (!d || !m || len < 256 || mlen < 64)
        return NULL;
    im->w = im->h = 16;
    im->rgba = bb_malloc(16 * 16 * 4, BB_BYTES);
    for (int i = 0; i < 256; i++) {
        uint16_t c[3];
        qd_std_rgb8(d[i], c);
        uint8_t *p = im->rgba + i * 4;
        for (int k = 0; k < 3; k++)
            p[k] = (uint8_t)(c[k] >> 8);
        p[3] = (m[32 + i / 8] >> (7 - i % 8)) & 1 ? 255 : 0;
    }
    return im;
}

static wnd_desc wnd_for(int16_t id)
{
    wnd_desc w;
    memset(&w, 0, sizeof w);
    uint32_t len;
    const uint8_t *d = find_res(fourcc("wnd#"), id, &len);
    if (!d)
        return w;
    uint32_t o = 0;
    int n = (int16_t)be16(d) + 1;
    o = 2;
    for (int i = 0; i < n && o + 10 <= len; i++, o += 10) {
        int part = (int16_t)be16(d + o);
        if (part >= 0 && part < 5) {
            w.part[part] = (qrect){ (int16_t)be16(d + o + 2), (int16_t)be16(d + o + 4), (int16_t)be16(d + o + 6),
                                    (int16_t)be16(d + o + 8) };
            w.has_part[part] = true;
        }
    }
    for (int s = 0; s < 4; s++) {
        if (o + 2 > len)
            break;
        int k = (int16_t)be16(d + o) + 1;
        o += 2;
        for (int i = 0; i < k && o + 4 <= len; i++, o += 4)
            if (w.nside[s] < 24)
                w.side[s][w.nside[s]++] = (seg_entry){ (int16_t)be16(d + o), (int16_t)be16(d + o + 2) };
    }
    w.valid = w.has_part[0];
    return w;
}

static cinf_desc cinf_for(int16_t id)
{
    cinf_desc c;
    memset(&c, 0, sizeof c);
    uint32_t len;
    const uint8_t *d = find_res(fourcc("cinf"), id, &len);
    if (!d || len < 14)
        return c;
    c.corner = d[0];
    c.thickness = d[1];
    c.tile = d[2];
    c.text_y = (int16_t)be16(d + 10);
    c.text_x = (int16_t)be16(d + 12);
    c.valid = true;
    return c;
}

/* "platinum": the Appearance Manager's own look with no theme file, as
 * Mac OS 8.0 and 8.1 drew it before themes (and 8.5's Apple platinum
 * file holds no pictures of it either): thme_platinum.c's drawing, the
 * colour variation Mac OS Default's, from a fork holding only the owner
 * resource an Apple theme file has. */
static bool load_platinum(char *err, size_t errlen)
{
    static const uint8_t owner[1] = { 0 };
    rsrc_spec spec = { .type = fourcc("tthm"), .id = 0, .data = owner, .len = 0 };
    uint8_t *fork;
    size_t len;
    if (!rsrc_build(&spec, 1, &fork, &len)) {
        snprintf(err, errlen, "no memory for Platinum");
        return false;
    }
    bool ok = thme_load("Platinum", fork, len, err, errlen);
    bb_free(fork);
    if (!ok)
        return false;
    loaded = false;
    machine_set_appearance(MACHINE_APPEARANCE_THEME);
    return true;
}

bool machine_load_theme(const char *path, char *err, size_t errlen)
{
    if (!strcmp(path, "platinum")) {
        char side[16];
        snprintf(side, sizeof side, "._%s", path);
        if (access(path, F_OK) != 0 && access(side, F_OK) != 0)
            return load_platinum(err, errlen);
    }
    mac_file mf;
    if (!appledouble_read(path, &mf, err, errlen))
        return false;
    if (!mf.rsrc_len) {
        snprintf(err, errlen, "%s has no resource fork", path);
        mac_file_free(&mf);
        return false;
    }
    if (mac_file_type(&mf) == fourcc("thme") || thme_fork_is_theme(mf.rsrc, mf.rsrc_len)) {
        /* A Mac OS 8.5 Appearance theme file, not a scheme. */
        bool ok = thme_load(path, mf.rsrc, mf.rsrc_len, err, errlen);
        mac_file_free(&mf);
        if (!ok)
            return false;
        loaded = false;
        machine_set_appearance(MACHINE_APPEARANCE_THEME);
        return true;
    }
    thme_unload();
    bb_free(scheme_fork);
    scheme_fork = bb_malloc(mf.rsrc_len, BB_BYTES);
    memcpy(scheme_fork, mf.rsrc, mf.rsrc_len);
    scheme_len = mf.rsrc_len;
    mac_file_free(&mf);
    if (scheme_idx.entries)
        rsrc_index_free(&scheme_idx);
    if (!rsrc_parse(scheme_fork, scheme_len, &scheme_idx, err, errlen))
        return false;
    for (int i = 0; i < nimages; i++)
        bb_free(images[i].rgba);
    nimages = 0;
    loaded = true;
    const char *base = strrchr(path, '/');
    snprintf(scheme_name, sizeof scheme_name, "%s", base ? base + 1 : path);
    uint32_t len;
    k1 = !wnd_for(-14336).valid;
    if (k1 && !find_res(fourcc("cicn"), -14336, &len) && !find_res(fourcc("cicn"), -12288, &len) &&
        find_res(fourcc("cicn"), -14331, &len)) {
        /* Kaleidoscope 2's Apple platinum: a few parts over the Platinum
         * the control panel draws from its own maps (the windows' -14336
         * and on, the menu bar's -12288), which the scheme leaves out.
         * Blue Box's Platinum, as Apple's theme file has it. */
        loaded = false;
        if (!thme_load(path, scheme_fork, scheme_len, err, errlen))
            return false;
        machine_set_appearance(MACHINE_APPEARANCE_THEME);
        return true;
    }
    if (k1 && !find_res(fourcc("cicn"), -14331, &len)) {
        snprintf(err, errlen, "%s is not a Kaleidoscope scheme (no window artwork)", path);
        loaded = false;
        return false;
    }
    machine_set_appearance(MACHINE_APPEARANCE_THEME);
    return true;
}

bool theme_active(void) { return (loaded || thme_on()) && g_appearance == MACHINE_APPEARANCE_THEME; }

static bool appearance_theme(void) { return thme_on() && g_appearance == MACHINE_APPEARANCE_THEME; }

/* Whether a window variant (as theme_draw_window has it) has a zoom box. */
static bool window_zoom(gaddr w, int var)
{
    (void)w;
    int v = var & ~0x200;
    return (v & 0x100) ? (v & 4) != 0 : v == 8 || v == 12;
}

/* A scheme's Finder and system icons (Kaleidoscope 2's "icxx" resources,
 * IDs -20999 to -3700) take the place of the System file's: put them into
 * the list it is built from. */
void theme_system_icons(rsrc_spec *specs, size_t *n, size_t max)
{
    if (!theme_active())
        return;
    static const char *const types[] = { "ICN#", "icl4", "icl8", "ics#", "ics4", "ics8", "icm#", "icm4", "icm8" };
    for (size_t i = 0; i < scheme_idx.count; i++) {
        rsrc_entry *e = &scheme_idx.entries[i];
        if (e->id < -20999 || e->id > -3700)
            continue;
        bool icon = false;
        for (size_t t = 0; t < sizeof types / sizeof types[0]; t++)
            icon |= e->type == fourcc(types[t]);
        if (!icon)
            continue;
        const uint8_t *d = rsrc_data(scheme_fork, &scheme_idx, e);
        size_t k = 0;
        while (k < *n && !(specs[k].type == e->type && specs[k].id == e->id))
            k++;
        if (k == *n) {
            if (*n >= max)
                continue;
            (*n)++;
        }
        specs[k] = (rsrc_spec){ e->type, e->id, NULL, RES_SYS_HEAP | RES_PURGEABLE, d, e->data_len };
    }
}

/* ---------------------------------------------------------------------- */
/* Blitting */

/* Draw part of an image (sx, sy, w, h) at (dx, dy) in the current port,
 * through its clip; transparent pixels are left alone. */
static void blit(const image *im, int sx, int sy, int w, int h, int dx, int dy, const hrgn *clip)
{
    if (!im || w <= 0 || h <= 0)
        return;
    gaddr port = qd_port();
    pixdst d = qd_port_pixels(port);
    for (int y = 0; y < h; y++) {
        int yy = sy + y;
        if (yy < 0 || yy >= im->h)
            continue;
        int ty = dy + y;
        int n;
        const int16_t *xs = hrgn_row(clip, ty, &n);
        if (!xs)
            continue;
        for (int x = 0; x < w; x++) {
            int xx = sx + x;
            if (xx < 0 || xx >= im->w)
                continue;
            const uint8_t *p = im->rgba + ((size_t)yy * (size_t)im->w + (size_t)xx) * 4;
            if (!p[3])
                continue;
            int tx = dx + x;
            bool in = false;
            for (int k = 0; k < n; k += 2)
                if (tx >= xs[k] && tx < xs[k + 1]) {
                    in = true;
                    break;
                }
            if (!in || tx < d.bounds.left || tx >= d.bounds.right || ty < d.bounds.top || ty >= d.bounds.bottom)
                continue;
            uint16_t c[3] = { (uint16_t)(p[0] * 0x101), (uint16_t)(p[1] * 0x101), (uint16_t)(p[2] * 0x101) };
            put_px(&d, tx - d.bounds.left, ty - d.bounds.top, qd_rgb_px(d.depth, d.ctab, c));
        }
    }
}

/* Tile a source span to fill a destination span. */
static void blit_tiled(const image *im, int sx, int sy, int sw, int sh, int dx, int dy, int dw, int dh, const hrgn *clip)
{
    if (sw <= 0 || sh <= 0)
        return;
    for (int y = 0; y < dh; y += sh)
        for (int x = 0; x < dw; x += sw)
            blit(im, sx, sy, dw - x < sw ? dw - x : sw, dh - y < sh ? dh - y : sh, dx + x, dy + y, clip);
}

/* Nine-slice: corners fixed, edges and middle tiled. */
static void blit_nine(const image *im, int corner, qrect r, const hrgn *clip)
{
    if (!im)
        return;
    int c = corner > 0 ? corner : im->w / 3;
    if (c * 2 > im->w)
        c = im->w / 2;
    int cy = c * 2 > im->h ? im->h / 2 : c;
    int w = r.right - r.left, h = r.bottom - r.top;
    int mw = im->w - 2 * c, mh = im->h - 2 * cy;
    blit(im, 0, 0, c, cy, r.left, r.top, clip);
    blit(im, im->w - c, 0, c, cy, r.right - c, r.top, clip);
    blit(im, 0, im->h - cy, c, cy, r.left, r.bottom - cy, clip);
    blit(im, im->w - c, im->h - cy, c, cy, r.right - c, r.bottom - cy, clip);
    blit_tiled(im, c, 0, mw, cy, r.left + c, r.top, w - 2 * c, cy, clip);
    blit_tiled(im, c, im->h - cy, mw, cy, r.left + c, r.bottom - cy, w - 2 * c, cy, clip);
    blit_tiled(im, 0, cy, c, mh, r.left, r.top + cy, c, h - 2 * cy, clip);
    blit_tiled(im, im->w - c, cy, c, mh, r.right - c, r.top + cy, c, h - 2 * cy, clip);
    blit_tiled(im, c, cy, mw, mh, r.left + c, r.top + cy, w - 2 * c, h - 2 * cy, clip);
}

static void port_clip(hrgn *clip) { qd_port_clip(qd_port(), clip); }

/* ---------------------------------------------------------------------- */
/* Window layout */

typedef struct {
    int16_t active_id, inactive_id, wnd_id, down_id;
} window_kind;

static bool kind_for(int var, window_kind *k)
{
    if (var & 0x200) { /* collapsed: the title bar alone */
        if (var & 0x100)
            *k = var & 8 ? (window_kind){ -14291, -14292, -14292, -14290 } : (window_kind){ -14299, -14300, -14300, -14298 };
        else
            *k = (window_kind){ -14331, -14332, -14332, -14330 };
        return true;
    }
    switch (var) {
    case 0: case 4: case 8: case 12: /* document windows */
        *k = (window_kind){ -14335, -14336, -14336, -14330 };
        return true;
    case 1: /* dBoxProc */
        *k = (window_kind){ -14327, -14328, -14328, 0 };
        return true;
    case 3: /* altDBoxProc: an alert */
        *k = (window_kind){ -14325, -14326, -14326, 0 };
        return true;
    case 5: /* movableDBoxProc */
        *k = (window_kind){ -14323, -14324, -14324, 0 };
        return true;
    default:
        break;
    }
    if (var & 0x100) { /* WDEF 124's floating windows: title on top, or at the side */
        *k = var & 8 ? (window_kind){ -14295, -14296, -14296, -14290 } : (window_kind){ -14303, -14304, -14304, -14298 };
        return true;
    }
    return false;
}

/* Lay out one side's segments along a length.  Writes (src0, src1, dst0,
 * dst1) for each segment; the title segment takes title_w if > 0. */
typedef struct {
    int type, s0, s1, d0, d1;
} placed;

static int layout(const seg_entry *e, int n, int sample_end, int start, int length, int title_w, placed *out)
{
    int count = 0, fixed = 0, stretch = 0;
    for (int i = 1; i < n; i++) {
        int s0 = e[i - 1].pos, s1 = e[i].pos > sample_end ? sample_end : e[i].pos;
        if (s1 <= s0)
            continue;
        out[count] = (placed){ e[i].type, s0, s1, 0, 0 };
        if (e[i].type == 8)
            stretch++;
        else if (e[i].type == 5 && title_w > 0)
            fixed += title_w;
        else
            fixed += s1 - s0;
        count++;
    }
    int origin = n ? e[0].pos : 0;
    int extra = length - fixed - (origin - start) * 0;
    int each = stretch ? (extra > 0 ? extra / stretch : 0) : 0, rem = stretch && extra > 0 ? extra % stretch : 0;
    int x = origin;
    for (int i = 0; i < count; i++) {
        int w;
        if (out[i].type == 8) {
            w = each + (rem-- > 0 ? 1 : 0);
        } else if (out[i].type == 5 && title_w > 0) {
            w = title_w;
        } else {
            w = out[i].s1 - out[i].s0;
        }
        out[i].d0 = x;
        out[i].d1 = x + w;
        x += w;
    }
    return count;
}

/* Insets of the frame around the content, from the sample. */
static bool insets(int var, int *l, int *t, int *r, int *b)
{
    window_kind k;
    if (!kind_for(var, &k))
        return false;
    wnd_desc w = wnd_for(k.wnd_id);
    const image *im = img(k.active_id);
    if (!w.valid || !im)
        return false;
    *l = w.part[0].left;
    *t = w.part[0].top;
    *r = im->w - w.part[0].right;
    *b = im->h - w.part[0].bottom;
    return true;
}

bool theme_window_insets(int var, int *l, int *t, int *r, int *b) { return theme_active() && loaded && insets(var, l, t, r, b); }

/* Where a sample x lands in a laid-out side. */
static int map_pos(const placed *p, int n, int s)
{
    for (int i = 0; i < n; i++)
        if (s >= p[i].s0 && s < p[i].s1)
            return p[i].d0 + (s - p[i].s0) * (p[i].d1 - p[i].d0 > 0 && p[i].type == 8 ? 1 : 1);
    return n ? p[n - 1].d1 : s;
}

static int title_width(gaddr w, const wnd_desc *wd)
{
    gaddr th = WindowRecord_titleHandle(w);
    if (!th || !rd32(th) || !wd->has_part[4])
        return 0;
    int n = rd8(rd32(th));
    if (!n)
        return 0;
    uint8_t s[256];
    gget(s, rd32(th) + 1, (uint32_t)n);
    gaddr port = qd_port();
    int16_t f = GrafPort_txFont(port), sz = GrafPort_txSize(port);
    uint8_t face = GrafPort_txFace(port);
    GrafPort_set_txFont(port, 0);
    GrafPort_set_txSize(port, 12);
    GrafPort_set_txFace(port, 0);
    int tw = qd_text_width(port, s, n);
    GrafPort_set_txFont(port, f);
    GrafPort_set_txSize(port, sz);
    GrafPort_set_txFace(port, face);
    int sample = wd->part[4].right - wd->part[4].left;
    return tw + 12 > sample ? tw + 12 : sample;
}

/* The title bar parts of a laid-out window, in global coordinates. */
typedef struct {
    placed top[24], bottom[24], left[24], right[24];
    int ntop, nbottom, nleft, nright;
    int ox, oy; /* structure origin */
    int W, H;
    wnd_desc wd;
    window_kind k;
    const image *sample;
} frame;

static bool frame_for(gaddr w, int var, qrect c, bool active, frame *f)
{
    memset(f, 0, sizeof *f);
    if (!kind_for(var, &f->k))
        return false;
    f->wd = wnd_for(f->k.wnd_id);
    f->sample = img(active ? f->k.active_id : f->k.inactive_id);
    if (!f->sample)
        f->sample = img(f->k.active_id);
    if (!f->wd.valid || !f->sample)
        return false;
    const wnd_desc *wd = &f->wd;
    int l = wd->part[0].left, t = wd->part[0].top;
    int r = f->sample->w - wd->part[0].right, b = f->sample->h - wd->part[0].bottom;
    f->ox = c.left - l;
    f->oy = c.top - t;
    f->W = (c.right - c.left) + l + r;
    f->H = (c.bottom - c.top) + t + b;
    int tw = title_width(w, wd);
    f->ntop = layout(wd->side[0], wd->nside[0], f->sample->w, 0, f->W, tw, f->top);
    int bstart = wd->nside[1] ? wd->side[1][0].pos : 0;
    f->nbottom = layout(wd->side[1], wd->nside[1], f->sample->w, 0, f->W - 2 * bstart, 0, f->bottom);
    int vstart = wd->nside[2] ? wd->side[2][0].pos : t;
    f->nleft = layout(wd->side[2], wd->nside[2], wd->part[0].bottom, vstart, (c.bottom - c.top), 0, f->left);
    f->nright = layout(wd->side[3], wd->nside[3], wd->part[0].bottom, vstart, (c.bottom - c.top), 0, f->right);
    return true;
}

static qrect widget_rect(const frame *f, int part)
{
    qrect s = f->wd.part[part];
    int x = map_pos(f->top, f->ntop, s.left);
    return (qrect){ (int16_t)(f->oy + s.top), (int16_t)(f->ox + x), (int16_t)(f->oy + s.bottom),
                    (int16_t)(f->ox + x + (s.right - s.left)) };
}

/* Draw a laid-out band of the sample: rows [sy0, sy1) of the sample along
 * a horizontal layout at target y. */
static void draw_hband(const frame *f, const placed *p, int n, int sy0, int sy1, int ty, const hrgn *clip)
{
    for (int i = 0; i < n; i++) {
        int sw = p[i].s1 - p[i].s0, dw = p[i].d1 - p[i].d0;
        if (p[i].type == 8 || (p[i].type == 5 && dw != sw))
            blit_tiled(f->sample, p[i].s0, sy0, sw, sy1 - sy0, f->ox + p[i].d0, ty, dw, sy1 - sy0, clip);
        else
            blit(f->sample, p[i].s0, sy0, sw, sy1 - sy0, f->ox + p[i].d0, ty, clip);
    }
}

static void draw_vband(const frame *f, const placed *p, int n, int sx0, int sx1, int tx, int content_top, const hrgn *clip)
{
    for (int i = 0; i < n; i++) {
        int sh = p[i].s1 - p[i].s0, dh = p[i].d1 - p[i].d0;
        if (p[i].type == 8)
            blit_tiled(f->sample, sx0, p[i].s0, sx1 - sx0, sh, tx, content_top + p[i].d0 - f->wd.part[0].top, sx1 - sx0, dh, clip);
        else
            blit(f->sample, sx0, p[i].s0, sx1 - sx0, sh, tx, content_top + p[i].d0 - f->wd.part[0].top, clip);
    }
}

/* Cover an absent widget with the title bar's stretch pattern. */
static void cover_widget(const frame *f, qrect wr, const hrgn *clip)
{
    for (int i = 0; i < f->ntop; i++)
        if (f->top[i].type == 8) {
            int sw = f->top[i].s1 - f->top[i].s0;
            blit_tiled(f->sample, f->top[i].s0, wr.top - f->oy, sw, wr.bottom - wr.top, wr.left, wr.top,
                       wr.right - wr.left, wr.bottom - wr.top, clip);
            return;
        }
}

#define MAX_DOWN 8
static struct {
    gaddr w;
    int part;
} down[MAX_DOWN];

static bool is_down(gaddr w, int part)
{
    for (int i = 0; i < MAX_DOWN; i++)
        if (down[i].w == w && down[i].part == part)
            return true;
    return false;
}

static bool toggle_down(gaddr w, int part)
{
    for (int i = 0; i < MAX_DOWN; i++)
        if (down[i].w == w && down[i].part == part) {
            down[i].w = 0;
            return false;
        }
    for (int i = 0; i < MAX_DOWN; i++)
        if (!down[i].w) {
            down[i].w = w;
            down[i].part = part;
            return true;
        }
    return false;
}

static void draw_widget(const frame *f, gaddr w, int part, bool present, bool pressed, const hrgn *clip)
{
    if (!f->wd.has_part[part])
        return;
    qrect wr = widget_rect(f, part);
    if (!present) {
        cover_widget(f, wr, clip);
        return;
    }
    const image *dn = f->k.down_id ? img(f->k.down_id) : NULL;
    if (pressed && dn) {
        int cw = dn->w / 3;
        blit(dn, (part - 1) * cw, 0, cw, dn->h, wr.left, wr.top, clip);
    } else {
        qrect s = f->wd.part[part];
        blit(f->sample, s.left, s.top, s.right - s.left, s.bottom - s.top, wr.left, wr.top, clip);
    }
}

/* Average luminance of the title area: dark titles get white text. */
static bool dark_title(const frame *f)
{
    qrect s = f->wd.part[4];
    long sum = 0, n = 0;
    for (int y = s.top; y < s.bottom; y++)
        for (int x = s.left; x < s.right; x++) {
            if (x < 0 || y < 0 || x >= f->sample->w || y >= f->sample->h)
                continue;
            const uint8_t *p = f->sample->rgba + ((size_t)y * (size_t)f->sample->w + (size_t)x) * 4;
            sum += p[0] * 30 + p[1] * 59 + p[2] * 11;
            n++;
        }
    return n && sum / n / 100 < 110;
}

/* A run of racing stripes w wide from the scheme's stripe icon: its first
 * and last columns are the stripes' ends (Platinum's bevels), drawn once
 * at each end; the columns between them tile the rest. */
static void blit_stripes(const image *st, int x, int y, int w, const hrgn *clip)
{
    if (st->w < 3 || w < 3) {
        blit_tiled(st, 0, 0, st->w, st->h, x, y, w, st->h, clip);
        return;
    }
    blit(st, 0, 0, 1, st->h, x, y, clip);
    blit_tiled(st, 1, 0, st->w - 2, st->h, x + 1, y, w - 2, st->h, clip);
    blit(st, st->w - 1, 0, 1, st->h, x + w - 1, y, clip);
}

/* Kaleidoscope 1.x: a window icon (-14332 active, -14336 inactive) is a
 * map of the colours of System 7's colour title bar: its outer ring the
 * frame, then the bar's light top and left edges and dark bottom and
 * right ones round its colour, a pixel of the title's colour (row 3),
 * and the close box's well, frame and face in its middle. */
static bool k1_rgb(const image *im, int x, int y, uint16_t out[3])
{
    if (!im || x >= im->w || y >= im->h)
        return false;
    const uint8_t *p = im->rgba + ((size_t)y * (size_t)im->w + (size_t)x) * 4;
    for (int i = 0; i < 3; i++)
        out[i] = (uint16_t)(p[i] * 0x101);
    return p[3] != 0;
}

static void k1_fill(const image *im, int ix, int iy, qrect r)
{
    uint16_t c[3];
    if (r.right > r.left && r.bottom > r.top && k1_rgb(im, ix, iy, c))
        ap_fill(r, c);
}

/* A close or zoom box from the icon's: a well 13 square (dark top and
 * left, light bottom and right), the box's frame, a face lit at its top
 * left and shaded at its bottom right. */
static void k1_box(const image *im, int x, int y, bool zoom)
{
    k1_fill(im, 4, 4, (qrect){ (int16_t)y, (int16_t)x, (int16_t)(y + 1), (int16_t)(x + 12) });
    k1_fill(im, 4, 4, (qrect){ (int16_t)y, (int16_t)x, (int16_t)(y + 12), (int16_t)(x + 1) });
    k1_fill(im, 11, 5, (qrect){ (int16_t)(y + 1), (int16_t)(x + 12), (int16_t)(y + 13), (int16_t)(x + 13) });
    k1_fill(im, 5, 11, (qrect){ (int16_t)(y + 12), (int16_t)(x + 1), (int16_t)(y + 13), (int16_t)(x + 13) });
    qrect b = { (int16_t)(y + 1), (int16_t)(x + 1), (int16_t)(y + 12), (int16_t)(x + 12) };
    k1_fill(im, 5, 5, b);
    qrect f = { (int16_t)(b.top + 1), (int16_t)(b.left + 1), (int16_t)(b.bottom - 1), (int16_t)(b.right - 1) };
    k1_fill(im, 6, 6, f);
    k1_fill(im, 7, 7, (qrect){ (int16_t)(f.top + 1), (int16_t)(f.left + 1), (int16_t)(f.top + 2), (int16_t)(f.right - 2) });
    k1_fill(im, 7, 7, (qrect){ (int16_t)(f.top + 1), (int16_t)(f.left + 1), (int16_t)(f.bottom - 2), (int16_t)(f.left + 2) });
    k1_fill(im, 9, 9, (qrect){ (int16_t)(f.bottom - 1), (int16_t)(f.left + 1), f.bottom, f.right });
    k1_fill(im, 9, 9, (qrect){ (int16_t)(f.top + 1), (int16_t)(f.right - 1), f.bottom, f.right });
    k1_fill(im, 8, 8, (qrect){ (int16_t)(f.bottom - 2), (int16_t)(f.right - 2), (int16_t)(f.bottom - 1), (int16_t)(f.right - 1) });
    if (zoom) { /* the small box in its top left */
        qrect z = { b.top, b.left, (int16_t)(b.top + 6), (int16_t)(b.left + 7) };
        k1_fill(im, 5, 5, (qrect){ z.top, z.left, (int16_t)(z.top + 1), z.right });
        k1_fill(im, 5, 5, (qrect){ z.top, (int16_t)(z.right - 1), z.bottom, z.right });
        k1_fill(im, 5, 5, (qrect){ (int16_t)(z.bottom - 1), z.left, z.bottom, z.right });
    }
}

/* The scheme's icons for the boxes in a title bar ('ics8'): a document's
 * close and zoom boxes (-14336, -14334; pressed -14333, -14331) and a
 * floating window's (-14320, -14318; pressed -14317, -14315). */
static const image *k1_box_icon(bool small, int part, bool pressed)
{
    static const int16_t ids[2][2][2] = { { { -14336, -14333 }, { -14334, -14331 } },
                                          { { -14320, -14317 }, { -14318, -14315 } } };
    return ics(ids[small][part == 2][pressed]);
}

/* A box from its icon, pressed or not, at (x, y): false without one. */
static bool k1_icon_box(gaddr w, bool small, int part, int x, int y, const hrgn *clip)
{
    const image *im = k1_box_icon(small, part, is_down(w, part));
    if (!im)
        return false;
    blit(im, 0, 0, im->w, im->h, x, y, clip);
    return true;
}

/* A box pressed or let go (WDEF messages wInGoAway, wInZoomIn and Out):
 * the scheme's pressed icon, or its normal one. */
bool theme_press_box(gaddr w, bool small, int part, int x, int y)
{
    if (!theme_active() || !loaded || !k1 || !k1_box_icon(small, part, false) || !k1_box_icon(small, part, true))
        return false;
    toggle_down(w, part);
    hrgn clip;
    hrgn_init(&clip);
    port_clip(&clip);
    k1_icon_box(w, small, part, x, y, &clip);
    hrgn_free(&clip);
    return true;
}

/* A rectangle's edges in two colours of a map: light ones along its top
 * and left, dark ones along its bottom and right, and the corners where
 * they meet (top right, bottom left) in theirs. */
static void k1_bevel(const image *m, qrect r, const int light[2], const int dark[2], const int tr[2], const int bl[2])
{
    int16_t t = r.top, l = r.left, b = r.bottom, rt = r.right;
    k1_fill(m, light[0], light[1], (qrect){ t, l, (int16_t)(t + 1), (int16_t)(rt - 1) });
    k1_fill(m, light[0], light[1], (qrect){ t, l, (int16_t)(b - 1), (int16_t)(l + 1) });
    k1_fill(m, dark[0], dark[1], (qrect){ (int16_t)(b - 1), (int16_t)(l + 1), b, rt });
    k1_fill(m, dark[0], dark[1], (qrect){ (int16_t)(t + 1), (int16_t)(rt - 1), b, rt });
    k1_fill(m, tr[0], tr[1], (qrect){ t, (int16_t)(rt - 1), (int16_t)(t + 1), rt });
    k1_fill(m, bl[0], bl[1], (qrect){ (int16_t)(b - 1), l, b, (int16_t)(l + 1) });
}

static qrect outset(qrect r, int n)
{
    return (qrect){ (int16_t)(r.top - n), (int16_t)(r.left - n), (int16_t)(r.bottom + n), (int16_t)(r.right + n) };
}

/* A dialog box's 8-pixel frame (dBoxProc) from the dialog map, as its
 * rings run from the outside in: the outline, the light and dark edges,
 * four of the fill, the well round the content (dark at the top and left,
 * light at the bottom and right) and the inner outline. */
static void k1_dialog_frame(const image *m, qrect c)
{
    qrect o = outset(c, 8);
    static const int lt[2] = { 1, 1 }, dk[2] = { 14, 2 }, tr[2] = { 14, 1 }, bl[2] = { 1, 14 };
    static const int wl[2] = { 4, 4 }, wd[2] = { 11, 5 }, wtr[2] = { 11, 4 }, wbl[2] = { 4, 11 };
    static const int ol[2] = { 0, 0 }, in[2] = { 5, 5 };
    k1_bevel(m, o, ol, ol, ol, ol);
    k1_bevel(m, outset(c, 7), lt, dk, tr, bl);
    qrect f = outset(c, 6), g = outset(c, 2);
    k1_fill(m, 2, 2, (qrect){ f.top, f.left, g.top, f.right });
    k1_fill(m, 2, 2, (qrect){ g.bottom, f.left, f.bottom, f.right });
    k1_fill(m, 2, 2, (qrect){ g.top, f.left, g.bottom, g.left });
    k1_fill(m, 2, 2, (qrect){ g.top, g.right, g.bottom, f.right });
    k1_bevel(m, g, wl, wd, wtr, wbl);
    k1_bevel(m, outset(c, 1), in, in, in, in);
}

/* A window kind's map and racing stripes: documents, dialog boxes and
 * movable modal ones (the dialog's), and altDBoxProc's (the alert's). */
static bool k1_kind(int var, bool hilited, const image **map, const image **st)
{
    switch (var) {
    case 0: case 4: case 8: case 12:
        *map = img(hilited ? -14332 : -14336);
        *st = img(-14331);
        return true;
    case 1: case 5:
        *map = img(hilited ? -14326 : -14328);
        *st = img(-14325);
        break;
    case 3:
        *map = img(hilited ? -14322 : -14324);
        *st = img(-14321);
        break;
    default:
        return false;
    }
    if (!*map) /* a scheme from before the dialogs had theirs */
        *map = img(hilited ? -14332 : -14336);
    if (!*st)
        *st = img(-14331);
    return true;
}

/* After the classic frame is drawn: a dialog box's frame, or the title
 * bar in the scheme's colours with its racing stripes, boxes and title. */
void theme_decorate_window(gaddr w, int var, qrect c, bool hilited, bool goaway, bool zoom)
{
    const image *map, *st;
    if (!theme_active() || !k1 || !k1_kind(var, hilited, &map, &st))
        return;
    if (var == 1 || var == 3) {
        if (var == 1 && map && ap_in_color())
            k1_dialog_frame(map, c);
        return;
    }
    qrect t = { (int16_t)(c.top - 18), c.left, (int16_t)(c.top - 1), c.right };
    if (map) {
        k1_fill(map, 2, 2, t);
        k1_fill(map, 1, 1, (qrect){ t.top, t.left, (int16_t)(t.top + 1), (int16_t)(t.right - 1) });
        k1_fill(map, 1, 1, (qrect){ t.top, t.left, (int16_t)(t.bottom - 1), (int16_t)(t.left + 1) });
        k1_fill(map, 14, 2, (qrect){ (int16_t)(t.top + 1), (int16_t)(t.right - 1), t.bottom, t.right });
        k1_fill(map, 2, 14, (qrect){ (int16_t)(t.bottom - 1), (int16_t)(t.left + 1), t.bottom, (int16_t)(t.right - 1) });
        k1_fill(map, 14, 1, (qrect){ t.top, (int16_t)(t.right - 1), (int16_t)(t.top + 1), t.right });
        k1_fill(map, 1, 14, (qrect){ (int16_t)(t.bottom - 1), t.left, t.bottom, (int16_t)(t.left + 1) });
    }
    hrgn clip;
    hrgn_init(&clip);
    port_clip(&clip);
    int top = t.top + 3; /* the classic title bar's stripe rows */
    int x0 = c.left + 2, x1 = c.right - 2;
    int tw = 0, n = 0;
    uint8_t s[256];
    gaddr th = WindowRecord_titleHandle(w);
    if (th && rd32(th) && (n = rd8(rd32(th))) > 0) {
        gget(s, rd32(th) + 1, (uint32_t)n);
        gaddr port = qd_port();
        GrafPort_set_txFont(port, 0);
        GrafPort_set_txSize(port, 12);
        GrafPort_set_txFace(port, 0);
        tw = qd_text_width(port, s, n);
        if (tw > c.right - c.left - 64)
            tw = c.right - c.left - 64;
    }
    int tx = c.left + (c.right - c.left - tw) / 2;
    if (hilited && st) {
        int cuts[3][2] = { { goaway ? c.left + 7 : 0, goaway ? c.left + 21 : 0 },
                           { n ? tx - 6 : 0, n ? tx + tw + 6 : 0 },
                           { zoom ? c.right - 22 : 0, zoom ? c.right - 7 : 0 } };
        int x = x0;
        for (int k = 0; k <= 3; k++) {
            int end = k < 3 && cuts[k][1] ? cuts[k][0] : (k == 3 ? x1 : x);
            if (k < 3 && !cuts[k][1])
                continue;
            if (end > x)
                blit_stripes(st, x, top, end - x, &clip);
            if (k < 3)
                x = cuts[k][1];
        }
    }
    if (hilited && goaway && !k1_icon_box(w, false, 1, c.left + 7, t.top + 2, &clip) && map)
        k1_box(map, c.left + 7, t.top + 2, false);
    if (hilited && zoom && !k1_icon_box(w, false, 2, c.right - 21, t.top + 2, &clip) && map)
        k1_box(map, c.right - 21, t.top + 2, true);
    if (n && map) {
        uint16_t col[3];
        if (!k1_rgb(map, 7, 3, col))
            col[0] = col[1] = col[2] = 0;
        gaddr port = qd_port();
        GrafPort_set_txMode(port, 1);
        tb_MoveTo((int16_t)tx, (int16_t)(t.top + 13));
        qd_set_fg_override(col);
        qd_draw_text(port, s, n);
        qd_set_fg_override(NULL);
    }
    hrgn_free(&clip);
}

/* A floating window's (WDEF 124's) title bar, after the classic one is
 * drawn: from the utility map (-14316 active, -14320 inactive; with the
 * title at the side -14315 and -14319, the same turned), its fill inside a
 * light top and left and a dark right edge, the racing stripes (-14314,
 * or -14318 at the side) tiled between the boxes and round the title, the
 * boxes from their icons, and the title in the map's text colour. */
static bool k1_upx(const image *m, bool side, int a, int b, uint16_t out[3])
{
    return k1_rgb(m, side ? b : a, side ? a : b, out);
}

static void k1_ufill(const image *m, bool side, int a, int b, qrect r)
{
    uint16_t c[3];
    if (r.right > r.left && r.bottom > r.top && k1_upx(m, side, a, b, c))
        ap_fill(r, c);
}

void theme_decorate_float(gaddr w, int var, qrect bar, bool hilited, bool goaway, bool zoom)
{
    if (!theme_active() || !loaded || !k1 || !ap_in_color())
        return;
    bool side = (var & 8) != 0;
    const image *m = img(side ? (hilited ? -14315 : -14319) : (hilited ? -14316 : -14320));
    if (!m || m->w < 12 || m->h < 12)
        return;
    /* inside the outline: along the bar from a to a1, across it from b to b1 */
    qrect in = { (int16_t)(bar.top + 1), (int16_t)(bar.left + 1), (int16_t)(side ? bar.bottom - 1 : bar.bottom),
                 (int16_t)(side ? bar.right : bar.right - 1) };
    k1_ufill(m, side, 5, 2, in);
    if (side) {
        k1_ufill(m, side, 5, 1, (qrect){ in.top, in.left, in.bottom, (int16_t)(in.left + 1) });
        k1_ufill(m, side, 1, 2, (qrect){ in.top, in.left, (int16_t)(in.top + 1), in.right });
        k1_ufill(m, side, 10, 2, (qrect){ (int16_t)(in.bottom - 1), (int16_t)(in.left + 1), in.bottom, in.right });
    } else {
        k1_ufill(m, side, 5, 1, (qrect){ in.top, in.left, (int16_t)(in.top + 1), in.right });
        k1_ufill(m, side, 1, 2, (qrect){ in.top, in.left, in.bottom, (int16_t)(in.left + 1) });
        k1_ufill(m, side, 10, 2, (qrect){ (int16_t)(in.top + 1), (int16_t)(in.right - 1), in.bottom, in.right });
    }
    hrgn clip;
    hrgn_init(&clip);
    port_clip(&clip);
    /* the boxes' places along the bar, and the title's */
    int a0 = side ? in.top : in.left, a1 = side ? in.bottom : in.right;
    int close_at = a0 + 1, zoom_at = a1 - 10;
    int n = 0, tw = 0, tx = 0;
    uint8_t s[256];
    gaddr th = WindowRecord_titleHandle(w);
    gaddr port = qd_port();
    if (!side && th && rd32(th) && (n = rd8(rd32(th))) > 0) {
        gget(s, rd32(th) + 1, (uint32_t)n);
        GrafPort_set_txFont(port, 3);
        GrafPort_set_txSize(port, 9);
        GrafPort_set_txFace(port, 0);
        tw = qd_text_width(port, s, n);
        if (tw > bar.right - bar.left - 30)
            n = 0; /* as the classic one: no room, no title */
        tx = bar.left + (bar.right - bar.left - tw) / 2;
    }
    const image *st = side ? img(-14318) : NULL;
    if (!st)
        st = img(-14314);
    if (hilited && st) {
        int cuts[3][2] = { { goaway ? close_at - 1 : 0, goaway ? close_at + 11 : 0 },
                           { n ? tx - 4 : 0, n ? tx + tw + 4 : 0 },
                           { zoom ? zoom_at - 1 : 0, zoom ? zoom_at + 11 : 0 } };
        int a = a0 + 1;
        for (int k = 0; k <= 3; k++) {
            if (k < 3 && !cuts[k][1])
                continue;
            int end = k < 3 ? cuts[k][0] : a1 - 1;
            if (end > a) {
                if (side)
                    blit_tiled(st, 0, 0, st->w, st->h, in.left + 1, a, in.right - in.left - 2, end - a, &clip);
                else
                    blit_tiled(st, 0, 0, st->w, st->h, a, in.top + 1, end - a, in.bottom - in.top - 1, &clip);
            }
            if (k < 3)
                a = cuts[k][1];
        }
    }
    for (int part = 1; part <= 2 && hilited; part++) {
        if (part == 1 ? !goaway : !zoom)
            continue;
        int at = part == 1 ? close_at : zoom_at;
        const image *im = k1_box_icon(true, part, is_down(w, part));
        if (im)
            blit(im, 0, 0, im->w, im->h, side ? in.left : at, side ? at : in.top, &clip);
    }
    if (n) {
        uint16_t col[3];
        if (!k1_upx(m, side, 5, 3, col))
            col[0] = col[1] = col[2] = 0;
        GrafPort_set_txMode(port, 1);
        tb_MoveTo((int16_t)tx, (int16_t)(bar.top + 9));
        qd_set_fg_override(col);
        qd_draw_text(port, s, n);
        qd_set_fg_override(NULL);
    }
    hrgn_free(&clip);
}

/* Where a floating window's box icon goes, for theme_press_box. */
void theme_float_box_at(int var, qrect bar, int part, int *x, int *y)
{
    bool side = (var & 8) != 0;
    int a0 = side ? bar.top + 1 : bar.left + 1, a1 = side ? bar.bottom - 1 : bar.right - 1;
    int at = part == 1 ? a0 + 1 : a1 - 10;
    *x = side ? bar.left + 1 : at;
    *y = side ? at : bar.top + 1;
}
bool theme_draw_window(gaddr w, int var, qrect c, bool hilited, bool goaway, bool zoom, int param)
{
    if (appearance_theme()) {
        if (param >= 4 && param <= 6) /* a box pressed or released */
            toggle_down(w, param == 4 ? 1 : 2);
        uint32_t pressed = (is_down(w, 1) ? THME_CLOSE : 0) | (is_down(w, 2) ? THME_ZOOM : 0);
        return thme_draw_window(w, var, c, hilited, goaway, zoom, pressed);
    }
    if (!theme_active() || k1)
        return false;
    frame f;
    if (!frame_for(w, var, c, hilited, &f))
        return false;
    hrgn clip;
    hrgn_init(&clip);
    port_clip(&clip);
    if (param >= 4 && param <= 6) { /* a box pressed or released */
        int part = param == 4 ? 1 : 2;
        bool d = toggle_down(w, part);
        draw_widget(&f, w, part, true, d, &clip);
        hrgn_free(&clip);
        return true;
    }
    int t = f.wd.part[0].top, cb = f.wd.part[0].bottom;
    /* Top band (rows above the content), bottom band, sides. */
    draw_hband(&f, f.top, f.ntop, 0, t, f.oy, &clip);
    int bstart = f.wd.nside[1] ? f.wd.side[1][0].pos : 0;
    for (int i = 0; i < f.nbottom; i++) {
        placed p = f.bottom[i];
        int sw = p.s1 - p.s0, dw = p.d1 - p.d0;
        int ty = c.bottom, sh = f.sample->h - cb;
        if (p.type == 8)
            blit_tiled(f.sample, p.s0, cb, sw, sh, f.ox + bstart + (p.d0 - bstart), ty, dw, sh, &clip);
        else
            blit(f.sample, p.s0, cb, sw, sh, f.ox + bstart + (p.d0 - bstart), ty, &clip);
    }
    /* Bottom corners outside the bottom list (e.g. a body narrower than the title bar). */
    draw_vband(&f, f.left, f.nleft, 0, f.wd.part[0].left, f.ox, c.top, &clip);
    draw_vband(&f, f.right, f.nright, f.wd.part[0].right, f.sample->w, c.right, c.top, &clip);
    /* Widgets and title. */
    if (f.wd.has_part[1])
        draw_widget(&f, w, 1, goaway, is_down(w, 1), &clip);
    if (f.wd.has_part[2])
        draw_widget(&f, w, 2, zoom, is_down(w, 2), &clip);
    if (f.wd.has_part[3])
        draw_widget(&f, w, 3, !(var & 0x100) ? (var & 0xFF) == 0 || (var & 0xFF) == 4 || (var & 0xFF) == 8 ||
                                                     (var & 0xFF) == 12 : true,
                    false, &clip); /* the collapse box */
    gaddr th = WindowRecord_titleHandle(w);
    bool floating = var & 0x100;
    if (f.wd.has_part[4] && th && rd32(th) && rd8(rd32(th)) && !(floating && (var & 8))) {
        int n = rd8(rd32(th));
        uint8_t s[256];
        gget(s, rd32(th) + 1, (uint32_t)n);
        gaddr port = qd_port();
        GrafPort_set_txFont(port, floating ? 3 : 0);
        GrafPort_set_txSize(port, floating ? 9 : 12);
        GrafPort_set_txFace(port, 0);
        GrafPort_set_txMode(port, 1);
        qrect tr = widget_rect(&f, 4);
        int tw = qd_text_width(port, s, n);
        int x = tr.left + (tr.right - tr.left - tw) / 2;
        for (int i = 0; i < f.ntop; i++)
            if (f.top[i].type == 5)
                x = f.ox + (f.top[i].d0 + f.top[i].d1) / 2 - tw / 2;
        tb_MoveTo((int16_t)x, (int16_t)(tr.top + (tr.bottom - tr.top) / 2 + 4));
        uint16_t col[3];
        bool dark = dark_title(&f);
        uint16_t v = dark ? 0xFFFF : 0;
        if (!hilited)
            v = dark ? 0xBBBB : 0x7777;
        col[0] = col[1] = col[2] = v;
        qd_set_fg_override(col);
        qd_draw_text(port, s, n);
        qd_set_fg_override(NULL);
    }
    hrgn_free(&clip);
    return true;
}

/* The structure region: every opaque pixel of the composed frame plus the content. */
bool theme_window_region(gaddr w, int var, qrect c, hrgn *out)
{
    if (appearance_theme())
        return thme_window_region(w, var, c, WindowRecord_goAwayFlag(w) != 0, window_zoom(w, var), out);
    if (!theme_active() || k1)
        return false;
    frame f;
    if (!frame_for(w, var, c, true, &f))
        return false;
    hrgn_init(out);
    hrgn_rect(out, (qrect){ (int16_t)f.oy, (int16_t)f.ox, (int16_t)(f.oy + f.H), (int16_t)(f.ox + f.W) });
    /* Cut away the transparent pixels of the top band and its corners. */
    int t = f.wd.part[0].top;
    hrgn cut;
    hrgn_init(&cut);
    for (int y = 0; y < t; y++) {
        for (int i = 0; i < f.ntop; i++) {
            placed p = f.top[i];
            int sw = p.s1 - p.s0;
            for (int dx = p.d0; dx < p.d1; dx++) {
                int sx = p.s0 + (sw ? (dx - p.d0) % sw : 0);
                const uint8_t *px = f.sample->rgba + ((size_t)y * (size_t)f.sample->w + (size_t)sx) * 4;
                if (!px[3]) {
                    hrgn r;
                    hrgn_init(&r);
                    hrgn_rect(&r, (qrect){ (int16_t)(f.oy + y), (int16_t)(f.ox + dx), (int16_t)(f.oy + y + 1),
                                           (int16_t)(f.ox + dx + 1) });
                    hrgn_op(&cut, &cut, &r, RGN_UNION);
                    hrgn_free(&r);
                }
            }
        }
    }
    /* Side margins outside the sides' sample columns (e.g. indented bodies). */
    for (int y = t; y < f.sample->h; y++) {
        for (int sx = 0; sx < f.sample->w; sx++) {
            if (sx >= f.wd.part[0].left && sx < f.wd.part[0].right)
                continue;
            const uint8_t *px = f.sample->rgba + ((size_t)y * (size_t)f.sample->w + (size_t)sx) * 4;
            if (px[3])
                continue;
            int dx = sx < f.wd.part[0].left ? sx : f.W - (f.sample->w - sx);
            int y0 = y < f.wd.part[0].bottom ? f.oy + t + (y - t) : f.oy + f.H - (f.sample->h - y);
            int y1 = y < f.wd.part[0].bottom ? f.oy + f.H - (f.sample->h - f.wd.part[0].bottom) : y0 + 1;
            if (y < f.wd.part[0].bottom && y != t)
                continue; /* one span covers the whole side */
            hrgn r;
            hrgn_init(&r);
            hrgn_rect(&r, (qrect){ (int16_t)y0, (int16_t)(f.ox + dx), (int16_t)y1, (int16_t)(f.ox + dx + 1) });
            hrgn_op(&cut, &cut, &r, RGN_UNION);
            hrgn_free(&r);
        }
    }
    hrgn_op(out, out, &cut, RGN_DIFF);
    hrgn_free(&cut);
    return true;
}

/* Hit testing: 1 close, 2 zoom, 3 collapse, 4 title/drag, 0 none. */
int theme_window_hit(gaddr w, int var, qrect c, int h, int v)
{
    if (appearance_theme())
        return thme_window_hit(w, var, c, WindowRecord_goAwayFlag(w) != 0, window_zoom(w, var), h, v);
    frame f;
    if (!theme_active() || k1 || !frame_for(w, var, c, true, &f))
        return -1;
    for (int part = 1; part <= 3; part++) {
        if (!f.wd.has_part[part])
            continue;
        qrect r = widget_rect(&f, part);
        if (h >= r.left && h < r.right && v >= r.top && v < r.bottom)
            return part;
    }
    if (h >= f.ox && h < f.ox + f.W && v >= f.oy && v < f.oy + f.H)
        return 4;
    return 0;
}

/* ---------------------------------------------------------------------- */
/* Controls */

/* A Kaleidoscope 1.x scheme's (below, with its menus). */
static bool k1_button(qrect r, const uint8_t *title, int n, bool pressed, bool disabled);
static bool k1_check(qrect box, bool radio, bool on, bool pressed, bool disabled);
static bool k1_scrollbar(qrect r, bool vertical, int hilite, bool enabled, bool active, qrect thumb);

bool theme_draw_grow(qrect c, bool active, bool small)
{
    if (appearance_theme())
        return thme_draw_grow(c, active, small);
    if (!theme_active())
        return false;
    /* A Kaleidoscope 1.x scheme's floating windows have their own, 16 square. */
    const image *im = k1 && small ? img(active ? -14313 : -14317) : NULL;
    if (im) {
        hrgn clip;
        hrgn_init(&clip);
        port_clip(&clip);
        blit(im, 0, 0, im->w, im->h, c.right - 15, c.bottom - 15, &clip);
        hrgn_free(&clip);
        return true;
    }
    im = img(k1 ? (active ? -14330 : -14334) : (active ? -14333 : -14334));
    if (!im)
        return false;
    hrgn clip;
    hrgn_init(&clip);
    port_clip(&clip);
    /* Widen the clip to the window's frame: the grow box overlaps it. */
    if (k1)
        blit(im, 0, 0, im->w, im->h, c.right - 16, c.bottom - 16, &clip);
    else
        blit(im, 0, 0, im->w, im->h, c.right - 15, c.bottom - 15, &clip);
    hrgn_free(&clip);
    return true;
}

bool theme_draw_button(qrect r, const uint8_t *title, int n, bool pressed, bool disabled)
{
    if (appearance_theme()) {
        if (!thme_push_button(r, disabled ? 0 : pressed ? 2 : 1, false))
            return false;
        gaddr fi = tb_NewPtr(8, false, false);
        tb_GetFontInfo(fi);
        int asc = (int16_t)rd16(fi), desc = (int16_t)rd16(fi + 2);
        tb_DisposePtr(fi);
        gaddr port = qd_port();
        int tw = qd_text_width(port, title, n);
        tb_MoveTo((int16_t)(r.left + (r.right - r.left - tw) / 2), (int16_t)(r.top + (r.bottom - r.top + asc - desc) / 2));
        uint16_t col[3] = { 0, 0, 0 };
        if (!thme_text_rgb(disabled ? 13 : pressed ? 14 : 12, col) && disabled)
            col[0] = col[1] = col[2] = 0x8888;
        qd_set_fg_override(col);
        qd_draw_text(port, title, n);
        qd_set_fg_override(NULL);
        return true;
    }
    if (!theme_active())
        return false;
    if (k1)
        return k1_button(r, title, n, pressed, disabled);
    int16_t id = disabled ? -10240 : pressed ? -10238 : -10239;
    const image *im = img(id);
    if (!im)
        return false;
    cinf_desc ci = cinf_for(id);
    hrgn clip;
    hrgn_init(&clip);
    port_clip(&clip);
    blit_nine(im, ci.valid ? ci.corner : 4, r, &clip);
    hrgn_free(&clip);
    gaddr port = qd_port();
    gaddr fi = tb_NewPtr(8, false, false);
    tb_GetFontInfo(fi);
    int asc = (int16_t)rd16(fi), desc = (int16_t)rd16(fi + 2);
    tb_DisposePtr(fi);
    int tw = qd_text_width(port, title, n);
    tb_MoveTo((int16_t)(r.left + (r.right - r.left - tw) / 2), (int16_t)(r.top + (r.bottom - r.top + asc - desc) / 2));
    uint16_t col[3] = { 0, 0, 0 };
    if (ci.valid && ci.text_x >= 0 && ci.text_y >= 0 && ci.text_x < im->w && ci.text_y < im->h) {
        const uint8_t *p = im->rgba + ((size_t)ci.text_y * (size_t)im->w + (size_t)ci.text_x) * 4;
        col[0] = (uint16_t)(p[0] * 0x101);
        col[1] = (uint16_t)(p[1] * 0x101);
        col[2] = (uint16_t)(p[2] * 0x101);
    } else if (disabled) {
        col[0] = col[1] = col[2] = 0x8888;
    }
    qd_set_fg_override(col);
    qd_draw_text(port, title, n);
    qd_set_fg_override(NULL);
    return true;
}

bool theme_draw_check(qrect box, bool radio, bool on, bool pressed, bool disabled)
{
    if (appearance_theme())
        return thme_check_box(box, radio, on ? 1 : 0, disabled ? 0 : pressed ? 2 : 1);
    if (!theme_active())
        return false;
    if (k1)
        return k1_check(box, radio, on, pressed, disabled);
    /* -9504.. check boxes (inactive, normal, pressed; unchecked then checked),
     * -9492.. radio buttons likewise. */
    int16_t base = radio ? -9492 : -9504;
    int16_t id = (int16_t)(base + (on ? 3 : 0) + (disabled ? 0 : pressed ? 2 : 1));
    const image *im = img(id);
    if (!im)
        return false;
    hrgn clip;
    hrgn_init(&clip);
    port_clip(&clip);
    blit(im, 0, 0, im->w, im->h, box.left, box.top + (box.bottom - box.top - im->h) / 2, &clip);
    hrgn_free(&clip);
    return true;
}

bool theme_draw_scrollbar(qrect r, bool vertical, int hilite, bool enabled, bool active, qrect thumb)
{
    if (appearance_theme())
        return thme_scroll_bar(r, vertical, hilite, enabled, active, thumb);
    if (!theme_active())
        return false;
    if (k1)
        return k1_scrollbar(r, vertical, hilite, enabled, active, thumb);
    hrgn clip;
    hrgn_init(&clip);
    port_clip(&clip);
    int len = vertical ? r.bottom - r.top : r.right - r.left;
    if (!enabled || !active) {
        const image *im = img(vertical ? (enabled ? -8279 : -8280) : (enabled ? -8287 : -8288));
        if (!im) {
            hrgn_free(&clip);
            return false;
        }
        int ends = 4;
        if (vertical) {
            blit(im, 0, 0, im->w, ends, r.left, r.top, &clip);
            blit_tiled(im, 0, im->h / 2 - 2, im->w, 4, r.left, r.top + ends, im->w, len - 2 * ends, &clip);
            blit(im, 0, im->h - ends, im->w, ends, r.left, r.bottom - ends, &clip);
        } else {
            blit(im, 0, 0, ends, im->h, r.left, r.top, &clip);
            blit_tiled(im, im->w / 2 - 2, 0, 4, im->h, r.left + ends, r.top, len - 2 * ends, im->h, &clip);
            blit(im, im->w - ends, 0, ends, im->h, r.right - ends, r.top, &clip);
        }
        hrgn_free(&clip);
        return true;
    }
    const image *im = img(vertical ? -8278 : -8286), *pr = img(vertical ? -8277 : -8285);
    if (!im) {
        hrgn_free(&clip);
        return false;
    }
    int a = 16; /* arrow length in the sample */
    if (vertical) {
        int sl = im->h - 2 * a, cap = sl > 12 ? 4 : 0, mid = sl - 2 * cap;
        blit(hilite == 20 && pr ? pr : im, 0, 0, im->w, a, r.left, r.top, &clip);
        blit(im, 0, a, im->w, cap, r.left, r.top + a, &clip);
        blit_tiled(im, 0, a + cap + mid / 2 - 2, im->w, 4, r.left, r.top + a + cap, im->w, len - 2 * a - 2 * cap, &clip);
        blit(im, 0, a + sl - cap, im->w, cap, r.left, r.bottom - a - cap, &clip);
        blit(hilite == 21 && pr ? pr : im, 0, im->h - a, im->w, a, r.left, r.bottom - a, &clip);
    } else {
        int sl = im->w - 2 * a, cap = sl > 12 ? 4 : 0, mid = sl - 2 * cap;
        blit(hilite == 20 && pr ? pr : im, 0, 0, a, im->h, r.left, r.top, &clip);
        blit(im, a, 0, cap, im->h, r.left + a, r.top, &clip);
        blit_tiled(im, a + cap + mid / 2 - 2, 0, 4, im->h, r.left + a + cap, r.top, len - 2 * a - 2 * cap, im->h, &clip);
        blit(im, a + sl - cap, 0, cap, im->h, r.right - a - cap, r.top, &clip);
        blit(hilite == 21 && pr ? pr : im, im->w - a, 0, a, im->h, r.right - a, r.top, &clip);
    }
    const image *th = img(vertical ? (hilite == 129 ? -10207 : -10208) : (hilite == 129 ? -10205 : -10206));
    if (th) {
        if (vertical) {
            int half = (thumb.bottom - thumb.top) / 2;
            blit(th, 0, 0, th->w, half, thumb.left, thumb.top, &clip);
            blit(th, 0, th->h - half, th->w, half, thumb.left, thumb.top + half, &clip);
        } else {
            int half = (thumb.right - thumb.left) / 2;
            blit(th, 0, 0, half, th->h, thumb.left, thumb.top, &clip);
            blit(th, th->w - half, 0, half, th->h, thumb.left + half, thumb.top, &clip);
        }
    }
    hrgn_free(&clip);
    return true;
}

/* ---------------------------------------------------------------------- */
/* Kaleidoscope 1.x menus */

/* A Kaleidoscope 1.x scheme is in use and the port shows colour (in black
 * and white the classic drawing stands). */
static bool k1_colour(void) { return theme_active() && loaded && k1 && ap_in_color(); }

/* A colour of a map icon, whether its mask shows the pixel or not (the
 * menu bar's mask leaves out the very pixels that hold its colours). */
static bool k1_px(const image *im, int x, int y, uint16_t out[3])
{
    if (!im || x < 0 || y < 0 || x >= im->w || y >= im->h)
        return false;
    const uint8_t *p = im->rgba + ((size_t)y * (size_t)im->w + (size_t)x) * 4;
    for (int i = 0; i < 3; i++)
        out[i] = (uint16_t)(p[i] * 0x101);
    return true;
}

static void k1_fill_px(const image *im, int x, int y, qrect r)
{
    uint16_t c[3];
    if (r.right > r.left && r.bottom > r.top && k1_px(im, x, y, c))
        ap_fill(r, c);
}

/* The menu bar (-12288, 20 by 8): its fill, the text (row 2), the upper
 * and lower divider lines of the pulled-down menus (rows 4 and 5), the
 * highlight along its top and the shadow along its bottom; column 8's top
 * and bottom pixels colour its left and right ends.  The pixels its mask
 * shows at the sides are the bar's ends: its top seven rows the bar's,
 * the last its bottom row, the seventh repeated between. */
static const image *k1_bar(void)
{
    const image *m = img(-12288);
    return m && m->w >= 20 && m->h >= 8 ? m : NULL;
}

/* A menu (-12272) or highlight map (8 by 4): its left column the light
 * edge, its right the dark one, the fill between them and the text in its
 * middle.  Without -12272 a menu is the menu bar's colours, as in
 * Kaleidoscope before 1.7. */
static const image *k1_menu_map(void)
{
    const image *m = img(-12272);
    return m && m->w >= 8 && m->h >= 4 ? m : NULL;
}

/* The selected item's and title's map: the variation in the accent
 * colour, among those the scheme has (-12287 lavender, the one every
 * scheme has, -12286 to -12280 gold to silver, and -12256 to -12247 for
 * Mac OS 8.5's other accents), the one whose light edge is the nearest. */
static const image *k1_hilite_map(void)
{
    const image *best = NULL;
    uint16_t acc[3];
    if (!ap_brush_rgb(-5, acc))
        acc[0] = acc[1] = acc[2] = 0;
    long bestd = 0;
    for (int id = -12287; id <= -12247; id++) {
        if (id > -12280 && id < -12256)
            continue;
        const image *m = img((int16_t)id);
        uint16_t c[3];
        if (!m || m->w < 8 || m->h < 4 || !k1_px(m, 0, 0, c))
            continue;
        long d = 0;
        for (int i = 0; i < 3; i++)
            d += ((long)c[i] - acc[i]) / 256 * (((long)c[i] - acc[i]) / 256);
        if (!best || d < bestd) {
            best = m;
            bestd = d;
        }
    }
    return best;
}

static void mix(const uint16_t a[3], const uint16_t b[3], uint16_t out[3])
{
    for (int i = 0; i < 3; i++)
        out[i] = (uint16_t)(((uint32_t)a[i] + b[i]) / 2);
}

/* Fill r as an 8-by-4 map has it: light left column, dark right one. */
static void k1_map_rect(const image *m, qrect r)
{
    k1_fill_px(m, 2, 0, r);
    k1_fill_px(m, 0, 1, (qrect){ r.top, r.left, r.bottom, (int16_t)(r.left + 1) });
    k1_fill_px(m, 7, 1, (qrect){ r.top, (int16_t)(r.right - 1), r.bottom, r.right });
}

/* The bar is drawn above the classic black line along its bottom, as
 * Kaleidoscope drew it (Apple platinum 2 under Kaleidoscope 2.3.1). */
bool theme_menu_bar(qrect r)
{
    const image *m = k1_bar();
    if (!k1_colour() || !m)
        return false;
    uint16_t black[3] = { 0, 0, 0 };
    ap_fill((qrect){ (int16_t)(r.bottom - 1), r.left, r.bottom, r.right }, black);
    r.bottom--;
    int w = r.right - r.left, h = r.bottom - r.top;
    k1_fill_px(m, 9, 6, r);
    k1_fill_px(m, 9, 0, (qrect){ r.top, r.left, (int16_t)(r.top + 1), r.right });
    k1_fill_px(m, 9, 7, (qrect){ (int16_t)(r.bottom - 1), r.left, r.bottom, r.right });
    k1_fill_px(m, 8, 0, (qrect){ r.top, r.left, r.bottom, (int16_t)(r.left + 1) });
    k1_fill_px(m, 8, 7, (qrect){ r.top, (int16_t)(r.right - 1), r.bottom, r.right });
    hrgn clip;
    hrgn_init(&clip);
    port_clip(&clip);
    for (int y = 0; y < h; y++) {
        int sy = y < 7 ? y : y == h - 1 ? 7 : 6;
        blit(m, 0, sy, 8, 1, r.left, r.top + y, &clip);
        if (w >= 16)
            blit(m, m->w - 8, sy, 8, 1, r.right - 8, r.top + y, &clip);
    }
    hrgn_free(&clip);
    return true;
}

/* A title (the bar's height less its bottom line): selected, the
 * highlight's fill with its light edge along the top and its dark one
 * along the bottom; else the bar's own rows. */
bool theme_menu_title(qrect r, bool selected)
{
    const image *bar = k1_bar(), *hl = selected ? k1_hilite_map() : NULL;
    if (!k1_colour() || !bar || (selected && !hl))
        return false;
    const image *m = selected ? hl : bar;
    k1_fill_px(m, selected ? 2 : 9, selected ? 0 : 6, r);
    k1_fill_px(m, selected ? 0 : 9, selected ? 1 : 0, (qrect){ r.top, r.left, (int16_t)(r.top + 1), r.right });
    k1_fill_px(m, selected ? 7 : 9, selected ? 1 : 7, (qrect){ (int16_t)(r.bottom - 1), r.left, r.bottom, r.right });
    return true;
}

/* A menu's or an item's: the map's fill between its light left and dark
 * right edges; the menu has the light edge along its top too. */
static bool k1_menu_rect(qrect r, bool top)
{
    const image *m = k1_menu_map(), *bar = k1_bar();
    if (!k1_colour() || (!m && !bar))
        return false;
    if (m) {
        k1_map_rect(m, r);
        if (top)
            k1_fill_px(m, 0, 1, (qrect){ r.top, r.left, (int16_t)(r.top + 1), (int16_t)(r.right - 1) });
    } else {
        k1_fill_px(bar, 9, 6, r);
        k1_fill_px(bar, 8, 0, (qrect){ r.top, r.left, r.bottom, (int16_t)(r.left + 1) });
        k1_fill_px(bar, 8, 7, (qrect){ r.top, (int16_t)(r.right - 1), r.bottom, r.right });
        if (top)
            k1_fill_px(bar, 8, 0, (qrect){ r.top, r.left, (int16_t)(r.top + 1), (int16_t)(r.right - 1) });
    }
    return true;
}

bool theme_menu_background(qrect r) { return k1_menu_rect(r, true); }

bool theme_menu_item(qrect r, bool selected)
{
    if (!selected)
        return k1_menu_rect(r, false);
    const image *hl = k1_hilite_map();
    if (!k1_colour() || !hl)
        return false;
    k1_map_rect(hl, r);
    return true;
}

/* A divider: the bar's upper divider colour over its lower one, across
 * the middle of the item. */
bool theme_menu_divider(qrect r)
{
    const image *bar = k1_bar();
    if (!k1_colour() || !bar)
        return false;
    int y = r.top + (r.bottom - r.top) / 2 - 1;
    k1_fill_px(bar, 9, 4, (qrect){ (int16_t)y, (int16_t)(r.left + 1), (int16_t)(y + 1), (int16_t)(r.right - 1) });
    k1_fill_px(bar, 9, 5, (qrect){ (int16_t)(y + 1), (int16_t)(r.left + 1), (int16_t)(y + 2), (int16_t)(r.right - 1) });
    return true;
}

/* Text colours: 0 a title in the bar, 1 a selected title, 2 an item, 3 a
 * selected item.  A disabled one is halfway to its background. */
bool theme_menu_text(int what, bool enabled, uint16_t out[3])
{
    const image *bar = k1_bar();
    if (!k1_colour() || !bar)
        return false;
    const image *m = what == 1 || what == 3 ? k1_hilite_map() : what == 2 ? k1_menu_map() : NULL;
    uint16_t fill[3];
    bool ok;
    if (m)
        ok = k1_px(m, 3, 1, out) && k1_px(m, 2, 0, fill);
    else
        ok = k1_px(bar, 9, 2, out) && k1_px(bar, 9, 6, fill);
    if (ok && !enabled)
        mix(out, fill, out);
    return ok;
}

/* ---------------------------------------------------------------------- */
/* Kaleidoscope 1.x controls */

/* Which of the accent variations the scheme's selections take: 0 the
 * lavender every scheme has, 1 to 7 gold to silver, or for Mac OS 8.5's
 * other accents (-12256 to -12247) 8 and up. */
static int k1_accent(void)
{
    const image *m = k1_hilite_map();
    int id = m ? m->id : -12287;
    return id >= -12287 && id <= -12280 ? -12287 - id : id >= -12256 && id <= -12247 ? 8 + (id + 12256) : 0;
}

/* Stretching: an icon's pixels before column (row) c keep their place at
 * the start, those after it at the end, and column c fills between. */
static int stretch_src(int d, int n, int len, int c)
{
    int tail = len - c - 1;
    if (d >= n - tail)
        return len - (n - d);
    return d < c ? d : c;
}

static void blit_stretch(const image *im, int cx, int cy, qrect r, const hrgn *clip)
{
    int w = r.right - r.left, h = r.bottom - r.top, tail = im->w - cx - 1;
    int rs = w - tail < 0 ? 0 : w - tail, ls = cx < rs ? cx : rs;
    for (int y = 0; y < h; y++) {
        int sy = stretch_src(y, h, im->h, cy);
        blit(im, 0, sy, ls, 1, r.left, r.top + y, clip);
        if (rs > ls)
            blit_tiled(im, cx, sy, 1, 1, r.left + ls, r.top + y, rs - ls, 1, clip);
        blit(im, im->w - (w - rs), sy, w - rs, 1, r.left + rs, r.top + y, clip);
    }
}

/* A push button (-10239, pressed -10238, disabled -10240; 16 square,
 * stretched at column and row 6).  Its middle holds a patch of the text's
 * colour (columns 6 to 9 of rows 8 and 9), drawn as the face round it. */
static bool k1_button(qrect r, const uint8_t *title, int n, bool pressed, bool disabled)
{
    const image *im = img(disabled ? -10240 : pressed ? -10238 : -10239);
    uint16_t text[3], face[3];
    if (!k1_colour() || !im || im->w != 16 || im->h != 16 || !k1_px(im, 7, 8, text) || !k1_px(im, 11, 8, face))
        return false;
    hrgn clip;
    hrgn_init(&clip);
    port_clip(&clip);
    blit_stretch(im, 6, 6, r, &clip);
    hrgn_free(&clip);
    int w = r.right - r.left, h = r.bottom - r.top;
    for (int y = 0; y < h; y++) {
        int sy = stretch_src(y, h, 16, 6);
        if (sy != 8 && sy != 9)
            continue;
        for (int x = 0; x < w; x++) {
            int sx = stretch_src(x, w, 16, 6);
            if (sx >= 6 && sx <= 9)
                ap_fill((qrect){ (int16_t)(r.top + y), (int16_t)(r.left + x), (int16_t)(r.top + y + 1), (int16_t)(r.left + x + 1) },
                        face);
        }
    }
    gaddr port = qd_port();
    gaddr fi = tb_NewPtr(8, false, false);
    tb_GetFontInfo(fi);
    int asc = (int16_t)rd16(fi), desc = (int16_t)rd16(fi + 2);
    tb_DisposePtr(fi);
    int tw = qd_text_width(port, title, n);
    tb_MoveTo((int16_t)(r.left + (r.right - r.left - tw) / 2), (int16_t)(r.top + (r.bottom - r.top + asc - desc) / 2));
    qd_set_fg_override(text);
    qd_draw_text(port, title, n);
    qd_set_fg_override(NULL);
    return true;
}

/* A default button's ring (-10231, inactive -10232): 16 square round the
 * button outset by 4, stretched at column and row 6, its middle masked. */
bool theme_draw_ring(qrect button, bool active)
{
    const image *im = img(active ? -10231 : -10232);
    if (!k1_colour() || !im || im->w != 16 || im->h != 16)
        return false;
    hrgn clip;
    hrgn_init(&clip);
    port_clip(&clip);
    blit_stretch(im, 6, 6, outset(button, 4), &clip);
    hrgn_free(&clip);
    return true;
}

/* Check boxes and radio buttons are 'ics8's: check boxes from -10240,
 * radio buttons from -10224, four to a state (disabled, normal, pressed),
 * off, on and mixed in each.  Their 12-pixel box is the icon's top, two
 * pixels in. */
static bool k1_check(qrect box, bool radio, bool on, bool pressed, bool disabled)
{
    const image *im = k1_colour() ? ics((int16_t)((radio ? -10224 : -10240) + (disabled ? 0 : pressed ? 8 : 4) + on)) : NULL;
    if (!im)
        return false;
    hrgn clip;
    hrgn_init(&clip);
    port_clip(&clip);
    blit(im, 0, 0, im->w, im->h, box.left - 2, box.top, &clip);
    hrgn_free(&clip);
    return true;
}

/* A scroll bar: the arrows are 'ics8's (-10204 up, then down, left and
 * right; pressed from -10200, inactive from -10208), the track between
 * them the bar's icon stretched (pressed, -8277 or -8285, on the side of
 * the thumb pressed), in two pieces round the thumb, which is drawn its
 * own length (the accent's, -10208 on), centred on the thumb's place.
 * In an inactive window the bar is its disabled icon stretched end to
 * end; with nothing to scroll, its empty one between inactive arrows. */
static bool k1_scrollbar(qrect r, bool vertical, int hilite, bool enabled, bool active, qrect thumb)
{
    if (!k1_colour())
        return false;
    int16_t base = vertical ? -8280 : -8288; /* disabled, empty, normal, pressed */
    const image *dis = img(base), *empty = img((int16_t)(base + 1)), *norm = img((int16_t)(base + 2)),
                *pr = img((int16_t)(base + 3));
    if (!dis || !empty || !norm || dis->w != 16 || empty->w != 16 || norm->w != 16 || !ics(-10204))
        return false;
    hrgn clip;
    hrgn_init(&clip);
    port_clip(&clip);
    if (!enabled) {
        blit_stretch(dis, 7, 7, r, &clip);
        hrgn_free(&clip);
        return true;
    }
    int len = vertical ? r.bottom - r.top : r.right - r.left;
    qrect a0 = vertical ? (qrect){ r.top, r.left, (int16_t)(r.top + 16), r.right }
                        : (qrect){ r.top, r.left, r.bottom, (int16_t)(r.left + 16) };
    qrect a1 = vertical ? (qrect){ (int16_t)(r.bottom - 16), r.left, r.bottom, r.right }
                        : (qrect){ r.top, (int16_t)(r.right - 16), r.bottom, r.right };
    qrect tr = vertical ? (qrect){ (int16_t)(r.top + 15), r.left, (int16_t)(r.bottom - 15), r.right }
                        : (qrect){ r.top, (int16_t)(r.left + 15), r.bottom, (int16_t)(r.right - 15) };
    if (len >= 32) {
        if (!active) {
            blit_stretch(empty, 7, 7, tr, &clip);
        } else {
            const image *th = img((int16_t)((vertical ? -10208 : -10206) + 4 * (k1_accent() < 8 ? k1_accent() : 0) +
                                             (hilite == 129)));
            if (!th)
                th = img((int16_t)((vertical ? -10208 : -10206) + (hilite == 129)));
            int t0 = vertical ? tr.top : tr.left, t1 = vertical ? tr.bottom : tr.right;
            int tl = th ? (vertical ? th->h : th->w) : 0, mid = vertical ? (thumb.top + thumb.bottom) / 2 : (thumb.left + thumb.right) / 2;
            int s = mid - tl / 2;
            if (s + tl > t1)
                s = t1 - tl;
            if (s < t0)
                s = t0;
            if (!th || tl > t1 - t0)
                s = t1, tl = 0;
            for (int k = 0; k < 2; k++) {
                int p0 = k ? s + tl : t0, p1 = k ? t1 : s;
                if (p1 <= p0)
                    continue;
                const image *im = hilite == (k ? 23 : 22) && pr ? pr : norm;
                blit_stretch(im, 7, 7, vertical ? (qrect){ (int16_t)p0, r.left, (int16_t)p1, r.right }
                                                : (qrect){ r.top, (int16_t)p0, r.bottom, (int16_t)p1 }, &clip);
            }
            if (tl)
                blit(th, 0, 0, th->w, th->h, vertical ? r.left : s, vertical ? s : r.top, &clip);
        }
    }
    for (int k = 0; k < 2; k++) {
        int dir = vertical ? k : 2 + k; /* up, down, left, right */
        int16_t set = !active ? -10208 : hilite == 20 + k ? -10200 : -10204;
        const image *ar = ics((int16_t)(set + dir));
        if (!ar)
            ar = ics((int16_t)(-10204 + dir));
        qrect a = k ? a1 : a0;
        if (ar)
            blit(ar, 0, 0, ar->w, ar->h, a.left, a.top, &clip);
    }
    hrgn_free(&clip);
    return true;
}

/* A progress bar: the track (-10224) and the done part (the accent's,
 * -10223 on, or -10080 on for Mac OS 8.5's other accents), both 12 by 14
 * stretched at their middles.  Not the indeterminate kind (its barber
 * pole is a 'ppat' this doesn't draw). */
bool theme_draw_progress(qrect r, int32_t min, int32_t max, int32_t value, bool rtl)
{
    const image *track = img(-10224);
    int k = k1_accent();
    const image *fill = img((int16_t)(k < 8 ? -10223 + k : -10080 + (k - 8)));
    if (!fill)
        fill = img(-10223);
    if (!k1_colour() || !track || !fill)
        return false;
    hrgn clip;
    hrgn_init(&clip);
    port_clip(&clip);
    blit_stretch(track, track->w / 2, track->h / 2, r, &clip);
    int w = r.right - r.left;
    int done = max > min ? (int)((int64_t)(value - min) * w / (max - min)) : 0;
    done = done < 0 ? 0 : done > w ? w : done;
    if (done >= fill->w / 2)
        blit_stretch(fill, fill->w / 2, fill->h / 2,
                     rtl ? (qrect){ r.top, (int16_t)(r.right - done), r.bottom, r.right }
                         : (qrect){ r.top, r.left, r.bottom, (int16_t)(r.left + done) }, &clip);
    hrgn_free(&clip);
    return true;
}

const char *theme_name(void) { return thme_on() ? thme_name() : loaded ? scheme_name : ""; }

/* A cicn's image as RGBA (malloc'd), for PlotCIcon. */
uint8_t *qd_cicn_rgba(const uint8_t *d, uint32_t len, int *w, int *h)
{
    image im;
    if (!decode_cicn(d, len, &im))
        return NULL;
    *w = im.w;
    *h = im.h;
    return im.rgba;
}
