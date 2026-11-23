/*
 * PostScript Printer Description files, as LaserWriter 8 read them from
 * the Printer Descriptions folder: the printer's names (*NickName, the
 * *Product its PostScript reports, used to find its PPD by asking it),
 * its paper sizes (*PageSize with *PaperDimension and *ImageableArea),
 * resolutions, the user interface groups (*OpenUI ... *CloseUI, with
 * those in *OpenGroup: InstallableOptions being the printer's installed
 * options that Setup's Configure sets), their defaults and order, the
 * *UIConstraints between choices, and each choice's PostScript, which
 * goes into the job.
 *
 * A PPD is lines of "*Keyword Option/Translation: Value", the value a
 * quoted string (which may run over lines, a *End after it), a symbol or
 * the rest of the line; "*%" starts a comment.  Mac PPDs end lines with
 * returns, others with line feeds; both are taken.  Translations may have
 * hexadecimal bytes in <>.  Only what is needed is kept, in fixed arrays;
 * a choice's PostScript is read from the file again when it is wanted.
 *
 * The generic PPD is LaserWriter 8's "Generic", for a printer without
 * its own: written here, not one of Apple's.
 */
#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "forks.h"
#include "machine.h"
#include "ppd.h"
#include "tb_internal.h"

static const char generic_text[] =
    "*PPD-Adobe: \"4.3\"\n"
    "*% Blue Box's generic PostScript printer, for one without a PPD of its own.\n"
    "*FormatVersion: \"4.3\"\n"
    "*FileVersion: \"1.0\"\n"
    "*LanguageVersion: English\n"
    "*LanguageEncoding: MacStandard\n"
    "*PCFileName: \"GENERIC.PPD\"\n"
    "*Manufacturer: \"Generic\"\n"
    "*ModelName: \"Generic\"\n"
    "*ShortNickName: \"Generic\"\n"
    "*NickName: \"Generic\"\n"
    "*PSVersion: \"(2010.0) 0\"\n"
    "*LanguageLevel: \"1\"\n"
    "*ColorDevice: False\n"
    "*DefaultColorSpace: Gray\n"
    "*FreeVM: \"500000\"\n"
    "*Throughput: \"4\"\n"
    "*DefaultResolution: 300dpi\n"
    "*OpenUI *PageSize/Paper: PickOne\n"
    "*OrderDependency: 30 AnySetup *PageSize\n"
    "*DefaultPageSize: Letter\n"
    "*PageSize Letter/US Letter: \"/setpagedevice where {pop 1 dict dup /PageSize [612 792] put setpagedevice} if\"\n"
    "*PageSize Legal/US Legal: \"/setpagedevice where {pop 1 dict dup /PageSize [612 1008] put setpagedevice} if\"\n"
    "*PageSize A4/A4 Letter: \"/setpagedevice where {pop 1 dict dup /PageSize [595 842] put setpagedevice} if\"\n"
    "*PageSize B5/B5 Letter: \"/setpagedevice where {pop 1 dict dup /PageSize [516 729] put setpagedevice} if\"\n"
    "*PageSize Executive: \"/setpagedevice where {pop 1 dict dup /PageSize [522 756] put setpagedevice} if\"\n"
    "*PageSize Tabloid: \"/setpagedevice where {pop 1 dict dup /PageSize [792 1224] put setpagedevice} if\"\n"
    "*PageSize A3: \"/setpagedevice where {pop 1 dict dup /PageSize [842 1191] put setpagedevice} if\"\n"
    "*PageSize Env10/#10 Envelope: \"/setpagedevice where {pop 1 dict dup /PageSize [297 684] put setpagedevice} if\"\n"
    "*PageSize EnvDL/DL Envelope: \"/setpagedevice where {pop 1 dict dup /PageSize [312 624] put setpagedevice} if\"\n"
    "*CloseUI: *PageSize\n"
    "*DefaultImageableArea: Letter\n"
    "*ImageableArea Letter: \"18 18 594 774\"\n"
    "*ImageableArea Legal: \"18 18 594 990\"\n"
    "*ImageableArea A4: \"18 18 577 824\"\n"
    "*ImageableArea B5: \"18 18 498 711\"\n"
    "*ImageableArea Executive: \"18 18 504 738\"\n"
    "*ImageableArea Tabloid: \"18 18 774 1206\"\n"
    "*ImageableArea A3: \"18 18 824 1173\"\n"
    "*ImageableArea Env10: \"18 18 279 666\"\n"
    "*ImageableArea EnvDL: \"18 18 294 606\"\n"
    "*DefaultPaperDimension: Letter\n"
    "*PaperDimension Letter: \"612 792\"\n"
    "*PaperDimension Legal: \"612 1008\"\n"
    "*PaperDimension A4: \"595 842\"\n"
    "*PaperDimension B5: \"516 729\"\n"
    "*PaperDimension Executive: \"522 756\"\n"
    "*PaperDimension Tabloid: \"792 1224\"\n"
    "*PaperDimension A3: \"842 1191\"\n"
    "*PaperDimension Env10: \"297 684\"\n"
    "*PaperDimension EnvDL: \"312 624\"\n"
    "*DefaultFont: Courier\n"
    "*Font Courier: Standard \"(001.000)\" Standard ROM\n"
    "*Font Courier-Bold: Standard \"(001.000)\" Standard ROM\n"
    "*Font Courier-Oblique: Standard \"(001.000)\" Standard ROM\n"
    "*Font Courier-BoldOblique: Standard \"(001.000)\" Standard ROM\n"
    "*Font Helvetica: Standard \"(001.000)\" Standard ROM\n"
    "*Font Helvetica-Bold: Standard \"(001.000)\" Standard ROM\n"
    "*Font Helvetica-Oblique: Standard \"(001.000)\" Standard ROM\n"
    "*Font Helvetica-BoldOblique: Standard \"(001.000)\" Standard ROM\n"
    "*Font Symbol: Special \"(001.000)\" Special ROM\n"
    "*Font Times-Roman: Standard \"(001.000)\" Standard ROM\n"
    "*Font Times-Bold: Standard \"(001.000)\" Standard ROM\n"
    "*Font Times-Italic: Standard \"(001.000)\" Standard ROM\n"
    "*Font Times-BoldItalic: Standard \"(001.000)\" Standard ROM\n";

