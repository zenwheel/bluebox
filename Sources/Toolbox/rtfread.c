/*
 * RTF read as TextEdit's styled text: the host's pasteboard's RTF comes
 * into the desk scrap as 'TEXT' with its 'styl' (a StScrpRec), as the
 * classic Mac OS's own programs exchanged styled text (scrap.c).  What
 * styled text holds is kept: the font (by name, through GetFNum), size,
 * bold, italic, underline, outline and shadow, and the colour; paragraphs
 * and line breaks are returns, tabs tabs.  The text is MacRoman, from the
 * document's code page (\mac, \ansi, \ansicpg1252 and \pc) or its Unicode
 * escapes.  What styled text can't hold (paragraph formats, tables,
 * pictures, fields' instructions, the document's information) is left out.
 */
#include <stdlib.h>
#include <string.h>

#include "forks.h"
#include "qd_internal.h"
#include "tb_internal.h"

enum { MAX_DEPTH = 64, MAX_FONTS = 64, MAX_COLORS = 64, RUN = 20 };

typedef struct {
    int font;           /* \f: an index in the font table */
    int half_points;    /* \fs */
    uint8_t face;       /* bold 1, italic 2, underline 4, outline 8, shadow 16 */
    int color;          /* \cf: an index in the colour table, 0 automatic */
    int uc;             /* \uc: the characters after \u to skip */
    bool skip;          /* a destination left out */
    enum { BODY, FONTS, COLORS } dest;
} rstate;

typedef struct {
    int number;         /* \fN */
    char name[64];
} rfont;

typedef struct {
    /* the text and its runs */
    uint8_t *text;
    size_t n, cap;
    uint8_t *runs;
    size_t nruns, rcap;
    /* the tables */
    rfont fonts[MAX_FONTS];
    int nfonts;
    uint16_t colors[MAX_COLORS][3];
    int ncolors;
    int red, green, blue; /* the colour being read */
    enum { CP_ANSI, CP_MAC, CP_PC } cp;
    int skip_chars;       /* after \u */
} reader;

/* Windows-1252's 0x80-0x9F, as Unicode (the rest is Latin-1's). */
static const uint16_t cp1252[32] = {
    0x20AC, 0x81, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x8D, 0x017D, 0x8F,
    0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x9D, 0x017E, 0x0178,
};

static bool grow(uint8_t **p, size_t *cap, size_t need)
{
    if (need <= *cap)
        return true;
    size_t c = *cap ? *cap * 2 : 256;
    while (c < need)
        c *= 2;
    uint8_t *q = bb_realloc(*p, c, BB_BYTES);
    if (!q)
        return false;
    *p = q;
    *cap = c;
    return true;
}

static void put_be16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8), p[1] = (uint8_t)v; }
static void put_be32(uint8_t *p, uint32_t v) { put_be16(p, (uint16_t)(v >> 16)), put_be16(p + 2, (uint16_t)v); }

/* The style the next character gets, as a run: font number, face, size,
 * colour (height and ascent are filled in at the end). */
static void style_of(const reader *r, const rstate *s, int16_t *font, uint8_t *face, int16_t *size, uint16_t rgb[3])
{
    *font = (int16_t)s->font;
    *face = s->face;
    *size = (int16_t)(s->half_points > 0 ? (s->half_points + 1) / 2 : 12);
    if (s->color > 0 && s->color < r->ncolors)
        memcpy(rgb, r->colors[s->color], 6);
    else
        rgb[0] = rgb[1] = rgb[2] = 0;
}

static void emit(reader *r, const rstate *s, uint8_t c)
{
    int16_t font, size;
    uint8_t face;
    uint16_t rgb[3];
    style_of(r, s, &font, &face, &size, rgb);
    uint8_t *last = r->nruns ? r->runs + (r->nruns - 1) * RUN : NULL;
    bool same = last && (int16_t)(last[8] << 8 | last[9]) == font && last[10] == face &&
                (int16_t)(last[12] << 8 | last[13]) == size && (uint16_t)(last[14] << 8 | last[15]) == rgb[0] &&
                (uint16_t)(last[16] << 8 | last[17]) == rgb[1] && (uint16_t)(last[18] << 8 | last[19]) == rgb[2];
    if (!same && grow(&r->runs, &r->rcap, (r->nruns + 1) * RUN)) {
        uint8_t *e = r->runs + r->nruns++ * RUN;
        memset(e, 0, RUN);
        put_be32(e, (uint32_t)r->n);
        put_be16(e + 8, (uint16_t)font); /* the font's number in the table, for now */
        e[10] = face;
        put_be16(e + 12, (uint16_t)size);
        for (int k = 0; k < 3; k++)
            put_be16(e + 14 + 2 * k, rgb[k]);
    }
    if (grow(&r->text, &r->cap, r->n + 1))
        r->text[r->n++] = c;
}

