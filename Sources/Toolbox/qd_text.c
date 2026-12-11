/*
 * Font Manager and QuickDraw text: bitmap fonts (FONT/NFNT, found through
 * FOND families), and outline fonts ('sfnt', ttscaler.c; PostScript Type 1
 * in 'LWFN' files, type1.c, as Adobe Type Manager drew them) drawn as
 * strikes of their sizes, drawn with the port's text mode, style and
 * clipping.
 */
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "m68k.h"
#include "qd_internal.h"
#include "tb_internal.h"
#include "lw.h"
#include "trap.h"
#include "ttscaler.h"

enum { bold = 1, italic = 2, underline = 4, outline = 8, shadow = 16, condense = 32, extend = 64 };

/* A strike as drawn at the port's size: when the family has no strike of
 * that size, the Font Manager scales the nearest one (num/den, the size
 * asked for over the strike's), widths and metrics with it; the glyphs too
 * unless FScaleDisable is set, when the strike's glyphs are drawn as they
 * are at the scaled widths (gnum/gden 1). The metrics here are scaled;
 * rows is the strike's own height, for reading its image. */
typedef struct {
    gaddr rec;          /* FontRec in guest memory (locked while used) */
    gaddr handle;
    int first, last;
    int kern, ascent, descent, leading, widmax;
    int height, rows, row_words;
    gaddr image, loc, ow;
    int face;
    int num, den, gnum, gden;
} strike;

/* v scaled by num/den, rounded to the nearest pixel (halves away from 0). */
static int scale_by(int v, int num, int den)
{
    if (num == den)
        return v;
    int64_t t = (int64_t)v * num;
    return (int)(t >= 0 ? (t + den / 2) / den : -((-t + den / 2) / den));
}

static int16_t rd16s(gaddr a) { return (int16_t)rd16(a); }

/* The families a System 7 Mac had installed, by their classic names and
 * numbers, and the family of ours that draws each. */
static const struct {
    int16_t num;
    const char *name;
    int16_t drawn_as;
} classic_fonts[] = {
    { 0, "Chicago", 0 },  { 2, "New York", 2 },  { 3, "Geneva", 3 },  { 4, "Monaco", 4 },
    { 16, "Palatino", 2 }, /* HyperCard's stacks ask for it */
    { 20, "Times", 2 },   { 21, "Helvetica", 3 }, { 22, "Courier", 4 }, { 23, "Symbol", 3 },
    { 2002, "Charcoal", 2002 }, /* Mac OS 8's system font */
};

static int classic_index(int num)
{
    for (unsigned i = 0; i < sizeof classic_fonts / sizeof classic_fonts[0]; i++)
        if (classic_fonts[i].num == num)
            return (int)i;
    return -1;
}

/* A classic family's number by its name, or -1 (for settings made before
 * the Resource Manager is there, as a theme's fonts at boot). */
int qd_classic_family(const char *name)
{
    for (unsigned i = 0; i < sizeof classic_fonts / sizeof classic_fonts[0]; i++)
        if (!strcasecmp(name, classic_fonts[i].name))
            return classic_fonts[i].num;
    return -1;
}

/* The font resource ID for a family and size, through its FOND if any. */
static gaddr font_resource_of(int family, int size, int *got);

static gaddr font_resource_lookup(int family, int size, int *got)
{
    gaddr h = font_resource_of(family, size, got);
    int k;
    if (!h && (k = classic_index(family)) >= 0 && classic_fonts[k].drawn_as != family)
        h = font_resource_of(classic_fonts[k].drawn_as, size, got);
    return h;
}

/* A font of a family's, by its ID in the family's FOND: from the file the
 * FOND came from first, as fonts in the Fonts folder repeat each other's
 * IDs (every one of Apple's TrueType suitcases has its 'sfnt' 9217 and its
 * first strike 1025), then the resource chain. A strike of a family in the
 * System file is looked for along the chain alone, as before, so a program
 * may still bring its own strike of a System font's ID. */
static gaddr family_font(gaddr fond, uint32_t type, int16_t id)
{
    int16_t home = fond ? tb_HomeResFile(fond) : -1;
    bool system = home == 0 || home == (int16_t)rd16(LM_SysMap);
    if (home >= 0 && !(system && type != fourcc("sfnt"))) {
        int16_t cur = tb_CurResFile();
        uint16_t res_err = rd16(LM_ResErr);
        tb_UseResFile(home);
        gaddr h = tb_Get1Resource((int32_t)type, id);
        tb_UseResFile(cur);
        wr16(LM_ResErr, res_err);
        if (h && rd32(h))
            return h;
    }
    return tb_GetResource((int32_t)type, id);
}

/* The 'sfnt' of a family, by the size-0 entry of its FOND. */
static gaddr sfnt_resource(int family)
{
    gaddr fond = tb_GetResource((int32_t)fourcc("FOND"), (int16_t)family);
    if (!fond || !rd32(fond))
        return 0;
    gaddr assoc = rd32(fond) + FamRec_SIZEOF;
    int n = (int)rd16(assoc) + 1;
    for (int i = 0; i < n; i++) {
        gaddr e = assoc + 2 + (uint32_t)i * 6;
        if (rd16s(e) == 0) {
            gaddr h = family_font(fond, fourcc("sfnt"), rd16s(e + 4));
            if (h && rd32(h))
                return h;
        }
    }
    return 0;
}

/* The 'sfnt' of a family for a style (bold 1, italic 2): the size-0
 * entry of that style, else the plain one; *styled says which (for
 * printing: the outline a PostScript printer is sent). */
gaddr qd_sfnt_for(int family, int style, bool *styled)
{
    *styled = false;
    gaddr fond = tb_GetResource((int32_t)fourcc("FOND"), (int16_t)family);
    if (!fond || !rd32(fond))
        return 0;
    gaddr assoc = rd32(fond) + FamRec_SIZEOF;
    int n = (int)rd16(assoc) + 1;
    for (int i = 0; style && i < n; i++) {
        gaddr e = assoc + 2 + (uint32_t)i * 6;
        if (rd16s(e) == 0 && rd16s(e + 2) == style) {
            gaddr h = family_font(fond, fourcc("sfnt"), rd16s(e + 4));
            if (h && rd32(h)) {
                *styled = true;
                return h;
            }
        }
    }
    return sfnt_resource(family);
}

/* Whether the family has a plain bitmap strike of exactly this size. */
static bool has_strike(int family, int size)
{
    gaddr fond = tb_GetResource((int32_t)fourcc("FOND"), (int16_t)family);
    if (fond && rd32(fond)) {
        gaddr assoc = rd32(fond) + FamRec_SIZEOF;
        int n = (int)rd16(assoc) + 1;
        for (int i = 0; i < n; i++) {
            gaddr e = assoc + 2 + (uint32_t)i * 6;
            if (rd16s(e) == size && rd16s(e + 2) == 0)
                return true;
        }
    }
    return tb_GetResource((int32_t)fourcc("FONT"), (int16_t)(family * 128 + size)) != 0;
}

/* Whether the family has any plain bitmap strike. */
static bool has_any_strike(int family)
{
    gaddr fond = tb_GetResource((int32_t)fourcc("FOND"), (int16_t)family);
    if (fond && rd32(fond)) {
        gaddr assoc = rd32(fond) + FamRec_SIZEOF;
        int n = (int)rd16(assoc) + 1;
        for (int i = 0; i < n; i++) {
            gaddr e = assoc + 2 + (uint32_t)i * 6;
            if (rd16s(e) != 0 && rd16s(e + 2) == 0)
                return true;
        }
    }
    return false;
}

/* Whether outlines are drawn even at the sizes a family has strikes of
 * (SetOutlinePreferred). */
static bool outline_preferred;

/* The smallest size an outline is drawn at when the family has strikes.
 * Mac OS 8 drew any size without a strike from the outline, its fonts'
 * instructions fitting the glyphs to the pixels; Blue Box's scaler does
 * not run them, and below this size an unhinted outline reads worse
 * than the nearest strike scaled (strokes of half a pixel come and go),
 * so a strike is scaled there, as before there were outlines. */
enum { OUTLINE_MIN_SIZE = 13 };

/* Whether the Font Manager draws this size of a family with an outline
 * from the outline: when no strike has the size, or outlines are
 * preferred (and always when the family has no strikes at all). */