/* ---- The scanner ---- */

typedef struct {
    const char *key; size_t klen;   /* without '*' */
    const char *opt; size_t olen;
    const char *tr; size_t tlen;
    const char *val; size_t vlen;   /* a quoted value without its quotes */
    bool quoted;
} ppd_line;

typedef bool (*line_fn)(const ppd_line *l, void *ctx); /* false: stop */

static bool eol(char c) { return c == '\r' || c == '\n'; }

static const char *next_line(const char *p, const char *end)
{
    while (p < end && !eol(*p))
        p++;
    while (p < end && eol(*p))
        p++;
    return p;
}

static void scan(const char *text, size_t len, line_fn fn, void *ctx)
{
    const char *p = text, *end = text + len;
    while (p < end) {
        if (*p != '*' || (p + 1 < end && (p[1] == '%' || p[1] == '\n' || p[1] == '\r'))) {
            p = next_line(p, end);
            continue;
        }
        ppd_line l;
        memset(&l, 0, sizeof l);
        const char *q = p + 1;
        l.key = q;
        while (q < end && !eol(*q) && *q != ':' && *q != ' ' && *q != '\t')
            q++;
        l.klen = (size_t)(q - l.key);
        while (q < end && (*q == ' ' || *q == '\t'))
            q++;
        if (q < end && *q != ':' && !eol(*q)) { /* the option, and its translation */
            l.opt = q;
            while (q < end && !eol(*q) && *q != ':' && *q != '/')
                q++;
            l.olen = (size_t)(q - l.opt);
            while (l.olen && (l.opt[l.olen - 1] == ' ' || l.opt[l.olen - 1] == '\t'))
                l.olen--;
            if (q < end && *q == '/') {
                l.tr = ++q;
                while (q < end && !eol(*q) && *q != ':')
                    q++;
                l.tlen = (size_t)(q - l.tr);
            }
        }
        if (q >= end || *q != ':') { /* "*End", or a line without a value */
            if (l.klen && !(l.klen == 3 && !memcmp(l.key, "End", 3)))
                l.val = "", fn(&l, ctx);
            p = next_line(q, end);
            continue;
        }
        q++;
        while (q < end && (*q == ' ' || *q == '\t'))
            q++;
        if (q < end && *q == '"') {
            l.quoted = true;
            l.val = ++q;
            while (q < end && *q != '"')
                q++;
            l.vlen = (size_t)(q - l.val);
            if (q < end)
                q++;
        } else {
            l.val = q;
            while (q < end && !eol(*q))
                q++;
            l.vlen = (size_t)(q - l.val);
            while (l.vlen && (l.val[l.vlen - 1] == ' ' || l.val[l.vlen - 1] == '\t'))
                l.vlen--;
        }
        if (!fn(&l, ctx))
            return;
        p = next_line(q, end);
    }
}

