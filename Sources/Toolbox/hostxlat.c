/*
 * The host as a translation extension (the Translation Manager's, in
 * translation.c): a component of type 'xlat' in C, offering the
 * conversions Blue Box and the host can do themselves, so classic programs
 * open modern documents:
 *   RTF (and Word 97 to 2004, Word 2007 and OpenDocument text where the
 *   host reads them: hosttext.h), to styled text ('TEXT' with a 'styl'
 *   resource, as SimpleText keeps it);
 *   text (with its styles) to RTF;
 *   the host's image formats (JPEG, PNG, GIF, TIFF, BMP, JPEG 2000,
 *   Photoshop) to PICT, and PICT to those it writes.
 * The RTF reader is ours, so RTF works on every host.  The documents are
 * recognized by what they hold (DoIdentifyFile), whatever their type.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ppc.h"
#include "filemgr_internal.h"
#include "forks.h"
#include "hostvideo.h"
#include "machine.h"
#include "tb_internal.h"
#include "trap.h"

#define T(s) fourcc(s)

enum { noTypeErr = -102, badComponentSelector = (int32_t)0x80008002, couldNotParseSourceFileErr = -3026 };
enum { kSupportsFileTranslation = 1, taDstDocNeedsResourceFork = 1 };

bool hosttext_can_read(uint32_t format);
bool hosttext_to_rtf(const uint8_t *data, size_t len, uint32_t format, uint8_t **rtf, size_t *rtf_len);
char *drag_text_rtf(const uint8_t *text, size_t n, const uint8_t *styl, size_t sn, size_t *len);

/* ---- RTF to styled text ---- */

/* A run of text in one style. */
typedef struct {
    uint32_t start;
    int font, size;  /* index into the font table, points */
    uint8_t face;
    uint16_t rgb[3];
} rtf_run;

typedef struct {
    uint8_t *text;
    size_t n, cap;
    rtf_run *runs;
    int nruns, cap_runs;
    struct {
        int num;
        char name[64];
        char family; /* r(oman), s(wiss), m(odern), else 0 */
    } fonts[64];
    int nfonts;
    uint16_t colors[64][3];
    int ncolors;
    bool mac; /* \mac or \ansicpg10000: \'hh is MacRoman */
} rtf_doc;

typedef struct {
    int font, size2, color, uc;
    uint8_t face;
    int dest; /* 0 text, 1 skipped, 2 font table, 3 colour table */
} rtf_state;

/* Windows-1252's 0x80 to 0x9F, as Unicode. */
static const uint16_t cp1252[32] = {
    0x20AC, 0x81,   0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
    0x2039, 0x0152, 0x8D,   0x017D, 0x8F,   0x90,   0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
    0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x9D,   0x017E, 0x0178,
};

static void put_byte(rtf_doc *d, const rtf_state *s, uint8_t c)
{
    rtf_run want = { (uint32_t)d->n, s->font, (s->size2 > 0 ? s->size2 : 24) / 2, s->face, { 0, 0, 0 } };
    if (s->color > 0 && s->color < d->ncolors)
        memcpy(want.rgb, d->colors[s->color], sizeof want.rgb);
    rtf_run *last = d->nruns ? &d->runs[d->nruns - 1] : NULL;
    if (!last || last->font != want.font || last->size != want.size || last->face != want.face ||
        memcmp(last->rgb, want.rgb, sizeof want.rgb)) {
        if (d->nruns == d->cap_runs) {
            d->cap_runs = d->cap_runs ? d->cap_runs * 2 : 16;
            d->runs = bb_realloc(d->runs, (size_t)d->cap_runs * sizeof *d->runs, BB_BYTES);
        }
        d->runs[d->nruns++] = want;
    }
    if (d->n == d->cap) {
        d->cap = d->cap ? d->cap * 2 : 4096;
        d->text = bb_realloc(d->text, d->cap, BB_BYTES);
    }
    d->text[d->n++] = c;
}