static bool outline_chosen(int family, int size)
{
    if (!has_any_strike(family))
        return true;
    return size >= OUTLINE_MIN_SIZE && (outline_preferred || !has_strike(family, size));
}

/* The same for a Type 1 outline, which is fitted to the pixels by its
 * hints: every size without a strike, as Adobe Type Manager drew them. */
static bool type1_chosen(int family, int size)
{
    return !has_any_strike(family) || outline_preferred || !has_strike(family, size);
}

/* The strikes made from outline fonts: the 'sfnt' (and where its data
 * was, which changes if it is purged and read again), the size, and the
 * strike, a purgeable handle in the system heap as the Font Manager's
 * cache of outline glyphs was. */
enum { NOUTLINE = 8, MAX_PPEM = 127 };
static struct {
    gaddr sfnt, data, nfnt;
    int ppem;
} outline_strikes[NOUTLINE];
static int outline_next;
/* Counts the outline strikes thrown away, so an answer kept about one
 * (font_resource) is not taken for another made where it was. */
static uint32_t outline_dropped;
/* The record FMSwapFont answers with (a pointer in the system heap). */
static gaddr fmoutput;

/* The family's outline drawn at ppem as a strike, made the first time. */
static gaddr outline_nfnt(gaddr sf, int ppem)
{
    gaddr data = rd32(sf);
    for (int i = 0; i < NOUTLINE; i++)
        if (outline_strikes[i].sfnt == sf && outline_strikes[i].data == data && outline_strikes[i].ppem == ppem &&
            outline_strikes[i].nfnt && rd32(outline_strikes[i].nfnt))
            return outline_strikes[i].nfnt;
    uint32_t len = (uint32_t)tb_GetHandleSize(sf);
    uint8_t *copy = bb_malloc(len ? len : 1, BB_BYTES);
    gget(copy, data, len);
    tt_font tf;
    uint8_t *nfnt = NULL;
    uint32_t nlen = 0;
    gaddr h = 0;
    if (tt_open(&tf, copy, len) && tt_make_nfnt(&tf, ppem, &nfnt, &nlen)) {
        h = mm_new_handle_in(rd32(LM_SysZone), nlen, false);
        if (h && rd32(h)) {
            gput(rd32(h), nfnt, nlen);
            tb_HPurge(h);
        }
        bb_free(nfnt);
    }
    bb_free(copy);
    if (!h)
        return 0;
    int i = outline_next++ % NOUTLINE;
    if (outline_strikes[i].nfnt && outline_strikes[i].nfnt != h) {
        tb_DisposeHandle(outline_strikes[i].nfnt);
        outline_dropped++;
    }
    outline_strikes[i].sfnt = sf;
    outline_strikes[i].data = data;
    outline_strikes[i].ppem = ppem;
    outline_strikes[i].nfnt = h;
    return h;
}

/* The strikes made from PostScript Type 1 outlines (a family whose FOND
 * names an 'LWFN' file, type1.c, and has no 'sfnt'), as Adobe Type
 * Manager made them: by the FOND (and where its data was), the size. */
static struct {
    gaddr fond, data, nfnt;
    int ppem;
} type1_strikes[NOUTLINE];
static int type1_next;
/* The FONDs found to have no Type 1 font (looking is a search of the
 * font folders), until their data moves. */
static struct {
    gaddr fond, data;
} type1_none[NOUTLINE];
static int type1_none_next;

static gaddr type1_nfnt(int family, gaddr fond, int ppem)
{
    gaddr data = rd32(fond);
    for (int i = 0; i < NOUTLINE; i++)
        if (type1_strikes[i].fond == fond && type1_strikes[i].data == data && type1_strikes[i].ppem == ppem &&
            type1_strikes[i].nfnt && rd32(type1_strikes[i].nfnt))
            return type1_strikes[i].nfnt;
    for (int i = 0; i < NOUTLINE; i++)
        if (type1_none[i].fond == fond && type1_none[i].data == data)
            return 0;
    uint8_t *nfnt = NULL;
    uint32_t nlen = 0;
    gaddr h = 0;
    if (t1_make_nfnt(family, ppem, &nfnt, &nlen)) {
        h = mm_new_handle_in(rd32(LM_SysZone), nlen, false);
        if (h && rd32(h)) {
            gput(rd32(h), nfnt, nlen);
            tb_HPurge(h);
        }
        bb_free(nfnt);
    } else {
        int i = type1_none_next++ % NOUTLINE;
        type1_none[i].fond = fond;
        type1_none[i].data = data;
    }
    if (!h)
        return 0;
    int i = type1_next++ % NOUTLINE;
    if (type1_strikes[i].nfnt && type1_strikes[i].nfnt != h) {
        tb_DisposeHandle(type1_strikes[i].nfnt);
        outline_dropped++;
    }
    type1_strikes[i].fond = fond;
    type1_strikes[i].data = data;
    type1_strikes[i].ppem = ppem;
    type1_strikes[i].nfnt = h;
    return h;
}

/* The strike the Font Manager draws a size from when the family has an
 * outline and outline_chosen says to draw it: a strike made from the
 * outline at that size (its 'sfnt', else its Type 1 font). Above 127
 * points the outline is drawn at a fraction of the size and that strike
 * scaled, in *got. */
static gaddr outline_strike(int family, int size, int *got)
{
    uint16_t res_err = rd16(LM_ResErr);
    gaddr sf = sfnt_resource(family);
    int k;
    if (!sf && (k = classic_index(family)) >= 0 && classic_fonts[k].drawn_as != family &&
        !tb_GetResource((int32_t)fourcc("FOND"), (int16_t)family)) {
        family = classic_fonts[k].drawn_as;
        sf = sfnt_resource(family);
    }
    gaddr h = 0;
    int ppem = size, parts = size > 0 ? (size + MAX_PPEM - 1) / MAX_PPEM : 1;
    if (parts > 1)
        ppem = (size + parts / 2) / parts;
    if (sf && size > 0 && outline_chosen(family, size)) {
        int8_t state = tb_HGetState(sf);
        tb_HLock(sf);
        h = outline_nfnt(sf, ppem);
        tb_HSetState(sf, state);
    } else if (!sf && size > 0) {
        gaddr fond = tb_GetResource((int32_t)fourcc("FOND"), (int16_t)family);
        if (fond && rd32(fond) && type1_chosen(family, size)) {
            int8_t state = tb_HGetState(fond);
            tb_HNoPurge(fond);
            h = type1_nfnt(family, fond, ppem);
            tb_HSetState(fond, state);
        }
    }
    if (h)
        *got = ppem;
    wr16(LM_ResErr, res_err);
    return h;
}

/* A fresh machine: the strikes made from outlines, and the answers kept
 * about strikes (font_resource, by outline_dropped), were handles in the
 * last machine's memory, where the same addresses now hold other blocks.
 * Kept, a measurement read a strike from them (GetFontInfo's ascent of
 * -26788 in PrintOwnDriver's test, after other tests), and making a new
 * outline strike disposed of a handle that was not one; FMSwapFont's
 * record was written over whatever block is there now. */
void qd_text_reset(void)
{
    memset(outline_strikes, 0, sizeof outline_strikes);
    outline_next = 0;
    memset(type1_strikes, 0, sizeof type1_strikes);
    type1_next = 0;
    memset(type1_none, 0, sizeof type1_none);
    type1_none_next = 0;
    outline_dropped++;
    fmoutput = 0;
}

/* The last few answers kept: every measurement loads the strike, and
 * finding it searched the open resource files each time (TextEdit placing
 * its caret measured the line again for every character inserted, and
 * Sirtet's Keys text took minutes).  An answer holds while the resource
 * files in use are the same and its handle still holds the same data. */
