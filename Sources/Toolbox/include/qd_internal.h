/* QuickDraw internals shared between the QuickDraw source files. */
#ifndef QD_INTERNAL_H
#define QD_INTERNAL_H

#include <stdbool.h>
#include <stdint.h>

#include "mem.h"

/* ---- Rectangles and points (host side) ---- */

typedef struct {
    int16_t top, left, bottom, right;
} qrect;

static inline qrect qrect_get(gaddr r)
{
    return (qrect){ (int16_t)rd16(r), (int16_t)rd16(r + 2), (int16_t)rd16(r + 4), (int16_t)rd16(r + 6) };
}
static inline void qrect_put(gaddr r, qrect q)
{
    wr16(r, (uint16_t)q.top);
    wr16(r + 2, (uint16_t)q.left);
    wr16(r + 4, (uint16_t)q.bottom);
    wr16(r + 6, (uint16_t)q.right);
}
static inline bool qrect_empty(qrect r) { return r.bottom <= r.top || r.right <= r.left; }
static inline int16_t pt_v(uint32_t p) { return (int16_t)(p >> 16); }
static inline int16_t pt_h(uint32_t p) { return (int16_t)(p & 0xFFFF); }
static inline uint32_t make_pt(int16_t v, int16_t h) { return ((uint32_t)(uint16_t)v << 16) | (uint16_t)h; }

/* ---- Regions (host side) ----
 * A region is a list of horizontal bands; each band covers rows [top, bottom)
 * and holds sorted, disjoint x intervals [x0, x1). */

typedef struct {
    int16_t top, bottom;
    int n;           /* number of x values (2 per interval) */
    int16_t *x;      /* in its region's xs */
} rband;

/* The bands' x values share one block (xs, nx used of xcap): a block per
 * band was a million allocations a second in a program that redraws
 * (Shards), each of them tracked for a snapshot. */
typedef struct {
    int nbands, cap;
    rband *bands;
    int nx, xcap;
    int16_t *xs;
} hrgn;

void hrgn_init(hrgn *r);
void hrgn_free(hrgn *r);
void hrgn_rect(hrgn *r, qrect q);
bool hrgn_empty(const hrgn *r);
qrect hrgn_bbox(const hrgn *r);
void hrgn_copy(hrgn *dst, const hrgn *src);
void hrgn_offset(hrgn *r, int dh, int dv);
void hrgn_inset(hrgn *r, int dh, int dv);
enum { RGN_UNION, RGN_SECT, RGN_DIFF, RGN_XOR };
void hrgn_op(hrgn *dst, const hrgn *a, const hrgn *b, int op);
bool hrgn_contains(const hrgn *r, int h, int v);
bool hrgn_equal(const hrgn *a, const hrgn *b);
/* Add one row's interval [x0, x1) at row y (rows must be added in order). */
void hrgn_add_row(hrgn *r, int y, int x0, int x1);
/* Add one row's sorted, disjoint intervals (x0, x1, x0, x1 …); rows in order. */
void hrgn_add_runs(hrgn *r, int y, const int16_t *x, int n);
/* Build from a per-row list of intervals: rows[y - top] = {x0, x1} (empty if x0 >= x1). */
void hrgn_from_rows(hrgn *r, int top, int nrows, const int16_t (*rows)[2]);
/* The area inside edges {h0, v0, h1, v1}, even-odd, sampled at row centres. */
void hrgn_even_odd(hrgn *out, const int (*edges)[4], int n);

/* Guest region handles. */
void rgn_read(gaddr rh, hrgn *out);
void rgn_write(gaddr rh, const hrgn *r);
gaddr rgn_new_rect(qrect q);

/* ---- Ports and drawing ---- */

/* Pixel destination: a BitMap or PixMap resolved to concrete numbers. */
typedef struct {
    gaddr base;
    uint32_t row_bytes;
    qrect bounds;   /* in the port's local coordinates */
    int depth;      /* bits per pixel: 1, 2, 4, 8, 16, 32 */
    gaddr ctab;     /* colour table handle for indexed depths (0: the standard one) */
} pixdst;