/* A Unicode character as MacRoman ('?' for one it lacks). */
static void emit_unicode(reader *r, const rstate *s, uint32_t u)
{
    if (u == '\n' || u == '\r') {
        emit(r, s, '\r');
        return;
    }
    if (u < 0x80) {
        emit(r, s, (uint8_t)u);
        return;
    }
    char utf8[5];
    int n;
    if (u < 0x800) {
        utf8[0] = (char)(0xC0 | u >> 6);
        utf8[1] = (char)(0x80 | (u & 0x3F));
        n = 2;
    } else if (u < 0x10000) {
        utf8[0] = (char)(0xE0 | u >> 12);
        utf8[1] = (char)(0x80 | (u >> 6 & 0x3F));
        utf8[2] = (char)(0x80 | (u & 0x3F));
        n = 3;
    } else {
        utf8[0] = (char)(0xF0 | u >> 18);
        utf8[1] = (char)(0x80 | (u >> 12 & 0x3F));
        utf8[2] = (char)(0x80 | (u >> 6 & 0x3F));
        utf8[3] = (char)(0x80 | (u & 0x3F));
        n = 4;
    }
    utf8[n] = 0;
    uint8_t mac[4];
    if (utf8_to_macroman(utf8, mac, sizeof mac) >= 1)
        emit(r, s, mac[0]);
}

/* A byte of the document's code page (\'hh, or a raw one). */
static void emit_byte(reader *r, const rstate *s, uint8_t b)
{
    if (b < 0x80 || r->cp == CP_MAC)
        emit(r, s, b == '\n' ? '\r' : b);
    else if (r->cp == CP_ANSI && b < 0xA0)
        emit_unicode(r, s, cp1252[b - 0x80]);
    else
        emit_unicode(r, s, b); /* Latin-1 above 0x9F (and \pc taken as such) */
}

/* Text inside the font table: the current entry's name, to its ';'. */
static void font_char(reader *r, char c)
{
    if (!r->nfonts)
        return;
    rfont *f = &r->fonts[r->nfonts - 1];
    size_t n = strlen(f->name);
    if (c == ';' || n + 1 >= sizeof f->name)
        return;
    f->name[n] = c;
    f->name[n + 1] = 0;
}

static bool skipped_destination(const char *word)
{
    static const char *const skip[] = { "info",   "stylesheet", "pict",    "header",  "footer",   "headerl",
                                        "headerr", "footerl",   "footerr", "fldinst", "object",   "themedata",
                                        "listtable", "listoverridetable", "rsidtbl", "xmlnstbl", "generator",
                                        "latentstyles", "datastore", "colorschememapping", "filetbl", "revtbl",
                                        "footnote", "annotation", "bkmkstart", "bkmkend", "nonshppict" };
    for (size_t i = 0; i < sizeof skip / sizeof skip[0]; i++)
        if (!strcmp(word, skip[i]))
            return true;
    return false;
}