static gaddr font_resource(int family, int size, int *got)
{
    enum { NFONTS = 16 };
    static struct {
        int family, size;
        uint32_t top;
        uint16_t cur;
        gaddr h, data;
        bool outline_preferred; /* the choice it was made under */
        uint32_t outline_dropped;
    } fonts[NFONTS];
    static int next;
    static int sizes[NFONTS]; /* each one's strike's own size */
    uint32_t top = rd32(LM_TopMapHndl);
    uint16_t cur = rd16(LM_CurMap);
    for (int i = 0; i < NFONTS; i++)
        if (fonts[i].h && fonts[i].family == family && fonts[i].size == size && fonts[i].top == top &&
            fonts[i].cur == cur && rd32(fonts[i].h) == fonts[i].data &&
            fonts[i].outline_preferred == outline_preferred && fonts[i].outline_dropped == outline_dropped) {
            *got = sizes[i] > 0 ? sizes[i] : size;
            return fonts[i].h;
        }
    *got = size;
    gaddr h = outline_strike(family, size, got);
    if (!h)
        h = font_resource_lookup(family, size, got);
    if (h && rd32(h)) {
        int i = next++ % NFONTS;
        sizes[i] = *got;
        fonts[i].family = family;
        fonts[i].size = size;
        fonts[i].top = top;
        fonts[i].cur = cur;
        fonts[i].h = h;
        fonts[i].data = rd32(h);
        fonts[i].outline_preferred = outline_preferred;
        fonts[i].outline_dropped = outline_dropped;
    }
    return h;
}

/* The family's strike nearest the size, and that strike's size in *got. */
static gaddr font_resource_of(int family, int size, int *got)
{
    gaddr fond = tb_GetResource((int32_t)fourcc("FOND"), (int16_t)family);
    if (fond && rd32(fond)) {
        gaddr f = rd32(fond);
        gaddr assoc = f + FamRec_SIZEOF;
        int n = (int)rd16(assoc) + 1;
        int best_id = -1, best_d = 1 << 30, best_size = size;
        for (int i = 0; i < n; i++) {
            gaddr e = assoc + 2 + (uint32_t)i * 6;
            int fsize = rd16s(e), fstyle = rd16s(e + 2), fid = rd16s(e + 4);
            if (fstyle != 0 || fsize == 0) /* plain bitmap strikes only (0 = outline) */
                continue;
            int d = abs(fsize - size) * 2 + (fsize > size);
            if (d < best_d) {
                best_d = d;
                best_id = fid;
                best_size = fsize;
            }
        }
        if (best_id >= 0) {
            gaddr h = family_font(fond, fourcc("NFNT"), (int16_t)best_id);
            if (!h)
                h = family_font(fond, fourcc("FONT"), (int16_t)best_id);
            if (h && rd32(h)) {
                *got = best_size;
                return h;
            }
        }
    }
    gaddr h = tb_GetResource((int32_t)fourcc("FONT"), (int16_t)(family * 128 + size));
    *got = size;
    return h && rd32(h) ? h : 0;
}

static void port_font(gaddr port, int *family, int *size, int *face)
{
    *family = GrafPort_txFont(port);
    *size = GrafPort_txSize(port);
    *face = GrafPort_txFace(port);
    if (*family == 0) {
        *family = rd16s(LM_SysFontFam);
        if (*size == 0)
            *size = rd16s(LM_SysFontSiz) ? rd16s(LM_SysFontSiz) : 12;
    } else if (*family == 1) {
        *family = rd16s(LM_ApFontID);
    }
    if (*size <= 0)
        *size = 12;
}

static bool load_strike(gaddr port, strike *s)
{
    int family, size, face;
    port_font(port, &family, &size, &face);
    uint8_t saved = rd8(LM_ResLoad);
    wr8(LM_ResLoad, 1);
    int got = size;
    gaddr h = font_resource(family, size, &got);
    if (!h && family != rd16s(LM_SysFontFam)) /* fall back to the system font */
        h = font_resource(rd16s(LM_SysFontFam), size, &got);
    wr8(LM_ResLoad, saved);
    memset(s, 0, sizeof *s);
    s->face = face;
    if (!h)
        return false;
    gaddr f = rd32(h);
    s->handle = h;
    s->rec = f;
    s->num = s->den = s->gnum = s->gden = 1;
    if (got > 0 && got != size) {
        s->num = size;
        s->den = got;
        if (!rd8(LM_FScaleDisable)) {
            s->gnum = size;
            s->gden = got;
        }
    }
    s->first = rd16s(f + 2);
    s->last = rd16s(f + 4);
    s->kern = rd16s(f + 8);
    int ndescent = rd16s(f + 10);
    s->rows = rd16s(f + 14);
    uint32_t owtloc = rd16(f + 16);
    if (ndescent > 0) /* NFNT: high word of owTLoc */
        owtloc |= (uint32_t)ndescent << 16;
    s->widmax = scale_by(rd16s(f + 6), s->num, s->den);
    s->height = scale_by(s->rows, s->gnum, s->gden);
    s->ascent = scale_by(rd16s(f + 18), s->gnum, s->gden);
    s->descent = scale_by(rd16s(f + 20), s->gnum, s->gden);
    s->leading = scale_by(rd16s(f + 22), s->gnum, s->gden);
    s->row_words = rd16s(f + 24);
    s->image = f + 26;
    s->loc = s->image + (uint32_t)s->row_words * 2u * (uint32_t)s->rows;
    s->ow = f + 16 + owtloc * 2;
    return true;
}

/* Index of a character's glyph (the missing-glyph slot if absent). */
static int glyph_index(const strike *s, uint8_t c, int *offset, int *width)
{
    int missing = s->last - s->first + 1;
    int i = (c < s->first || c > s->last) ? missing : c - s->first;
    uint16_t ow = rd16(s->ow + (uint32_t)i * 2);
    if (ow == 0xFFFF) {
        i = missing;
        ow = rd16(s->ow + (uint32_t)i * 2);
    }
    *offset = (ow >> 8) + s->kern;
    *width = ow & 0xFF;
    return i;
}

static int style_extra(int face)
{
    int e = 0;
    if (face & bold)
        e++;
    if (face & outline)
        e++;
    if (face & shadow)
        e += 2;
    if (face & condense)
        e--;
    if (face & extend)
        e++;
    return e;
}

static int char_advance(const strike *s, uint8_t c, gaddr port)
{
    if (!s->rec)
        return 7;
    int off, w;
    glyph_index(s, c, &off, &w);
    int adv = scale_by(w, s->num, s->den) + style_extra(s->face);
    if (c == ' ') {
        int32_t sp = (int32_t)GrafPort_spExtra(port);
        adv += (sp + 0x8000) >> 16;
    }
    return adv;
}

/* CharExtra's widening of every character but the space, as a Fixed
 * number of pixels. The colour port keeps it in chExtra as 4.12 per point
 * of txSize, so it scales with the size; a basic port has no chExtra. */
static int32_t char_extra(gaddr port)
{
    if (!qd_port_is_color(port))
        return 0;
    int family, size, face;
    port_font(port, &family, &size, &face);
    return (int32_t)CGrafPort_chExtra(port) * size * 16;
}

/* Where each character starts, from the start of the text: the extra is
 * fractional, so it accumulates as a Fixed and is rounded once per
 * character rather than lost on each one, and measuring and drawing step
 * through the same positions. */
static int pen_offset(int32_t fixed) { return (int)((fixed + 0x8000) >> 16); }

static int32_t char_step(const strike *s, uint8_t c, gaddr port, int32_t extra)
{
    return ((int32_t)char_advance(s, c, port) << 16) + (c == ' ' ? 0 : extra);
}

static void note_width_table(const strike *s, gaddr port);

int qd_text_width(gaddr port, const uint8_t *text, int len)
{
    strike s;
    if (load_strike(port, &s))
        note_width_table(&s, port);
    int32_t extra = char_extra(port), w = 0;
    for (int i = 0; i < len; i++)
        w += char_step(&s, text[i], port, extra);
    return pen_offset(w);
}