/* No wider than its rows hold: a PixMap whose pixelSize disagrees with its
 * rowBytes (set up for another screen depth) is drawn into only as far as
 * each row reaches, and not past the end of its buffer. */
static inline void pixdst_clamp(pixdst *d)
{
    /* A pixel size that isn't one (a dead port's pixel map) draws as 8 bits. */
    if (d->depth != 1 && d->depth != 2 && d->depth != 4 && d->depth != 8 && d->depth != 16 && d->depth != 32)
        d->depth = 8;
    int fit = (int)(d->row_bytes * 8u / (unsigned)(d->depth > 0 ? d->depth : 1));
    if (d->bounds.right - d->bounds.left > fit)
        d->bounds.right = (int16_t)(d->bounds.left + fit);
}

gaddr qd_port(void);
bool qd_port_is_color(gaddr port);
void qd_open_screen_cport(gaddr p);
pixdst qd_port_pixels(gaddr port);
/* visRgn ∩ clipRgn ∩ bitmap bounds, in local coordinates. */
void qd_port_clip(gaddr port, hrgn *out);

/* ---- Colour ---- */

/* The screen's depth (1 or 8) and colour table. */
int qd_screen_depth(void);
gaddr qd_screen_ctab(void);
/* The routines that change the screen's colours (SetEntries, the Palette
 * Manager) load the video hardware's colours from its table. */
void qd_screen_load_clut(gaddr ctab);
/* Pixel value <-> RGB for a depth and colour table. */
void qd_px_rgb(int depth, gaddr ctab, uint32_t v, uint16_t rgb[3]);
/* Every value's colour at an indexed depth (2, 4 or 8) at once. */
void qd_px_rgb_all(int depth, gaddr ctab, uint16_t (*rgb)[3]);
uint32_t qd_rgb_px(int depth, gaddr ctab, const uint16_t rgb[3]);
/* A device colour table's entries keep flags in their value field
 * (Inside Macintosh: Advanced Color Imaging, ProtectEntry and
 * ReserveEntry): protected from SetEntries, reserved (left out of colour
 * matching, for animation), and in the low byte the client that set them. */
enum { ctProtectBit = 0x8000, ctReserveBit = 0x4000, ctClientMask = 0x00FF };
/* A table's colours changed with its seed as it was (palette animation):
 * colours are found again by the table's entries, not its seed. */
void qd_colors_changed(void);
/* The standard Macintosh colour for an 8-bit index. */
void qd_std_rgb8(int i, uint16_t rgb[3]);
int qd_classic_family(const char *name);

/* ---- Pixel access (raw values: bit, index, or 16/32-bit RGB) ---- */

static inline uint32_t px_mask(int depth) { return depth >= 32 ? 0xFFFFFFu : (1u << depth) - 1; }

static inline uint32_t get_px(const pixdst *d, int col, int row)
{
    gaddr rowp = d->base + (uint32_t)row * d->row_bytes;
    switch (d->depth) {
    case 1: return (rd8(rowp + (uint32_t)(col >> 3)) >> (7 - (col & 7))) & 1;
    case 8: return rd8(rowp + (uint32_t)col);
    case 16: return rd16(rowp + (uint32_t)col * 2);
    case 32: return rd32(rowp + (uint32_t)col * 4) & 0xFFFFFF;
    default: {
        int bit = col * d->depth;
        return (uint32_t)(rd8(rowp + (uint32_t)(bit >> 3)) >> (8 - d->depth - (bit & 7))) & px_mask(d->depth);
    }
    }
}

/* While a program that seems to be waiting is watched (idle.c), what
 * QuickDraw draws: the pixels [c0, c1) x [r0, r1) of a destination, which
 * the processors' store watch doesn't see.  put_px says so for each pixel;
 * a blitter that writes rows its own way says so for its whole area, and
 * may turn the per-pixel calls off meanwhile (qd_drawn_area). */
extern bool g_qd_drawn_watch;
void qd_drawn(const pixdst *d, int c0, int r0, int c1, int r1);
/* An area in the destination's local coordinates; returns whether the
 * watch was on, and turns put_px's off until qd_drawn_resume. */