/* One control word with its parameter (has: whether it had one). */
static void control(reader *r, rstate *s, const char *w, bool has, long v, bool first_in_group)
{
    if (first_in_group && skipped_destination(w)) {
        s->skip = true;
        return;
    }
    if (!strcmp(w, "fonttbl")) {
        s->dest = FONTS;
        return;
    }
    if (!strcmp(w, "colortbl")) {
        s->dest = COLORS;
        r->red = r->green = r->blue = 0;
        return;
    }
    if (s->dest == FONTS) {
        if (!strcmp(w, "f") && r->nfonts < MAX_FONTS) {
            r->fonts[r->nfonts].number = (int)v;
            r->fonts[r->nfonts].name[0] = 0;
            r->nfonts++;
        }
        return; /* \fswiss, \fcharset ...: no use here */
    }
    if (s->dest == COLORS) {
        if (!strcmp(w, "red"))
            r->red = (int)v;
        else if (!strcmp(w, "green"))
            r->green = (int)v;
        else if (!strcmp(w, "blue"))
            r->blue = (int)v;
        return;
    }
    if (!strcmp(w, "mac"))
        r->cp = CP_MAC;
    else if (!strcmp(w, "ansi"))
        r->cp = CP_ANSI;
    else if (!strcmp(w, "pc") || !strcmp(w, "pca"))
        r->cp = CP_PC;
    else if (!strcmp(w, "ansicpg"))
        r->cp = v == 10000 ? CP_MAC : CP_ANSI;
    else if (!strcmp(w, "f"))
        s->font = (int)v;
    else if (!strcmp(w, "fs"))
        s->half_points = has ? (int)v : 24;
    else if (!strcmp(w, "cf"))
        s->color = (int)v;
    else if (!strcmp(w, "plain")) {
        s->face = 0;
        s->half_points = 24;
        s->color = 0;
    } else if (!strcmp(w, "b"))
        s->face = (uint8_t)(has && !v ? s->face & ~1 : s->face | 1);
    else if (!strcmp(w, "i"))
        s->face = (uint8_t)(has && !v ? s->face & ~2 : s->face | 2);
    else if (!strcmp(w, "ul"))
        s->face = (uint8_t)(has && !v ? s->face & ~4 : s->face | 4);
    else if (!strcmp(w, "ulnone"))
        s->face &= (uint8_t)~4;
    else if (!strcmp(w, "outl"))
        s->face = (uint8_t)(has && !v ? s->face & ~8 : s->face | 8);
    else if (!strcmp(w, "shad"))
        s->face = (uint8_t)(has && !v ? s->face & ~16 : s->face | 16);
    else if (!strcmp(w, "uc"))
        s->uc = (int)v;
    else if (!strcmp(w, "u")) {
        emit_unicode(r, s, (uint32_t)(v < 0 ? v + 65536 : v));
        r->skip_chars = s->uc;
    } else if (!strcmp(w, "par") || !strcmp(w, "line") || !strcmp(w, "sect") || !strcmp(w, "page"))
        emit(r, s, '\r');
    else if (!strcmp(w, "tab"))
        emit(r, s, '\t');
    else if (!strcmp(w, "emdash"))
        emit_unicode(r, s, 0x2014);
    else if (!strcmp(w, "endash"))
        emit_unicode(r, s, 0x2013);
    else if (!strcmp(w, "bullet"))
        emit_unicode(r, s, 0x2022);
    else if (!strcmp(w, "lquote"))
        emit_unicode(r, s, 0x2018);
    else if (!strcmp(w, "rquote"))
        emit_unicode(r, s, 0x2019);
    else if (!strcmp(w, "ldblquote"))
        emit_unicode(r, s, 0x201C);
    else if (!strcmp(w, "rdblquote"))
        emit_unicode(r, s, 0x201D);
}

/* A run's font number in the document's table made the font's number
 * here (by name), and its line height and ascent from that font. */
static void finish_runs(reader *r)
{
    gaddr name = tb_NewPtr(256, false, true), info = tb_NewPtr(8, false, true), num = tb_NewPtr(2, false, true);
    uint8_t sysname[256] = { 0 };
    if (name) { /* GetFNum answers 0, the system font's number, for a font not here */
        wr8(name, 0);
        tb_GetFontName(0, name);
        gget(sysname, name, 256);
    }
    gaddr port = qd_port();
    int16_t f0 = port ? GrafPort_txFont(port) : 0, z0 = port ? GrafPort_txSize(port) : 0;
    uint8_t face0 = port ? GrafPort_txFace(port) : 0;
    for (size_t i = 0; i < r->nruns; i++) {
        uint8_t *e = r->runs + i * RUN;
        int index = (int16_t)(e[8] << 8 | e[9]);
        int16_t font = 1; /* applFont, for a font not in the table or not here */
        for (int k = 0; k < r->nfonts && name; k++)
            if (r->fonts[k].number == index && r->fonts[k].name[0]) {
                uint8_t mac[64];
                size_t n = utf8_to_macroman(r->fonts[k].name, mac, sizeof mac);
                wr8(name, (uint8_t)n);
                gput(name + 1, mac, (uint32_t)n);
                wr16(num, 0);
                tb_GetFNum(name, num);
                if (rd16(num) || (n == sysname[0] && !memcmp(mac, sysname + 1, n)))
                    font = (int16_t)rd16(num);
                break;
            }
        put_be16(e + 8, (uint16_t)font);
        int16_t size = (int16_t)(e[12] << 8 | e[13]);
        int16_t height = (int16_t)(size + size / 4), ascent = (int16_t)(size - size / 5);
        if (port && info) {
            GrafPort_set_txFont(port, font);
            GrafPort_set_txSize(port, size);
            GrafPort_set_txFace(port, e[10]);
            tb_GetFontInfo(info);
            ascent = (int16_t)rd16(info);
            height = (int16_t)(ascent + (int16_t)rd16(info + 2) + (int16_t)rd16(info + 6));
        }
        put_be16(e + 4, (uint16_t)height);
        put_be16(e + 6, (uint16_t)ascent);
    }
    if (port) {
        GrafPort_set_txFont(port, f0);
        GrafPort_set_txSize(port, z0);
        GrafPort_set_txFace(port, face0);
    }
    if (name)
        tb_DisposePtr(name);
    if (info)
        tb_DisposePtr(info);
    if (num)
        tb_DisposePtr(num);
}