/* Draw one glyph's bitmap with its top-left at (x, top) in local coordinates. */
static void draw_glyph(const strike *s, int idx, int x, int top, const pixdst *d, const hrgn *clip, int mode,
                       uint32_t fg, uint32_t bk)
{
    int c0 = (int16_t)rd16(s->loc + (uint32_t)idx * 2), c1 = (int16_t)rd16(s->loc + (uint32_t)idx * 2 + 2);
    int gw = c1 - c0;
    if (gw <= 0)
        return;
    gaddr row_base = s->image;
    uint32_t row_bytes = (uint32_t)s->row_words * 2;
    /* A scaled strike: each pixel drawn from the one of the strike's it
     * falls in. */
    int dw = scale_by(gw, s->gnum, s->gden);
    if (!(s->face & bold) && dw <= 1024) {
        /* A row's run at a time, each run the glyph's row inside one of
         * the clip's intervals: in the copy modes every pixel, in the
         * others the set ones. */
        uint32_t vals[1024], dv[1024];
        uint8_t bits[1024];
        uint32_t inv = px_mask(d->depth);
        for (int r = 0; r < s->height; r++) {
            int y = top + r;
            int n;
            const int16_t *xs = hrgn_row(clip, y, &n);
            if (!xs)
                continue;
            int sr = (int)((int64_t)r * s->gden / s->gnum);
            if (sr >= s->rows)
                sr = s->rows - 1;
            int x0 = x + ((s->face & italic) ? (s->ascent - r) / 2 : 0);
            gaddr srow = row_base + (uint32_t)sr * row_bytes;
            bool unscaled = s->gnum == s->gden;
            for (int k = 0; k < dw; k++) {
                int col = unscaled ? c0 + k : c0 + (int)((int64_t)k * s->gden / s->gnum);
                if (col >= c1)
                    col = c1 - 1;
                bits[k] = (rd8(srow + (uint32_t)(col >> 3)) >> (7 - (col & 7))) & 1;
            }
            int dr = y - d->bounds.top;
            for (int j = 0; j < n; j += 2) {
                int lo = xs[j] > x0 ? xs[j] : x0, hi = xs[j + 1] < x0 + dw ? xs[j + 1] : x0 + dw;
                if (hi <= lo)
                    continue;
                int dc = lo - d->bounds.left, cn = hi - lo;
                const uint8_t *b = bits + (lo - x0);
                if ((mode & 3) == 0) {
                    for (int i = 0; i < cn; i++)
                        vals[i] = apply_mode(mode, b[i], 0, fg, bk, inv);
                    qd_put_row(d, dc, dc + cn, dr, vals);
                    continue;
                }
                if (d->depth != 8 && d->depth != 16) { /* the set pixels, one by one */
                    for (int i = 0; i < cn; i++)
                        if (b[i])
                            put_px(d, dc + i, dr, apply_mode(mode, 1, get_px(d, dc + i, dr), fg, bk, inv));
                    continue;
                }
                /* At 8 and 16 bits the run stored whole, the unset pixels as
                 * they were. */
                qd_get_row(d, dc, dc + cn, dr, dv);
                for (int i = 0; i < cn; i++)
                    vals[i] = b[i] ? apply_mode(mode, 1, dv[i], fg, bk, inv) : dv[i];
                qd_put_row(d, dc, dc + cn, dr, vals);
            }
        }
        return;
    }
    for (int r = 0; r < s->height; r++) {
        int y = top + r;
        int n;
        const int16_t *xs = hrgn_row(clip, y, &n);
        if (!xs)
            continue;
        int sr = (int)((int64_t)r * s->gden / s->gnum);
        if (sr >= s->rows)
            sr = s->rows - 1;
        int italic_shift = (s->face & italic) ? (s->ascent - r) / 2 : 0;
        for (int k = 0; k < dw; k++) {
            int col = c0 + (int)((int64_t)k * s->gden / s->gnum);
            if (col >= c1)
                col = c1 - 1;
            int bit = (rd8(row_base + (uint32_t)sr * row_bytes + (uint32_t)(col >> 3)) >> (7 - (col & 7))) & 1;
            int xx = x + k + italic_shift;
            bool in = false;
            for (int j = 0; j < n; j += 2)
                if (xx >= xs[j] && xx < xs[j + 1])
                    in = true;
            if (!in)
                continue;
            if (!bit && (mode & 3) != 0) /* or/xor/bic leave unset pixels alone */
                continue;
            int dc = xx - d->bounds.left, dr = y - d->bounds.top;
            put_px(d, dc, dr, apply_mode(mode, bit, get_px(d, dc, dr), fg, bk, px_mask(d->depth)));
            if ((s->face & bold) && bit && xx + 1 < xs[n - 1]) {
                int dc2 = dc + 1;
                put_px(d, dc2, dr, apply_mode(mode, 1, get_px(d, dc2, dr), fg, bk, px_mask(d->depth)));
            }
        }
    }
}

/* srcCopy and notSrcCopy paint a character's whole cell, its advance wide
 * from the ascent to the descent, the glyph's unset pixels in the
 * background: programs redraw a number over the last one so (Maelstrom's
 * score and lives), and the old digits must not show through. */
static void paint_cell(const strike *s, int x, int w, int base, const pixdst *d, const hrgn *clip, int mode,
                       uint32_t fg, uint32_t bk)
{
    /* (Only the copy modes paint the cell: each pixel the background, or
     * the foreground for notSrcCopy, whatever was there.) */
    uint32_t v = apply_mode(mode, 0, 0, fg, bk, px_mask(d->depth)), vals[256];
    for (int i = 0; i < 256; i++)
        vals[i] = v;
    for (int y = base - s->ascent; y < base + s->descent; y++) {
        int n;
        const int16_t *xs = hrgn_row(clip, y, &n);
        if (!xs)
            continue;
        for (int j = 0; j < n; j += 2) {
            int x0 = xs[j] > x ? xs[j] : x, x1 = xs[j + 1] < x + w ? xs[j + 1] : x + w;
            for (int xx = x0; xx < x1; xx += 256) {
                int dc = xx - d->bounds.left, dr = y - d->bounds.top;
                qd_put_row(d, dc, dc + (x1 - xx < 256 ? x1 - xx : 256), dr, vals);
            }
        }
    }
}

void qd_draw_text(gaddr port, const uint8_t *text, int len)
{
    /* A negative count (DrawText's is a signed integer) draws nothing. */
    if (len < 0)
        len = 0;
    strike s;
    bool have = load_strike(port, &s);
    if (have)
        note_width_table(&s, port);
    uint32_t loc = rd32(port + GrafPort_pnLoc_off);
    int x = pt_h(loc), base = pt_v(loc);
    int start = x;
    qd_pic_text(port, x, base, text, len);
    int32_t extra = char_extra(port), at = 0;
    if (have && GrafPort_pnVis(port) < 0) {
        /* A hidden pen (a picture being recorded) draws nothing. */
        for (int i = 0; i < len; i++)
            at += char_step(&s, text[i], port, extra);
        x = start + pen_offset(at);
    } else if (have) {
        int8_t st = tb_HGetState(s.handle);
        tb_HLock(s.handle);
        load_strike(port, &s); /* re-read after locking */
        pixdst d = qd_port_pixels(port);
        hrgn clip;
        hrgn_init(&clip);
        qd_port_clip(port, &clip);
        uint32_t fg, bk;
        qd_port_bits(port, &fg, &bk);
        int mode = GrafPort_txMode(port) & 7;
        /* Characters wholly outside the clip are only measured: a long
         * line drawn into a narrow view (a log TextEdit never wraps,
         * UAE's, drawn again at each line added) was drawn glyph by
         * glyph, all of them clipped away. */
        qrect cb = hrgn_bbox(&clip);
        uint64_t drawn = 0; /* the glyphs' cells, in pixels */
        for (int i = 0; i < len; i++) {
            int off, w;
            int idx = glyph_index(&s, text[i], &off, &w);
            off = scale_by(off, s.gnum, s.gden);
            at += char_step(&s, text[i], port, extra);
            int adv = start + pen_offset(at) - x;
            /* (A margin for a face's emboldening, outline, shadow and
             * italic slant.) */
            int c0 = (int16_t)rd16(s.loc + (uint32_t)idx * 2), c1 = (int16_t)rd16(s.loc + (uint32_t)idx * 2 + 2);
            int margin = 8 + s.height / 2, dw = c1 > c0 ? scale_by(c1 - c0, s.gnum, s.gden) : 0;
            int gl = (x + off < x ? x + off : x) - margin, gr = (x + off + dw > x + adv ? x + off + dw : x + adv) + margin;
            bool outside = gl >= cb.right || gr <= cb.left;
            if (!outside) {
                if ((mode & 3) == 0 && adv > 0)
                    paint_cell(&s, x, adv, base, &d, &clip, mode, fg, bk);
                draw_glyph(&s, idx, x + off, base - s.ascent, &d, &clip, mode, fg, bk);
                drawn += (uint64_t)(adv > 0 ? adv : 0) * (uint64_t)(s.ascent + s.descent);
            }
            x += adv;
        }
        /* The time the glyphs took, headless, as other drawing's: a
         * benchmark drawing text for so many ticks (System Info's Display
         * test) otherwise drew it a hundred thousand times a tick.  (Not
         * in a 68000's own cycles, whose accurate timing has text in its
         * calls' instructions.) */
        machine_charge_drawing(drawn, 0);
        if ((s.face & underline) && x > start) {
            hrgn line;
            hrgn_init(&line);
            hrgn_rect(&line, (qrect){ (int16_t)(base + 1), (int16_t)start, (int16_t)(base + 2), (int16_t)x });
            hrgn_op(&line, &line, &clip, RGN_SECT);
            qd_fill_region(port, &line, qd_pat_black, 8 + (mode & 3));
            hrgn_free(&line);
        }
        hrgn_free(&clip);
        tb_HSetState(s.handle, st);
        walker_note_text(port, base - s.ascent, start, base + s.descent, x, text, len);
        if (qd_rec_active(port)) {
            int family, size, face;
            port_font(port, &family, &size, &face);
            qd_rec_text(port, family, size, face, start, base, text, len, x - start);
        }
    } else {
        x += 7 * len;
    }
    wr32(port + GrafPort_pnLoc_off, make_pt((int16_t)base, (int16_t)x));
}

