/*
 * Recorded QuickDraw pages as PostScript, for a LaserWriter (pap.c).
 *
 * The same pages the host turns into PDF (PrintRenderer.swift), written
 * as a PostScript Level 1 program as the LaserWriter driver did: shapes
 * are paths painted in the grey their pattern makes, text is set in the
 * printer's own fonts (the LaserWriter's substitutions for the classic
 * bitmap families) fitted to the width it had on screen, and pictures'
 * bitmaps are grey images.  Text is re-encoded in the Macintosh character
 * set, as LaserPrep did.
 */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "chooser.h"
#include "lw.h"

enum { CS_CMYK = 0x434D594B /* 'CMYK' */, CS_GRAY = 0x47524159 /* 'GRAY' */ };

typedef struct {
    char *b;
    size_t len, cap;
} buf;

static void put(buf *o, const char *fmt, ...)
{
    va_list ap;
    for (;;) {
        va_start(ap, fmt);
        int n = vsnprintf(o->b + o->len, o->cap - o->len, fmt, ap);
        va_end(ap);
        if (n >= 0 && o->len + (size_t)n < o->cap) {
            o->len += (size_t)n;
            return;
        }
        size_t want = o->cap * 2 + (size_t)(n > 0 ? n : 0) + 4096;
        char *g = bb_realloc(o->b, want, BB_BYTES);
        if (!g)
            return;
        o->b = g;
        o->cap = want;
    }
}

/* The Macintosh character set's glyphs from 128 up (Adobe's names). */
static const char *const mac_upper[128] = {
    "Adieresis", "Aring", "Ccedilla", "Eacute", "Ntilde", "Odieresis", "Udieresis", "aacute", "agrave", "acircumflex",
    "adieresis", "atilde", "aring", "ccedilla", "eacute", "egrave", "ecircumflex", "edieresis", "iacute", "igrave",
    "icircumflex", "idieresis", "ntilde", "oacute", "ograve", "ocircumflex", "odieresis", "otilde", "uacute", "ugrave",
    "ucircumflex", "udieresis", "dagger", "degree", "cent", "sterling", "section", "bullet", "paragraph",
    "germandbls", "registered", "copyright", "trademark", "acute", "dieresis", "notequal", "AE", "Oslash", "infinity",
    "plusminus", "lessequal", "greaterequal", "yen", "mu", "partialdiff", "summation", "product", "pi", "integral",
    "ordfeminine", "ordmasculine", "Omega", "ae", "oslash", "questiondown", "exclamdown", "logicalnot", "radical",
    "florin", "approxequal", "Delta", "guillemotleft", "guillemotright", "ellipsis", "space", "Agrave", "Atilde",
    "Otilde", "OE", "oe", "endash", "emdash", "quotedblleft", "quotedblright", "quoteleft", "quoteright", "divide",
    "lozenge", "ydieresis", "Ydieresis", "fraction", "currency", "guilsinglleft", "guilsinglright", "fi", "fl",
    "daggerdbl", "periodcentered", "quotesinglbase", "quotedblbase", "perthousand", "Acircumflex", "Ecircumflex",
    "Aacute", "Edieresis", "Egrave", "Iacute", "Icircumflex", "Idieresis", "Igrave", "Oacute", "Ocircumflex", "apple",
    "Ograve", "Uacute", "Ucircumflex", "Ugrave", "dotlessi", "circumflex", "tilde", "macron", "breve", "dotaccent",
    "ring", "cedilla", "hungarumlaut", "ogonek", "caron",
};

const char *print_ps_mac_glyph(int c) { return c >= 128 && c < 256 ? mac_upper[c - 128] : NULL; }

/* The printer's font for a classic family and style, as the LaserWriter
 * substituted Times for New York, Helvetica for Geneva and Courier for
 * Monaco. */