/* A Unicode character in MacRoman ('?' when it has none). */
static uint8_t mac_of(uint32_t u)
{
    if (u < 0x80)
        return (uint8_t)u;
    char utf8[5] = { 0 };
    if (u < 0x800) {
        utf8[0] = (char)(0xC0 | u >> 6);
        utf8[1] = (char)(0x80 | (u & 0x3F));
    } else if (u < 0x10000) {
        utf8[0] = (char)(0xE0 | u >> 12);
        utf8[1] = (char)(0x80 | ((u >> 6) & 0x3F));
        utf8[2] = (char)(0x80 | (u & 0x3F));
    } else {
        return '?';
    }
    uint8_t out[4];
    return utf8_to_macroman(utf8, out, sizeof out) == 1 ? out[0] : '?';
}

static void put_char(rtf_doc *d, rtf_state *s, uint32_t u)
{
    if (s->dest == 2) {
        /* a font's name, to its ';' */
        if (d->nfonts && u != ';') {
            char *nm = d->fonts[d->nfonts - 1].name;
            size_t k = strlen(nm);
            if (k < sizeof d->fonts[0].name - 1 && (u >= 0x20 || k)) {
                nm[k] = (char)mac_of(u);
                nm[k + 1] = 0;
            }
        }
        return;
    }
    if (s->dest == 3) {
        if (u == ';' && d->ncolors < 64)
            d->ncolors++;
        return;
    }
    if (s->dest)
        return;
    put_byte(d, s, mac_of(u));
}

static bool word_is(const char *w, const char *x) { return !strcmp(w, x); }