/* ---- Traps ---- */

void tb_TextFont(int16_t f) { GrafPort_set_txFont(qd_port(), f); }
void tb_TextFace(int16_t thef) { GrafPort_set_txFace(qd_port(), (uint8_t)thef); }
void tb_TextMode(int16_t m) { GrafPort_set_txMode(qd_port(), m); }
void tb_TextSize(int16_t s) { GrafPort_set_txSize(qd_port(), s); }
void tb_SpaceExtra(int32_t e) { GrafPort_set_spExtra(qd_port(), e); }
/* CharExtra keeps the extra per point of the current size, in 4.12 (Inside
 * Macintosh: Text), which is why programs set the size first; a colour port
 * alone has the field, and a basic port ignores the call. */
void tb_CharExtra(int32_t extra)
{
    gaddr port = qd_port();
    if (!qd_port_is_color(port))
        return;
    int family, size, face;
    port_font(port, &family, &size, &face);
    int64_t v = ((int64_t)extra / size + 8) >> 4;
    CGrafPort_set_chExtra(port, (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v));
}

static void draw_guest(gaddr p, int n)
{
    uint8_t *buf = bb_malloc(n > 0 ? (size_t)n : 1, BB_BYTES);
    gget(buf, p, (uint32_t)(n > 0 ? n : 0));
    qd_draw_text(qd_port(), buf, n);
    bb_free(buf);
}

/* Text goes through the port's textProc when the application installed one. */
static void text_entry(gaddr p, int n)
{
    gaddr port = qd_port();
    gaddr procs = port ? GrafPort_grafProcs(port) : 0;
    gaddr proc = procs ? rd32(procs + QDProcs_textProc_off) : 0;
    if (!proc || native_index_for(proc) >= 0) {
        draw_guest(p, n);
        return;
    }
    gaddr sp0 = g_cpu->a[7];
    cpu_push16(g_cpu, (uint16_t)n);
    cpu_push32(g_cpu, p);
    cpu_push32(g_cpu, 0x00010001); /* numer, denom: 1:1 */
    cpu_push32(g_cpu, 0x00010001);
    guest_call(proc);
    guest_result(sp0, 0);
}

void tb_DrawChar(int16_t thec)
{
    gaddr c = mm_scratch_ptr(1, false);
    wr8(c, (uint8_t)thec);
    text_entry(c, 1);
    tb_DisposePtr(c);
}

void tb_DrawString(gaddr s) { text_entry(s + 1, rd8(s)); }
void tb_DrawText(gaddr tb, int16_t fb, int16_t bc) { text_entry(tb + (uint32_t)fb, bc); }
/* StdText: the text scaled by numer/denom (Points, vertical first), as a
 * printer driver drawing a page at its own resolution asks (Apple's
 * StyleWriter driver draws at 360 dots an inch, five times the size): at
 * the size scaled vertically, the pen moved on by the width scaled
 * across. */
void tb_StdText(int16_t n, gaddr p, uint32_t numer, uint32_t denom)
{
    int nv = pt_v(numer), nh = pt_h(numer), dv = pt_v(denom), dh = pt_h(denom);
    gaddr port = qd_port();
    if ((nv == dv && nh == dh) || nv <= 0 || nh <= 0 || dv <= 0 || dh <= 0 || !port || n <= 0) {
        draw_guest(p, n);
        return;
    }
    int family, size, face;
    port_font(port, &family, &size, &face);
    int16_t was = GrafPort_txSize(port);
    uint32_t start = rd32(port + GrafPort_pnLoc_off);
    int w = tb_TextWidth(p, 0, n);
    long scaled = ((long)size * nv + dv / 2) / dv;
    GrafPort_set_txSize(port, (int16_t)(scaled < 1 ? 1 : scaled > 32767 ? 32767 : scaled));
    draw_guest(p, n);
    GrafPort_set_txSize(port, was);
    long h = pt_h(start) + ((long)w * nh + dh / 2) / dh;
    wr32(port + GrafPort_pnLoc_off, make_pt(pt_v(start), (int16_t)h));
}

static void font_info(gaddr port, gaddr ip);

/* StdTxMeas: the width and the font's measurements, scaled by numer and
 * denom (Points, vertical first, as StdText scales); they come back 1:1,
 * nothing more to scale. */
int16_t tb_StdTxMeas(int16_t n, gaddr p, gaddr numer, gaddr denom, gaddr info)
{
    gaddr port = qd_port();
    uint32_t nu = numer ? rd32(numer) : 0x00010001, de = denom ? rd32(denom) : 0x00010001;
    int nv = pt_v(nu), nh = pt_h(nu), dv = pt_v(de), dh = pt_h(de);
    int w = tb_TextWidth(p, 0, n);
    if ((nv == dv && nh == dh) || nv <= 0 || nh <= 0 || dv <= 0 || dh <= 0 || !port) {
        if (info)
            font_info(port, info);
        return (int16_t)w;
    }
    if (info) {
        int family, size, face;
        port_font(port, &family, &size, &face);
        int16_t was = GrafPort_txSize(port);
        long scaled = ((long)size * nv + dv / 2) / dv;
        GrafPort_set_txSize(port, (int16_t)(scaled < 1 ? 1 : scaled > 32767 ? 32767 : scaled));
        font_info(port, info);
        GrafPort_set_txSize(port, was);
    }
    wr32(numer, 0x00010001);
    wr32(denom, 0x00010001);
    long sw = ((long)w * nh + dh / 2) / dh;
    return (int16_t)(sw > 32767 ? 32767 : sw);
}

int16_t tb_CharWidth(int16_t thec)
{
    uint8_t c = (uint8_t)thec;
    return (int16_t)qd_text_width(qd_port(), &c, 1);
}

static int width_guest(gaddr p, int n)
{
    uint8_t *buf = bb_malloc(n > 0 ? (size_t)n : 1, BB_BYTES);
    gget(buf, p, (uint32_t)(n > 0 ? n : 0));
    int w = qd_text_width(qd_port(), buf, n);
    bb_free(buf);
    return w;
}

int16_t tb_StringWidth(gaddr s) { return (int16_t)width_guest(s + 1, rd8(s)); }
int16_t tb_TextWidth(gaddr tb, int16_t fb, int16_t bc) { return (int16_t)width_guest(tb + (uint32_t)fb, bc); }

/* GetFontInfo: through the port's measuring procedure when a program (a
 * printer driver) put its own in grafProcs, as QuickDraw asked it, for no
 * text at 1:1, its answer scaled by what it left in numer and denom
 * (Apple's StyleWriter driver measures its pages' text so, at 360 dots
 * an inch, and clipped it to the 72 dpi descent without). */