/* A font the job carries for the op's family and style, from its map. */
static bool carried(const machine_print_job *job, const machine_print_op *op, char *name, size_t size)
{
    char key[32];
    int n = snprintf(key, sizeof key, "%d %d ", op->font_id, op->face & 3);
    for (const char *s = job ? job->font_map : NULL; s && *s;) {
        const char *e = strchr(s, '\n');
        size_t len = e ? (size_t)(e - s) : strlen(s);
        if (len > (size_t)n && !strncmp(s, key, (size_t)n)) {
            snprintf(name, size, "%.*s", (int)(len - (size_t)n), s + n);
            return true;
        }
        s = e ? e + 1 : s + len;
    }
    return false;
}

const char *print_ps_font(const machine_print_op *op, bool *mac_encoded, int *kind)
{
    static char name[80];
    const char *fam = op->font_name;
    bool bold = op->face & 1, italic = op->face & 2;
    int id = op->font_id;
    const char *base = "Helvetica";
    /* the classic families the LaserWriter substitutes, then the printer's */
    *kind = id == 2 || id == 3 || id == 4 || id == 0 || strstr(fam, "New York") || strstr(fam, "Geneva") ||
                    strstr(fam, "Monaco") || strstr(fam, "Chicago")
              ? PS_FONT_CLASSIC
              : PS_FONT_PRINTER;
    if (id == 2 || id == 20 || strstr(fam, "Times") || strstr(fam, "New York"))
        base = "Times";
    else if (id == 4 || id == 22 || strstr(fam, "Courier") || strstr(fam, "Monaco"))
        base = "Courier";
    else if (id == 23 || !strcmp(fam, "Symbol"))
        base = "Symbol";
    else if (strstr(fam, "Palatino"))
        base = "Palatino";
    else if (strstr(fam, "Bookman"))
        base = "Bookman";
    else if (strstr(fam, "Avant Garde") || strstr(fam, "AvantGarde"))
        base = "AvantGarde";
    else if (strstr(fam, "Century"))
        base = "NewCenturySchlbk";
    else if (strstr(fam, "Zapf Chancery"))
        base = "ZapfChancery";
    else if (strstr(fam, "Zapf Dingbats") || strstr(fam, "Dingbats"))
        base = "ZapfDingbats";
    else if (strstr(fam, "Narrow"))
        base = "Helvetica-Narrow";
    else if (id == 0 || strstr(fam, "Chicago"))
        bold = true; /* Chicago: Helvetica Bold */
    else if (id != 3 && id != 21 && !strstr(fam, "Helvetica") && !strstr(fam, "Geneva"))
        *kind = PS_FONT_OTHER; /* none of the printer's: Helvetica stands in */
    *mac_encoded = strcmp(base, "Symbol") && strcmp(base, "ZapfDingbats");
    static const char *const roman[4] = { "-Roman", "-Bold", "-Italic", "-BoldItalic" };
    static const char *const sans[4] = { "", "-Bold", "-Oblique", "-BoldOblique" };
    static const char *const bookman[4] = { "-Light", "-Demi", "-LightItalic", "-DemiItalic" };
    static const char *const avant[4] = { "-Book", "-Demi", "-BookOblique", "-DemiOblique" };
    int s = (bold ? 1 : 0) | (italic ? 2 : 0);
    if (!strcmp(base, "Times") || !strcmp(base, "Palatino") || !strcmp(base, "NewCenturySchlbk"))
        snprintf(name, sizeof name, "%s%s", base, roman[s]);
    else if (!strcmp(base, "Bookman"))
        snprintf(name, sizeof name, "%s%s", base, bookman[s]);
    else if (!strcmp(base, "AvantGarde"))
        snprintf(name, sizeof name, "%s%s", base, avant[s]);
    else if (!strcmp(base, "ZapfChancery"))
        snprintf(name, sizeof name, "ZapfChancery-MediumItalic");
    else if (!strcmp(base, "Symbol") || !strcmp(base, "ZapfDingbats"))
        snprintf(name, sizeof name, "%s", base);
    else
        snprintf(name, sizeof name, "%s%s", base, sans[s]);
    return name;
}