/* RTF read: its text in MacRoman with CR line ends, and its runs. */
static bool rtf_read(const uint8_t *p, size_t n, rtf_doc *d)
{
    memset(d, 0, sizeof *d);
    if (n < 5 || memcmp(p, "{\\rtf", 5))
        return false;
    rtf_state stack[64], s = { 0, 24, 0, 1, 0, 0 };
    int depth = 0, skip = 0; /* characters after \u still to skip */
    memset(d->colors, 0, sizeof d->colors);
    for (size_t i = 0; i < n;) {
        uint8_t c = p[i];
        if (c == '{') {
            if (depth < 64)
                stack[depth] = s;
            depth++;
            i++;
            continue;
        }
        if (c == '}') {
            if (s.dest == 2 && d->nfonts) {
                /* a name's trailing spaces */
                char *nm = d->fonts[d->nfonts - 1].name;
                for (size_t k = strlen(nm); k && nm[k - 1] == ' '; k--)
                    nm[k - 1] = 0;
            }
            depth--;
            if (depth >= 0 && depth < 64)
                s = stack[depth];
            if (depth <= 0)
                break;
            i++;
            continue;
        }
        if (c == '\r' || c == '\n') {
            i++;
            continue;
        }
        if (c != '\\') {
            i++;
            if (skip > 0)
                skip--;
            else if (c >= 0x80 && d->mac && !s.dest)
                put_byte(d, &s, c);
            else
                put_char(d, &s, c >= 0x80 && c < 0xA0 ? cp1252[c - 0x80] : c);
            continue;
        }
        /* a control word or symbol */
        i++;
        if (i >= n)
            break;
        c = p[i];
        if (c == '\'') {
            unsigned v = 0;
            if (i + 2 < n)
                sscanf((const char *)p + i + 1, "%2x", &v);
            i += 3;
            if (skip > 0) {
                skip--;
                continue;
            }
            if (d->mac) {
                if (!s.dest)
                    put_byte(d, &s, (uint8_t)v);
                else
                    put_char(d, &s, v < 0x80 ? v : '?');
            } else {
                put_char(d, &s, v >= 0x80 && v < 0xA0 ? cp1252[v - 0x80] : v);
            }
            continue;
        }
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))) {
            i++;
            if (skip > 0 && c != '*') {
                skip--;
                continue;
            }
            switch (c) {
            case '\\': case '{': case '}': put_char(d, &s, c); break;
            case '~': put_char(d, &s, 0xA0); break;
            case '_': put_char(d, &s, '-'); break;
            case '*': s.dest = s.dest ? s.dest : 1; break; /* an optional destination: skipped */
            case '\r': case '\n': if (!s.dest) put_byte(d, &s, '\r'); break;
            default: break;
            }
            continue;
        }
        char word[32];
        int k = 0;
        while (i < n && ((p[i] >= 'a' && p[i] <= 'z') || (p[i] >= 'A' && p[i] <= 'Z'))) {
            if (k < 31)
                word[k++] = (char)p[i];
            i++;
        }
        word[k] = 0;
        bool has = false, neg = false;
        long arg = 0;
        if (i < n && p[i] == '-') {
            neg = true;
            i++;
        }
        while (i < n && p[i] >= '0' && p[i] <= '9') {
            arg = arg * 10 + (p[i] - '0');
            has = true;
            i++;
        }
        if (neg)
            arg = -arg;
        if (i < n && p[i] == ' ')
            i++;
        if (word_is(word, "u")) {
            put_char(d, &s, (uint32_t)(arg < 0 ? arg + 65536 : arg));
            skip = s.uc;
            continue;
        }
        if (skip > 0) {
            skip--;
            continue;
        }
        if (word_is(word, "fonttbl"))
            s.dest = 2;
        else if (word_is(word, "colortbl")) {
            s.dest = 3;
            d->ncolors = 0;
        } else if (word_is(word, "stylesheet") || word_is(word, "info") || word_is(word, "pict") ||
                   word_is(word, "object") || word_is(word, "header") || word_is(word, "footer") ||
                   word_is(word, "headerl") || word_is(word, "headerr") || word_is(word, "footerl") ||
                   word_is(word, "footerr") || word_is(word, "fldinst") || word_is(word, "footnote") ||
                   word_is(word, "listtable") || word_is(word, "listoverridetable") || word_is(word, "rsidtbl") ||
                   word_is(word, "generator") || word_is(word, "xmlnstbl") || word_is(word, "themedata") ||
                   word_is(word, "colorschememapping") || word_is(word, "latentstyles") ||
                   word_is(word, "datastore") || word_is(word, "expandedcolortbl"))
            s.dest = 1;
        else if (word_is(word, "mac") || (word_is(word, "ansicpg") && arg == 10000))
            d->mac = true;
        else if (word_is(word, "f")) {
            if (s.dest == 2) {
                if (d->nfonts < 64) {
                    d->fonts[d->nfonts].num = (int)arg;
                    d->fonts[d->nfonts].name[0] = 0;
                    d->fonts[d->nfonts].family = 0;
                    d->nfonts++;
                }
            } else {
                s.font = (int)arg;
            }
        } else if (s.dest == 2 && d->nfonts && (word_is(word, "froman") || word_is(word, "fswiss") ||
                                                 word_is(word, "fmodern") || word_is(word, "fscript")))
            d->fonts[d->nfonts - 1].family = word[1];
        else if (s.dest == 3 && (word_is(word, "red") || word_is(word, "green") || word_is(word, "blue")) &&
                 d->ncolors < 64)
            d->colors[d->ncolors][word[0] == 'r' ? 0 : word[0] == 'g' ? 1 : 2] = (uint16_t)(arg * 257);
        else if (word_is(word, "fs"))
            s.size2 = has ? (int)arg : 24;
        else if (word_is(word, "b"))
            s.face = (uint8_t)(has && !arg ? s.face & ~1 : s.face | 1);
        else if (word_is(word, "i"))
            s.face = (uint8_t)(has && !arg ? s.face & ~2 : s.face | 2);
        else if (word_is(word, "ul"))
            s.face = (uint8_t)(has && !arg ? s.face & ~4 : s.face | 4);
        else if (word_is(word, "ulnone"))
            s.face &= (uint8_t)~4;
        else if (word_is(word, "outl"))
            s.face = (uint8_t)(has && !arg ? s.face & ~8 : s.face | 8);
        else if (word_is(word, "shad"))
            s.face = (uint8_t)(has && !arg ? s.face & ~16 : s.face | 16);
        else if (word_is(word, "plain")) {
            s.face = 0;
            s.size2 = 24;
            s.color = 0;
        } else if (word_is(word, "cf"))
            s.color = (int)arg;
        else if (word_is(word, "uc"))
            s.uc = (int)arg;
        else if (word_is(word, "par") || word_is(word, "line") || word_is(word, "row") || word_is(word, "sect") ||
                 word_is(word, "page")) {
            if (!s.dest)
                put_byte(d, &s, '\r');
        } else if (word_is(word, "tab") || word_is(word, "cell"))
            put_char(d, &s, '\t');
        else if (word_is(word, "emdash"))
            put_char(d, &s, 0x2014);
        else if (word_is(word, "endash"))
            put_char(d, &s, 0x2013);
        else if (word_is(word, "lquote"))
            put_char(d, &s, 0x2018);
        else if (word_is(word, "rquote"))
            put_char(d, &s, 0x2019);
        else if (word_is(word, "ldblquote"))
            put_char(d, &s, 0x201C);
        else if (word_is(word, "rdblquote"))
            put_char(d, &s, 0x201D);
        else if (word_is(word, "bullet"))
            put_char(d, &s, 0x2022);
    }
    /* A last paragraph mark ends the document, not a line of its own. */
    if (d->n && d->text[d->n - 1] == '\r')
        d->n--;
    while (d->nruns && d->runs[d->nruns - 1].start >= d->n && d->nruns > 1)
        d->nruns--;
    return true;
}