void tb_GetFontInfo(gaddr ip)
{
    gaddr port = qd_port();
    gaddr procs = port ? GrafPort_grafProcs(port) : 0;
    gaddr proc = procs ? rd32(procs + QDProcs_txMeasProc_off) : 0;
    gaddr nd = proc && native_index_for(proc) < 0 && g_cpu ? mm_scratch_ptr(8, false) : 0;
    if (!nd) {
        font_info(port, ip);
        return;
    }
    wr32(nd, 0x00010001);
    wr32(nd + 4, 0x00010001);
    gaddr sp0 = g_cpu->a[7];
    cpu_push16(g_cpu, 0);
    cpu_push16(g_cpu, 0);
    cpu_push32(g_cpu, 0);
    cpu_push32(g_cpu, nd);
    cpu_push32(g_cpu, nd + 4);
    cpu_push32(g_cpu, ip);
    guest_call(proc);
    guest_result(sp0, 2);
    int nv = pt_v(rd32(nd)), nh = pt_h(rd32(nd)), dv = pt_v(rd32(nd + 4)), dh = pt_h(rd32(nd + 4));
    if (nv > 0 && nh > 0 && dv > 0 && dh > 0 && (nv != dv || nh != dh)) {
        static const uint32_t vertical[] = { FontInfo_ascent_off, FontInfo_descent_off, FontInfo_leading_off };
        for (int k = 0; k < 3; k++)
            wr16(ip + vertical[k], (uint16_t)(((int16_t)rd16(ip + vertical[k]) * nv + dv / 2) / dv));
        wr16(ip + FontInfo_widMax_off, (uint16_t)(((int16_t)rd16(ip + FontInfo_widMax_off) * nh + dh / 2) / dh));
    }
    tb_DisposePtr(nd);
}

static void font_info(gaddr port, gaddr ip)
{
    strike s;
    if (!load_strike(port, &s)) {
        wr16(ip, 9);
        wr16(ip + 2, 3);
        wr16(ip + 4, 7);
        wr16(ip + 6, 0);
        return;
    }
    wr16(ip + FontInfo_ascent_off, (uint16_t)s.ascent);
    wr16(ip + FontInfo_descent_off, (uint16_t)s.descent);
    wr16(ip + FontInfo_widMax_off, (uint16_t)(s.widmax + style_extra(s.face)));
    wr16(ip + FontInfo_leading_off, (uint16_t)s.leading);
}

void tb_InitFonts(void)
{
    /* Font data is found on demand; just make sure the defaults are sane. */
    if (!rd16(LM_SysFontSiz))
        wr16(LM_SysFontSiz, 12);
}

void tb_GetFontName(int16_t fnum, gaddr fnam)
{
    wr8(fnam, 0);
    /* systemFont and applFont name the families they stand for: Mac OS
     * 8's Finder takes its views font, applFont in its defaults, by name,
     * and an empty name made it the system font (Charcoal 10, scaled). */
    if (fnum == 0 && rd16s(LM_SysFontFam))
        fnum = rd16s(LM_SysFontFam);
    else if (fnum == 1)
        fnum = rd16s(LM_ApFontID);
    int k = classic_index(fnum);
    if (k >= 0) {
        size_t n = strlen(classic_fonts[k].name);
        wr8(fnam, (uint8_t)n);
        gput(fnam + 1, classic_fonts[k].name, (uint32_t)n);
        return;
    }
    gaddr name = mm_scratch_ptr(256, true);
    gaddr id = mm_scratch_ptr(2, false), type = mm_scratch_ptr(4, false);
    uint8_t saved = rd8(LM_ResLoad);
    wr8(LM_ResLoad, 0);
    gaddr h = tb_GetResource((int32_t)fourcc("FOND"), fnum);
    if (!h)
        h = tb_GetResource((int32_t)fourcc("FONT"), (int16_t)(fnum * 128));
    wr8(LM_ResLoad, saved);
    if (h) {
        tb_GetResInfo(h, id, type, name);
        gmemcpy(fnam, name, (uint32_t)rd8(name) + 1);
    }
    tb_DisposePtr(name);
    tb_DisposePtr(id);
    tb_DisposePtr(type);
}

void tb_GetFNum(gaddr fnam, gaddr fnum)
{
    wr16(fnum, 0);
    uint8_t saved = rd8(LM_ResLoad);
    wr8(LM_ResLoad, 0);
    gaddr h = tb_GetNamedResource((int32_t)fourcc("FOND"), fnam);
    gaddr id = mm_scratch_ptr(2, false), type = mm_scratch_ptr(4, false);
    if (h) {
        tb_GetResInfo(h, id, type, 0);
        wr16(fnum, rd16(id));
    } else if ((h = tb_GetNamedResource((int32_t)fourcc("FONT"), fnam))) {
        tb_GetResInfo(h, id, type, 0);
        wr16(fnum, (uint16_t)((int16_t)rd16(id) / 128));
    } else {
        char name[256];
        pstr_to_c(fnam, name, sizeof name);
        for (unsigned i = 0; i < sizeof classic_fonts / sizeof classic_fonts[0]; i++)
            if (!strcasecmp(name, classic_fonts[i].name))
                wr16(fnum, (uint16_t)classic_fonts[i].num);
    }
    wr8(LM_ResLoad, saved);
    tb_DisposePtr(id);
    tb_DisposePtr(type);
}

int8_t tb_RealFont(int16_t fnum, int16_t sz)
{
    if (sz == 0) /* size 0 is the default size, as TextSize 0 is: the system font's */
        sz = rd16(LM_SysFontSiz) ? (int16_t)rd16(LM_SysFontSiz) : 12;
    int k = classic_index(fnum);
    if (k >= 0 && classic_fonts[k].drawn_as != fnum && !tb_GetResource((int32_t)fourcc("FOND"), fnum))
        fnum = classic_fonts[k].drawn_as;
    gaddr fond = tb_GetResource((int32_t)fourcc("FOND"), fnum);
    if (fond && rd32(fond)) {
        gaddr assoc = rd32(fond) + FamRec_SIZEOF;
        int n = (int)rd16(assoc) + 1;
        for (int i = 0; i < n; i++) {
            int size = rd16s(assoc + 2 + (uint32_t)i * 6);
            if (size == sz || size == 0)
                return 1;
        }
        return 0;
    }
    return tb_GetResource((int32_t)fourcc("FONT"), (int16_t)(fnum * 128 + sz)) != 0;
}

void tb_SetFontLock(int8_t lflag) {}
void tb_SetFScaleDisable(int8_t disable) { wr8(LM_FScaleDisable, disable ? 0xFF : 0); }
void tb_SetFractEnable(int8_t enable) { wr8(LM_FractEnable, enable ? 0xFF : 0); }

/* The width table of the font FMSwapFont last chose (WidthTabHandle, and
 * WidthPtr to it), as the Font Manager kept it for programs that measure
 * text themselves: each character's advance as a Fixed, and the font. */
static void fill_width_table(const strike *s, gaddr port, int16_t family, int16_t size, uint8_t face, uint16_t device,
                             uint32_t numer, uint32_t denom)
{
    gaddr h = rd32(LM_WidthTabHandle);
    if (!h || !rd32(h)) {
        h = mm_new_handle_in(rd32(LM_SysZone), WidthTable_SIZEOF, true);
        if (!h)
            return;
        wr32(LM_WidthTabHandle, h);
        gaddr list = mm_new_handle_in(rd32(LM_SysZone), 4, true); /* the cached tables: just this one */
        if (list) {
            wr32(rd32(list), h);
            wr32(LM_WidthListHand, list);
        }
    }
    gaddr t = rd32(h);
    for (int c = 0; c < 256; c++)
        wr32(t + WidthTable_tabData_off + (uint32_t)c * 4, (uint32_t)char_advance(s, (uint8_t)c, port) << 16);
    WidthTable_set_tabFont(t, s->handle);
    WidthTable_set_sExtra(t, (int32_t)GrafPort_spExtra(port));
    wr32(t + WidthTable_style_off, (uint32_t)style_extra(s->face) << 16);
    wr16(t + WidthTable_fID_off, (uint16_t)family);
    wr16(t + WidthTable_fSize_off, (uint16_t)size);
    wr16(t + WidthTable_face_off, face);
    wr16(t + WidthTable_device_off, device);
    wr32(t + WidthTable_inNumer_off, numer);
    wr32(t + WidthTable_inDenom_off, denom);
    wr16(t + WidthTable_aFID_off, (uint16_t)family);
    uint16_t res_err = rd16(LM_ResErr); /* measuring text leaves ResErr alone */
    wr32(t + WidthTable_fHand_off, tb_GetResource((int32_t)fourcc("FOND"), family));
    wr16(LM_ResErr, res_err);
    wr8(t + WidthTable_usedFam_off, rd32(t + WidthTable_fHand_off) ? 1 : 0);
    wr8(t + WidthTable_aFace_off, (uint8_t)s->face);
    wr16(t + WidthTable_vOutput_off, 256); /* no scaling: 1.0 as 8.8 */
    wr16(t + WidthTable_hOutput_off, 256);
    wr16(t + WidthTable_vFactor_off, 256);
    wr16(t + WidthTable_hFactor_off, 256);
    wr16(t + WidthTable_aSize_off, (uint16_t)size);
    wr16(t + WidthTable_tabSize_off, WidthTable_SIZEOF);
    wr32(LM_WidthPtr, t);
    wr32(LM_LastSPExtra, (uint32_t)GrafPort_spExtra(port));
}

