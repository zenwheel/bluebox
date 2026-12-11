/*
 * PostScript Type 1 fonts, as the Mac kept them: an 'LWFN' file (the
 * LaserWriter's font file) in the Fonts folder (System 7.1 on), the
 * System Folder or its Extensions folder, its 'POST' resources (501 on,
 * in order) the font's parts: type 1 a part of text, 2 binary (the
 * eexec-encrypted private part), 3 the end of the file, 4 the font is in
 * the data fork (as text, or PFB's segments), 5 the end of the font
 * (Adobe Technical Note 5040, "Supporting Downloadable PostScript Language
 * Fonts").
 *
 * The family's 'FOND' names each style's font (its style-mapping table,
 * Inside Macintosh: Text, "The Font Family Resource"): 48 indexes, one a
 * style (bold 1, italic 2, outline 4, shadow 8; condensed 16, extended
 * 32), into its string table, whose first string is the base name; an
 * index of 1 is the base name alone, any other names a string of
 * suffixes, each byte the index of a string to add.  The file is found
 * as LaserWriter 8 found it, by the name made of the PostScript name's
 * first five letters and three of each word after ("Helvetica-
 * BoldOblique" is HelveBolObl), else by looking at every 'LWFN' file's
 * /FontName.
 *
 * What is done with it: a LaserWriter job carries the font as LaserWriter
 * 8 downloaded it (print_fonts.c), and the host draws the job's text in
 * its outlines (machine_print_text_outline), the charstrings run here: the
 * font's own glyphs rather than a host font standing in for it.  The
 * screen draws the sizes a family has no bitmap of from them, as Adobe
 * Type Manager did (t1_make_nfnt, for qd_text.c), each glyph fitted to
 * the pixels by its hints.  The charstrings are Type 1's (Adobe Type 1
 * Font Format, chapter 6), flex and hint replacement through the usual
 * OtherSubrs, seac's accented letters, and a Multiple Master font's
 * blends (Adobe Technical Note 5015, OtherSubrs 14 to 18).  A font with
 * StandardEncoding takes the Mac's characters by the Mac's glyph names
 * (as LaserWriter 8 re-encoded such fonts); one with an encoding of its
 * own takes them as they are; either way the FOND's own names for some
 * characters (its glyph-encoding subtable) go over those.
 */
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "forks.h"
#include "lw.h"
#include "tb_internal.h"
#include "ttscaler.h"

/* (the fonts are the host's memory: not saved, read again after a resume) */
static char *host_strdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *d = bb_host_malloc(n);
    if (d)
        memcpy(d, s, n);
    return d;
}

struct t1_font {
    char name[64];
    double matrix[6];
    bool standard;      /* StandardEncoding: the Mac's characters by name */
    char *enc[256];     /* glyph names by code (an encoding of its own) */
    int nglyphs;
    char **gname;
    uint8_t **gdata;    /* charstrings, decrypted */
    int *glen;
    int nsubrs;
    uint8_t **sdata;
    int *slen;
    char *pfa;          /* the font as PostScript text */
    size_t pfa_len;
    double bbox[4];     /* /FontBBox, in the font's units */
    /* A Multiple Master font: its masters' weights for the default
     * instance (/WeightVector), where each master sits on the axes
     * (/BlendDesignPositions) and each axis's design values mapped to 0
     * to 1 (/BlendDesignMap). */
    int nmasters, naxes;
    double wv[T1_MAX_MASTERS];
    double pos[T1_MAX_MASTERS][T1_MAX_AXES];
    int nmap[T1_MAX_AXES];
    double map[T1_MAX_AXES][12][2];
    /* The alignment zones (the private part's BlueValues, the first a
     * bottom zone and the rest top ones, and OtherBlues, all bottom
     * zones), and below what scale their overshoots are flattened. */
    double blues[14][2];
    bool blue_top[14];
    int nblues;
    double blue_scale;
};

/* ---------------------------------------------------------------------- */
/* Encodings */

static const char *const std_low[95] = {
    "space", "exclam", "quotedbl", "numbersign", "dollar", "percent", "ampersand", "quoteright", "parenleft",
    "parenright", "asterisk", "plus", "comma", "hyphen", "period", "slash", "zero", "one", "two", "three", "four",
    "five", "six", "seven", "eight", "nine", "colon", "semicolon", "less", "equal", "greater", "question", "at", "A",
    "B", "C", "D", "E", "F", "G", "H", "I", "J", "K", "L", "M", "N", "O", "P", "Q", "R", "S", "T", "U", "V", "W", "X",
    "Y", "Z", "bracketleft", "backslash", "bracketright", "asciicircum", "underscore", "quoteleft", "a", "b", "c",
    "d", "e", "f", "g", "h", "i", "j", "k", "l", "m", "n", "o", "p", "q", "r", "s", "t", "u", "v", "w", "x", "y", "z",
    "braceleft", "bar", "braceright", "asciitilde",
};

static const struct {
    uint8_t code;
    const char *name;
} std_high[] = {
    { 161, "exclamdown" }, { 162, "cent" }, { 163, "sterling" }, { 164, "fraction" }, { 165, "yen" },
    { 166, "florin" }, { 167, "section" }, { 168, "currency" }, { 169, "quotesingle" }, { 170, "quotedblleft" },
    { 171, "guillemotleft" }, { 172, "guilsinglleft" }, { 173, "guilsinglright" }, { 174, "fi" }, { 175, "fl" },
    { 177, "endash" }, { 178, "dagger" }, { 179, "daggerdbl" }, { 180, "periodcentered" }, { 182, "paragraph" },
    { 183, "bullet" }, { 184, "quotesinglbase" }, { 185, "quotedblbase" }, { 186, "quotedblright" },
    { 187, "guillemotright" }, { 188, "ellipsis" }, { 189, "perthousand" }, { 191, "questiondown" },
    { 193, "grave" }, { 194, "acute" }, { 195, "circumflex" }, { 196, "tilde" }, { 197, "macron" },
    { 198, "breve" }, { 199, "dotaccent" }, { 200, "dieresis" }, { 202, "ring" }, { 203, "cedilla" },
    { 205, "hungarumlaut" }, { 206, "ogonek" }, { 207, "caron" }, { 208, "emdash" }, { 225, "AE" },
    { 227, "ordfeminine" }, { 232, "Lslash" }, { 233, "Oslash" }, { 234, "OE" }, { 235, "ordmasculine" },
    { 241, "ae" }, { 245, "dotlessi" }, { 248, "lslash" }, { 249, "oslash" }, { 250, "oe" }, { 251, "germandbls" },
};

/* StandardEncoding's name for a code (seac's characters), or NULL. */
static const char *standard_name(int c)
{
    if (c >= 32 && c < 127)
        return std_low[c - 32];
    for (size_t i = 0; i < sizeof std_high / sizeof std_high[0]; i++)
        if (std_high[i].code == c)
            return std_high[i].name;
    return NULL;
}

/* The Mac's name for a MacRoman character, as print_ps.c's MacEncoding
 * has it. */
static const char *mac_name(int c)
{
    if (c == 39)
        return "quotesingle";
    if (c == 96)
        return "grave";
    if (c >= 32 && c < 127)
        return std_low[c - 32];
    return c >= 128 ? print_ps_mac_glyph(c) : NULL;
}

/* ---------------------------------------------------------------------- */
/* Reading the font */

typedef struct {
    uint8_t *b;
    size_t len, cap;
} buf;

static void add(buf *o, const void *p, size_t n)
{
    if (o->len + n + 1 > o->cap) {
        size_t cap = (o->len + n + 1) * 2 + 1024;
        uint8_t *g = bb_host_realloc(o->b, cap);
        if (!g)
            return;
        o->b = g;
        o->cap = cap;
    }
    memcpy(o->b + o->len, p, n);
    o->len += n;
    o->b[o->len] = 0;
}

static void decrypt(uint8_t *d, size_t n, uint16_t r)
{
    for (size_t i = 0; i < n; i++) {
        uint8_t c = d[i];
        d[i] = (uint8_t)(c ^ (r >> 8));
        r = (uint16_t)((c + r) * 52845u + 22719u);
    }
}

static bool space(uint8_t c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == 0; }
static bool delim(uint8_t c) { return space(c) || strchr("()<>[]{}/%", c); }

typedef struct {
    const uint8_t *p;
    size_t n, at;
} scan;

static void skip_space(scan *s)
{
    while (s->at < s->n) {
        if (s->p[s->at] == '%') {
            while (s->at < s->n && s->p[s->at] != '\r' && s->p[s->at] != '\n')
                s->at++;
        } else if (space(s->p[s->at])) {
            s->at++;
        } else {
            break;
        }
    }
}