static void rtf_free(rtf_doc *d)
{
    bb_free(d->text);
    bb_free(d->runs);
}

/* A font's family number: by name where Blue Box has it, else the like
 * of the host's font (its family in the table), else the application font. */
static int16_t font_number(const rtf_doc *d, int font)
{
    const char *name = "";
    char family = 0;
    for (int k = 0; k < d->nfonts; k++)
        if (d->fonts[k].num == font) {
            name = d->fonts[k].name;
            family = d->fonts[k].family;
        }
    if (name[0]) {
        gaddr p = tb_NewPtr(256, false, true), num = tb_NewPtr(2, false, true);
        int16_t fnum = -1;
        if (p && num) {
            size_t len = strlen(name) > 63 ? 63 : strlen(name);
            wr8(p, (uint8_t)len);
            gput(p + 1, name, (uint32_t)len);
            wr16(num, 0xFFFF);
            tb_GetFNum(p, num);
            fnum = (int16_t)rd16(num);
            /* 0 is the system font's number, and the answer for a name not
             * found: only Chicago (or the system font's own name) means it. */
            if (fnum == 0 && strcmp(name, "Chicago") && strcmp(name, "Charcoal"))
                fnum = -1;
        }
        if (p)
            tb_DisposePtr(p);
        if (num)
            tb_DisposePtr(num);
        if (fnum >= 0)
            return fnum;
        if (strstr(name, "Times") || strstr(name, "Georgia") || strstr(name, "Cambria") || strstr(name, "Garamond"))
            return 20;
        if (strstr(name, "Courier") || strstr(name, "Mono") || strstr(name, "Menlo") || strstr(name, "Consolas"))
            return 22;
        if (strstr(name, "Helvetica") || strstr(name, "Arial") || strstr(name, "Calibri") || strstr(name, "Verdana"))
            return 21;
        if (strstr(name, "Symbol"))
            return 23;
    }
    return family == 'r' ? 20 : family == 's' ? 21 : family == 'm' ? 22 : 1;
}

static void put16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void put32(uint8_t *p, uint32_t v)
{
    put16(p, v >> 16);
    put16(p + 2, v);
}

/* The runs as a 'styl' (a StScrpRec: a count, then each run's start,
 * height, ascent, font, face, size and colour); bb_malloc'd. */