bool qd_drawn_area(const pixdst *d, qrect local);
static inline void qd_drawn_resume(bool was) { g_qd_drawn_watch = was; }

static inline void put_px(const pixdst *d, int col, int row, uint32_t v)
{
    if (__builtin_expect(g_qd_drawn_watch, 0))
        qd_drawn(d, col, row, col + 1, row + 1);
    gaddr rowp = d->base + (uint32_t)row * d->row_bytes;
    switch (d->depth) {
    case 1: {
        gaddr a = rowp + (uint32_t)(col >> 3);
        uint8_t m = (uint8_t)(0x80 >> (col & 7));
        wr8(a, v ? (uint8_t)(rd8(a) | m) : (uint8_t)(rd8(a) & ~m));
        break;
    }
    case 8: wr8(rowp + (uint32_t)col, (uint8_t)v); break;
    case 16: wr16(rowp + (uint32_t)col * 2, (uint16_t)v); break;
    case 32: wr32(rowp + (uint32_t)col * 4, v & 0xFFFFFF); break;
    default: {
        int bit = col * d->depth, shift = 8 - d->depth - (bit & 7);
        gaddr a = rowp + (uint32_t)(bit >> 3);
        uint8_t m = (uint8_t)(px_mask(d->depth) << shift);
        wr8(a, (uint8_t)((rd8(a) & ~m) | ((v << shift) & m)));
        break;
    }
    }
}

/* Apply a transfer mode for one pixel: s is the source/pattern bit, fg and
 * bk are pixel values at the destination's depth, inv inverts a pixel. */
static inline uint32_t apply_mode(int mode, int s, uint32_t dst, uint32_t fg, uint32_t bk, uint32_t inv)
{
    if (mode & 4)
        s = !s;
    switch (mode & 3) {
    case 0: return s ? fg : bk;         /* copy */
    case 1: return s ? fg : dst;        /* or */
    case 2: return s ? dst ^ inv : dst; /* xor */
    default: return s ? bk : dst;       /* bic */
    }
}

/* Clip intervals of a region on row y: returns the band's x list (or NULL). */
const int16_t *hrgn_row(const hrgn *r, int y, int *n);
/* The Window Manager painted the desktop there (display.c keeps it). */
void display_desk_painted(const hrgn *area);
/* What the windows show inside area kept as it is about to be covered
 * (wm_hold.c); unshown: a window not drawn yet, covering nothing. */
void wmhold_will_cover(const hrgn *area, gaddr unshown);
/* What they showed there put back on the screen, where each shows now. */
void wmhold_put_back(const hrgn *area);
/* Rootless, each window's own pixels where windows in front cover it
 * (wm_hold.c): for qd_port_clip, the covered part of port's content its
 * drawing takes in too (global; false if none or not rootless), its own
 * pixels swapped onto the screen there until wmhold_back_end; w's update
 * begun, upd (global) what it is to update, out what its visRgn takes in
 * of the covered part for it (false: none); the covered part of w's frame
 * within area (unseen_only: only if some of it was never seen), drawn
 * through the Window Manager's port between wmhold_back_frame_begin(w,
 * part) and wmhold_back_end; the covered part
 * of w's content within area it never had (shown behind another window
 * or made larger under one), to be erased the same way; wmhold_exposed:
 * w's area uncovered, shown from what it kept until its update. */
bool wmhold_back_clip(gaddr port, hrgn *out);
bool wmhold_update_begin(gaddr w, const hrgn *upd, hrgn *out);
bool wmhold_back_frame_area(gaddr w, const hrgn *area, bool unseen_only, hrgn *out);
bool wmhold_back_content_area(gaddr w, const hrgn *area, hrgn *out);
bool wmhold_back_begin(gaddr w, const hrgn *area);
bool wmhold_back_frame_begin(gaddr w, const hrgn *area);
void wmhold_exposed(gaddr w, const hrgn *area);
/* For display.c: w's kept pixels (its structure's box b) where its mask
 * is covered (2; made so where it waits for an update to what was
 * uncovered) as RGBA into rgba, left as is elsewhere; whether any. */
