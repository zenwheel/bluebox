/*
 * TrueType outlines drawn as bitmap strikes (ttscaler.c): the Font Manager
 * draws a size a family has no strike of from its 'sfnt', as Mac OS 7.5
 * onwards did, by making that size's strike from the outlines once and then
 * drawing it as any other.
 */
#ifndef TTSCALER_H
#define TTSCALER_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    const uint8_t *data;
    uint32_t len;
    uint32_t head, hhea, hmtx, maxp, loca, glyf, hdmx;
    uint32_t glyf_len, loca_len;
    uint32_t mac_map, uni_map; /* cmap subtables: Macintosh Roman, Unicode */
    int units_per_em, long_loca, num_glyphs, num_hmetrics;
    int ascender, descender, line_gap;
} tt_font;

/* The font's tables; false if it is not a TrueType font this can draw
 * (no glyf, or no Macintosh Roman or Unicode cmap). */
bool tt_open(tt_font *f, const uint8_t *data, uint32_t len);
/* A MacRoman character's glyph, 0 (.notdef) if it has none. */
int tt_glyph(const tt_font *f, uint8_t c);
/* A glyph's advance in font units, and in whole pixels at ppem (the
 * font's hdmx width for that size if it has one, else rounded). */
int tt_advance(const tt_font *f, int glyph);
int tt_device_advance(const tt_font *f, int glyph, int ppem);

/* A glyph drawn at ppem pixels per em, black and white (pixel centres
 * inside the outline, by the non-zero winding rule, with dropouts filled
 * in so thin strokes don't vanish): a bitmap of w by h pixels, one byte
 * each, whose top-left is (left, top) pixels from the glyph's origin, y
 * down. The caller frees *bits with bb_free. False if it has no outline. */
bool tt_render(const tt_font *f, int glyph, int ppem, uint8_t **bits, int *w, int *h, int *left, int *top);

/* The font's whole MacRoman character set at ppem as an 'NFNT' (a
 * proportional font record, characters 0 to 255 and the missing glyph),
 * in a block the caller frees with bb_free. */
bool tt_make_nfnt(const tt_font *f, int ppem, uint8_t **nfnt, uint32_t *len);

/* Outlines as straight edges, in pixels with y down, filled as the
 * TrueType glyphs are (shared with Type 1's, type1.c): an edge added, a
 * cubic curve added as edges, the edges filled into a bitmap as
 * tt_render's (false if none), the edges freed. */
typedef struct {
    float x0, y0, x1, y1;
} tt_edge;
typedef struct {
    tt_edge *e;
    int n, cap;
} tt_edges;
void tt_edges_add(tt_edges *es, float x0, float y0, float x1, float y1);
void tt_edges_cubic(tt_edges *es, float x0, float y0, float x1, float y1, float x2, float y2, float x3, float y3);
bool tt_edges_fill(const tt_edges *es, uint8_t **bits, int *w, int *h, int *left, int *top);
void tt_edges_free(tt_edges *es);

/* A strike's characters, 0 to 255 and the missing glyph (the last):
 * each present one's advance in pixels and its bitmap as tt_render
 * makes them (bits NULL for a blank one), made an 'NFNT' as
 * tt_make_nfnt's (the ascent and descent grown to hold every glyph);
 * the bitmaps stay the caller's. */
enum { TT_STRIKE_GLYPHS = 257 };
typedef struct {
    uint8_t *bits;
    int w, h, left, top, adv;
    bool present;
} tt_strike_glyph;
bool tt_build_nfnt(tt_strike_glyph *g, int ascent, int descent, int leading, uint8_t **nfnt, uint32_t *len);

/* A glyph's outline as a PostScript path in font units ("x y m", "l",
 * "c" with cubic control points made from TrueType's quadratic ones,
 * "h" closing each contour), malloc'd (bb_free); NULL if it can't be
 * read.  Its bounding box, and the font's, in font units. */
char *tt_glyph_path(const tt_font *f, int glyph);
bool tt_glyph_box(const tt_font *f, int glyph, int box[4]);
void tt_font_box(const tt_font *f, int box[4]);

#endif