static const char *ps_font(const machine_print_job *job, const machine_print_op *op, bool *mac_encoded)
{
    static char name[80];
    if (carried(job, op, name, sizeof name)) {
        *mac_encoded = false; /* (its encoding is the Mac's already) */
        return name;
    }
    int kind;
    return print_ps_font(op, mac_encoded, &kind);
}

/* The colour an operation lays on the paper: in its device space, or
 * RGB (in the job's CIE-based space for PostScript Color Matching); grey
 * for a printer without colour. */
static void set_color(buf *o, const machine_print_job *job, const machine_print_color *c)
{
    double v[4];
    machine_print_over_paper(c, v);
    bool cmyk = c->space == CS_CMYK, gray = c->space == CS_GRAY;
    if (gray || !job->color_ps) {
        double g = gray ? v[0]
                 : cmyk ? 1 - fmin(1, 0.3 * v[0] + 0.59 * v[1] + 0.11 * v[2] + v[3])
                        : 0.299 * v[0] + 0.587 * v[1] + 0.114 * v[2];
        put(o, "%.3f setgray ", g);
    } else if (cmyk) {
        put(o, "%.3f %.3f %.3f %.3f setcmykcolor ", v[0], v[1], v[2], v[3]);
    } else if (job->ps_color_space && job->ps_level >= 2) {
        put(o, "bbCS setcolorspace %.3f %.3f %.3f setcolor ", v[0], v[1], v[2]);
    } else {
        put(o, "%.3f %.3f %.3f setrgbcolor ", v[0], v[1], v[2]);
    }
}

static void rect_path(buf *o, mprect r)
{
    put(o, "%d %d %d %d R ", r.left, r.top, r.right - r.left, r.bottom - r.top);
}

static void oval_path(buf *o, double l, double t, double r, double b)
{
    if (r <= l || b <= t)
        return;
    put(o, "%.2f %.2f %.2f %.2f O ", (l + r) / 2, (t + b) / 2, (r - l) / 2, (b - t) / 2);
}

static void rrect_path(buf *o, double l, double t, double r, double b, double ow, double oh)
{
    if (r <= l || b <= t)
        return;
    double rx = fmin(fmax(ow / 2, 0), (r - l) / 2), ry = fmin(fmax(oh / 2, 0), (b - t) / 2);
    if (rx <= 0 || ry <= 0) {
        put(o, "%.2f %.2f %.2f %.2f R ", l, t, r - l, b - t);
        return;
    }
    put(o, "%.2f %.2f %.2f %.2f %.2f %.2f RR ", l, t, r, b, rx, ry);
}

/* An arc's points: QuickDraw's angles start at 12 o'clock, clockwise. */
static void arc_points(buf *o, double l, double t, double r, double b, double start, double angle, bool first)
{
    int steps = (int)fmax(2, fabs(angle) / 2);
    for (int i = 0; i <= steps; i++) {
        double a = (start + angle * i / steps) * M_PI / 180;
        double x = (l + r) / 2 + (r - l) / 2 * sin(a), y = (t + b) / 2 - (b - t) / 2 * cos(a);
        put(o, "%.2f %.2f %s ", x, y, first && i == 0 ? "moveto" : "lineto");
    }
}