static uint8_t *styl_of(const rtf_doc *d, size_t *len)
{
    int n = d->nruns > 1600 ? 1600 : d->nruns;
    uint8_t *s = bb_calloc(1, 2 + (size_t)n * 20, BB_BYTES);
    put16(s, (uint32_t)n);
    for (int i = 0; i < n; i++) {
        uint8_t *e = s + 2 + i * 20;
        const rtf_run *r = &d->runs[i];
        int sz = r->size > 0 && r->size < 128 ? r->size : 12;
        put32(e, i ? r->start : 0);
        put16(e + 4, (uint32_t)(sz + (sz + 3) / 4)); /* height: ascent, descent and leading */
        put16(e + 6, (uint32_t)(sz - sz / 5));       /* ascent */
        put16(e + 8, (uint32_t)(uint16_t)font_number(d, r->font));
        e[10] = r->face;
        put16(e + 12, (uint32_t)sz);
        for (int k = 0; k < 3; k++)
            put16(e + 14 + k * 2, r->rgb[k]);
    }
    *len = 2 + (size_t)n * 20;
    return s;
}

/* ---- The component ---- */

/* What a document holds, by its first bytes (and its type). */
static uint32_t identify(const char *path, uint32_t type)
{
    FILE *f = fopen(path, "rb");
    uint8_t b[64] = { 0 };
    size_t n = f ? fread(b, 1, sizeof b, f) : 0;
    uint32_t format = 0;
    if (n >= 5 && !memcmp(b, "{\\rtf", 5))
        format = T("RTF ");
    else if (n >= 4 && !memcmp(b, "PK\3\4", 4) && f) {
        /* a zip: Word's if it has a word/document.xml, OpenDocument
         * text's if its first entry, "mimetype", says so */
        if (n >= 30 + 8 + 39 && !memcmp(b + 30, "mimetype", 8)) {
            char mt[64] = { 0 };
            fseek(f, 38, SEEK_SET);
            if (fread(mt, 1, 39, f) == 39 && !strncmp(mt, "application/vnd.oasis.opendocument.text", 39))
                format = T("ODT ");
        }
        if (!format) {
            fseek(f, 0, SEEK_END);
            long size = ftell(f);
            if (size > 0 && size < 64 << 20) {
                uint8_t *all = bb_malloc((size_t)size, BB_BYTES);
                fseek(f, 0, SEEK_SET);
                if (fread(all, 1, (size_t)size, f) == (size_t)size && memmem(all, (size_t)size, "word/document.xml", 17))
                    format = T("WXBN");
                bb_free(all);
            }
        }
    } else if (n >= 8 && !memcmp(b, "\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1", 8))
        format = type == T("XLS8") || type == T("XLS5") || type == T("SLD8") ? 0 : T("W8BN");
    else if (n >= 3 && !memcmp(b, "\xFF\xD8\xFF", 3))
        format = T("JPEG");
    else if (n >= 8 && !memcmp(b, "\x89PNG\r\n\x1A\n", 8))
        format = T("PNGf");
    else if (n >= 4 && !memcmp(b, "GIF8", 4))
        format = T("GIFf");
    else if (n >= 4 && (!memcmp(b, "II*\0", 4) || !memcmp(b, "MM\0*", 4)))
        format = T("TIFF");
    else if (n >= 2 && !memcmp(b, "BM", 2) && type != T("TEXT"))
        format = T("BMPp");
    else if (n >= 12 && !memcmp(b + 4, "jP  ", 4))
        format = T("jp2 ");
    else if (n >= 4 && !memcmp(b, "8BPS", 4))
        format = T("8BPS");
    else if (type == T("PICT"))
        format = T("PICT");
    else if (type == T("TEXT") || type == T("ttro"))
        format = T("TEXT");
    if (f)
        fclose(f);
    return format;
}

static const uint32_t image_formats[] = { 0x4A504547 /* JPEG */, 0x504E4766 /* PNGf */, 0x47494666 /* GIFf */,
                                          0x54494646 /* TIFF */, 0x424D5070 /* BMPp */, 0x424D5066 /* BMPf */,
                                          0x6A703220 /* jp2  */, 0x38425053 /* 8BPS */ };
static const uint32_t image_out[] = { 0x504E4766 /* PNGf */, 0x4A504547 /* JPEG */, 0x54494646 /* TIFF */ };
static const uint32_t text_formats[] = { 0x52544620 /* RTF  */, 0x5738424E /* W8BN */, 0x5758424E /* WXBN */,
                                         0x4F445420 /* ODT  */ };

