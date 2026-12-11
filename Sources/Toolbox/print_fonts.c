/*
 * The fonts a PostScript job carries, as LaserWriter 8 downloaded them:
 * a font the printer hasn't is sent with the job, made from the
 * family's TrueType outline ('sfnt'), so the text prints in its own
 * font rather than in Helvetica.  As Type 42 (the TrueType font itself
 * in PostScript strings, for Level 2 printers' TrueType rasterizers)
 * or, for a Level 1 printer or with Font Settings' Never generate Type
 * 42 format, as a Type 3 font whose glyphs are the outlines as paths
 * (LaserWriter 8 made Type 1 fonts there; a Type 3 font of the same
 * outlines prints the same, without hints).  A PostScript Type 1 font
 * the Mac has for the family's style (an 'LWFN' file, type1.c) goes
 * first, as itself: the font as its 'POST' resources hold it, sent as
 * text, re-encoded for the Mac's characters (as "NAME-Mac") when it has
 * StandardEncoding.
 *
 * Which fonts: for the printer, those the PPD doesn't list (all of
 * them with Always download needed fonts; with TrueType preferred, the
 * Mac's TrueType even for a font the printer has); for a file, Save as
 * File's Font Inclusion (none, all, all but the standard 13, all but
 * the PPD's).  New York, Geneva, Monaco and Chicago go as the printer's
 * Times, Helvetica and Courier while Page Setup's Substitute Fonts is
 * on, as on a LaserWriter.
 */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lw.h"
#include "tb_internal.h"
#include "ttscaler.h"

typedef struct {
    char *b;
    size_t len, cap;
} sbuf;