/* Measuring and drawing go through FMSwapFont on a real Mac, so the width
 * table follows the port's font: rebuilt when that changes. */
static void note_width_table(const strike *s, gaddr port)
{
    gaddr h = rd32(LM_WidthTabHandle);
    gaddr t = h ? rd32(h) : 0;
    int16_t family = GrafPort_txFont(port), size = GrafPort_txSize(port);
    uint8_t face = GrafPort_txFace(port);
    if (t && rd32(LM_WidthPtr) == t && (int16_t)rd16(t + WidthTable_fID_off) == family &&
        (int16_t)rd16(t + WidthTable_fSize_off) == size && rd16(t + WidthTable_face_off) == face &&
        WidthTable_sExtra(t) == (int32_t)GrafPort_spExtra(port) && WidthTable_tabFont(t) == s->handle)
        return;
    fill_width_table(s, port, family, size, face, 0, 0x00010001, 0x00010001);
}

gaddr tb_FMSwapFont(gaddr fmip)
{
    if (!fmoutput)
        fmoutput = tb_NewPtr(FMOutput_SIZEOF, true, true);
    /* Evaluate the request in a scratch port state. */
    gaddr port = qd_port();
    int16_t f = GrafPort_txFont(port), sz = GrafPort_txSize(port);
    uint8_t face = GrafPort_txFace(port);
    GrafPort_set_txFont(port, (int16_t)rd16(fmip + FMInput_family_off));
    GrafPort_set_txSize(port, (int16_t)rd16(fmip + FMInput_size_off));
    GrafPort_set_txFace(port, rd8(fmip + FMInput_face_off));
    strike s;
    bool ok = load_strike(port, &s);
    if (ok)
        fill_width_table(&s, port, (int16_t)rd16(fmip + FMInput_family_off), (int16_t)rd16(fmip + FMInput_size_off),
                         rd8(fmip + FMInput_face_off), rd16(fmip + FMInput_device_off),
                         rd32(fmip + FMInput_numer_off), rd32(fmip + FMInput_denom_off));
    GrafPort_set_txFont(port, f);
    GrafPort_set_txSize(port, sz);
    GrafPort_set_txFace(port, face);
    gmemset(fmoutput, 0, FMOutput_SIZEOF);
    if (ok) {
        wr32(fmoutput + FMOutput_fontHandle_off, s.handle);
        wr8(fmoutput + FMOutput_bold_off, (s.face & bold) ? 1 : 0);
        wr8(fmoutput + FMOutput_ulOffset_off, 1);
        wr8(fmoutput + FMOutput_ulThick_off, 1);
        wr8(fmoutput + FMOutput_extra_off, (uint8_t)style_extra(s.face));
        wr8(fmoutput + FMOutput_ascent_off, (uint8_t)s.ascent);
        wr8(fmoutput + FMOutput_descent_off, (uint8_t)s.descent);
        wr8(fmoutput + FMOutput_widMax_off, (uint8_t)s.widmax);
        wr8(fmoutput + FMOutput_leading_off, (uint8_t)s.leading);
    } else {
        wr16(fmoutput + FMOutput_errNum_off, (uint16_t)-1);
    }
    /* The stretch QuickDraw gives the strike's glyphs (v, h). */
    int gn = ok ? s.gnum : 1, gd = ok ? s.gden : 1;
    wr32(fmoutput + FMOutput_numer_off, (uint32_t)gn << 16 | (uint16_t)gn);
    wr32(fmoutput + FMOutput_denom_off, (uint32_t)gd << 16 | (uint16_t)gd);
    return fmoutput;
}

void tb_FontMetrics(gaddr metrp)
{
    strike s;
    load_strike(qd_port(), &s);
    wr32(metrp, (uint32_t)s.ascent << 16);
    wr32(metrp + 4, (uint32_t)s.descent << 16);
    wr32(metrp + 8, (uint32_t)s.leading << 16);
    wr32(metrp + 12, (uint32_t)s.widmax << 16);
    wr32(metrp + 16, 0);
}

/* MeasureText: the left edge of each character and the end, in charLocs
 * (count + 1 words). */
void tb_MeasureText(int16_t count, gaddr text, gaddr locs)
{
    int x = 0;
    wr16(locs, 0);
    for (int i = 0; i < count; i++) {
        x += tb_TextWidth(text, (int16_t)i, 1);
        wr16(locs + (uint32_t)(i + 1) * 2, (uint16_t)x);
    }
}

/* ---------------------------------------------------------------------- */
/* The outline font calls (FontDispatch).
 *
 * A family with an 'sfnt' (a FOND entry of size 0: the built-in families'
 * outlines, traced from their strikes, or a font a program or the Fonts
 * folder brings) is drawn from it at the sizes the Font Manager chooses
 * the outline for (outline_strike, above). IsOutline answers by the same
 * choice, and OutlineMetrics measures the glyphs from hmtx and the glyph
 * headers in glyf: unhinted, and without the algorithmic styles. */

enum { fontNotOutlineErr = -32615 };

static bool preserve_glyph;

typedef struct {
    gaddr base;
    uint32_t len;
    uint32_t head, hhea, hmtx, maxp, cmap, loca, glyf;
    uint32_t glyf_len;
    int units_per_em, long_loca, num_glyphs, num_hmetrics;
    uint32_t map; /* the Macintosh Roman (1, 0) cmap subtable */
    gaddr handle;
    int8_t state;
} sfnt;

static uint32_t sf16(const sfnt *f, uint32_t at) { return at + 2 <= f->len ? rd16(f->base + at) : 0; }
static uint32_t sf32(const sfnt *f, uint32_t at) { return at + 4 <= f->len ? rd32(f->base + at) : 0; }

/* Find the tables the metrics come from; false if any is missing or the
 * font is not one this can read (no Macintosh Roman cmap of format 0, 4 or
 * 6), and then the family is not counted as an outline font. */
static bool sfnt_open(gaddr h, sfnt *f)
{
    int8_t state = f->state;
    memset(f, 0, sizeof *f);
    f->handle = h;
    f->state = state;
    f->base = rd32(h);
    f->len = (uint32_t)tb_GetHandleSize(h);
    uint32_t version = sf32(f, 0);
    if (version != 0x00010000 && version != fourcc("true"))
        return false;
    int n = (int)sf16(f, 4);
    for (int i = 0; i < n; i++) {
        uint32_t e = 12 + (uint32_t)i * 16, tag = sf32(f, e), off = sf32(f, e + 8), len = sf32(f, e + 12);
        if (off > f->len || len > f->len - off)
            continue;
        if (tag == fourcc("head"))
            f->head = off;
        else if (tag == fourcc("hhea"))
            f->hhea = off;
        else if (tag == fourcc("hmtx"))
            f->hmtx = off;
        else if (tag == fourcc("maxp"))
            f->maxp = off;
        else if (tag == fourcc("cmap"))
            f->cmap = off;
        else if (tag == fourcc("loca"))
            f->loca = off;
        else if (tag == fourcc("glyf"))
            f->glyf = off, f->glyf_len = len;
    }
    if (!f->head || !f->hhea || !f->hmtx || !f->maxp || !f->cmap || !f->loca || !f->glyf)
        return false;
    f->units_per_em = (int)sf16(f, f->head + 18);
    f->long_loca = sf16(f, f->head + 50) != 0;
    f->num_glyphs = (int)sf16(f, f->maxp + 4);
    f->num_hmetrics = (int)sf16(f, f->hhea + 34);
    if (f->units_per_em == 0 || f->num_hmetrics == 0)
        return false;
    int subtables = (int)sf16(f, f->cmap + 2);
    for (int i = 0; i < subtables; i++) {
        uint32_t e = f->cmap + 4 + (uint32_t)i * 8;
        if (sf16(f, e) == 1 && sf16(f, e + 2) == 0) {
            uint32_t at = f->cmap + sf32(f, e + 4);
            uint32_t format = sf16(f, at);
            if (format == 0 || format == 4 || format == 6)
                f->map = at;
        }
    }
    return f->map != 0;
}

