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
 * charstrings are Type 1's (Adobe Type 1 Font Format, chapter 6), flex
 * and hint replacement through the usual OtherSubrs, seac's accented
 * letters.  A font with StandardEncoding takes the Mac's characters by
 * the Mac's glyph names (as LaserWriter 8 re-encoded such fonts); one
 * with an encoding of its own takes them as they are.
 */
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "forks.h"
#include "lw.h"
#include "tb_internal.h"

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

static void parse_clear(t1_font *f, const uint8_t *t, size_t n)
{
    f->matrix[0] = f->matrix[3] = 0.001;
    char tok[256];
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
} t1_run;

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
    t1_run sub = { f, r->out, 0, 0, 0, 0, 0, r->ox, r->oy, { 0 }, 0, { 0 }, 0, false, { { 0 } }, 0, false, r->depth + 1 };
    run(&sub, f->gdata[b], f->glen[b]);
    close_path(&sub);
    t1_run acc = { f, r->out, 0, 0, 0, 0, 0, r->ox + adx - asb, r->oy + ady, { 0 }, 0, { 0 }, 0, false,
                   { { 0 } }, 0, false, r->depth + 1 };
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
        case 1: case 3: break; /* hstem, vstem */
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
            case 0: case 1: case 2: break; /* dotsection, vstem3, hstem3 */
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
                r->psp = 0;
                for (int k = 0; k < nargs && k < 8; k++) /* (pop gives the last first) */
                    r->ps[r->psp++] = s[r->sp - nargs + k];
                r->sp -= nargs;
                if (which == 1) { /* flex begins */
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

/* A glyph's outline by name, in the font's units, put at x0; its
 * advance.  False: no such glyph. */
bool t1_glyph(const t1_font *f, const char *name, double x0, t1_path *out, double *advance)
{
    int g = glyph_index(f, name);
    if (g < 0)
        g = glyph_index(f, ".notdef");
    if (g < 0)
        return false;
    t1_run r;
    memset(&r, 0, sizeof r);
    r.f = f;
    r.out = out;
    r.ox = x0;
    run(&r, f->gdata[g], f->glen[g]);
    close_path(&r);
    *advance = r.wx;
    return true;
}

/* The glyph's name for a MacRoman character. */
const char *t1_char_name(const t1_font *f, uint8_t c)
{
    return f->standard ? mac_name(c) : f->enc[c];
}

/* A run of MacRoman text as an outline, in ems (the font matrix applied),
 * from the origin on the baseline, y up; its advance in ems. */
bool t1_text_path(const t1_font *f, const uint8_t *text, int len, t1_path *out, double *advance)
{
    double x = 0;
    int first = out->n;
    for (int i = 0; i < len; i++) {
        double w = 0;
        const char *name = t1_char_name(f, text[i]);
        if (name && t1_glyph(f, name, x, out, &w))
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
/* The job's families and styles that are Type 1 fonts. */
enum { NJOB = 64 };
BB_HOST static struct {
    int family, face;
    t1_font *f;
} job_fonts[NJOB];
BB_HOST static int njob_fonts;

/* A new run: the fonts read again when wanted (they may have changed). */
void t1_reset(void)
{
    for (int i = 0; i < ncache; i++)
        t1_free(cache[i].f);
    ncache = 0;
    njob_fonts = 0;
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

t1_font *t1_find(const char *ps)
{
    char dirs[3][1024], file[64], path[1100];
    int nd = font_folders(dirs);
    t1_file_name(ps, file, sizeof file);
    for (int i = 0; i < nd; i++) {
        snprintf(path, sizeof path, "%s/%s", dirs[i], file);
        t1_font *f = cached(path);
        if (f && !strcmp(f->name, ps))
            return f;
    }
    /* any LWFN file with that /FontName */
    for (int i = 0; i < nd; i++) {
        DIR *d = opendir(dirs[i]);
        struct dirent *e;
        while (d && (e = readdir(d))) {
            if (e->d_name[0] == '.')
                continue;
            snprintf(path, sizeof path, "%s/%s", dirs[i], e->d_name);
            t1_font *f = cached(path);
            if (f && !strcmp(f->name, ps)) {
                closedir(d);
                return f;
            }
        }
        if (d)
            closedir(d);
    }
    return NULL;
}

/* A family's style as a Type 1 font: by the FOND's name for it, else by
 * the family's name made a PostScript name. */
t1_font *t1_for_family(int family, const char *family_name, int face)
{
    char ps[256];
    if (fond_name(family, face, ps, sizeof ps)) {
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
        snprintf(ps, sizeof ps, "%s%s", base, list[i]);
        t1_font *f = t1_find(ps);
        if (f)
            return f;
    }
    return NULL;
}

/* ---------------------------------------------------------------------- */
/* The job's text in its Type 1 fonts, for the host's drawing */


/* The job's families and styles found as Type 1 fonts, for
 * machine_print_text_outline (on the machine's thread, before the host
 * draws the job). */
void t1_prepare_job(const machine_print_job *job)
{
    njob_fonts = 0;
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
            job_fonts[njob_fonts++].f = t1_for_family(op->font_id, op->font_name, face);
        }
}

int machine_print_text_outline(const machine_print_op *op, machine_path_seg **segs, double *advance)
{
    *segs = NULL;
    *advance = 0;
    if (!op || op->kind != MACHINE_PRINT_TEXT || op->len <= 0)
        return -1;
    int face = op->face & 0x6B;
    t1_font *f = NULL;
    for (int k = 0; k < njob_fonts && !f; k++)
        if (job_fonts[k].family == op->font_id && job_fonts[k].face == face)
            f = job_fonts[k].f;
    if (!f || !f->nglyphs)
        return -1;
    t1_path path = { NULL, 0, 0 };
    double em = 0;
    t1_text_path(f, op->text, op->len, &path, &em);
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