static void sput(sbuf *o, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void sput(sbuf *o, const char *fmt, ...)
{
    va_list ap;
    for (;;) {
        va_start(ap, fmt);
        int n = vsnprintf(o->b ? o->b + o->len : NULL, o->b ? o->cap - o->len : 0, fmt, ap);
        va_end(ap);
        if (n < 0)
            return;
        if (o->b && o->len + (size_t)n < o->cap) {
            o->len += (size_t)n;
            return;
        }
        size_t cap = (o->cap + (size_t)n) * 2 + 4096;
        char *g = bb_realloc(o->b, cap, BB_BYTES);
        if (!g)
            return;
        o->b = g;
        o->cap = cap;
    }
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }

/* A table of the font: its offset and length, or false. */
static bool table(const uint8_t *d, uint32_t n, const char *tag, uint32_t *off, uint32_t *len)
{
    if (n < 12)
        return false;
    int nt = be16(d + 4);
    for (int i = 0; i < nt && 12 + (uint32_t)i * 16 + 16 <= n; i++) {
        const uint8_t *e = d + 12 + i * 16;
        if (!memcmp(e, tag, 4)) {
            *off = be32(e + 8);
            *len = be32(e + 12);
            return *off <= n && *len <= n - *off;
        }
    }
    return false;
}

/* The font's PostScript name (its 'name' table's, Macintosh Roman), or
 * the family's name made one. */
static void ps_name(const uint8_t *d, uint32_t n, const char *family, int face, bool own, char *out, size_t size)
{
    out[0] = 0;
    uint32_t off, len;
    if (!own && table(d, n, "name", &off, &len) && len >= 6) {
        const uint8_t *t = d + off;
        int count = be16(t + 2), strings = be16(t + 4);
        for (int i = 0; i < count && 6 + (uint32_t)i * 12 + 12 <= len; i++) {
            const uint8_t *r = t + 6 + i * 12;
            int platform = be16(r), enc = be16(r + 2), id = be16(r + 6), l = be16(r + 8), o = be16(r + 10);
            if (id != 6 || (uint32_t)(strings + o + l) > len)
                continue;
            const uint8_t *str = t + strings + o;
            size_t k = 0;
            if (platform == 1 && enc == 0) {
                for (int c = 0; c < l && k + 1 < size; c++)
                    out[k++] = (char)str[c];
            } else if (platform == 3 || platform == 0) { /* UTF-16 */
                for (int c = 1; c < l && k + 1 < size; c += 2)
                    out[k++] = (char)str[c];
            } else {
                continue;
            }
            out[k] = 0;
            break;
        }
    }
    /* a name PostScript can take: no spaces, nothing odd */
    size_t k = 0;
    for (size_t i = 0; out[i]; i++)
        if (out[i] > 32 && out[i] < 127 && !strchr("()<>[]{}/%", out[i]))
            out[k++] = out[i];
    out[k] = 0;
    if (!out[0]) {
        for (size_t i = 0; family[i] && k + 1 < size; i++)
            if (family[i] > 32 && family[i] < 127 && !strchr("()<>[]{}/%", family[i]))
                out[k++] = family[i];
        out[k] = 0;
        static const char *const styles[4] = { "", "-Bold", "-Italic", "-BoldItalic" };
        snprintf(out + k, size - k, "%s", styles[face & 3]);
    }
}

/* The standard 13: the PostScript printers' fonts every one has. */
static bool standard13(const char *name)
{
    static const char *const s[] = { "Courier", "Courier-Bold", "Courier-Oblique", "Courier-BoldOblique", "Symbol",
                                     "Helvetica", "Helvetica-Bold", "Helvetica-Oblique", "Helvetica-BoldOblique",
                                     "Times-Roman", "Times-Bold", "Times-Italic", "Times-BoldItalic" };
    for (size_t i = 0; i < sizeof s / sizeof s[0]; i++)
        if (!strcmp(name, s[i]))
            return true;
    return false;
}

static bool in_printer(const ppd_file *p, const char *name)
{
    if (!p || p->generic)
        return standard13(name);
    char *v = ppd_value(p, "Font", name);
    bool has = v != NULL;
    bb_free(v);
    return has;
}

/* The font's MacRoman encoding as glyph names, "g" and the glyph's
 * number. */
static void encoding(sbuf *o, const tt_font *f)
{
    sput(o, "/Encoding 256 array def 0 1 255 {Encoding exch /.notdef put} for\n");
    for (int c = 32; c < 256; c++) {
        int g = tt_glyph(f, (uint8_t)c);
        if (g > 0)
            sput(o, "Encoding %d /g%d put\n", c, g);
    }
}

/* As Type 42: the sfnt's tables as PostScript strings, split where a
 * table (or, in the glyph table, a glyph) starts, each under 64K. */
static void type42(sbuf *o, const tt_font *f, const uint8_t *d, uint32_t n, const char *name)
{
    int box[4];
    tt_font_box(f, box);
    double u = f->units_per_em > 0 ? f->units_per_em : 2048;
    sput(o, "%%%%BeginResource: font %s\n%%!PS-TrueTypeFont-1.0\n11 dict begin\n/FontName /%s def\n/FontType 42 def\n"
            "/FontMatrix [1 0 0 1 0 0] def\n/FontBBox [%.4f %.4f %.4f %.4f] def\n/PaintType 0 def\n",
         name, name, box[0] / u, box[1] / u, box[2] / u, box[3] / u);
    encoding(o, f);
    sput(o, "/CharStrings %d dict dup begin\n/.notdef 0 def\n", f->num_glyphs + 1);
    for (int g = 1; g < f->num_glyphs; g++)
        sput(o, "/g%d %d def\n", g, g);
    sput(o, "end def\n/sfnts [\n");
    /* the break points: each table's start, and the glyphs' within glyf */
    uint32_t glyf_off = 0, glyf_len = 0;
    table(d, n, "glyf", &glyf_off, &glyf_len);
    uint32_t at = 0;
    while (at < n) {
        uint32_t end = n < at + 65532 ? n : at + 65532;
        if (end < n) { /* back to the last table or glyph start before it */
            uint32_t best = 0;
            int nt = be16(d + 4);
            for (int i = 0; i < nt; i++) {
                uint32_t s = be32(d + 12 + i * 16 + 8);
                if (s > at && s <= end && s > best)
                    best = s;
            }
            if (glyf_len && end > glyf_off && at < glyf_off + glyf_len)
                for (int g = 0; g <= f->num_glyphs; g++) {
                    uint32_t s = glyf_off + (f->long_loca ? be32(d + f->loca + (uint32_t)g * 4)
                                                          : be16(d + f->loca + (uint32_t)g * 2) * 2u);
                    if (s > at && s <= end && s > best)
                        best = s;
                }
            if (best)
                end = best;
        }
        sput(o, "<");
        for (uint32_t i = at; i < end; i++)
            sput(o, "%02x%s", d[i], (i - at) % 38 == 37 ? "\n" : "");
        sput(o, "00>\n"); /* (each string's last byte is padding) */
        at = end;
    }
    sput(o, "] def\nFontName currentdict end definefont pop\n%%%%EndResource\n");
}

/* As Type 3: each glyph's outline a procedure. */
static void type3(sbuf *o, const tt_font *f, const char *name)
{
    int box[4];
    tt_font_box(f, box);
    double u = f->units_per_em > 0 ? f->units_per_em : 2048;
    sput(o, "%%%%BeginResource: font %s\n10 dict begin\n/FontType 3 def\n/FontMatrix [%.8f 0 0 %.8f 0 0] def\n"
            "/FontBBox [%d %d %d %d] def\n",
         name, 1 / u, 1 / u, box[0], box[1], box[2], box[3]);
    encoding(o, f);
    sput(o, "/CharProcs %d dict def\nCharProcs begin\n/.notdef {0 0 0 0 0 0 setcachedevice} def\n", 257);
    uint8_t *done = bb_calloc(65536 / 8, 1, BB_BYTES);
    if (!done)
        return;
    for (int c = 32; c < 256; c++) {
        int g = tt_glyph(f, (uint8_t)c);
        if (g <= 0 || g >= 65536 || (done[g >> 3] & (1 << (g & 7))))
            continue;
        done[g >> 3] |= (uint8_t)(1 << (g & 7));
        int gb[4];
        tt_glyph_box(f, g, gb);
        char *path = tt_glyph_path(f, g);
        sput(o, "/g%d {%d 0 %d %d %d %d setcachedevice\n%sfill} bind def\n", g, tt_advance(f, g), gb[0], gb[1], gb[2],
             gb[3], path ? path : "");
        bb_free(path);
    }
    bb_free(done);
    sput(o, "end\n/BuildGlyph {exch begin CharProcs exch 2 copy known not {pop /.notdef} if get exec end} bind def\n"
            "/BuildChar {1 index /Encoding get exch get 1 index /BuildGlyph get exec} bind def\n"
            "/m {moveto} bind def /l {lineto} bind def /c {curveto} bind def /h {closepath} bind def\n"
            "currentdict end /%s exch definefont pop\n%%%%EndResource\n",
         name);
}

/* A font re-encoded with the FOND's own names for the Mac's characters
 * over its encoding (the Mac's, for one with StandardEncoding), as a font
 * of the family's own; its name in *used. */
static void reencode(sbuf *fonts, const char *ps, bool mac, const t1_style *st, int family, char *used, size_t size)
{
    snprintf(used, size, "%s-Mac%d", ps, family);
    sput(fonts, "/%s findfont dup length dict begin {1 index /FID ne {def} {pop pop} ifelse} forall\n"
                "/Encoding %s 256 array copy\n", ps, mac ? "MacEncoding" : "Encoding");
    for (int c = 0; c < 256; c++)
        if (st->enc[c])
            sput(fonts, "dup %d /%s put\n", c, st->enc[c]);
    sput(fonts, "def currentdict end /%s exch definefont pop\n", used);
}

/* The family's style as a Type 1 font the Mac has: sent (or named, when
 * the printer has it) as the rules say; false if there is none.  A
 * Multiple Master instance goes by its name with its design coordinates
 * ("AdobeSerifMM_790_100"), which the font's own findfont makes (its
 * makeblendedfont); a FOND with names of its own for the Mac's
 * characters (its glyph-encoding subtable: Zapf Dingbats' a89 for $80)
 * has them put over the encoding as the font is re-encoded. */
static bool type1(sbuf *fonts, sbuf *names, const machine_print_op *op, int face, int kind, const print_font_rules *r)
{
    if (kind == PS_FONT_CLASSIC && r->substitute)
        return false;
    t1_style st;
    if (!t1_style_for(op->font_id, op->font_name, face, &st))
        return false;
    t1_font *f = st.f;
    const char *name = t1_name(f);
    bool send;
    if (r->to_file)
        send = r->inclusion == LW_FONTS_ALL || (r->inclusion == LW_FONTS_ALL_BUT_13 && !standard13(name)) ||
               (r->inclusion == LW_FONTS_ALL_BUT_PPD && !in_printer(r->ppd, name));
    else
        send = r->always || !in_printer(r->ppd, name);
    if (send) {
        size_t len;
        const char *ps = t1_postscript(f, &len);
        sput(fonts, "%%%%BeginResource: font %s\n", name);
        sput(fonts, "%.*s", (int)len, ps);
        sput(fonts, "%s%%%%EndResource\n", len && ps[len - 1] != '\n' ? "\n" : "");
    }
    bool std = t1_standard_encoding(f);
    char used[160];
    snprintf(used, sizeof used, "%s", st.ps);
    if (st.encoded) {
        reencode(fonts, st.ps, std, &st, op->font_id, used, sizeof used);
    } else if (std) { /* the Mac's characters by the Mac's names */
        snprintf(used, sizeof used, "%s-Mac", st.ps);
        sput(fonts, "/%s /%s RF\n", used, st.ps);
    }
    sput(names, "%d %d %s\n", op->font_id, face, used);
    if (r->annotate)
        sput(fonts, "%% Font key: \"%s\" (family %d), style %d: %s (Type 1)%s\n", op->font_name, op->font_id, face,
             st.ps, send ? ", sent" : "");
    LOGF(LOG_TRAPS, "  LaserWriter: \"%s\" style %d as the Type 1 font %s%s\n", op->font_name, face, st.ps,
         send ? ", sent" : "");
    t1_style_free(&st);
    return true;
}

void print_fonts(const machine_print_job *job, const print_font_rules *r, char **setup, char **map)
{
    *setup = *map = NULL;
    sbuf fonts = { 0 }, names = { 0 };
    int seen[64][2], nseen = 0;
    for (int p = 0; p < job->npages; p++)
        for (int i = 0; i < job->pages[p].nops; i++) {
            const machine_print_op *op = &job->pages[p].ops[i];
            if (op->kind != MACHINE_PRINT_TEXT)
                continue;
            int face = op->face & 3;
            bool dup = false;
            for (int k = 0; k < nseen && !dup; k++)
                dup = seen[k][0] == op->font_id && seen[k][1] == face;
            if (dup || nseen == 64)
                continue;
            seen[nseen][0] = op->font_id;
            seen[nseen++][1] = face;
            bool mac;
            int kind;
            print_ps_font(op, &mac, &kind);
            if (type1(&fonts, &names, op, face, kind, r))
                continue;
            if (kind == PS_FONT_CLASSIC && r->substitute)
                continue; /* the printer's Times, Helvetica, Courier */
            bool styled;
            gaddr h = qd_sfnt_for(op->font_id, face, &styled);
            if (!h || !rd32(h)) { /* no outline: the printer's own, or its stand-in */
                t1_style st;
                if (kind == PS_FONT_PRINTER && t1_family_encoding(op->font_id, &st)) {
                    /* the printer's font with the FOND's own names (Zapf
                     * Dingbats' a89 for $80) */
                    char used[160];
                    const char *pn = print_ps_font(op, &mac, &kind);
                    char base[96];
                    snprintf(base, sizeof base, "%s", pn);
                    reencode(&fonts, base, mac, &st, op->font_id, used, sizeof used);
                    sput(&names, "%d %d %s\n", op->font_id, face, used);
                    t1_style_free(&st);
                }
                continue;
            }
            uint32_t n = (uint32_t)tb_GetHandleSize(h);
            uint8_t *d = bb_malloc(n ? n : 1, BB_BYTES);
            tt_font f;
            if (!d || (gget(d, rd32(h), n), !tt_open(&f, d, n))) {
                bb_free(d);
                continue;
            }
            char name[64];
            /* (Blue Box's own New York, Geneva and Monaco go by the printer
             * fonts' names, for programs that look for those; sent, they
             * are themselves) */
            ps_name(d, n, op->font_name, styled ? face : 0, kind == PS_FONT_CLASSIC, name, sizeof name);
            bool send;
            if (r->to_file)
                send = r->inclusion == LW_FONTS_ALL || (r->inclusion == LW_FONTS_ALL_BUT_13 && !standard13(name)) ||
                       (r->inclusion == LW_FONTS_ALL_BUT_PPD && !in_printer(r->ppd, name));
            else
                send = r->always || (r->truetype && kind != PS_FONT_OTHER) || !in_printer(r->ppd, name);
            /* the printer's own, by name: unless sent, only for one it has
             * (or a file's reader may), else the stand-in */
            bool referenced = send || (r->to_file ? kind == PS_FONT_OTHER : in_printer(r->ppd, name));
            if (send) {
                if (r->level >= 2 && !r->never42)
                    type42(&fonts, &f, d, n, name);
                else
                    type3(&fonts, &f, name);
            }
            if (referenced) {
                sput(&names, "%d %d %s\n", op->font_id, face, name);
                if (r->annotate)
                    sput(&fonts, "%% Font key: \"%s\" (family %d), style %d: %s%s\n", op->font_name, op->font_id, face,
                         name, send ? ", sent" : "");
            }
            LOGF(LOG_TRAPS, "  LaserWriter: \"%s\" style %d as %s%s\n", op->font_name, face, name,
                 send ? (r->level >= 2 && !r->never42 ? ", sent as Type 42" : ", sent as Type 3") : "");
            bb_free(d);
        }
    *setup = fonts.b;
    *map = names.b;
}