static bool is(const char *s, size_t n, const char *word) { return strlen(word) == n && !memcmp(s, word, n); }

static void copy(char *out, size_t size, const char *s, size_t n)
{
    if (n >= size)
        n = size - 1;
    memcpy(out, s, n);
    out[n] = 0;
}

/* A translation or value as text: <hex> bytes decoded, quotes and
 * parentheses as written. */
static void copy_text(char *out, size_t size, const char *s, size_t n)
{
    size_t k = 0;
    for (size_t i = 0; i < n && k + 1 < size; i++) {
        if (s[i] == '<') {
            size_t j = i + 1;
            int hi = -1;
            while (j < n && s[j] != '>' && k + 1 < size) {
                int c = s[j++];
                int v = isdigit(c) ? c - '0' : isxdigit(c) ? (tolower(c) - 'a' + 10) : -1;
                if (v < 0)
                    continue;
                if (hi < 0)
                    hi = v;
                else {
                    out[k++] = (char)(hi << 4 | v);
                    hi = -1;
                }
            }
            i = j;
            continue;
        }
        out[k++] = eol(s[i]) ? ' ' : s[i];
    }
    out[k] = 0;
}

/* "(LaserWriter II NT)" as LaserWriter II NT. */
static void unparen(char *out, size_t size, const char *s, size_t n)
{
    while (n && (*s == ' ' || *s == '('))
        s++, n--;
    while (n && (s[n - 1] == ' ' || s[n - 1] == ')'))
        n--;
    copy(out, size, s, n);
}

/* ---- Building the description ---- */

enum { MAX_DEFAULTS = 128 };

typedef struct {
    ppd_file *p;
    int open_ui;          /* the *OpenUI being read, or -1 */
    bool in_installable;
    bool got_any;
    int ndefaults;        /* *Default<key>s seen before their *OpenUI */
    char defaults[MAX_DEFAULTS][2][PPD_NAME];
} build;

static ppd_ui *ui_for(ppd_file *p, const char *key, size_t n, bool make)
{
    for (int i = 0; i < p->nui; i++)
        if (is(key, n, p->ui[i].key))
            return &p->ui[i];
    if (!make || p->nui >= PPD_MAX_UI)
        return NULL;
    ppd_ui *u = &p->ui[p->nui++];
    memset(u, 0, sizeof *u);
    copy(u->key, sizeof u->key, key, n);
    snprintf(u->text, sizeof u->text, "%s", u->key);
    u->order = 50;
    snprintf(u->section, sizeof u->section, "AnySetup");
    return u;
}