static bool format_readable(uint32_t f)
{
    if (f == T("RTF "))
        return true;
    for (size_t i = 0; i < sizeof text_formats / sizeof *text_formats; i++)
        if (text_formats[i] == f)
            return hosttext_can_read(f);
    for (size_t i = 0; i < sizeof image_formats / sizeof *image_formats; i++)
        if (image_formats[i] == f)
            return hostimage_can_decode(f);
    return f == T("TEXT") || f == T("PICT");
}

/* The FileTranslationList: the groups the host can do. */
static void put_spec(uint8_t **b, size_t *n, uint32_t format, uint32_t flags, uint32_t type, uint32_t creator)
{
    *b = bb_realloc(*b, *n + 20, BB_BYTES);
    put32(*b + *n, format);
    put32(*b + *n + 4, 0);
    put32(*b + *n + 8, flags);
    put32(*b + *n + 12, type);
    put32(*b + *n + 16, creator);
    *n += 20;
}

static void put_count(uint8_t **b, size_t *n, uint32_t count)
{
    *b = bb_realloc(*b, *n + 8, BB_BYTES);
    put32(*b + *n, count);
    put32(*b + *n + 4, 20);
    *n += 8;
}

static int32_t translation_list(gaddr h)
{
    size_t n = 8;
    uint8_t *b = bb_calloc(1, 8, BB_BYTES);
    uint32_t groups = 0;
    /* RTF, Word's and OpenDocument's text to styled text */
    uint32_t texts[8];
    int nt = 0;
    for (size_t i = 0; i < sizeof text_formats / sizeof *text_formats; i++)
        if (format_readable(text_formats[i]))
            texts[nt++] = text_formats[i];
    put_count(&b, &n, (uint32_t)nt + 1);
    for (int i = 0; i < nt; i++)
        put_spec(&b, &n, texts[i], 0, texts[i] == T("RTF ") ? T("RTF ") : texts[i], T("MSWD"));
    put_spec(&b, &n, T("RTF "), 0, T("TEXT"), T("MSWD")); /* Internet Config's .rtf */
    put_count(&b, &n, 1);
    put_spec(&b, &n, T("TEXT"), taDstDocNeedsResourceFork, T("TEXT"), T("ttxt"));
    groups++;
    /* text to RTF */
    put_count(&b, &n, 1);
    put_spec(&b, &n, T("TEXT"), 0, T("TEXT"), 0);
    put_count(&b, &n, 1);
    put_spec(&b, &n, T("RTF "), 0, T("RTF "), T("MSWD"));
    groups++;
    /* images to PICT */
    uint32_t ims[8];
    int ni = 0;
    for (size_t i = 0; i < sizeof image_formats / sizeof *image_formats; i++)
        if (hostimage_can_decode(image_formats[i]))
            ims[ni++] = image_formats[i];
    if (ni) {
        put_count(&b, &n, (uint32_t)ni);
        for (int i = 0; i < ni; i++)
            put_spec(&b, &n, ims[i], 0, ims[i], 0);
        put_count(&b, &n, 1);
        put_spec(&b, &n, T("PICT"), 0, T("PICT"), T("ttxt"));
        groups++;
    }
    /* PICT to the host's images */
    uint32_t outs[4];
    int no = 0;
    for (size_t i = 0; i < sizeof image_out / sizeof *image_out; i++)
        if (hostimage_can_encode(image_out[i]))
            outs[no++] = image_out[i];
    if (no) {
        put_count(&b, &n, 1);
        put_spec(&b, &n, T("PICT"), 0, T("PICT"), 0);
        put_count(&b, &n, (uint32_t)no);
        for (int i = 0; i < no; i++)
            put_spec(&b, &n, outs[i], 0, outs[i], T("ogle"));
        groups++;
    }
    put32(b, 0x00000001); /* modDate: the list never changes in a run */
    put32(b + 4, groups);
    tb_SetHandleSize(h, (int32_t)n);
    int32_t err = rd16(LM_MemErr) ? memFullErr : noErr;
    if (!err)
        gput(rd32(h), b, (uint32_t)n);
    bb_free(b);
    return err;
}