bool rtf_to_styled(const uint8_t *rtf, size_t len, uint8_t **text, size_t *text_len, uint8_t **styl, size_t *styl_len)
{
    if (len < 5 || memcmp(rtf, "{\\rtf", 5))
        return false;
    reader *r = bb_calloc(1, sizeof *r, BB_BYTES);
    if (!r)
        return false;
    rstate stack[MAX_DEPTH];
    int depth = 0;
    rstate s = { .half_points = 24, .uc = 1 };
    bool group_start = false;
    for (size_t i = 0; i < len;) {
        uint8_t c = rtf[i];
        if (c == '{') {
            if (depth < MAX_DEPTH)
                stack[depth++] = s;
            group_start = true;
            i++;
            continue;
        }
        if (c == '}') {
            if (depth)
                s = stack[--depth];
            group_start = false;
            i++;
            continue;
        }
        if (c == '\\' && i + 1 < len) {
            uint8_t d = rtf[i + 1];
            bool first = group_start;
            group_start = false;
            if ((d >= 'a' && d <= 'z') || (d >= 'A' && d <= 'Z')) {
                char word[32];
                size_t j = i + 1, n = 0;
                while (j < len && ((rtf[j] >= 'a' && rtf[j] <= 'z') || (rtf[j] >= 'A' && rtf[j] <= 'Z'))) {
                    if (n + 1 < sizeof word)
                        word[n++] = (char)rtf[j];
                    j++;
                }
                word[n] = 0;
                bool has = false, neg = false;
                long v = 0;
                if (j < len && rtf[j] == '-') {
                    neg = true;
                    j++;
                }
                while (j < len && rtf[j] >= '0' && rtf[j] <= '9') {
                    v = v * 10 + (rtf[j] - '0');
                    has = true;
                    j++;
                }
                if (neg)
                    v = -v;
                if (j < len && rtf[j] == ' ')
                    j++; /* the delimiter */
                i = j;
                if (s.skip)
                    continue;
                if (r->skip_chars > 0 && strcmp(word, "u")) {
                    r->skip_chars--; /* a control word stands for one fallback character */
                    continue;
                }
                control(r, &s, word, has, v, first);
                continue;
            }
            i += 2;
            if (d == '*') { /* an optional destination: left out */
                if (first)
                    s.skip = true;
                continue;
            }
            if (s.skip)
                continue;
            if (d == '\'' && i + 1 < len) {
                char hex[3] = { (char)rtf[i], (char)rtf[i + 1], 0 };
                i += 2;
                if (r->skip_chars > 0) {
                    r->skip_chars--;
                    continue;
                }
                uint8_t b = (uint8_t)strtol(hex, NULL, 16);
                if (s.dest == FONTS)
                    font_char(r, (char)b);
                else if (s.dest == BODY)
                    emit_byte(r, &s, b);
                continue;
            }
            if (s.dest != BODY)
                continue;
            if (d == '~')
                emit_unicode(r, &s, 0xA0);
            else if (d == '_')
                emit(r, &s, '-');
            else if (d == '\\' || d == '{' || d == '}')
                emit(r, &s, d);
            else if (d == '\n' || d == '\r')
                emit(r, &s, '\r'); /* \<newline> is \par */
            continue; /* \- and others: nothing */
        }
        i++;
        group_start = false;
        if (c == '\r' || c == '\n' || s.skip)
            continue;
        if (r->skip_chars > 0) {
            r->skip_chars--;
            continue;
        }
        if (s.dest == FONTS)
            font_char(r, (char)c);
        else if (s.dest == COLORS) {
            if (c == ';' && r->ncolors < MAX_COLORS) {
                r->colors[r->ncolors][0] = (uint16_t)(r->red * 257);
                r->colors[r->ncolors][1] = (uint16_t)(r->green * 257);
                r->colors[r->ncolors][2] = (uint16_t)(r->blue * 257);
                r->ncolors++;
                r->red = r->green = r->blue = 0;
            }
        } else {
            emit_byte(r, &s, c);
        }
    }
    bool ok = r->n > 0;
    if (ok) {
        finish_runs(r);
        size_t sn = 2 + r->nruns * RUN;
        uint8_t *st = bb_malloc(sn, BB_BYTES);
        if (st) {
            put_be16(st, (uint16_t)r->nruns);
            memcpy(st + 2, r->runs, r->nruns * RUN);
        }
        *styl = st;
        *styl_len = st ? sn : 0;
        *text = r->text;
        *text_len = r->n;
        r->text = NULL;
    }
    bb_free(r->text);
    bb_free(r->runs);
    bb_free(r);
    return ok;
}