static ppd_paper *paper_for(ppd_file *p, const char *name, size_t n, bool make)
{
    for (int i = 0; i < p->npapers; i++)
        if (is(name, n, p->papers[i].name))
            return &p->papers[i];
    if (!make || p->npapers >= PPD_MAX_PAPERS)
        return NULL;
    ppd_paper *pp = &p->papers[p->npapers++];
    memset(pp, 0, sizeof *pp);
    copy(pp->name, sizeof pp->name, name, n);
    snprintf(pp->text, sizeof pp->text, "%s", pp->name);
    return pp;
}

/* Keywords that are options to choose even in PPDs older than *OpenUI. */
static bool standard_ui(const char *k, size_t n)
{
    return is(k, n, "PageSize") || is(k, n, "InputSlot") || is(k, n, "ManualFeed") || is(k, n, "Duplex") ||
           is(k, n, "Resolution") || is(k, n, "SetResolution") || is(k, n, "OutputBin") || is(k, n, "MediaType") ||
           is(k, n, "Collate");
}

static int dpi_of(const char *s, size_t n)
{
    char t[32];
    copy(t, sizeof t, s, n);
    return atoi(t);
}

static void add_res(ppd_file *p, int dpi)
{
    if (dpi < 36 || dpi > 5000)
        return;
    for (int i = 0; i < p->nres; i++)
        if (p->res[i] == dpi)
            return;
    if (p->nres < PPD_MAX_RES)
        p->res[p->nres++] = dpi;
}