static bool spec_path(gaddr spec, char *out, size_t n)
{
    return fm_resolve((int16_t)rd16(spec + FSSpec_vRefNum_off), (int32_t)rd32(spec + FSSpec_parID_off),
                      spec + FSSpec_name_off, out, n) == noErr;
}

static void progress(int32_t refnum, int percent)
{
    gaddr c = tb_NewPtr(2, false, true);
    tb_UpdateTranslationProgress(refnum, (int16_t)percent, c);
    if (c)
        tb_DisposePtr(c);
}

/* A resource put in a file (its own 'styl' for styled text). */
static int16_t put_resource(gaddr spec, uint32_t type, int16_t id, const uint8_t *data, size_t len)
{
    int16_t before = tb_CurResFile();
    int16_t rn = tb_FSpOpenResFile(spec, 3 /* fsRdWrPerm */);
    if (rn <= 0)
        return (int16_t)rd16(LM_ResErr) ? (int16_t)rd16(LM_ResErr) : resFNotFound;
    gaddr h = tb_NewHandle((int32_t)len, false, false);
    int16_t err = memFullErr;
    if (h) {
        gput(rd32(h), data, (uint32_t)len);
        tb_UseResFile(rn);
        tb_AddResource(h, (int32_t)type, id, 0);
        err = (int16_t)rd16(LM_ResErr);
    }
    tb_CloseResFile(rn);
    if (before)
        tb_UseResFile(before);
    return err;
}

/* A file's resource, copied (bb_malloc'd), or NULL. */
static uint8_t *get_resource(gaddr spec, uint32_t type, int16_t id, size_t *len)
{
    int16_t before = tb_CurResFile();
    int16_t rn = tb_FSpOpenResFile(spec, 1);
    uint8_t *out = NULL;
    *len = 0;
    if (rn > 0) {
        tb_UseResFile(rn);
        gaddr h = tb_Get1Resource((int32_t)type, id);
        if (h && rd32(h)) {
            *len = (size_t)tb_GetHandleSize(h);
            out = bb_malloc(*len + 1, BB_BYTES);
            gget(out, rd32(h), (uint32_t)*len);
        }
        tb_CloseResFile(rn);
        if (before)
            tb_UseResFile(before);
    }
    set_res_err(noErr);
    return out;
}