/* A line's pen sweep: the hull of the pen at its two ends. */
static void line_path(buf *o, const machine_print_op *op)
{
    double w = op->pen_w, h = op->pen_h;
    double p[8][2] = { { op->h0, op->v0 }, { op->h0 + w, op->v0 }, { op->h0, op->v0 + h }, { op->h0 + w, op->v0 + h },
                       { op->h1, op->v1 }, { op->h1 + w, op->v1 }, { op->h1, op->v1 + h }, { op->h1 + w, op->v1 + h } };
    /* monotone chain */
    for (int i = 1; i < 8; i++)
        for (int k = i; k > 0 && (p[k][0] < p[k - 1][0] || (p[k][0] == p[k - 1][0] && p[k][1] < p[k - 1][1])); k--) {
            double t0 = p[k][0], t1 = p[k][1];
            p[k][0] = p[k - 1][0], p[k][1] = p[k - 1][1];
            p[k - 1][0] = t0, p[k - 1][1] = t1;
        }
    double hull[16][2];
    int n = 0;
#define CROSS(a, b, c) (((b)[0] - (a)[0]) * ((c)[1] - (a)[1]) - ((b)[1] - (a)[1]) * ((c)[0] - (a)[0]))
    for (int i = 0; i < 8; i++) {
        while (n >= 2 && CROSS(hull[n - 2], hull[n - 1], p[i]) <= 0)
            n--;
        hull[n][0] = p[i][0], hull[n][1] = p[i][1], n++;
    }
    for (int i = 6, lo = n + 1; i >= 0; i--) {
        while (n >= lo && CROSS(hull[n - 2], hull[n - 1], p[i]) <= 0)
            n--;
        hull[n][0] = p[i][0], hull[n][1] = p[i][1], n++;
    }
#undef CROSS
    n--;
    for (int i = 0; i < n; i++)
        put(o, "%.2f %.2f %s ", hull[i][0], hull[i][1], i ? "lineto" : "moveto");
    put(o, "closepath ");
}

static void ps_string(buf *o, const uint8_t *s, int n)
{
    put(o, "(");
    for (int i = 0; i < n; i++) {
        uint8_t c = s[i];
        if (c == '(' || c == ')' || c == '\\')
            put(o, "\\%c", c);
        else if (c < 32 || c >= 127)
            put(o, "\\%03o", c == 13 ? 32 : c);
        else
            put(o, "%c", c);
    }
    put(o, ")");
}

static void text(buf *o, const machine_print_job *job, const machine_print_op *op)
{
    if (op->len <= 0 || !op->text)
        return;
    machine_print_color ink;
    machine_print_ink(op, &ink);
    bool mac;
    const char *font = ps_font(job, op, &mac);
    put(o, "gsave ");
    set_color(o, job, &ink);
    if (op->angle != 0 || op->flip_h || op->flip_v)
        put(o, "%.2f %.2f translate %.3f rotate %d %d scale %.2f %.2f translate ", op->rot_h, op->rot_v, op->angle,
            op->flip_h ? -1 : 1, op->flip_v ? -1 : 1, -op->rot_h, -op->rot_v);
    put(o, "/%s%s %d F %d %d translate ", font, mac ? "-Mac" : "", op->size > 0 ? op->size : 12, op->h0, op->v0);
    ps_string(o, op->text, op->len);
    put(o, " %d T", op->width);
    if (op->face & 4) /* underline, as QuickDraw draws it */
        put(o, " grestore gsave newpath %d %d %d 1 R fill", op->h0, op->v0 + 1, op->width);
    put(o, " grestore\n");
}

/* An image's samples: hex (readhexstring), or binary (Save as File's
 * Binary data format: readstring, the bytes counted for %%BeginBinary). */
static void samples(buf *o, const machine_print_job *job, const uint8_t *row, int n)
{
    if (job->ps_binary) {
        for (int i = 0; i < n; i++)
            put(o, "%c", row[i]);
        return;
    }
    for (int i = 0; i < n; i++) {
        put(o, "%02x", row[i]);
        if ((i & 63) == 63)
            put(o, "\n");
    }
    put(o, "\n");
}