bool wmhold_kept_rgba(gaddr w, qrect b, uint8_t *mask, uint8_t *rgba);
/* Draw with this foreground colour instead of the port's (NULL to stop);
 * for the system's own colour drawing in old-style ports. */
void qd_set_fg_override(const uint16_t *rgb);
/* The port's foreground and background as pixel values for its depth. */
void qd_port_bits(gaddr port, uint32_t *fg, uint32_t *bk);
/* The port's foreground and background colours as RGB; _asked: an old
 * port's as RGBForeColor and RGBBackColor asked for them (for printing). */
void qd_port_rgb(gaddr port, uint16_t f[3], uint16_t b[3]);
void qd_port_rgb_asked(gaddr port, uint16_t f[3], uint16_t b[3]);
/* PmForeColor/PmBackColor: draw with this index of the screen's table. */
void qd_port_set_index(gaddr port, bool fore, uint32_t index);
void qd_port_forget(gaddr port);
void qd_port_pattern(gaddr port, int which, uint8_t out[8]);
void qd_port_op_color(gaddr port, uint16_t out[3]);

/* Pixel loops on the host's vector unit (qd_simd.c); the _c forms are the
 * plain loops, the reference the tests compare with.  The form is chosen
 * once (the best the processor has, or BLUEBOX_QD_SIMD=c|neon|sse2|ssse3|
 * avx2|avx512; AVX-512 VBMI only when named, never run here yet);
 * qd_simd_force picks one that qd_simd_has (tests), returning the one
 * before. */
enum { QD_SIMD_C, QD_SIMD_NEON, QD_SIMD_SSE2, QD_SIMD_SSSE3, QD_SIMD_AVX2, QD_SIMD_AVX512, QD_SIMD_COUNT };
int qd_simd_level(void);
bool qd_simd_has(int level);
int qd_simd_force(int level);
const char *qd_simd_name(int level);
void qd_map_bytes(uint8_t *p, size_t n, const uint8_t lut[256]);
void qd_map_bytes_c(uint8_t *p, size_t n, const uint8_t lut[256]);
/* n pixels of the screen as RGBA: 32-bit xRGB; 16-bit x1555 (big-endian),
 * widened (_c) or each channel through a table of 32 (qd_x1555_tables:
 * widened and through the video output's table); a byte each through the
 * colour table (_c) or a table of whole pixels (qd_index_rgba_table, the
 * video output's table in it). */
void qd_xrgb_to_rgba(const uint8_t *p, uint8_t *o, size_t n);
void qd_xrgb_to_rgba_c(const uint8_t *p, uint8_t *o, size_t n);
void qd_x1555_to_rgba_c(const uint8_t *p, uint8_t *o, size_t n);
void qd_x1555_tables(const uint8_t (*lut)[256], uint8_t t[3][32]);
void qd_x1555_to_rgba(const uint8_t *p, uint8_t *o, size_t n, const uint8_t t[3][32]);
void qd_x1555_lut_to_rgba_c(const uint8_t *p, uint8_t *o, size_t n, const uint8_t t[3][32]);
void qd_index_to_rgba_c(const uint8_t *p, uint8_t *o, size_t n, const uint8_t clut[256][3]);
void qd_index_rgba_table(const uint8_t clut[256][3], const uint8_t (*lut)[256], uint32_t tab[256]);
void qd_index_to_rgba(const uint8_t *p, uint8_t *o, size_t n, const uint32_t tab[256]);
/* The video output's table (NULL: none) and the screen dimmed to
 * brightness (255: not) as one table a channel, what the C loops do in two
 * passes; NULL when there is neither.  32-bit xRGB through such tables to
 * RGBA, RGBA through them in place (alpha kept), and RGBA dimmed alone. */