static bool on_line(const ppd_line *l, void *ctx)
{
    build *b = ctx;
    ppd_file *p = b->p;
    const char *k = l->key;
    size_t kn = l->klen;
    char v[256];
    copy(v, sizeof v, l->val, l->vlen);
    b->got_any = true;
    if (is(k, kn, "NickName"))
        copy_text(p->nickname, sizeof p->nickname, l->val, l->vlen);
    else if (is(k, kn, "ShortNickName"))
        copy_text(p->shortnick, sizeof p->shortnick, l->val, l->vlen);
    else if (is(k, kn, "ModelName"))
        copy_text(p->model, sizeof p->model, l->val, l->vlen);
    else if (is(k, kn, "Manufacturer"))
        copy_text(p->manufacturer, sizeof p->manufacturer, l->val, l->vlen);
    else if (is(k, kn, "Product") && !p->product[0])
        unparen(p->product, sizeof p->product, l->val, l->vlen);
    else if (is(k, kn, "PSVersion") && !p->psversion[0]) {
        /* "(2010.113) 1": the version, and its revision */
        const char *close = memchr(l->val, ')', l->vlen);
        size_t n = close ? (size_t)(close - l->val) : l->vlen;
        unparen(p->psversion, sizeof p->psversion, l->val, n);
        if (close)
            p->psrevision = atoi(close + 1);
    }
    else if (is(k, kn, "PCFileName"))
        copy(p->pcfile, sizeof p->pcfile, l->val, l->vlen);
    else if (is(k, kn, "LanguageLevel"))
        p->level = atoi(v);
    else if (is(k, kn, "ColorDevice"))
        p->color = !strncmp(v, "True", 4);
    else if (is(k, kn, "FreeVM") && !p->freevm)
        p->freevm = atol(v);
    else if (is(k, kn, "Throughput"))
        p->throughput = atoi(v);
    else if (is(k, kn, "Font") && l->opt)
        p->nfonts++;
    else if (is(k, kn, "OpenGroup")) {
        b->in_installable = !strncmp(v, "InstallableOptions", 18);
    } else if (is(k, kn, "CloseGroup")) {
        b->in_installable = false;
    } else if (is(k, kn, "OpenUI") || is(k, kn, "JCLOpenUI")) {
        if (l->opt && l->olen > 1 && l->opt[0] == '*') {
            ppd_ui *u = ui_for(p, l->opt + 1, l->olen - 1, true);
            if (u) {
                if (l->tr)
                    copy_text(u->text, sizeof u->text, l->tr, l->tlen);
                u->type = !strncmp(v, "PickMany", 8) ? PPD_PICK_MANY : !strncmp(v, "Boolean", 7) ? PPD_BOOLEAN
                                                                                                  : PPD_PICK_ONE;
                u->installable = b->in_installable;
                b->open_ui = (int)(u - p->ui);
                if (is(k, kn, "JCLOpenUI"))
                    snprintf(u->section, sizeof u->section, "JCLSetup");
            }
        }
    } else if (is(k, kn, "CloseUI") || is(k, kn, "JCLCloseUI")) {
        b->open_ui = -1;
    } else if (is(k, kn, "OrderDependency") || is(k, kn, "NonUIOrderDependency")) {
        /* "50 AnySetup *Key" */
        double order = atof(v);
        char sect[32] = "", key[64] = "";
        if (sscanf(v, "%*f %31s *%63s", sect, key) == 2) {
            ppd_ui *u = ui_for(p, key, strlen(key), false);
            if (u) {
                u->order = order;
                snprintf(u->section, sizeof u->section, "%s", sect);
            }
        }
    } else if (is(k, kn, "UIConstraints")) {
        /* "*Key1 Opt1 *Key2 Opt2", either option may be left out */
        char w[4][PPD_NAME];
        int nw = 0;
        const char *s = v;
        while (*s && nw < 4) {
            while (*s == ' ' || *s == '\t')
                s++;
            if (!*s)
                break;
            const char *st = s;
            while (*s && *s != ' ' && *s != '\t')
                s++;
            copy(w[nw++], PPD_NAME, st, (size_t)(s - st));
        }
        if (nw >= 2 && w[0][0] == '*' && p->nconstraints < PPD_MAX_CONSTRAINTS) {
            ppd_constraint *c = &p->constraints[p->nconstraints];
            memset(c, 0, sizeof *c);
            int i = 0;
            snprintf(c->key1, sizeof c->key1, "%s", w[i++] + 1);
            if (i < nw && w[i][0] != '*')
                snprintf(c->opt1, sizeof c->opt1, "%s", w[i++]);
            if (i < nw && w[i][0] == '*') {
                snprintf(c->key2, sizeof c->key2, "%s", w[i++] + 1);
                if (i < nw)
                    snprintf(c->opt2, sizeof c->opt2, "%s", w[i]);
                p->nconstraints++;
            }
        }
    } else if (kn > 7 && !memcmp(k, "Default", 7)) {
        const char *key = k + 7;
        size_t n = kn - 7;
        if (is(key, n, "PageSize"))
            copy(p->default_paper, sizeof p->default_paper, l->val, l->vlen);
        if (is(key, n, "Resolution") || is(key, n, "SetResolution"))
            p->default_res = dpi_of(l->val, l->vlen);
        ppd_ui *u = ui_for(p, key, n, false);
        if (!u && b->ndefaults < MAX_DEFAULTS) { /* for an *OpenUI after it */
            copy(b->defaults[b->ndefaults][0], PPD_NAME, key, n);
            copy(b->defaults[b->ndefaults++][1], PPD_NAME, l->val, l->vlen);
        }
        if (u)
            copy(u->def, sizeof u->def, l->val, l->vlen);
        else if (standard_ui(key, n) && !is(key, n, "Resolution")) {
            /* kept for when its choices come */
            u = ui_for(p, key, n, true);
            if (u)
                copy(u->def, sizeof u->def, l->val, l->vlen);
        }
    } else if (kn > 1 && k[0] == '?') {
        ppd_ui *u = ui_for(p, k + 1, kn - 1, false);
        if (u)
            u->query = true;
    } else if (is(k, kn, "PaperDimension") && l->opt) {
        ppd_paper *pp = paper_for(p, l->opt, l->olen, true);
        if (pp)
            sscanf(v, "%lf %lf", &pp->width, &pp->height);
    } else if (is(k, kn, "ImageableArea") && l->opt) {
        ppd_paper *pp = paper_for(p, l->opt, l->olen, true);
        if (pp)
            sscanf(v, "%lf %lf %lf %lf", &pp->llx, &pp->lly, &pp->urx, &pp->ury);
    } else if (l->opt && l->opt[0] != '*' && (b->open_ui >= 0 || standard_ui(k, kn))) {
        ppd_ui *u = b->open_ui >= 0 && is(k, kn, p->ui[b->open_ui].key) ? &p->ui[b->open_ui] : ui_for(p, k, kn, true);
        if (u && u->nchoices < PPD_MAX_CHOICES && is(k, kn, u->key)) {
            ppd_choice *c = &u->choices[u->nchoices++];
            copy(c->name, sizeof c->name, l->opt, l->olen);
            if (l->tr && l->tlen)
                copy_text(c->text, sizeof c->text, l->tr, l->tlen);
            else
                snprintf(c->text, sizeof c->text, "%s", c->name);
            if (is(k, kn, "PageSize")) {
                ppd_paper *pp = paper_for(p, l->opt, l->olen, true);
                if (pp)
                    snprintf(pp->text, sizeof pp->text, "%s", c->text);
            } else if (is(k, kn, "Resolution") || is(k, kn, "SetResolution")) {
                add_res(p, dpi_of(l->opt, l->olen));
            }
        }
    }
    return true;
}