/* A Macintosh Roman character's glyph, 0 (the missing glyph) if none. */
static int sfnt_glyph(const sfnt *f, uint8_t c)
{
    uint32_t m = f->map;
    int g = 0;
    switch (sf16(f, m)) {
    case 0:
        g = m + 6 + c < f->len ? rd8(f->base + m + 6 + c) : 0;
        break;
    case 6: {
        uint32_t first = sf16(f, m + 6), count = sf16(f, m + 8);
        if (c >= first && c < first + count)
            g = (int)sf16(f, m + 10 + (c - first) * 2);
        break;
    }
    case 4: {
        uint32_t segs = sf16(f, m + 6) / 2;
        uint32_t ends = m + 14, starts = ends + segs * 2 + 2, deltas = starts + segs * 2, ranges = deltas + segs * 2;
        for (uint32_t i = 0; i < segs; i++) {
            if (c > sf16(f, ends + i * 2))
                continue;
            uint32_t start = sf16(f, starts + i * 2), range = sf16(f, ranges + i * 2);
            if (c < start)
                break;
            uint32_t delta = sf16(f, deltas + i * 2);
            if (range == 0)
                g = (int)((c + delta) & 0xFFFF);
            else if ((g = (int)sf16(f, ranges + i * 2 + range + (c - start) * 2)) != 0)
                g = (int)((g + delta) & 0xFFFF);
            break;
        }
        break;
    }
    }
    return g < f->num_glyphs ? g : 0;
}

/* A glyph's advance and left side bearing in font units (hmtx), and its
 * bounding box from the glyph's header in glyf; false for a glyph with no
 * outline (a space), whose box is empty. */
static bool sfnt_metrics(const sfnt *f, int g, int *aw, int *lsb, int box[4])
{
    int last = f->num_hmetrics - 1;
    *aw = (int)sf16(f, f->hmtx + (uint32_t)(g < last ? g : last) * 4);
    *lsb = g <= last ? (int16_t)sf16(f, f->hmtx + (uint32_t)g * 4 + 2)
                     : (int16_t)sf16(f, f->hmtx + (uint32_t)f->num_hmetrics * 4 + (uint32_t)(g - f->num_hmetrics) * 2);
    uint32_t from, to;
    if (f->long_loca) {
        from = sf32(f, f->loca + (uint32_t)g * 4);
        to = sf32(f, f->loca + (uint32_t)g * 4 + 4);
    } else {
        from = sf16(f, f->loca + (uint32_t)g * 2) * 2;
        to = sf16(f, f->loca + (uint32_t)g * 2 + 2) * 2;
    }
    if (to <= from || to > f->glyf_len) {
        box[0] = box[1] = box[2] = box[3] = 0;
        return false;
    }
    uint32_t at = f->glyf + from;
    for (int k = 0; k < 4; k++)
        box[k] = (int16_t)sf16(f, at + 2 + (uint32_t)k * 2); /* xMin, yMin, xMax, yMax */
    return true;
}

/* The current port's outline font, if the Font Manager would draw this
 * size from it: numer and denom (Points, vertical first) scale the size
 * as they scale the text. The 'sfnt' is left locked until outline_done. */
static bool outline_font(uint32_t numer, uint32_t denom, sfnt *f, int *hsize, int *vsize)
{
    int family, size, face;
    port_font(qd_port(), &family, &size, &face);
    int nv = pt_v(numer), nh = pt_h(numer), dv = pt_v(denom), dh = pt_h(denom);
    *vsize = dv > 0 && nv > 0 ? size * nv / dv : size;
    *hsize = dh > 0 && nh > 0 ? size * nh / dh : size;
    uint8_t saved = rd8(LM_ResLoad);
    uint16_t res_err = rd16(LM_ResErr); /* asking leaves ResErr alone, as measuring does */
    wr8(LM_ResLoad, 1);
    gaddr h = sfnt_resource(family);
    int k;
    if (!h && (k = classic_index(family)) >= 0 && classic_fonts[k].drawn_as != family) {
        family = classic_fonts[k].drawn_as;
        h = sfnt_resource(family);
    }
    bool bitmap = h && !outline_chosen(family, *vsize);
    wr8(LM_ResLoad, saved);
    wr16(LM_ResErr, res_err);
    if (!h || bitmap)
        return false;
    f->state = tb_HGetState(h);
    tb_HLock(h);
    if (!sfnt_open(h, f)) {
        tb_HSetState(h, f->state);
        return false;
    }
    return true;
}

static void outline_done(sfnt *f) { tb_HSetState(f->handle, f->state); }

/* Font units to a Fixed number of pixels at this many pixels per em. */
static int32_t units_px(const sfnt *f, int units, int ppem)
{
    return (int32_t)((int64_t)units * ppem * 65536 / f->units_per_em);
}

static int px_floor(int32_t fixed) { return (int)(fixed >> 16); }
static int px_ceil(int32_t fixed) { return (int)((fixed + 0xFFFF) >> 16); }

int8_t tb_IsOutline(uint32_t numer, uint32_t denom)
{
    sfnt f;
    int hsize, vsize;
    if (!outline_font(numer, denom, &f, &hsize, &vsize))
        return false;
    outline_done(&f);
    return true;
}

void tb_SetOutlinePreferred(int8_t on) { outline_preferred = on != 0; }
int8_t tb_GetOutlinePreferred(void) { return outline_preferred; }
void tb_SetPreserveGlyph(int8_t on) { preserve_glyph = on != 0; }
int8_t tb_GetPreserveGlyph(void) { return preserve_glyph; }
int16_t tb_FlushFonts(void) { return noErr; }

/* Each glyph's advance (whole pixels unless FractEnable), left side
 * bearing (never rounded) and bounding box, the box in pixels about the
 * glyph's origin with y growing upwards as IM: Text describes it: so top
 * is the glyph's highest point and bottom its lowest. yMax and yMin are
 * the extremes over the whole text. */
int16_t tb_OutlineMetrics(int16_t byte_count, gaddr text, uint32_t numer, uint32_t denom, gaddr y_max, gaddr y_min,
                          gaddr aw_array, gaddr lsb_array, gaddr bounds_array)
{
    sfnt f;
    int hsize, vsize;
    if (!outline_font(numer, denom, &f, &hsize, &vsize))
        return fontNotOutlineErr;
    bool fract = rd8(LM_FractEnable) != 0;
    int top = 0, bottom = 0;
    bool any = false;
    for (int i = 0; i < byte_count; i++) {
        int aw, lsb, box[4];
        bool inked = sfnt_metrics(&f, sfnt_glyph(&f, rd8(text + (uint32_t)i)), &aw, &lsb, box);
        int32_t adv = units_px(&f, aw, hsize);
        if (!fract)
            adv = (adv + 0x8000) & ~0xFFFF;
        if (aw_array)
            wr32(aw_array + (uint32_t)i * 4, (uint32_t)adv);
        if (lsb_array)
            wr32(lsb_array + (uint32_t)i * 4, (uint32_t)units_px(&f, lsb, hsize));
        qrect r = { 0, 0, 0, 0 };
        if (inked) {
            r.left = (int16_t)px_floor(units_px(&f, box[0], hsize));
            r.bottom = (int16_t)px_floor(units_px(&f, box[1], vsize));
            r.right = (int16_t)px_ceil(units_px(&f, box[2], hsize));
            r.top = (int16_t)px_ceil(units_px(&f, box[3], vsize));
            top = any && top > r.top ? top : r.top;
            bottom = any && bottom < r.bottom ? bottom : r.bottom;
            any = true;
        }
        if (bounds_array)
            qrect_put(bounds_array + (uint32_t)i * 8, r);
    }
    if (y_max)
        wr16(y_max, (uint16_t)top);
    if (y_min)
        wr16(y_min, (uint16_t)bottom);
    outline_done(&f);
    return noErr;
}