const uint8_t (*qd_output_tables(const uint8_t (*lut)[256], int brightness, uint8_t t[3][256]))[256];
void qd_xrgb_lut_to_rgba(const uint8_t *p, uint8_t *o, size_t n, const uint8_t t[3][256]);
void qd_xrgb_lut_to_rgba_c(const uint8_t *p, uint8_t *o, size_t n, const uint8_t t[3][256]);
void qd_rgba_lut(uint8_t *o, size_t n, const uint8_t t[3][256]);
void qd_rgba_lut_c(uint8_t *o, size_t n, const uint8_t t[3][256]);
void qd_rgba_dim(uint8_t *o, size_t n, int brightness);
void qd_rgba_dim_c(uint8_t *o, size_t n, int brightness);
/* n raw pixel values to and from an 8-, 16- or 32-bit row's bytes. */
void qd_pack_row(const uint32_t *v, uint8_t *b, size_t n, int depth);
void qd_pack_row_c(const uint32_t *v, uint8_t *b, size_t n, int depth);
void qd_unpack_row(const uint8_t *p, uint32_t *v, size_t n, int depth);
void qd_unpack_row_c(const uint8_t *p, uint32_t *v, size_t n, int depth);
/* Pixels [c0, c1) of a row as raw values (put_px's and get_px's), a run
 * at a time. */
void qd_put_row(const pixdst *d, int c0, int c1, int row, const uint32_t *v);
void qd_get_row(const pixdst *d, int c0, int c1, int row, uint32_t *v);

/* Fill a region with an 8x8 1-bit pattern using a pattern transfer mode
 * (patCopy..notPatBic = 8..15), in the current port's colours. */
void qd_fill_region(gaddr port, const hrgn *shape, const uint8_t pat[8], int mode);
void qd_hilite_region(gaddr port, const hrgn *shape);
/* Shape helpers. */
void qd_oval_region(hrgn *out, qrect r);
void qd_rrect_region(hrgn *out, qrect r, int ow, int oh);
/* Region covered by the pen moving from (h0,v0) to (h1,v1). */
void qd_line_region(hrgn *out, int h0, int v0, int h1, int v1, int pw, int ph);

/* ---- Recording (printing) ---- */

/* Start recording drawing in port; qd_rec_end discards the recording. */
/* Pictures being recorded (OpenPicture): the port's picSave, or 0. */
gaddr qd_pic_of(gaddr port);
void qd_pic_shape(gaddr port, int opbase, int verb, qrect r, int a, int b, gaddr data, const uint8_t fill[8]);
void qd_pic_line(gaddr port, int h0, int v0, int h1, int v1);
void qd_pic_text(gaddr port, int x, int y, const uint8_t *text, int len);
void qd_pic_comment(gaddr port, int kind, int size, gaddr data);
void qd_pic_bits(gaddr port, int code, const uint8_t *data, uint32_t len);
void qd_rec_begin(gaddr port);
void qd_rec_end(void);
bool qd_rec_active(gaddr port);
void qd_rec_open_page(void);
void qd_rec_close_page(void);
void qd_rec_shape(gaddr port, int kind, int verb, qrect r, int a, int b, const hrgn *shape, const uint8_t pat[8],
                  int mode);
void qd_rec_line(gaddr port, int h0, int v0, int h1, int v1, const uint8_t pat[8], int mode);
void qd_rec_text(gaddr port, int family, int size, int face, int x, int y, const uint8_t *text, int len, int width);
/* A picture comment reaching StdComment in the printing port. */
void qd_rec_comment(gaddr port, int kind, int size, gaddr data);
/* An RGBA image (w x h) whose src part is shown in dst (local coordinates). */
void qd_rec_image(gaddr port, int w, int h, const uint8_t *rgba, qrect src, qrect dst);
/* CopyBits does not record while suppressed (the caller recorded already). */
void qd_rec_suppress(bool on);
/* A family's 'sfnt' for a style, the plain one when it has none of that
 * style (*styled false); 0 for none. */
gaddr qd_sfnt_for(int family, int style, bool *styled);
bool qd_rec_suppressed(void);