bool ppd_parse(const char *text, size_t len, ppd_file *out)
{
    memset(out, 0, sizeof *out);
    while (len && (*text == ' ' || eol(*text)))
        text++, len--;
    if (len < 10 || memcmp(text, "*PPD-Adobe", 10))
        return false;
    build *b = bb_calloc(1, sizeof *b, BB_BYTES);
    if (!b)
        return false;
    b->p = out;
    b->open_ui = -1;
    scan(text, len, on_line, b);
    ppd_file *p = out;
    for (int i = 0; i < p->nui; i++)
        for (int k = 0; k < b->ndefaults && !p->ui[i].def[0]; k++)
            if (!strcmp(b->defaults[k][0], p->ui[i].key))
                snprintf(p->ui[i].def, sizeof p->ui[i].def, "%s", b->defaults[k][1]);
    bb_free(b);
    if (!p->nickname[0])
        snprintf(p->nickname, sizeof p->nickname, "%s", p->model[0] ? p->model : p->shortnick);
    if (!p->level)
        p->level = 1;
    if (!p->default_res && p->nres)
        p->default_res = p->res[0];
    if (!p->default_res)
        p->default_res = 300;
    add_res(p, p->default_res);
    /* Papers without dimensions (a PageSize the file never sized) are dropped. */
    int k = 0;
    for (int i = 0; i < p->npapers; i++)
        if (p->papers[i].width > 0 && p->papers[i].height > 0) {
            if (p->papers[i].urx <= p->papers[i].llx) { /* no imageable area: the whole sheet */
                p->papers[i].llx = p->papers[i].lly = 0;
                p->papers[i].urx = p->papers[i].width;
                p->papers[i].ury = p->papers[i].height;
            }
            p->papers[k++] = p->papers[i];
        }
    p->npapers = k;
    /* UIs that never got a choice are dropped too. */
    k = 0;
    for (int i = 0; i < p->nui; i++)
        if (p->ui[i].nchoices)
            p->ui[k++] = p->ui[i];
    p->nui = k;
    if (!ppd_find_paper(p, p->default_paper) && p->npapers) /* none, or "Unknown" */
        snprintf(p->default_paper, sizeof p->default_paper, "%s", p->papers[0].name);
    return true;
}

static char *ppd_read_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0 || n > 8 << 20) {
        fclose(f);
        return NULL;
    }
    char *t = bb_malloc((size_t)n + 1, BB_BYTES);
    if (!t) {
        fclose(f);
        return NULL;
    }
    *len = fread(t, 1, (size_t)n, f);
    t[*len] = 0;
    fclose(f);
    return t;
}