/* The next token (a name keeps its '/'); false at the end. */
static bool token(scan *s, char *out, size_t size)
{
    skip_space(s);
    if (s->at >= s->n)
        return false;
    size_t k = 0;
    if (strchr("[]{}", s->p[s->at])) {
        out[k++] = (char)s->p[s->at++];
    } else {
        if (s->p[s->at] == '/')
            out[k++] = (char)s->p[s->at++];
        while (s->at < s->n && !delim(s->p[s->at])) {
            if (k + 1 < size)
                out[k++] = (char)s->p[s->at];
            s->at++;
        }
        if (!k) /* (a string or the like: skipped a byte at a time) */
            out[k++] = (char)s->p[s->at++];
    }
    out[k] = 0;
    return true;
}

/* Where text first holds key, from at; n if nowhere. */
static size_t find(const uint8_t *p, size_t n, size_t at, const char *key)
{
    size_t k = strlen(key);
    for (size_t i = at; i + k <= n; i++)
        if (!memcmp(p + i, key, k))
            return i;
    return n;
}

/* The numbers of a (nested) array from at; for each, which of the outer
 * array's own arrays holds it (-1: none). How many. */
static int numbers(const uint8_t *t, size_t n, size_t at, double *out, int *group, int max)
{
    scan s = { t, n, at };
    char tok[64];
    int d = 0, k = 0, g = -1;
    while (token(&s, tok, sizeof tok)) {
        if (tok[0] == '[' || tok[0] == '{') {
            if (++d == 2)
                g++;
        } else if (tok[0] == ']' || tok[0] == '}') {
            if (--d <= 0)
                break;
        } else if (d == 0 || k == max) {
            break;
        } else {
            char *end;
            double v = strtod(tok, &end);
            if (end == tok)
                break;
            group[k] = d >= 2 ? g : -1;
            out[k++] = v;
        }
    }
    return k;
}

/* A Multiple Master font's design space (FontInfo's
 * BlendDesignPositions and BlendDesignMap) and default instance
 * (WeightVector). */
static void parse_blend(t1_font *f, const uint8_t *t, size_t n)
{
    enum { MAXN = 128 };
    double v[MAXN];
    int g[MAXN];
    size_t at = find(t, n, 0, "/WeightVector");
    if (at >= n)
        return;
    int k = numbers(t, n, at + 13, v, g, MAXN);
    if (k < 2 || k > T1_MAX_MASTERS)
        return;
    f->nmasters = k;
    memcpy(f->wv, v, sizeof v[0] * (size_t)k);
    at = find(t, n, 0, "/BlendDesignPositions");
    if (at < n) { /* [ [0 0] [1 0] ... ]: a master's place an array */
        k = numbers(t, n, at + 21, v, g, MAXN);
        int axes = k / f->nmasters;
        if (axes >= 1 && axes <= T1_MAX_AXES && axes * f->nmasters == k) {
            f->naxes = axes;
            for (int m = 0; m < f->nmasters; m++)
                for (int a = 0; a < axes; a++)
                    f->pos[m][a] = v[m * axes + a];
        }
    }
    at = find(t, n, 0, "/BlendDesignMap");
    if (at < n && f->naxes) { /* [ [[design normalized] ...] an axis ] */
        k = numbers(t, n, at + 15, v, g, MAXN);
        for (int i = 0; i + 1 < k; i += 2) {
            int a = g[i];
            if (a < 0 || a >= f->naxes || g[i + 1] != a || f->nmap[a] >= 12)
                continue;
            f->map[a][f->nmap[a]][0] = v[i];
            f->map[a][f->nmap[a]++][1] = v[i + 1];
        }
    }
}

static void parse_clear(t1_font *f, const uint8_t *t, size_t n)
{
    f->matrix[0] = f->matrix[3] = 0.001;
    char tok[256];
    size_t bb = find(t, n, 0, "/FontBBox");
    if (bb < n) {
        double v[4];
        int g[4];
        if (numbers(t, n, bb + 9, v, g, 4) == 4)
            memcpy(f->bbox, v, sizeof v);
    }
    parse_blend(f, t, n);
    size_t at = find(t, n, 0, "/FontName");
    if (at < n) {
        scan s = { t, n, at + 9 };
        if (token(&s, tok, sizeof tok) && tok[0] == '/')
            snprintf(f->name, sizeof f->name, "%s", tok + 1);
    }
    at = find(t, n, 0, "/FontMatrix");
    if (at < n) {
        scan s = { t, n, at + 11 };
        token(&s, tok, sizeof tok); /* [ or { */
        for (int i = 0; i < 6 && token(&s, tok, sizeof tok); i++)
            f->matrix[i] = strtod(tok, NULL);
    }
    at = find(t, n, 0, "/Encoding");
    if (at < n) {
        scan s = { t, n, at + 9 };
        token(&s, tok, sizeof tok);
        f->standard = !strcmp(tok, "StandardEncoding");
        /* dup code /name put ... up to the def */
        char prev[2][64] = { "", "" };
        while (!f->standard && token(&s, tok, sizeof tok)) {
            if (!strcmp(tok, "def") || !strcmp(tok, "readonly") || !strcmp(tok, "eexec"))
                break;
            if (!strcmp(tok, "put") && prev[1][0] == '/') {
                int code = atoi(prev[0]);
                if (code >= 0 && code < 256 && !f->enc[code])
                    f->enc[code] = host_strdup(prev[1] + 1);
            }
            memcpy(prev[0], prev[1], sizeof prev[0]);
            snprintf(prev[1], sizeof prev[1], "%s", tok);
        }
    }
}

/* A charstring's bytes: len of them after "RD " (or "-| "), decrypted
 * and their lenIV bytes dropped. */
static uint8_t *charstring(scan *s, int len, int lenIV, int *out)
{
    char tok[64];
    token(s, tok, sizeof tok); /* RD */
    s->at++;                   /* its one space */
    if (len < 0 || s->at + (size_t)len > s->n)
        return NULL;
    uint8_t *d = bb_host_malloc((size_t)len + 1);
    if (!d)
        return NULL;
    memcpy(d, s->p + s->at, (size_t)len);
    s->at += (size_t)len;
    int skip = 0;
    if (lenIV >= 0) {
        decrypt(d, (size_t)len, 4330);
        skip = lenIV < len ? lenIV : len;
    }
    memmove(d, d + skip, (size_t)(len - skip));
    *out = len - skip;
    return d;
}

/* The private part's alignment zones (Adobe Type 1 Font Format, "Font
 * Level Hints"). */
static void parse_blues(t1_font *f, const uint8_t *p, size_t n)
{
    double v[28];
    int g[28];
    f->blue_scale = 0.039625;
    size_t at = find(p, n, 0, "/BlueScale");
    if (at < n) {
        scan s = { p, n, at + 10 };
        char tok[64];
        if (token(&s, tok, sizeof tok) && strtod(tok, NULL) > 0)
            f->blue_scale = strtod(tok, NULL);
    }
    /* (a Multiple Master font's are its default instance's, outside its
     * Blend dictionary's) */
    at = find(p, n, 0, "/BlueValues");
    if (at < n) {
        int k = numbers(p, n, at + 11, v, g, 14);
        for (int i = 0; i + 1 < k && f->nblues < 14; i += 2) {
            f->blues[f->nblues][0] = v[i];
            f->blues[f->nblues][1] = v[i + 1];
            f->blue_top[f->nblues++] = i > 0;
        }
    }
    at = find(p, n, 0, "/OtherBlues");
    if (at < n) {
        int k = numbers(p, n, at + 11, v, g, 10);
        for (int i = 0; i + 1 < k && f->nblues < 14; i += 2) {
            f->blues[f->nblues][0] = v[i];
            f->blues[f->nblues][1] = v[i + 1];
            f->blue_top[f->nblues++] = false;
        }
    }
}