static void image(buf *o, const machine_print_job *job, const machine_print_op *op)
{
    int w = op->image_w, h = op->image_h;
    if (w <= 0 || h <= 0 || !op->image)
        return;
    /* the samples: matched to the printer profile (its device's), or as
     * drawn; colour for a colour printer, else grey */
    int dev = op->image_dev ? (op->dev_space == CS_CMYK ? 4 : op->dev_space == CS_GRAY ? 1 : 3) : 0;
    int nc = !job->color_ps || dev == 1 ? 1 : dev == 4 ? 4 : 3;
    bool cie = nc == 3 && !dev && job->ps_color_space && job->ps_level >= 2;
    const char *read = job->ps_binary ? "readstring" : "readhexstring";
    put(o, "gsave %d %d translate %d %d scale /pix %d string def\n", op->r.left, op->r.top, op->r.right - op->r.left,
        op->r.bottom - op->r.top, w * nc);
    char op_line[400];
    if (cie)
        snprintf(op_line, sizeof op_line,
                 "bbCS setcolorspace << /ImageType 1 /Width %d /Height %d /BitsPerComponent 8 /Decode [0 1 0 1 0 1] "
                 "/ImageMatrix [%d 0 0 %d 0 0] /DataSource {currentfile pix %s pop} >> image\n",
                 w, h, w, h, read);
    else if (nc == 1)
        snprintf(op_line, sizeof op_line, "%d %d 8 [%d 0 0 %d 0 0] {currentfile pix %s pop} image\n", w, h, w, h, read);
    else
        snprintf(op_line, sizeof op_line, "%d %d 8 [%d 0 0 %d 0 0] {currentfile pix %s pop} false %d colorimage\n", w, h,
                 w, h, read, nc);
    if (job->ps_binary) /* (the operator and its bytes) */
        put(o, "%%%%BeginBinary: %ld\n", (long)strlen(op_line) + (long)w * h * nc);
    put(o, "%s", op_line);
    uint8_t *row = bb_malloc((size_t)w * (size_t)nc, BB_BYTES);
    for (int y = 0; row && y < h; y++) {
        for (int x = 0; x < w; x++) {
            size_t i = (size_t)y * (size_t)w + (size_t)x;
            const uint8_t *p = op->image + i * 4;
            int a = p[3];
            double v[4];
            if (dev) { /* device values over the paper by the pixel's coverage */
                for (int k = 0; k < dev; k++) {
                    double d = op->image_dev[i * (size_t)dev + (size_t)k] / 255.0, paper = dev == 4 ? 0 : 1;
                    v[k] = d * a / 255.0 + paper * (1 - a / 255.0);
                }
            } else { /* premultiplied, over white paper */
                for (int k = 0; k < 3; k++)
                    v[k] = (p[k] + 255 - a) / 255.0;
            }
            uint8_t *out = row + (size_t)x * (size_t)nc;
            if (nc == 1) {
                double g = dev == 1 ? v[0] : dev == 4 ? 1 - fmin(1, 0.3 * v[0] + 0.59 * v[1] + 0.11 * v[2] + v[3])
                                                        : (v[0] * 77 + v[1] * 151 + v[2] * 28) / 256;
                out[0] = (uint8_t)lround(fmin(1, fmax(0, g)) * 255);
            } else {
                for (int k = 0; k < nc; k++)
                    out[k] = (uint8_t)lround(fmin(1, fmax(0, v[k])) * 255);
            }
        }
        samples(o, job, row, w * nc);
    }
    bb_free(row);
    if (job->ps_binary)
        put(o, "\n%%%%EndBinary\n");
    put(o, "grestore\n");
}

static void shape(buf *o, const machine_print_job *job, const machine_print_op *op)
{
    machine_print_color c;
    if (!machine_print_paint(op, &c))
        return; /* inverting: paper can't */
    bool frame = op->verb == MACHINE_VERB_FRAME;
    double pw = op->pen_w, ph = op->pen_h;
    mprect r = op->r;
    put(o, "newpath ");
    switch (op->kind) {
    case MACHINE_PRINT_RECT:
        rect_path(o, r);
        if (frame)
            put(o, "%.2f %.2f %.2f %.2f R ", r.left + pw, r.top + ph, r.right - r.left - 2 * pw, r.bottom - r.top - 2 * ph);
        break;
    case MACHINE_PRINT_OVAL:
        oval_path(o, r.left, r.top, r.right, r.bottom);
        if (frame)
            oval_path(o, r.left + pw, r.top + ph, r.right - pw, r.bottom - ph);
        break;
    case MACHINE_PRINT_RRECT:
        rrect_path(o, r.left, r.top, r.right, r.bottom, op->a, op->b);
        if (frame)
            rrect_path(o, r.left + pw, r.top + ph, r.right - pw, r.bottom - ph, op->a - 2 * pw, op->b - 2 * ph);
        break;
    case MACHINE_PRINT_ARC:
        if (frame) {
            arc_points(o, r.left, r.top, r.right, r.bottom, op->a, op->b, true);
            arc_points(o, r.left + pw, r.top + ph, r.right - pw, r.bottom - ph, op->a + op->b, -op->b, false);
        } else {
            put(o, "%.2f %.2f moveto ", (r.left + r.right) / 2.0, (r.top + r.bottom) / 2.0);
            arc_points(o, r.left, r.top, r.right, r.bottom, op->a, op->b, false);
        }
        put(o, "closepath ");
        frame = false;
        break;
    case MACHINE_PRINT_REGION:
        for (int i = 0; i < op->nrects; i++)
            rect_path(o, op->rects[i]);
        frame = false;
        break;
    case MACHINE_PRINT_LINE:
        if (op->pen_w <= 0 || op->pen_h <= 0)
            return;
        line_path(o, op);
        frame = false;
        break;
    default: return;
    }
    set_color(o, job, &c);
    put(o, "%s\n", frame ? "eofill" : "fill");
}