static int32_t translate(int32_t refnum, gaddr src, uint32_t sfmt, gaddr dst, uint32_t dfmt)
{
    char spath[1024], dpath[1024];
    if (!spec_path(src, spath, sizeof spath) || !spec_path(dst, dpath, sizeof dpath))
        return fnfErr;
    uint8_t *data;
    size_t len;
    int16_t err = fm_read_data(spath, &data, &len);
    if (err)
        return err;
    progress(refnum, 10);
    int32_t r = couldNotParseSourceFileErr;
    uint8_t *out = NULL;
    size_t outlen = 0;
    if (dfmt == T("TEXT") && sfmt != T("TEXT")) {
        uint8_t *rtf = data;
        size_t rlen = len;
        if (sfmt != T("RTF ") && !hosttext_to_rtf(data, len, sfmt, &rtf, &rlen))
            rtf = NULL;
        rtf_doc d;
        if (rtf && rtf_read(rtf, rlen, &d)) {
            progress(refnum, 60);
            size_t sl;
            uint8_t *styl = styl_of(&d, &sl);
            r = fm_write_data(dpath, d.text ? d.text : (const uint8_t *)"", d.n);
            if (!r)
                r = put_resource(dst, T("styl"), 128, styl, sl);
            bb_free(styl);
            rtf_free(&d);
        }
        if (rtf && rtf != data)
            bb_host_free(rtf);
    } else if (dfmt == T("RTF ") && sfmt == T("TEXT")) {
        size_t sl;
        uint8_t *styl = get_resource(src, T("styl"), 128, &sl);
        char *rtf = drag_text_rtf(data, len, styl, styl ? sl : 0, &outlen);
        r = rtf ? fm_write_data(dpath, (const uint8_t *)rtf, outlen) : memFullErr;
        bb_free(rtf);
        bb_free(styl);
    } else if (dfmt == T("PICT")) {
        uint8_t *rgba;
        int w, h;
        if (hostimage_decode(data, len, &rgba, &w, &h)) {
            progress(refnum, 50);
            uint8_t *pict;
            size_t plen;
            if (machine_pict_from_rgba(rgba, w, h, &pict, &plen)) {
                out = bb_calloc(1, 512 + plen, BB_BYTES); /* a PICT file's 512 bytes before the picture */
                memcpy(out + 512, pict, plen);
                r = fm_write_data(dpath, out, 512 + plen);
                bb_host_free(pict);
            }
            bb_host_free(rgba);
        }
    } else if (sfmt == T("PICT")) {
        uint8_t *rgba = NULL;
        int w, h;
        bool ok = len > 512 && machine_picture_rgba(data + 512, len - 512, &rgba, &w, &h);
        if (!ok)
            ok = machine_picture_rgba(data, len, &rgba, &w, &h); /* one without the header */
        if (ok) {
            progress(refnum, 50);
            uint8_t *enc;
            size_t elen;
            if (hostimage_encode(dfmt, rgba, w, h, 0.9, 72, &enc, &elen)) {
                r = fm_write_data(dpath, enc, elen);
                bb_host_free(enc);
            }
            bb_free(rgba);
        }
    }
    bb_free(out);
    bb_free(data);
    progress(refnum, 100);
    return r;
}

/* The component's routine (ComponentParameters: the arguments after the
 * flags, size and selector, the last first). */
static int32_t hostxlat_fn(uint32_t ci, gaddr params, void *cookie)
{
    (void)ci, (void)cookie;
    int16_t what = (int16_t)rd16(params + 2);
    uint32_t size = rd8(params + 1);
    #define ARG(i, n) rd32(params + 4 + 4u * (uint32_t)((n) - 1 - (i)))
    switch (what) {
    case -1: /* kComponentOpenSelect */
    case -2: /* kComponentCloseSelect */
        return noErr;
    case -3: { /* kComponentCanDoSelect */
        int16_t sel = (int16_t)rd16(params + 4);
        return sel == -1 || sel == -2 || sel == -3 || sel == -4 || (sel >= 0 && sel <= 2);
    }
    case -4: /* kComponentVersionSelect */
        return 0x00010000;
    case 0: /* DoGetFileTranslationList(self, list) */
        return size >= 4 ? translation_list(ARG(0, 1)) : paramErr;
    case 1: { /* DoIdentifyFile(self, document, &format) */
        if (size < 8)
            return paramErr;
        gaddr doc = ARG(0, 2), out = ARG(1, 2);
        char path[1024];
        gaddr info = tb_NewPtr(16, false, true);
        uint32_t type = info && !tb_FSpGetFInfo(doc, info) ? rd32(info) : 0;
        if (info)
            tb_DisposePtr(info);
        uint32_t f = spec_path(doc, path, sizeof path) ? identify(path, type) : 0;
        if (!f || !format_readable(f))
            return noTypeErr;
        if (out)
            wr32(out, f);
        return noErr;
    }
    case 2: /* DoTranslateFile(self, refNum, src, srcType, srcHint, dst, dstType, dstHint) */
        if (size < 28)
            return paramErr;
        return translate((int32_t)ARG(0, 7), ARG(1, 7), ARG(2, 7), ARG(4, 7), ARG(5, 7));
    }
    #undef ARG
    return badComponentSelector;
}

/* Registered as a translator at a run's first use of the Translation
 * Manager. */
uint32_t hostxlat_register(void)
{
    return components_register_c(T("xlat"), 0, T("blbx"), kSupportsFileTranslation, "Host translators",
                                  "Converts documents the host knows (RTF, Word, OpenDocument, images)", hostxlat_fn,
                                  NULL);
}