static void parse_private(t1_font *f, const uint8_t *p, size_t n)
{
    char tok[256];
    int lenIV = 4;
    size_t at = find(p, n, 0, "/lenIV");
    if (at < n) {
        scan s = { p, n, at + 6 };
        if (token(&s, tok, sizeof tok))
            lenIV = atoi(tok);
    }
    size_t limit = find(p, n, 0, "/Subrs");
    parse_blues(f, p, limit);
    size_t chars = find(p, n, 0, "/CharStrings");
    at = find(p, n, 0, "/Subrs");
    if (at < chars) {
        scan s = { p, n, at + 6 };
        token(&s, tok, sizeof tok);
        int count = atoi(tok);
        if (count > 0 && count < 65536) {
            f->sdata = bb_host_calloc((size_t)count, sizeof *f->sdata);
            f->slen = bb_host_calloc((size_t)count, sizeof *f->slen);
            f->nsubrs = f->sdata && f->slen ? count : 0;
        }
        while (f->nsubrs && s.at < chars && token(&s, tok, sizeof tok)) {
            if (strcmp(tok, "dup"))
                continue;
            token(&s, tok, sizeof tok);
            int i = atoi(tok);
            token(&s, tok, sizeof tok);
            int len = atoi(tok), got = 0;
            uint8_t *d = charstring(&s, len, lenIV, &got);
            if (i >= 0 && i < f->nsubrs && !f->sdata[i]) {
                f->sdata[i] = d;
                f->slen[i] = got;
            } else {
                bb_host_free(d);
            }
        }
    }
    if (chars >= n)
        return;
    scan s = { p, n, chars + 12 };
    token(&s, tok, sizeof tok);
    int count = atoi(tok);
    if (count <= 0 || count > 65536)
        return;
    f->gname = bb_host_calloc((size_t)count, sizeof *f->gname);
    f->gdata = bb_host_calloc((size_t)count, sizeof *f->gdata);
    f->glen = bb_host_calloc((size_t)count, sizeof *f->glen);
    if (!f->gname || !f->gdata || !f->glen)
        return;
    while (f->nglyphs < count && token(&s, tok, sizeof tok)) {
        if (!strcmp(tok, "end"))
            break;
        if (tok[0] != '/' || !tok[1])
            continue;
        char name[128];
        snprintf(name, sizeof name, "%s", tok + 1);
        size_t mark = s.at;
        token(&s, tok, sizeof tok);
        if (!(tok[0] >= '0' && tok[0] <= '9')) { /* (not an entry: "/CharStrings 300 dict dup begin" and such) */
            s.at = mark;
            continue;
        }
        int len = atoi(tok), got = 0;
        uint8_t *d = charstring(&s, len, lenIV, &got);
        if (!d)
            break;
        f->gname[f->nglyphs] = host_strdup(name);
        f->gdata[f->nglyphs] = d;
        f->glen[f->nglyphs++] = got;
    }
}

void t1_free(t1_font *f)
{
    if (!f)
        return;
    for (int i = 0; i < 256; i++)
        bb_host_free(f->enc[i]);
    for (int i = 0; i < f->nglyphs; i++) {
        bb_host_free(f->gname[i]);
        bb_host_free(f->gdata[i]);
    }
    for (int i = 0; i < f->nsubrs; i++)
        bb_host_free(f->sdata[i]);
    bb_host_free(f->gname);
    bb_host_free(f->gdata);
    bb_host_free(f->glen);
    bb_host_free(f->sdata);
    bb_host_free(f->slen);
    bb_host_free(f->pfa);
    bb_host_free(f);
}