static void collect_fonts(const machine_print_job *job, char (*fonts)[80], int *n, int max)
{
    for (int p = 0; p < job->npages; p++)
        for (int i = 0; i < job->pages[p].nops; i++) {
            const machine_print_op *op = &job->pages[p].ops[i];
            if (op->kind != MACHINE_PRINT_TEXT)
                continue;
            bool mac;
            const char *f = ps_font(job, op, &mac);
            if (!mac)
                continue;
            bool seen = false;
            for (int k = 0; k < *n && !seen; k++)
                seen = !strcmp(fonts[k], f);
            if (!seen && *n < max)
                snprintf(fonts[(*n)++], 80, "%s", f);
        }
}

size_t print_postscript(const machine_print_job *job, char **out)
{
    buf o = { bb_malloc(65536, BB_BYTES), 0, 65536 };
    if (!o.b)
        return 0;
    /* (below 72: a LaserWriter's Page Setup scaled the page up) */
    double sx = job->hres > 0 ? 72.0 / job->hres : 1, sy = job->vres > 0 ? 72.0 / job->vres : 1;
    double pw = (job->paper.right - job->paper.left) * sx, ph = (job->paper.bottom - job->paper.top) * sy;
    put(&o, "%%!PS-Adobe-3.0\n%%%%Creator: Blue Box\n%%%%Title: ");
    for (const char *t = job->title; *t; t++)
        put(&o, "%c", *t >= 32 && *t < 127 ? *t : '?');
    put(&o, "\n%%%%Pages: %d\n%%%%BoundingBox: 0 0 %d %d\n%%%%LanguageLevel: %d\n", job->npages, (int)ceil(pw),
        (int)ceil(ph), job->ps_level >= 2 ? 2 : 1);
    if (job->ps_binary)
        put(&o, "%%%%DocumentData: Binary\n");
    put(&o, "%%%%EndComments\n");
    if (job->prolog)
        put(&o, "%s", job->prolog);
    put(&o, "%%%%BeginProlog\n/bd {bind def} bind def\n"
            "/R {4 2 roll moveto 1 index 0 rlineto 0 exch rlineto neg 0 rlineto closepath} bd\n"
            "/O {matrix currentmatrix 5 1 roll 4 2 roll translate scale 0 0 1 0 360 arc closepath setmatrix} bd\n"
            "/RR {/ry exch def /rx exch def /b exch def /r exch def /t exch def /l exch def\n"
            " l rx add t moveto r t r b rx ry add 2 div arcto 4 {pop} repeat\n"
            " r b l b rx ry add 2 div arcto 4 {pop} repeat l b l t rx ry add 2 div arcto 4 {pop} repeat\n"
            " l t r t rx ry add 2 div arcto 4 {pop} repeat closepath} bd\n"
            "/F {exch findfont exch scalefont setfont} bd\n"
            "/T {dup 0 le {pop 1} {1 index stringwidth pop dup 0 gt {div} {pop pop 1} ifelse} ifelse -1 scale 0 0 moveto show} bd\n"
            "/MacEncoding StandardEncoding 256 array copy def\n"
            "MacEncoding 39 /quotesingle put MacEncoding 96 /grave put\nMacEncoding 128 [");
    for (int i = 0; i < 128; i++)
        put(&o, "%s/%s", i % 8 ? " " : "\n", mac_upper[i]);
    put(&o, "] putinterval\n"
            "/RF {findfont dup length dict begin {1 index /FID ne {def} {pop pop} ifelse} forall\n"
            " /Encoding MacEncoding def currentdict end definefont pop} bd\n%%%%EndProlog\n%%%%BeginSetup\n");
    /* The PPD's code for the job's choices (paper, tray, resolution and
     * the rest), else the paper's size. */
    if (job->features && strstr(job->features, "*PageSize "))
        put(&o, "%s", job->features);
    else {
        put(&o, "/setpagedevice where {pop << /PageSize [%.2f %.2f] >> setpagedevice} if\n", pw, ph);
        if (job->features)
            put(&o, "%s", job->features);
    }
    if (job->copies > 1)
        put(&o, "/#copies %d def\n", job->copies);
    if (job->ps_color_space && job->ps_level >= 2) /* PostScript Color Matching: the colours' own space */
        put(&o, "/bbCS %s def\n", job->ps_color_space);
    if (job->font_setup && !job->fonts_per_page)
        put(&o, "%s", job->font_setup);
    char fonts[32][80];
    int nf = 0;
    collect_fonts(job, fonts, &nf, 32);
    for (int i = 0; i < nf; i++)
        put(&o, "/%s-Mac /%s RF\n", fonts[i], fonts[i]);
    put(&o, "%%%%EndSetup\n");
    for (int p = 0; p < job->npages; p++) {
        const machine_print_page *page = &job->pages[p];
        put(&o, "%%%%Page: %d %d\n", p + 1, p + 1);
        if (page->setup) /* this page's own paper source */
            put(&o, "%%%%BeginPageSetup\n%s%%%%EndPageSetup\n", page->setup);
        put(&o, "save\n");
        if (job->font_setup && job->fonts_per_page)
            put(&o, "%s", job->font_setup);
        /* Page Setup's PostScript Options: mirrored, upside down, inverted, 96% */
        if (job->flip_h)
            put(&o, "%.2f 0 translate -1 1 scale\n", pw);
        if (job->flip_v)
            put(&o, "0 %.2f translate 1 -1 scale\n", ph);
        if (job->invert)
            put(&o, "{1 exch sub} settransfer /setcolortransfer where {pop {1 exch sub} dup dup dup setcolortransfer} if\n"
                    "gsave 1 setgray clippath fill grestore\n");
        if (job->precision)
            put(&o, "0 %.2f translate 0.96 0.96 scale 0 %.2f translate\n", ph, -ph);
        put(&o, "0 %.2f translate %.5f %.5f scale %d %d translate\n", ph, sx, -sy, -job->paper.left, -job->paper.top);
        for (int i = 0; i < page->nops; i++) {
            const machine_print_op *op = &page->ops[i];
            if (op->nclip <= 0)
                continue; /* clipped away */
            put(&o, "gsave newpath ");
            for (int k = 0; k < op->nclip; k++)
                rect_path(&o, op->clip[k]);
            put(&o, "clip newpath\n");
            if (op->kind == MACHINE_PRINT_TEXT)
                text(&o, job, op);
            else if (op->kind == MACHINE_PRINT_IMAGE)
                image(&o, job, op);
            else
                shape(&o, job, op);
            put(&o, "grestore\n");
        }
        put(&o, "restore\nshowpage\n");
    }
    put(&o, "%%%%Trailer\n%%%%EOF\n");
    *out = o.b;
    return o.len;
}

char *machine_postscript(const machine_print_job *job, size_t *len)
{
    char *ps = NULL;
    *len = print_postscript(job, &ps);
    return ps;
}