/* A PixPat handle for a black-and-white pattern. */
gaddr qd_pixpat_for(const uint8_t pat[8]);
void qd_pixpat_free(gaddr pp);
/* A PixMap's pixels, through the handle an unlocked GWorld's baseAddr holds. */
gaddr qd_pixmap_base(gaddr pm, bool lock);
bool qd_pixpat_image(gaddr pp, int *w, int *h, uint16_t (**rgb)[3]);
/* The pixel pattern a FillC... call fills with, while it does. */
extern gaddr qd_fill_pixpat;
/* A cicn's image as RGBA (malloc'd); NULL if it cannot be read. */
uint8_t *qd_cicn_rgba(const uint8_t *d, uint32_t len, int *w, int *h);
/* Draw RGBA pixels (transparent where alpha is 0) scaled into dst in the
 * current port, through its clip. */
void qd_draw_rgba(const uint8_t *rgba, int w, int h, qrect dst);

/* Draw text at the pen location, advancing it. */
void qd_draw_text(gaddr port, const uint8_t *text, int len);
int qd_text_width(gaddr port, const uint8_t *text, int len);

/* Screen. */
void qd_screen_init(int width, int height);
void qd_gworlds_reset(void);
void qd_port_pats_reset(void);
void qd_port_pixpat_disposed(gaddr pp);
/* The palettes in use (windows' and the system's), at most max. */
int qd_palettes_in_use(gaddr *out, int max);
void qd_palettes_reset(void); /* windows' palettes and the default one, for a new launch */
void qd_device_itable(gaddr gdh); /* a device's inverse table handle; an indexed one's table, made again */
/* The pixel value the current device's search procedures give a colour
 * drawn into pixels at base (false when none answers). */
bool qd_search_color(gaddr base, const uint16_t rgb[3], uint32_t *out); /* forget the GWorlds of a previous launch */
extern int g_screen_width, g_screen_height;

/* Standard patterns. */
extern const uint8_t qd_pat_black[8], qd_pat_white[8], qd_pat_gray[8], qd_pat_ltgray[8], qd_pat_dkgray[8];

/* QDErr, QDError's answer (a low-memory word lowmem_gen.h lacks). */
#define LM_QDErr_ADDR 0x0D6Eu

/* ColorSync's matching of what QuickDraw draws (colorsync.c): qd_cs_match
 * is nonzero only while a matching session (NCMBeginMatching) or a matched
 * picture is on, and only then need the rest be asked.  cs_qd_matching
 * says whether colours drawn into the port change; cs_qd_match matches
 * one in place.  DrawPicture tells ColorSync of each picture it plays and
 * its comments (the profiles and matching switches embedded in it). */
extern int qd_cs_match;
bool cs_qd_matching(gaddr port);
void cs_qd_match(gaddr port, uint16_t rgb[3]);
bool cs_qd_picture_begin(gaddr port);
void cs_qd_picture_end(gaddr port);
void cs_qd_comment(gaddr port, int kind, gaddr data, int size);

/* Picture Utilities' survey of a picture as it is drawn (pictutil.c):
 * while qd_survey is set, playback reports to it and shows no images. */
typedef struct pict_survey pict_survey;
extern pict_survey *qd_survey;
void survey_op(pict_survey *s, int op);
void survey_image(pict_survey *s, bool pixmap, int depth, const uint8_t *rgba, int w, int h);
void survey_rgb(pict_survey *s, const uint16_t rgb[3]);
void survey_comment(pict_survey *s, int kind);
void survey_font(pict_survey *s, int pict_id);
void survey_font_name(pict_survey *s, int pict_id, int sys_id, const uint8_t *name);
void survey_text(pict_survey *s, gaddr port);

/* Screen depth changes (qd_screen.c). */
void qd_screen_port_opened(gaddr port);
void qd_screen_port_closed(gaddr port);
bool qd_screen_supports(int depth);
bool qd_screen_set_depth(int depth);
bool qd_screen_set_size(int width, int height);
bool qd_screen_size_fits(int width, int height);
void qd_screen_extend(int old_w, int old_h, int top);
gaddr qd_screen_bits(void);
void wm_repaint_all(void);

#endif