bool ppd_load(const char *path, ppd_file *out)
{
    size_t len = 0;
    char *t = ppd_read_file(path, &len);
    if (!t)
        return false;
    bool ok = ppd_parse(t, len, out);
    bb_free(t);
    if (ok)
        snprintf(out->path, sizeof out->path, "%s", path);
    return ok;
}

void ppd_generic(ppd_file *out)
{
    ppd_parse(generic_text, sizeof generic_text - 1, out);
    out->generic = true;
}

bool ppd_is_ppd(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return false;
    char head[64];
    size_t n = fread(head, 1, sizeof head, f);
    fclose(f);
    size_t i = 0;
    while (i < n && (head[i] == ' ' || eol(head[i])))
        i++;
    return n - i >= 10 && !memcmp(head + i, "*PPD-Adobe", 10);
}

const ppd_ui *ppd_find_ui(const ppd_file *p, const char *key)
{
    for (int i = 0; i < p->nui; i++)
        if (!strcmp(p->ui[i].key, key))
            return &p->ui[i];
    return NULL;
}

const ppd_paper *ppd_find_paper(const ppd_file *p, const char *name)
{
    for (int i = 0; i < p->npapers; i++)
        if (!strcmp(p->papers[i].name, name))
            return &p->papers[i];
    return NULL;
}

int ppd_find_choice(const ppd_ui *u, const char *name)
{
    for (int i = 0; u && i < u->nchoices; i++)
        if (!strcmp(u->choices[i].name, name))
            return i;
    return -1;
}

/* key's choice in "key=opt" lines, into out ("" if none). */
static void choice_in(const char *choices, const char *key, char *out, size_t size)
{
    out[0] = 0;
    size_t kl = strlen(key);
    for (const char *s = choices; s && *s;) {
        const char *e = strchr(s, '\n');
        size_t n = e ? (size_t)(e - s) : strlen(s);
        if (n > kl && !memcmp(s, key, kl) && s[kl] == '=') {
            copy(out, size, s + kl + 1, n - kl - 1);
            return;
        }
        s = e ? e + 1 : s + n;
    }
}

bool ppd_constrained(const ppd_file *p, const char *key, const char *opt, const char *choices)
{
    for (int i = 0; i < p->nconstraints; i++) {
        const ppd_constraint *c = &p->constraints[i];
        for (int side = 0; side < 2; side++) {
            const char *mk = side ? c->key2 : c->key1, *mo = side ? c->opt2 : c->opt1;
            const char *ok = side ? c->key1 : c->key2, *oo = side ? c->opt1 : c->opt2;
            if (strcmp(mk, key) || (mo[0] && strcmp(mo, opt)))
                continue;
            char have[PPD_NAME];
            choice_in(choices, ok, have, sizeof have);
            if (!have[0])
                continue;
            /* A Boolean left without an option is constrained when it is on. */
            if (oo[0] ? !strcmp(have, oo) : strcmp(have, "False") && strcmp(have, "None"))
                return true;
        }
    }
    return false;
}

typedef struct {
    const char *key, *opt;
    char *out;
} value_find;

static bool find_value(const ppd_line *l, void *ctx)
{
    value_find *f = ctx;
    if (!is(l->key, l->klen, f->key))
        return true;
    if (f->opt[0] ? !(l->opt && is(l->opt, l->olen, f->opt)) : l->opt != NULL)
        return true;
    f->out = bb_malloc(l->vlen + 1, BB_BYTES);
    if (f->out) {
        memcpy(f->out, l->val, l->vlen);
        f->out[l->vlen] = 0;
    }
    return false;
}

char *ppd_value(const ppd_file *p, const char *key, const char *opt)
{
    size_t len = 0;
    char *t = p->generic || !p->path[0] ? NULL : ppd_read_file(p->path, &len);
    const char *text = t ? t : generic_text;
    if (!t)
        len = sizeof generic_text - 1;
    if (!t && !p->generic && p->path[0])
        return NULL;
    value_find f = { key, opt ? opt : "", NULL };
    scan(text, len, find_value, &f);
    bb_free(t);
    return f.out;
}