static int hexval(uint8_t c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

t1_font *t1_parse(const uint8_t *clear, size_t clen, const uint8_t *bin, size_t blen, const uint8_t *trailer,
                  size_t tlen)
{
    t1_font *f = bb_host_calloc(1, sizeof *f);
    if (!f)
        return NULL;
    /* a font all text (PFA in 'POST' type 1 parts): the hex after eexec */
    uint8_t *hex = NULL;
    if (!blen) {
        size_t e = find(clear, clen, 0, "eexec");
        if (e < clen) {
            hex = bb_host_malloc(clen / 2 + 1);
            size_t k = 0;
            int hi = -1;
            for (size_t i = e + 5; hex && i < clen; i++) {
                int v = hexval(clear[i]);
                if (v < 0)
                    continue;
                if (hi < 0) {
                    hi = v;
                } else {
                    hex[k++] = (uint8_t)(hi << 4 | v);
                    hi = -1;
                }
            }
            bin = hex;
            blen = k;
            clen = e + 5;
        }
    }
    parse_clear(f, clear, clen);
    /* the PostScript: the text, the binary part as hex, the rest */
    buf o = { 0 };
    for (size_t i = 0; i < clen; i++)
        add(&o, clear[i] == '\r' ? (const uint8_t *)"\n" : &clear[i], 1);
    if (blen) {
        add(&o, "\n", 1);
        for (size_t i = 0; i < blen; i++) {
            char h[4];
            snprintf(h, sizeof h, "%02x", bin[i]);
            add(&o, h, 2);
            if (i % 32 == 31 || i + 1 == blen)
                add(&o, "\n", 1);
        }
    }
    for (size_t i = 0; i < tlen; i++)
        add(&o, trailer[i] == '\r' ? (const uint8_t *)"\n" : &trailer[i], 1);
    if (hex && !tlen) /* (the zeros and cleartomark of a PFA's own end) */
        add(&o, "\n0000000000000000000000000000000000000000000000000000000000000000\n"
                "0000000000000000000000000000000000000000000000000000000000000000\ncleartomark\n",
            150);
    f->pfa = (char *)o.b;
    f->pfa_len = o.len;
    if (blen > 4) {
        uint8_t *p = bb_host_malloc(blen);
        if (p) {
            memcpy(p, bin, blen);
            decrypt(p, blen, 55665);
            parse_private(f, p + 4, blen - 4);
            bb_host_free(p);
        }
    }
    bb_host_free(hex);
    /* (a font without Type 1 charstrings, a Type 3 one, is still sent as
     * it is; the host draws its text in a font of its own) */
    if (!f->name[0] || !f->pfa_len) {
        t1_free(f);
        return NULL;
    }
    return f;
}

/* An LWFN file's font: its 'POST' parts in order. */
t1_font *t1_load_lwfn(const char *path)
{
    mac_file mf;
    memset(&mf, 0, sizeof mf);
    char err[128];
    if (!appledouble_read(path, &mf, err, sizeof err))
        return NULL;
    t1_font *f = NULL;
    rsrc_index idx;
    if (mf.rsrc && rsrc_parse(mf.rsrc, mf.rsrc_len, &idx, err, sizeof err)) {
        buf clear = { 0 }, bin = { 0 }, trail = { 0 };
        for (int id = 501; id < 501 + 32767; id++) {
            const rsrc_entry *e = NULL;
            for (size_t i = 0; i < idx.count && !e; i++)
                if (idx.entries[i].type == 0x504F5354u /* 'POST' */ && idx.entries[i].id == id)
                    e = &idx.entries[i];
            if (!e || e->data_len < 2)
                break;
            const uint8_t *d = rsrc_data(mf.rsrc, &idx, e);
            if (!d)
                break;
            uint8_t kind = d[0];
            if (kind == 1)
                add(bin.len ? &trail : &clear, d + 2, e->data_len - 2);
            else if (kind == 2)
                add(&bin, d + 2, e->data_len - 2);
            else if (kind == 4) { /* the font in the data fork: PostScript text, or PFB's segments */
                const uint8_t *b = mf.data;
                size_t n = mf.data_len;
                if (n > 6 && b[0] == 0x80) {
                    for (size_t at = 0; at + 6 <= n && b[at] == 0x80 && b[at + 1] != 3;) {
                        size_t len = b[at + 2] | (size_t)b[at + 3] << 8 | (size_t)b[at + 4] << 16 | (size_t)b[at + 5] << 24;
                        if (len > n - at - 6)
                            len = n - at - 6;
                        add(b[at + 1] == 2 ? &bin : bin.len ? &trail : &clear, b + at + 6, len);
                        at += 6 + len;
                    }
                } else if (n) {
                    add(&clear, b, n);
                }
                break;
            } else if (kind == 5 || kind == 3)
                break;
        }
        if (clear.len)
            f = t1_parse(clear.b, clear.len, bin.b, bin.len, trail.b, trail.len);
        bb_host_free(clear.b);
        bb_host_free(bin.b);
        bb_host_free(trail.b);
        rsrc_index_free(&idx);
    }
    mac_file_free(&mf);
    return f;
}

const char *t1_name(const t1_font *f) { return f->name; }
bool t1_standard_encoding(const t1_font *f) { return f->standard; }
const char *t1_postscript(const t1_font *f, size_t *len)
{
    *len = f->pfa_len;
    return f->pfa;
}

/* ---------------------------------------------------------------------- */
/* The charstrings */

/* A glyph's stems (hstem, vstem; hint replacement's all together), in
 * the font's units, for fitting its outline to the screen's pixels. */
enum { T1_MAX_STEMS = 48 };
typedef struct {
    double lo, hi;
    int ghost; /* 0, or an edge alone: 1 a bottom one (at lo), 2 a top one */
} t1_stem;
typedef struct {
    t1_stem h[T1_MAX_STEMS], v[T1_MAX_STEMS];
    int nh, nv;
} t1_hints;

typedef struct {
    const t1_font *f;
    t1_path *out;
    double x, y;          /* the current point */
    double sbx, sby, wx;  /* hsbw/sbw */
    double ox, oy;        /* where this glyph is put (seac's accent) */
    double st[24];
    int sp;
    double ps[8];         /* what callothersubr leaves for pop */
    int psp;
    bool flex;
    double flexp[8][2];
    int nflex;
    bool open;
    int depth;
    const double *wv;     /* a Multiple Master instance's weights */
    t1_hints *hints;      /* the stems, gathered for the screen */
} t1_run;

/* A stem from its edge (from the side bearing) and width; the ghost
 * stems that only mark an edge (widths -20, -21) are left out. */
static void hint(t1_run *r, bool vertical, double at, double width)
{
    t1_hints *h = r->hints;
    double base = vertical ? r->sbx : r->sby;
    t1_stem st = { base + at, base + at + width, 0 };
    if (width < 0) { /* a ghost stem: -21 a bottom edge at at + width, -20 a top one at at */
        if (vertical || (width != -20 && width != -21))
            return;
        st.ghost = width == -21 ? 1 : 2;
        st.lo = st.hi = width == -21 ? base + at + width : base + at;
    } else if (width == 0) {
        return;
    }
    t1_stem *list = vertical ? h->v : h->h;
    int *n = vertical ? &h->nv : &h->nh;
    for (int i = 0; i < *n; i++)
        if (list[i].lo == st.lo && list[i].hi == st.hi && list[i].ghost == st.ghost)
            return;
    if (*n < T1_MAX_STEMS)
        list[(*n)++] = st;
}

static void seg(t1_run *r, int op, double x1, double y1, double x2, double y2, double x3, double y3)
{
    t1_path *o = r->out;
    if (o->n == o->cap) {
        int cap = o->cap ? o->cap * 2 : 64;
        machine_path_seg *g = bb_host_realloc(o->segs, sizeof *g * (size_t)cap);
        if (!g)
            return;
        o->segs = g;
        o->cap = cap;
    }
    machine_path_seg *s = &o->segs[o->n++];
    s->op = op;
    s->x1 = x1 + r->ox, s->y1 = y1 + r->oy;
    s->x2 = x2 + r->ox, s->y2 = y2 + r->oy;
    s->x = x3 + r->ox, s->y = y3 + r->oy;
}

static void close_path(t1_run *r)
{
    if (r->open)
        seg(r, MACHINE_PATH_CLOSE, 0, 0, 0, 0, r->x, r->y);
    r->open = false;
}

static void move_to(t1_run *r, double dx, double dy)
{
    r->x += dx;
    r->y += dy;
    if (r->flex) { /* (flex's points, gathered for othersubr 0) */
        if (r->nflex < 8) {
            r->flexp[r->nflex][0] = r->x;
            r->flexp[r->nflex++][1] = r->y;
        }
        return;
    }
    close_path(r);
    seg(r, MACHINE_PATH_MOVE, 0, 0, 0, 0, r->x, r->y);
    r->open = true;
}

static void line_to(t1_run *r, double dx, double dy)
{
    r->x += dx;
    r->y += dy;
    seg(r, MACHINE_PATH_LINE, 0, 0, 0, 0, r->x, r->y);
}

static void curve_to(t1_run *r, double a, double b, double c, double d, double e, double g)
{
    double x1 = r->x + a, y1 = r->y + b, x2 = x1 + c, y2 = y1 + d;
    r->x = x2 + e;
    r->y = y2 + g;
    seg(r, MACHINE_PATH_CURVE, x1, y1, x2, y2, r->x, r->y);
}

static int glyph_index(const t1_font *f, const char *name)
{
    for (int i = 0; name && i < f->nglyphs; i++)
        if (!strcmp(f->gname[i], name))
            return i;
    return -1;
}

static bool run(t1_run *r, const uint8_t *p, int n);

static bool seac(t1_run *r, double asb, double adx, double ady, int bchar, int achar)
{
    const t1_font *f = r->f;
    int b = glyph_index(f, standard_name(bchar)), a = glyph_index(f, standard_name(achar));
    if (b < 0 || a < 0 || r->depth > 2)
        return false;
    double wx = r->wx;
    t1_run sub = { f, r->out, 0, 0, 0, 0, 0, r->ox, r->oy, { 0 }, 0, { 0 }, 0, false, { { 0 } }, 0, false, r->depth + 1,
                   r->wv, NULL };
    run(&sub, f->gdata[b], f->glen[b]);
    close_path(&sub);
    t1_run acc = { f, r->out, 0, 0, 0, 0, 0, r->ox + adx - asb, r->oy + ady, { 0 }, 0, { 0 }, 0, false,
                   { { 0 } }, 0, false, r->depth + 1, r->wv, NULL };
    run(&acc, f->gdata[a], f->glen[a]);
    close_path(&acc);
    r->wx = wx;
    return true;
}

/* Runs a charstring; false at endchar (or a seac). */
static bool run(t1_run *r, const uint8_t *p, int n)
{
    const t1_font *f = r->f;
    for (int i = 0; i < n;) {
        int v = p[i++];
        if (v >= 32) {
            double num;
            if (v <= 246)
                num = v - 139;
            else if (v <= 250 && i < n)
                num = (v - 247) * 256 + p[i++] + 108;
            else if (v <= 254 && i < n)
                num = -(v - 251) * 256 - p[i++] - 108;
            else if (i + 4 <= n) {
                num = (int32_t)((uint32_t)p[i] << 24 | (uint32_t)p[i + 1] << 16 | (uint32_t)p[i + 2] << 8 | p[i + 3]);
                i += 4;
            } else
                return false;
            if (r->sp < 24)
                r->st[r->sp++] = num;
            continue;
        }
        double *s = r->st;
        switch (v) {
        case 1: case 3: /* hstem, vstem */
            if (r->hints && r->sp >= 2)
                hint(r, v == 3, s[0], s[1]);
            break;
        case 4: move_to(r, 0, s[0]); break;
        case 5: line_to(r, s[0], s[1]); break;
        case 6: line_to(r, s[0], 0); break;
        case 7: line_to(r, 0, s[0]); break;
        case 8: curve_to(r, s[0], s[1], s[2], s[3], s[4], s[5]); break;
        case 9: close_path(r); break;
        case 10: { /* callsubr */
            int k = r->sp ? (int)s[--r->sp] : -1;
            if (k >= 0 && k < f->nsubrs && f->sdata[k] && r->depth < 10) {
                r->depth++;
                bool go = run(r, f->sdata[k], f->slen[k]);
                r->depth--;
                if (!go)
                    return false;
            }
            continue; /* (the stack is the subroutine's to leave) */
        }
        case 11: return true; /* return */
        case 13: /* hsbw */
            r->sbx = s[0];
            r->wx = s[1];
            r->x = s[0];
            r->y = 0;
            break;
        case 14: close_path(r); return false; /* endchar */
        case 21: move_to(r, s[0], s[1]); break;
        case 22: move_to(r, s[0], 0); break;
        case 30: curve_to(r, 0, s[0], s[1], s[2], s[3], 0); break;
        case 31: curve_to(r, s[0], 0, s[1], s[2], 0, s[3]); break;
        case 12: {
            if (i >= n)
                return false;
            int e = p[i++];
            switch (e) {
            case 0: break; /* dotsection */
            case 1: case 2: /* vstem3, hstem3 */
                for (int k = 0; r->hints && k + 1 < r->sp && k < 6; k += 2)
                    hint(r, e == 1, s[k], s[k + 1]);
                break;
            case 6: /* seac */
                if (r->sp >= 5)
                    seac(r, s[0], s[1], s[2], (int)s[3], (int)s[4]);
                return false;
            case 7: /* sbw */
                r->sbx = s[0];
                r->sby = s[1];
                r->wx = s[2];
                r->x = s[0];
                r->y = s[1];
                break;
            case 12: /* div */
                if (r->sp >= 2) {
                    s[r->sp - 2] = s[r->sp - 1] ? s[r->sp - 2] / s[r->sp - 1] : 0;
                    r->sp--;
                }
                continue;
            case 16: { /* callothersubr */
                if (r->sp < 2)
                    break;
                int which = (int)s[--r->sp], nargs = (int)s[--r->sp];
                if (nargs < 0 || nargs > r->sp)
                    nargs = r->sp;
                r->sp -= nargs;
                const double *args = s + r->sp;
                r->psp = 0;
                for (int k = 0; k < nargs && k < 8; k++) /* (pop gives the last first) */
                    r->ps[r->psp++] = args[k];
                int nres = which == 18 ? 6 : which - 13, nm = f->nmasters;
                if (which >= 14 && which <= 18 && nm > 1 && nargs == nres * nm) {
                    /* a Multiple Master's blend: the first master's values,
                     * then each value's differences for the others, weighed
                     * by the instance (pop gives the first first) */
                    const double *w = r->wv ? r->wv : f->wv;
                    r->psp = nres;
                    for (int i = 0; i < nres; i++) {
                        double x = args[i];
                        for (int m = 1; m < nm; m++)
                            x += args[nres + i * (nm - 1) + m - 1] * w[m];
                        r->ps[nres - 1 - i] = x;
                    }
                } else if (which == 1) { /* flex begins */
                    r->flex = true;
                    r->nflex = 0;
                } else if (which == 0 && r->flex) { /* flex ends: two curves */
                    r->flex = false;
                    if (r->nflex >= 7) {
                        double (*q)[2] = r->flexp;
                        seg(r, MACHINE_PATH_CURVE, q[1][0], q[1][1], q[2][0], q[2][1], q[3][0], q[3][1]);
                        seg(r, MACHINE_PATH_CURVE, q[4][0], q[4][1], q[5][0], q[5][1], q[6][0], q[6][1]);
                        r->x = q[6][0];
                        r->y = q[6][1];
                    }
                    /* pop pop setcurrentpoint: the end point */
                    r->psp = 2;
                    r->ps[1] = r->x;
                    r->ps[0] = r->y;
                } else if (which == 3) { /* hint replacement: subr 3 */
                    r->psp = 1;
                    r->ps[0] = 3;
                }
                continue;
            }
            case 17: /* pop */
                if (r->psp > 0 && r->sp < 24)
                    r->st[r->sp++] = r->ps[--r->psp];
                continue;
            case 33: /* setcurrentpoint */
                if (r->sp >= 2) {
                    r->x = s[r->sp - 2];
                    r->y = s[r->sp - 1];
                }
                break;
            default: break;
            }
            r->sp = 0;
            continue;
        }
        default: break;
        }
        r->sp = 0;
    }
    return true;
}

/* A glyph's outline (an instance's, by its weights: NULL the default)
 * by its number, put at x0, its stems if asked; its advance. */
static void glyph_run(const t1_font *f, const double *wv, int g, double x0, t1_path *out, double *advance,
                      t1_hints *hints)
{
    t1_run r;
    memset(&r, 0, sizeof r);
    r.f = f;
    r.out = out;
    r.ox = x0;
    r.wv = wv;
    r.hints = hints;
    run(&r, f->gdata[g], f->glen[g]);
    close_path(&r);
    *advance = r.wx;
}

/* A glyph's outline by name, in the font's units, put at x0; its
 * advance.  False: no such glyph. */
static bool glyph_wv(const t1_font *f, const double *wv, const char *name, double x0, t1_path *out, double *advance)
{
    int g = glyph_index(f, name);
    if (g < 0)
        g = glyph_index(f, ".notdef");
    if (g < 0)
        return false;
    glyph_run(f, wv, g, x0, out, advance, NULL);
    return true;
}

bool t1_glyph(const t1_font *f, const char *name, double x0, t1_path *out, double *advance)
{
    return glyph_wv(f, NULL, name, x0, out, advance);
}

/* The glyph's name for a MacRoman character. */
const char *t1_char_name(const t1_font *f, uint8_t c)
{
    return f->standard ? mac_name(c) : f->enc[c];
}

/* A character's glyph name in a style: the FOND's own name for it, else
 * the font's. */
static const char *style_char_name(const t1_style *st, uint8_t c)
{
    return st->enc[c] ? st->enc[c] : t1_char_name(st->f, c);
}

/* A run of MacRoman text as an outline (an instance's, and by the
 * FOND's names, given a style), in ems (the font matrix applied), from
 * the origin on the baseline, y up; its advance in ems. */
static bool text_path(const t1_font *f, const t1_style *st, const uint8_t *text, int len, t1_path *out,
                      double *advance)
{
    double x = 0;
    int first = out->n;
    const double *wv = st && f->nmasters ? st->wv : NULL;
    for (int i = 0; i < len; i++) {
        double w = 0;
        const char *name = st ? style_char_name(st, text[i]) : t1_char_name(f, text[i]);
        if (name && glyph_wv(f, wv, name, x, out, &w))
            x += w;
    }
    const double *m = f->matrix;
    for (int i = first; i < out->n; i++) {
        machine_path_seg *s = &out->segs[i];
        double xs[3] = { s->x1, s->x2, s->x }, ys[3] = { s->y1, s->y2, s->y };
        for (int k = 0; k < 3; k++) {
            double nx = m[0] * xs[k] + m[2] * ys[k] + m[4], ny = m[1] * xs[k] + m[3] * ys[k] + m[5];
            xs[k] = nx;
            ys[k] = ny;
        }
        s->x1 = xs[0], s->y1 = ys[0], s->x2 = xs[1], s->y2 = ys[1], s->x = xs[2], s->y = ys[2];
    }
    *advance = x * m[0];
    return out->n > first || x > 0;
}

bool t1_text_path(const t1_font *f, const uint8_t *text, int len, t1_path *out, double *advance)
{
    return text_path(f, NULL, text, len, out, advance);
}

/* ---------------------------------------------------------------------- */
/* Finding a family's Type 1 font */

/* The FOND's PostScript name for a style (its style-mapping table), or
 * false. */
static bool fond_name(int family, int face, char *out, size_t size)
{
    gaddr h = tb_GetResource((int32_t)fourcc("FOND"), (int16_t)family);
    if (!h || !rd32(h))
        return false;
    uint32_t n = (uint32_t)tb_GetHandleSize(h);
    uint32_t off = rd32(rd32(h) + 24); /* ffStylOff */
    if (!off || off + 58 > n)
        return false;
    gaddr t = rd32(h) + off;
    int index = (face & 3) | (face >> 1 & 0x0C) | (face & 32 ? 16 : face & 64 ? 32 : 0);
    /* the class, the encoding's offset, 4 reserved bytes, the 48 indexes,
     * then the strings: a count and Pascal strings */
    int k = rd8(t + 10 + index);
    int count = (int16_t)rd16(t + 58);
    gaddr at = t + 60;
    gaddr where[256];
    int nw = 0;
    for (int i = 0; i < count && i < 256 && at < rd32(h) + n; i++) {
        where[nw++] = at;
        at += 1 + rd8(at);
    }
    if (!nw || k < 1 || k > nw)
        return false;
    size_t len = 0;
    int bl = rd8(where[0]);
    for (int i = 0; i < bl && len + 1 < size; i++)
        out[len++] = (char)rd8(where[0] + 1 + (uint32_t)i);
    if (k > 1) {
        int sl = rd8(where[k - 1]);
        for (int j = 0; j < sl; j++) {
            int piece = rd8(where[k - 1] + 1 + (uint32_t)j);
            if (piece < 1 || piece > nw)
                continue;
            int pl = rd8(where[piece - 1]);
            for (int i = 0; i < pl && len + 1 < size; i++)
                out[len++] = (char)rd8(where[piece - 1] + 1 + (uint32_t)i);
        }
    }
    out[len] = 0;
    return len > 0;
}

/* The LWFN file name for a PostScript name: five letters of its first
 * word, three of each word after (a word starts at a capital or after a
 * hyphen). */
void t1_file_name(const char *ps, char *out, size_t size)
{
    size_t k = 0;
    int word = 0, in_word = 0;
    for (const char *c = ps; *c && k + 1 < size; c++) {
        if (*c == '-') {
            in_word = 0;
            continue;
        }
        bool starts = c == ps || (*c >= 'A' && *c <= 'Z') || c[-1] == '-';
        if (starts && c != ps) {
            word++;
            in_word = 0;
        }
        if (in_word < (word ? 3 : 5))
            out[k++] = *c;
        in_word++;
    }
    out[k] = 0;
}

/* The folders an LWFN file may be in. */
static int font_folders(char dirs[3][1024])
{
    const char *sys = fm_system_folder_host();
    if (!sys || !sys[0])
        return 0;
    snprintf(dirs[0], 1024, "%s/Fonts", sys);
    snprintf(dirs[1], 1024, "%s", sys);
    snprintf(dirs[2], 1024, "%s/Extensions", sys);
    return 3;
}

/* Fonts read, by their file (the host's, not saved: read again after a
 * resume). */
enum { NCACHE = 32 };
BB_HOST static struct {
    char path[1024];
    t1_font *f;
} cache[NCACHE];
BB_HOST static int ncache;
/* Every LWFN file in the font folders, by its /FontName: looked up
 * without reading each font again (the screen asks for a family's font
 * whenever it draws a size it has no strike of), made again when a
 * folder changes. */
typedef struct {
    char path[1024];
    char name[96];
} index_entry;
BB_HOST static index_entry *lwfn_index;
BB_HOST static int nindex, index_cap;
BB_HOST static struct {
    char dir[1024];
    long long mtime;
    bool there;
} index_dirs[3];
/* The job's families and styles that are Type 1 fonts. */
enum { NJOB = 64 };
BB_HOST static struct {
    int family, face;
    t1_style st;
    bool found;
} job_fonts[NJOB];
BB_HOST static int njob_fonts;

void t1_style_free(t1_style *st)
{
    for (int i = 0; i < 256; i++) {
        bb_host_free(st->enc[i]);
        st->enc[i] = NULL;
    }
    st->f = NULL;
}

static void job_fonts_free(void)
{
    for (int i = 0; i < njob_fonts; i++)
        t1_style_free(&job_fonts[i].st);
    njob_fonts = 0;
}

/* A new run: the fonts read again when wanted (they may have changed). */
void t1_reset(void)
{
    for (int i = 0; i < ncache; i++)
        t1_free(cache[i].f);
    ncache = 0;
    job_fonts_free();
    bb_host_free(lwfn_index);
    lwfn_index = NULL;
    nindex = index_cap = 0;
    memset(index_dirs, 0, sizeof index_dirs);
}

static t1_font *cached(const char *path)
{
    for (int i = 0; i < ncache; i++)
        if (!strcmp(cache[i].path, path))
            return cache[i].f;
    if (fm_type_of_path(path) != fourcc("LWFN"))
        return NULL;
    t1_font *f = t1_load_lwfn(path);
    if (!f)
        return NULL;
    if (ncache == NCACHE) { /* the oldest out */
        t1_free(cache[0].f);
        memmove(cache, cache + 1, sizeof cache[0] * (NCACHE - 1));
        ncache--;
    }
    snprintf(cache[ncache].path, sizeof cache[ncache].path, "%s", path);
    cache[ncache++].f = f;
    return f;
}

/* An LWFN file's /FontName, from the text of its first 'POST'
 * resources (or its data fork's), without reading the rest. */
static bool lwfn_name(const char *path, char *out, size_t size)
{
    out[0] = 0;
    mac_file mf;
    memset(&mf, 0, sizeof mf);
    char err[128];
    if (!appledouble_read(path, &mf, err, sizeof err))
        return false;
    rsrc_index idx;
    if (mf.rsrc && rsrc_parse(mf.rsrc, mf.rsrc_len, &idx, err, sizeof err)) {
        for (int id = 501; id < 520 && !out[0]; id++) {
            const rsrc_entry *e = NULL;
            for (size_t i = 0; i < idx.count && !e; i++)
                if (idx.entries[i].type == 0x504F5354u /* 'POST' */ && idx.entries[i].id == id)
                    e = &idx.entries[i];
            const uint8_t *d = e && e->data_len >= 2 ? rsrc_data(mf.rsrc, &idx, e) : NULL;
            if (!d || (d[0] != 1 && d[0] != 4))
                break;
            const uint8_t *t = d[0] == 4 ? mf.data : d + 2;
            size_t n = d[0] == 4 ? mf.data_len : e->data_len - 2;
            size_t at = t ? find(t, n, 0, "/FontName") : n;
            if (at < n) {
                scan sc = { t, n, at + 9 };
                char tok[128];
                if (token(&sc, tok, sizeof tok) && tok[0] == '/')
                    snprintf(out, size, "%s", tok + 1);
            }
            if (d[0] == 4)
                break;
        }
        rsrc_index_free(&idx);
    }
    mac_file_free(&mf);
    return out[0] != 0;
}

static long long folder_time(const char *dir, bool *there)
{
    struct stat st;
    *there = stat(dir, &st) == 0 && S_ISDIR(st.st_mode);
    return *there ? (long long)st.st_mtime : 0;
}

/* The index brought up to date with the folders. */
static void index_folders(void)
{
    char dirs[3][1024];
    int nd = font_folders(dirs);
    for (int i = 0; i < 3; i++) {
        bool there = false;
        long long t = i < nd ? folder_time(dirs[i], &there) : 0;
        if (i >= nd)
            dirs[i][0] = 0;
        if (!strcmp(index_dirs[i].dir, dirs[i]) && index_dirs[i].there == there && index_dirs[i].mtime == t)
            continue;
        /* this folder's entries out, then read again */
        size_t dl = strlen(index_dirs[i].dir);
        int k = 0;
        for (int j = 0; j < nindex; j++)
            if (!(dl && !strncmp(lwfn_index[j].path, index_dirs[i].dir, dl) && lwfn_index[j].path[dl] == '/' &&
                  !strchr(lwfn_index[j].path + dl + 1, '/')))
                lwfn_index[k++] = lwfn_index[j];
        nindex = k;
        snprintf(index_dirs[i].dir, sizeof index_dirs[i].dir, "%s", dirs[i]);
        index_dirs[i].there = there;
        index_dirs[i].mtime = t;
        DIR *d = there ? opendir(dirs[i]) : NULL;
        struct dirent *e;
        while (d && (e = readdir(d))) {
            if (e->d_name[0] == '.')
                continue;
            index_entry ent;
            snprintf(ent.path, sizeof ent.path, "%s/%s", dirs[i], e->d_name);
            if (fm_type_of_path(ent.path) != fourcc("LWFN") || !lwfn_name(ent.path, ent.name, sizeof ent.name))
                continue;
            if (nindex == index_cap) {
                int cap = index_cap ? index_cap * 2 : 64;
                index_entry *g = bb_host_realloc(lwfn_index, sizeof *g * (size_t)cap);
                if (!g)
                    break;
                lwfn_index = g;
                index_cap = cap;
            }
            lwfn_index[nindex++] = ent;
        }
        if (d)
            closedir(d);
    }
}

t1_font *t1_find(const char *ps)
{
    index_folders();
    /* LaserWriter 8's way first: the 5-3-3 name, the Fonts folder first */
    char file[64];
    t1_file_name(ps, file, sizeof file);
    for (int d = 0; d < 3; d++)
        for (int i = 0; i < nindex; i++) {
            const char *slash = strrchr(lwfn_index[i].path, '/');
            size_t dl = strlen(index_dirs[d].dir);
            if (slash && !strcmp(slash + 1, file) && !strcmp(lwfn_index[i].name, ps) && dl &&
                !strncmp(lwfn_index[i].path, index_dirs[d].dir, dl) && lwfn_index[i].path + dl == slash) {
                t1_font *f = cached(lwfn_index[i].path);
                if (f && !strcmp(f->name, ps))
                    return f;
            }
        }
    /* any LWFN file with that /FontName */
    for (int i = 0; i < nindex; i++)
        if (!strcmp(lwfn_index[i].name, ps)) {
            t1_font *f = cached(lwfn_index[i].path);
            if (f && !strcmp(f->name, ps))
                return f;
        }
    return NULL;
}

/* A family's style as a Type 1 font: by the FOND's name for it, else by
 * the family's name made a PostScript name. *ps is the name it was
 * found by. */
static t1_font *family_font(int family, const char *family_name, int face, char *ps, size_t size)
{
    if (fond_name(family, face, ps, size)) {
        t1_font *f = t1_find(ps);
        if (f || (face & 3) == 0)
            return f;
    }
    char base[128];
    size_t k = 0;
    for (const char *c = family_name; c && *c && k + 1 < sizeof base; c++)
        if (*c > 32 && *c < 127 && !strchr("()<>[]{}/%", *c))
            base[k++] = *c;
    base[k] = 0;
    if (!k)
        return NULL;
    static const char *const plain[] = { "", "-Roman", "-Regular", "-Book", "-Medium" };
    static const char *const bold[] = { "-Bold", "-Demi" };
    static const char *const italic[] = { "-Italic", "-Oblique" };
    static const char *const both[] = { "-BoldItalic", "-BoldOblique", "-DemiItalic" };
    const char *const *list = (face & 3) == 1 ? bold : (face & 3) == 2 ? italic : (face & 3) == 3 ? both : plain;
    int nl = (face & 3) == 1 || (face & 3) == 2 ? 2 : (face & 3) == 3 ? 3 : 5;
    for (int i = 0; i < nl; i++) {
        snprintf(ps, size, "%s%s", base, list[i]);
        t1_font *f = t1_find(ps);
        if (f)
            return f;
    }
    return NULL;
}

t1_font *t1_for_family(int family, const char *family_name, int face)
{
    char ps[256];
    return family_font(family, family_name, face, ps, sizeof ps);
}

/* The FOND's glyph-encoding subtable (its own names for the Mac's
 * characters: a count, then each a character code and its glyph's name
 * as a Pascal string), at a signed offset from the style-mapping table
 * (Inside Macintosh: Text, "The Font Family Resource"). */
static void fond_encoding(int family, t1_style *st)
{
    gaddr h = tb_GetResource((int32_t)fourcc("FOND"), (int16_t)family);
    if (!h || !rd32(h))
        return;
    uint32_t n = (uint32_t)tb_GetHandleSize(h);
    uint32_t off = rd32(rd32(h) + 24); /* ffStylOff */
    if (!off || off + 6 > n)
        return;
    int64_t at = (int64_t)off + (int32_t)rd32(rd32(h) + off + 2);
    if (at == off || at < 0 || at + 2 > n)
        return;
    gaddr base = rd32(h);
    int count = (int16_t)rd16(base + (uint32_t)at);
    at += 2;
    for (int i = 0; i < count && at + 2 <= n; i++) {
        int c = rd8(base + (uint32_t)at), len = rd8(base + (uint32_t)at + 1);
        if (at + 2 + len > n)
            break;
        char name[256];
        for (int k = 0; k < len; k++)
            name[k] = (char)rd8(base + (uint32_t)at + 2 + (uint32_t)k);
        name[len] = 0;
        at += 2 + len;
        if (len && !st->enc[c]) {
            st->enc[c] = host_strdup(name);
            st->encoded = true;
        }
    }
}

bool t1_family_encoding(int family, t1_style *st)
{
    memset(st, 0, sizeof *st);
    fond_encoding(family, st);
    return st->encoded;
}

/* A Multiple Master instance's weights from its design coordinates (an
 * axis each): each normalized by the axis's BlendDesignMap, then each
 * master weighed by how near the instance is to its corner of the
 * design space.  False if the font's masters aren't at the corners. */
static bool instance_weights(const t1_font *f, const double *coord, int n, double *wv)
{
    if (n != f->naxes || !n)
        return false;
    double norm[T1_MAX_AXES];
    for (int a = 0; a < n; a++) {
        int m = f->nmap[a];
        double x = coord[a];
        if (m < 2) {
            norm[a] = x < 0 ? 0 : x > 1 ? 1 : x;
            continue;
        }
        const double (*p)[2] = f->map[a];
        if (x <= p[0][0])
            norm[a] = p[0][1];
        else if (x >= p[m - 1][0])
            norm[a] = p[m - 1][1];
        else
            for (int i = 1; i < m; i++)
                if (x <= p[i][0]) {
                    double d = p[i][0] - p[i - 1][0];
                    norm[a] = p[i - 1][1] + (d ? (x - p[i - 1][0]) / d : 0) * (p[i][1] - p[i - 1][1]);
                    break;
                }
    }
    for (int m = 0; m < f->nmasters; m++) {
        double w = 1;
        for (int a = 0; a < n; a++) {
            double c = f->pos[m][a];
            if (c != 0 && c != 1)
                return false;
            w *= c ? norm[a] : 1 - norm[a];
        }
        wv[m] = w;
    }
    return true;
}

/* The design coordinates in a Multiple Master instance's name: the
 * numbers after its first '_' ("AdobeSerMM_790 100", "MinionMM_367 RG
 * 585 NO"), the axes' abbreviations between them skipped. */
static int design_coords(const char *name, double *out, int max)
{
    const char *u = name ? strchr(name, '_') : NULL;
    int n = 0;
    for (const char *c = u ? u + 1 : NULL; c && *c && n < max;) {
        char *end;
        double v = strtod(c, &end);
        if (end != c && (*c >= '0' && *c <= '9')) {
            out[n++] = v;
            c = end;
        } else {
            c++;
        }
    }
    return n;
}

bool t1_style_for(int family, const char *family_name, int face, t1_style *st)
{
    memset(st, 0, sizeof *st);
    char ps[256];
    t1_font *f = family_font(family, family_name, face, ps, sizeof ps);
    if (!f) {
        /* an instance's own name ("MinionMM_367_RG_585_NO"): its base font */
        char *u = fond_name(family, face, ps, sizeof ps) ? strchr(ps, '_') : NULL;
        if (!u)
            return false;
        char base[256];
        snprintf(base, sizeof base, "%.*s", (int)(u - ps), ps);
        f = t1_find(base);
        if (!f || !f->nmasters)
            return false;
    }
    st->f = f;
    snprintf(st->ps, sizeof st->ps, "%s", f->name);
    if (f->nmasters) {
        memcpy(st->wv, f->wv, sizeof st->wv);
        double coord[T1_MAX_AXES];
        /* the coordinates in the name it was found by, else the family's */
        int n = strchr(ps, '_') ? design_coords(ps, coord, T1_MAX_AXES) : design_coords(family_name, coord, T1_MAX_AXES);
        if (n && instance_weights(f, coord, n, st->wv)) {
            size_t k = strlen(st->ps);
            for (int a = 0; a < n && k + 16 < sizeof st->ps; a++)
                k += (size_t)snprintf(st->ps + k, sizeof st->ps - k, "_%g", coord[a]);
            st->instance = true;
        }
    }
    fond_encoding(family, st);
    return true;
}

/* ---------------------------------------------------------------------- */
/* The job's text in its Type 1 fonts, for the host's drawing */

/* The job's families and styles found as Type 1 fonts, for
 * machine_print_text_outline (on the machine's thread, before the host
 * draws the job). */
void t1_prepare_job(const machine_print_job *job)
{
    job_fonts_free();
    for (int p = 0; job && p < job->npages; p++)
        for (int i = 0; i < job->pages[p].nops; i++) {
            const machine_print_op *op = &job->pages[p].ops[i];
            if (op->kind != MACHINE_PRINT_TEXT)
                continue;
            int face = op->face & 0x6B; /* (underline is drawn, not a font) */
            bool seen = false;
            for (int k = 0; k < njob_fonts && !seen; k++)
                seen = job_fonts[k].family == op->font_id && job_fonts[k].face == face;
            if (seen || njob_fonts == NJOB)
                continue;
            job_fonts[njob_fonts].family = op->font_id;
            job_fonts[njob_fonts].face = face;
            job_fonts[njob_fonts].found = t1_style_for(op->font_id, op->font_name, face, &job_fonts[njob_fonts].st);
            njob_fonts++;
        }
}

int machine_print_text_outline(const machine_print_op *op, machine_path_seg **segs, double *advance)
{
    *segs = NULL;
    *advance = 0;
    if (!op || op->kind != MACHINE_PRINT_TEXT || op->len <= 0)
        return -1;
    int face = op->face & 0x6B;
    const t1_style *st = NULL;
    for (int k = 0; k < njob_fonts && !st; k++)
        if (job_fonts[k].family == op->font_id && job_fonts[k].face == face && job_fonts[k].found)
            st = &job_fonts[k].st;
    if (!st || !st->f->nglyphs)
        return -1;
    t1_path path = { NULL, 0, 0 };
    double em = 0;
    text_path(st->f, st, op->text, op->len, &path, &em);
    double size = op->size > 0 ? op->size : 12;
    for (int i = 0; i < path.n; i++) {
        machine_path_seg *s = &path.segs[i];
        s->x1 *= size, s->y1 *= size, s->x2 *= size, s->y2 *= size, s->x *= size, s->y *= size;
    }
    *segs = path.segs;
    *advance = em * size;
    return path.n;
}

void machine_print_outline_free(machine_path_seg *segs) { bb_host_free(segs); }

/* ---------------------------------------------------------------------- */
/* The screen: an ATM of our own */

int t1_masters(const t1_font *f) { return f->nmasters; }

/* Fitting an outline to the pixels by its stems, as the hints mean it
 * (Adobe Type 1 Font Format, "Hints"): along an axis, each stem's edges
 * moved to whole pixels, its width rounded (a pixel at least), and the
 * points between two edges moved in proportion, those beyond the last
 * with it.  Overlapping stems (hint replacement's alternatives) keep the
 * first; the baseline stays where it is. */
enum { MAX_FIT = 2 * T1_MAX_STEMS + 1 };
typedef struct {
    double from[MAX_FIT], to[MAX_FIT];
    int n;
} fit;

static int cmp_stem(const void *a, const void *b)
{
    double x = ((const t1_stem *)a)->lo, y = ((const t1_stem *)b)->lo;
    return x < y ? -1 : x > y;
}

/* Where an edge in an alignment zone goes: to the zone's flat side (its
 * overshoot flattened while the scale is small enough, else kept in
 * whole pixels); false if it is in none. */
static bool zone_edge(const t1_font *f, double edge, bool top, double scale, double *to)
{
    for (int i = 0; i < f->nblues; i++) {
        if (f->blue_top[i] != top)
            continue;
        if (edge < f->blues[i][0] - 1 || edge > f->blues[i][1] + 1) /* (BlueFuzz's 1) */
            continue;
        double flat = top ? f->blues[i][0] : f->blues[i][1];
        *to = floor(flat * scale + 0.5);
        if (scale >= f->blue_scale)
            *to += floor((edge - flat) * scale + 0.5);
        return true;
    }
    return false;
}

static void fit_axis(const t1_font *f, const t1_stem *stems, int n, double scale, bool zones, fit *out)
{
    t1_stem s[T1_MAX_STEMS];
    memcpy(s, stems, sizeof s[0] * (size_t)n);
    qsort(s, (size_t)n, sizeof s[0], cmp_stem);
    out->n = 0;
    double last_hi = -1e9, last_to = -1e9;
    bool base_held = false;
    for (int i = 0; i < n && out->n + 2 <= MAX_FIT; i++) {
        double lo = s[i].lo * scale, hi = s[i].hi * scale, to, w = 0;
        if (s[i].ghost) {
            if (!zones || lo <= last_hi)
                continue;
            if (!zone_edge(f, s[i].lo, s[i].ghost == 2, scale, &to))
                to = floor(lo + 0.5);
        } else {
            if (lo < last_hi)
                continue;
            w = floor(hi - lo + 0.5);
            if (w < 1)
                w = 1;
            double t;
            if (zones && zone_edge(f, s[i].lo, false, scale, &to))
                ; /* its bottom on a bottom zone */
            else if (zones && zone_edge(f, s[i].hi, true, scale, &t))
                to = t - w; /* its top on a top zone */
            else
                to = floor((lo + hi) / 2 - w / 2 + 0.5);
        }
        if (to < last_to)
            to = last_to;
        out->from[out->n] = lo;
        out->to[out->n++] = to;
        if (!s[i].ghost) {
            out->from[out->n] = hi;
            out->to[out->n++] = to + w;
            base_held |= lo < 0 && hi > 0;
        }
        last_hi = hi;
        last_to = to + w;
    }
    if (!zones || base_held || out->n >= MAX_FIT)
        return;
    /* the baseline as a point of its own where no stem holds it, if the
     * order stays */
    int at = 0;
    while (at < out->n && out->from[at] < 0)
        at++;
    if (at < out->n && out->from[at] == 0)
        return;
    if ((at > 0 && out->to[at - 1] > 0) || (at < out->n && out->to[at] < 0))
        return;
    memmove(out->from + at + 1, out->from + at, sizeof out->from[0] * (size_t)(out->n - at));
    memmove(out->to + at + 1, out->to + at, sizeof out->to[0] * (size_t)(out->n - at));
    out->from[at] = out->to[at] = 0;
    out->n++;
}

static double fitted(const fit *f, double v)
{
    if (!f->n)
        return v;
    if (v <= f->from[0])
        return v + f->to[0] - f->from[0];
    for (int i = 1; i < f->n; i++)
        if (v <= f->from[i]) {
            double d = f->from[i] - f->from[i - 1];
            return f->to[i - 1] + (d > 0 ? (v - f->from[i - 1]) / d * (f->to[i] - f->to[i - 1]) : 0);
        }
    return v + f->to[f->n - 1] - f->from[f->n - 1];
}

/* A glyph drawn at ppem: its outline in pixels (the font matrix and the
 * size applied, its stems fitted to the pixels when the matrix only
 * scales), filled; its advance in pixels. */
static bool render_glyph(const t1_font *f, const double *wv, int g, int ppem, tt_strike_glyph *out)
{
    t1_path path = { NULL, 0, 0 };
    t1_hints hints;
    memset(&hints, 0, sizeof hints);
    double adv = 0;
    glyph_run(f, wv, g, 0, &path, &adv, &hints);
    const double *m = f->matrix;
    bool plain = m[1] == 0 && m[2] == 0;
    fit fx = { { 0 }, { 0 }, 0 }, fy = { { 0 }, { 0 }, 0 };
    if (plain) {
        fit_axis(f, hints.v, hints.nv, m[0] * ppem, false, &fx);
        fit_axis(f, hints.h, hints.nh, m[3] * ppem, true, &fy);
    }
    double ax = (m[0] * adv) * ppem;
    out->present = true;
    out->adv = (int)floor(ax + 0.5);
    tt_edges es = { 0 };
    double sx = 0, sy = 0, px = 0, py = 0;
    for (int i = 0; i < path.n; i++) {
        const machine_path_seg *sg = &path.segs[i];
        double xs[3] = { sg->x1, sg->x2, sg->x }, ys[3] = { sg->y1, sg->y2, sg->y };
        for (int k = 0; k < 3; k++) {
            double x = xs[k], y = ys[k];
            if (plain) {
                xs[k] = fitted(&fx, m[0] * ppem * x) + m[4] * ppem;
                ys[k] = -(fitted(&fy, m[3] * ppem * y) + m[5] * ppem);
            } else {
                xs[k] = (m[0] * x + m[2] * y + m[4]) * ppem;
                ys[k] = -(m[1] * x + m[3] * y + m[5]) * ppem;
            }
        }
        switch (sg->op) {
        case MACHINE_PATH_MOVE:
            sx = px = xs[2], sy = py = ys[2];
            break;
        case MACHINE_PATH_LINE:
            tt_edges_add(&es, (float)px, (float)py, (float)xs[2], (float)ys[2]);
            px = xs[2], py = ys[2];
            break;
        case MACHINE_PATH_CURVE:
            tt_edges_cubic(&es, (float)px, (float)py, (float)xs[0], (float)ys[0], (float)xs[1], (float)ys[1],
                           (float)xs[2], (float)ys[2]);
            px = xs[2], py = ys[2];
            break;
        case MACHINE_PATH_CLOSE:
            tt_edges_add(&es, (float)px, (float)py, (float)sx, (float)sy);
            px = sx, py = sy;
            break;
        }
    }
    bb_host_free(path.segs);
    tt_edges_fill(&es, &out->bits, &out->w, &out->h, &out->left, &out->top);
    tt_edges_free(&es);
    return true;
}

bool t1_render(const t1_font *f, const double *wv, const char *name, int ppem, uint8_t **bits, int *w, int *h,
               int *left, int *top, int *advance)
{
    tt_strike_glyph g;
    memset(&g, 0, sizeof g);
    int gi = glyph_index(f, name);
    if (gi < 0)
        return false;
    render_glyph(f, wv, gi, ppem, &g);
    *bits = g.bits;
    *w = g.w, *h = g.h, *left = g.left, *top = g.top, *advance = g.adv;
    return true;
}

bool t1_make_nfnt(int family, int ppem, uint8_t **nfnt, uint32_t *len)
{
    gaddr fond = tb_GetResource((int32_t)fourcc("FOND"), (int16_t)family);
    if (!fond || !rd32(fond) || ppem <= 0)
        return false;
    char name[256];
    uint32_t type;
    int16_t id, ref;
    if (!rsrc_info_of(fond, &type, &id, name, sizeof name, &ref))
        name[0] = 0;
    t1_style st;
    if (!t1_style_for(family, name, 0, &st))
        return false;
    const t1_font *f = st.f;
    const double *wv = f->nmasters ? st.wv : NULL;
    enum { N = TT_STRIKE_GLYPHS };
    tt_strike_glyph *g = bb_calloc(N, sizeof *g, BB_BYTES);
    if (!g) {
        t1_style_free(&st);
        return false;
    }
    for (int c = 0; c < N; c++) {
        int gi = c < 256 ? glyph_index(f, style_char_name(&st, (uint8_t)c)) : glyph_index(f, ".notdef");
        if (gi >= 0)
            render_glyph(f, wv, gi, ppem, &g[c]);
    }
    /* the family's own line spacing (the FOND's, in 4.12 fractions of an
     * em), else the font's bounding box */
    gaddr r = rd32(fond);
    double asc = (int16_t)rd16(r + 8) / 4096.0, desc = -(int16_t)rd16(r + 10) / 4096.0,
           lead = (int16_t)rd16(r + 12) / 4096.0;
    if (asc <= 0 && desc <= 0) {
        asc = f->bbox[3] * f->matrix[3];
        desc = -f->bbox[1] * f->matrix[3];
        lead = 0;
    }
    bool ok = tt_build_nfnt(g, (int)floor(asc * ppem + 0.5), (int)floor(desc * ppem + 0.5),
                            (int)floor(lead * ppem + 0.5), nfnt, len);
    for (int c = 0; c < N; c++)
        bb_free(g[c].bits);
    bb_free(g);
    t1_style_free(&st);
    return ok;
}