static int cmp_paths(const void *a, const void *b) { return strcasecmp((const char *)a, (const char *)b); }

int ppd_list(const char *folder, char (*paths)[PATH_MAX], int max)
{
    DIR *d = opendir(folder);
    if (!d)
        return 0;
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) && n < max) {
        if (e->d_name[0] == '.')
            continue;
        char path[PATH_MAX];
        snprintf(path, sizeof path, "%s/%s", folder, e->d_name);
        if (ppd_is_ppd(path))
            snprintf(paths[n++], PATH_MAX, "%s", path);
    }
    closedir(d);
    qsort(paths, (size_t)n, sizeof paths[0], cmp_paths);
    return n;
}

bool ppd_match(const char *folder, const char *product, const char *version, char *path, size_t size)
{
    enum { MAX = 512 };
    char (*paths)[PATH_MAX] = bb_malloc(sizeof(*paths) * MAX, BB_BYTES);
    ppd_file *p = bb_malloc(sizeof *p, BB_BYTES);
    bool found = false;
    if (paths && p) {
        int n = ppd_list(folder, paths, MAX);
        for (int i = 0; i < n; i++) {
            if (!ppd_load(paths[i], p) || strcasecmp(p->product, product))
                continue;
            /* The product found; the version too, if a PPD for it is there. */
            bool same = version && version[0] && !strncmp(p->psversion, version, strlen(version));
            if (!found || same)
                snprintf(path, size, "%s", paths[i]);
            found = true;
            if (same)
                break;
        }
    }
    bb_free(p);
    bb_free(paths);
    return found;
}

/* What a PPD says, as text (UTF-8), for `bluebox ppd`; false if the file
 * isn't one. */
bool machine_ppd_describe(const char *path, char *out, size_t size)
{
    ppd_file *p = bb_malloc(sizeof *p, BB_BYTES);
    if (!p)
        return false;
    bool ok = path && path[0] ? ppd_load(path, p) : (ppd_generic(p), true);
    if (!ok) {
        bb_free(p);
        return false;
    }
    size_t k = 0;
#define ADD(...) (k += (size_t)snprintf(out + k, k < size ? size - k : 0, __VA_ARGS__), k = k < size ? k : size)
    char u[512];
    macroman_to_utf8((const uint8_t *)p->nickname, strlen(p->nickname), u, sizeof u);
    ADD("%s\n  product \"%s\" version \"%s\", level %d, %s, %ld bytes free, %d fonts\n", u, p->product, p->psversion,
        p->level, p->color ? "colour" : "black and white", p->freevm, p->nfonts);
    ADD("  resolutions:");
    for (int i = 0; i < p->nres; i++)
        ADD(" %d%s", p->res[i], p->res[i] == p->default_res ? "*" : "");
    ADD("\n  papers (%d):", p->npapers);
    for (int i = 0; i < p->npapers; i++)
        ADD(" %s%s %gx%g", p->papers[i].name, strcmp(p->papers[i].name, p->default_paper) ? "" : "*",
            p->papers[i].width, p->papers[i].height);
    ADD("\n");
    for (int i = 0; i < p->nui; i++) {
        const ppd_ui *ui = &p->ui[i];
        macroman_to_utf8((const uint8_t *)ui->text, strlen(ui->text), u, sizeof u);
        ADD("  %s%s \"%s\" (%s, %g %s%s):", ui->installable ? "installable " : "", ui->key, u,
            ui->type == PPD_BOOLEAN ? "Boolean" : ui->type == PPD_PICK_MANY ? "PickMany" : "PickOne", ui->order,
            ui->section, ui->query ? ", queried" : "");
        for (int j = 0; j < ui->nchoices; j++)
            ADD(" %s%s", ui->choices[j].name, strcmp(ui->choices[j].name, ui->def) ? "" : "*");
        ADD("\n");
    }
    ADD("  %d constraints\n", p->nconstraints);
#undef ADD
    bb_free(p);
    return true;
}
