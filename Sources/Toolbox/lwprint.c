/*
 * LaserWriter 8's Page Setup and Print dialogs, for a LaserWriter set up
 * with a PPD (lwsetup.c): Page Setup offers the PPD's paper sizes (those
 * its installed options allow), the orientation and a scale; Print the
 * copies, the pages, the paper source, the destination (the printer, or
 * a PostScript file) and the PPD's other options.  The job's PostScript
 * then has each choice's code from the PPD, in the order the PPD gives
 * (%%BeginFeature ... %%EndFeature, each in a stopped context as
 * LaserWriter 8 sent them).
 *
 * The paper is kept in the print record, as LaserWriter 8 kept its own
 * there: in printX (offset 82) our signature 'bbLW', then the PPD paper's
 * name as a Pascal string (up to 31 characters), and at 118 the scale in
 * percent.  The Print dialog's choices are the job's.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "chooser.h"
#include "deskacc_internal.h"
#include "filemgr_internal.h"
#include "lw.h"
#include "ppd.h"
#include "tb_internal.h"

enum { PRINTX = 82, SIG = 0x62624C57 /* 'bbLW' */, PAPER_NAME = 86, SCALE = 118 };
/* Page Setup's PostScript Options, after the paper's name (which is up
 * to 29 characters): a marked word of flags, the defaults (Substitute
 * Fonts, Smooth Text and Smooth Graphics on) all clear. */
enum { PAPER_MAX = 29, PS_OPTIONS = 116, PSO_MARK = 0x8000, PSO_FLIP_H = 1, PSO_FLIP_V = 2, PSO_INVERT = 4,
       PSO_NO_SUBSTITUTE = 8, PSO_NO_SMOOTH_TEXT = 16, PSO_NO_SMOOTH_GRAPHICS = 32, PSO_PRECISION = 64,
       PSO_UNLIMITED = 128 };

static struct {
    char choices[2048];   /* the Print dialog's: "key=option" lines */
    bool chosen;          /* the dialog ran for this job */
    bool to_file;         /* Destination: File */
    char file[PATH_MAX];  /* where */
    int format;           /* Save as File's Format: LW_FILE_PS, _EPS, _PDF */
    int cover;            /* Cover Page: LW_COVER_NONE, _FIRST, _LAST */
} job;
/* The Layout and Color Matching panels' choices are the job's. */
static bool job_laid_out;

static void options_reset(void);

void lwprint_reset(void)
{
    memset(&job, 0, sizeof job);
    job_laid_out = false;
    options_reset();
}

/* ---- The paper in the print record ---- */

static void record_paper(gaddr p, char *out, size_t size)
{
    out[0] = 0;
    if (rd32(p + PRINTX) != SIG)
        return;
    int n = rd8(p + PAPER_NAME);
    if (n > PAPER_MAX)
        n = PAPER_MAX;
    if ((size_t)n >= size)
        n = (int)size - 1;
    gget(out, p + PAPER_NAME + 1, (uint32_t)n);
    out[n] = 0;
}

static void set_record_paper(gaddr p, const char *name, int scale)
{
    wr32(p + PRINTX, SIG);
    size_t n = strlen(name) > PAPER_MAX ? PAPER_MAX : strlen(name);
    wr8(p + PAPER_NAME, (uint8_t)n);
    gput(p + PAPER_NAME + 1, name, (uint32_t)n);
    wr16(p + SCALE, (uint16_t)scale);
}

static int ps_options(gaddr rec)
{
    if (!rec || rd32(rec + PRINTX) != SIG)
        return 0;
    int v = rd16(rec + PS_OPTIONS);
    return (v & 0xFF00) == PSO_MARK ? v & 0xFF : 0;
}

static void set_ps_options(gaddr rec, int flags) { wr16(rec + PS_OPTIONS, (uint16_t)(PSO_MARK | (flags & 0xFF))); }

static int record_scale(gaddr p)
{
    int s = rd32(p + PRINTX) == SIG ? (int16_t)rd16(p + SCALE) : 100;
    return s >= 25 && s <= 400 ? s : 100;
}

/* A PPD paper as a page setup in points, either way round. */
static void paper_setup(const ppd_paper *pp, bool landscape, machine_page_setup *ps)
{
    double w = pp->width, h = pp->height;
    if (!landscape) {
        *ps = (machine_page_setup){ w, h, pp->llx, h - pp->ury, pp->urx, h - pp->lly, false };
    } else { /* turned a quarter: the long side across */
        *ps = (machine_page_setup){ h, w, pp->lly, pp->llx, pp->ury, pp->urx, true };
    }
}

void lw_default_paper(const ppd_file *p, machine_page_setup *ps)
{
    const ppd_paper *pp = ppd_find_paper(p, p->default_paper);
    if (!pp && p->npapers)
        pp = &p->papers[0];
    if (pp)
        paper_setup(pp, false, ps);
}

/* The record's PPD paper: by its name, else the one its size is. */
static const ppd_paper *paper_of(const ppd_file *p, gaddr rec)
{
    char name[40];
    record_paper(rec, name, sizeof name);
    const ppd_paper *pp = name[0] ? ppd_find_paper(p, name) : NULL;
    if (pp)
        return pp;
    machine_page_setup ps;
    print_get_setup(rec, &ps);
    double w = ps.landscape ? ps.paper_height : ps.paper_width, h = ps.landscape ? ps.paper_width : ps.paper_height;
    for (int i = 0; i < p->npapers; i++)
        if (p->papers[i].width > w - 2 && p->papers[i].width < w + 2 && p->papers[i].height > h - 2 &&
            p->papers[i].height < h + 2)
            return &p->papers[i];
    pp = ppd_find_paper(p, p->default_paper);
    return pp ? pp : p->npapers ? &p->papers[0] : NULL;
}

/* A user's paper, choice or option: those the installed options rule out
 * are left out, as are the PPD's internal ones. */
static bool offered(const ppd_file *p, const char *key, const char *opt, const char *installed)
{
    return !ppd_constrained(p, key, opt, installed);
}

/* ---- Page Setup ---- */

/* Page Setup's PostScript Options (kept in the record: lwprint's
 * PS_OPTIONS, below). */
/* Page Setup's panels, as LaserWriter 8 had them: Page Attributes (the
 * paper, the orientation, the scale) and PostScript Options. */
static const char *const style_panels[2] = { "Page Attributes", "PostScript\xAA Options" };

static int page_attributes(const ppd_file *p, gaddr rec, const char *printer, const ppd_paper **cur, bool *landscape,
                           char *scale, size_t scale_size, const lw_config *cfg)
{
    kit_item items[] = {
        { 190, 330, 210, 400, KIT_BUTTON, "OK" },
        { 190, 240, 210, 310, KIT_BUTTON, "Cancel" },
        { 12, 20, 28, 400, KIT_STATIC, printer },
        { 106, 20, 122, 110, KIT_STATIC, "Orientation:" },
        { 106, 112, 122, 200, KIT_RADIO, "Portrait" },
        { 106, 204, 122, 300, KIT_RADIO, "Landscape" },
        { 140, 20, 156, 110, KIT_STATIC, "Scale:" },
        { 140, 115, 156, 155, KIT_EDIT, scale },
        { 140, 162, 156, 190, KIT_STATIC, "%" },
    };
    gaddr port = qd_port();
    gaddr d = kit_dialog(items, 9, 420, 226);
    if (!d)
        return 2;
    int panel_pop = kit_popup(d, (qrect){ 32, 20, 51, 250 }, "", style_panels, 2, 0);
    /* the papers offered: those the installed options allow, once each by name */
    const char *names[PPD_MAX_PAPERS];
    int index[PPD_MAX_PAPERS], n = 0, sel = 0;
    for (int i = 0; i < p->npapers; i++) {
        const ppd_paper *pp = &p->papers[i];
        if (!offered(p, "PageSize", pp->name, cfg->installed) && pp != *cur)
            continue;
        bool dup = false;
        for (int k = 0; k < n && !dup; k++)
            dup = !strcmp(names[k], pp->text);
        if (dup && pp != *cur)
            continue;
        if (pp == *cur)
            sel = n;
        index[n] = i;
        names[n++] = pp->text;
    }
    int paper_pop = kit_popup(d, (qrect){ 72, 20, 91, 340 }, "Paper:", names, n, sel);
    tb_SelectDialogItemText(d, 8, 0, 32767);
    int hit;
    for (;;) {
        kit_set_value(d, 5, !*landscape);
        kit_set_value(d, 6, *landscape);
        hit = kit_run(d, 1, 2);
        if (hit == 1 || hit == 2 || g_cpu->halted)
            break;
        if (hit == 1000 + panel_pop && kit_popup_value(panel_pop) == 1) {
            hit = -2;
            break;
        }
        if (hit == 5 || hit == 6)
            *landscape = hit == 6;
    }
    int v = kit_popup_value(paper_pop);
    if (v >= 0 && v < n)
        *cur = &p->papers[index[v]];
    kit_get_text(d, 8, scale, scale_size);
    kit_close(d, port);
    (void)rec;
    return hit;
}

static int postscript_options(const char *printer, int *flags)
{
    kit_item items[] = {
        { 266, 330, 286, 400, KIT_BUTTON, "OK" },
        { 266, 240, 286, 310, KIT_BUTTON, "Cancel" },
        { 12, 20, 28, 400, KIT_STATIC, printer },
        { 68, 20, 84, 200, KIT_STATIC, "Visual Effects:" },
        { 86, 30, 102, 250, KIT_CHECK, "Flip Horizontal" },
        { 104, 30, 120, 250, KIT_CHECK, "Flip Vertical" },
        { 122, 30, 138, 250, KIT_CHECK, "Invert Image" },
        { 146, 20, 162, 200, KIT_STATIC, "Image & Text:" },
        { 164, 30, 180, 300, KIT_CHECK, "Substitute Fonts" },
        { 182, 30, 198, 300, KIT_CHECK, "Smooth Text" },
        { 200, 30, 216, 300, KIT_CHECK, "Smooth Graphics" },
        { 218, 30, 234, 380, KIT_CHECK, "Precision Bitmap Alignment (4% reduction)" },
        { 236, 30, 252, 300, KIT_CHECK, "Unlimited Downloadable Fonts" },
    };
    gaddr port = qd_port();
    gaddr d = kit_dialog(items, 13, 420, 300);
    if (!d)
        return 2;
    int panel_pop = kit_popup(d, (qrect){ 32, 20, 51, 250 }, "", style_panels, 2, 1);
    /* the checkboxes and their flags (set: on, but the three that are on
     * by default, whose flags say off) */
    static const int flag[9] = { PSO_FLIP_H, PSO_FLIP_V, PSO_INVERT, 0, PSO_NO_SUBSTITUTE, PSO_NO_SMOOTH_TEXT,
                                 PSO_NO_SMOOTH_GRAPHICS, PSO_PRECISION, PSO_UNLIMITED };
    static const bool inverse[9] = { false, false, false, false, true, true, true, false, false };
    int hit;
    for (;;) {
        for (int i = 0; i < 9; i++)
            if (flag[i])
                kit_set_value(d, 5 + i, ((*flags & flag[i]) != 0) != inverse[i]);
        hit = kit_run(d, 1, 2);
        if (hit == 1 || hit == 2 || g_cpu->halted)
            break;
        if (hit == 1000 + panel_pop && kit_popup_value(panel_pop) == 0) {
            hit = -1;
            break;
        }
        if (hit >= 5 && hit <= 13 && flag[hit - 5])
            *flags ^= flag[hit - 5];
    }
    kit_close(d, port);
    return hit;
}

bool lw_style_dialog(gaddr h)
{
    lw_config cfg;
    const ppd_file *p = lw_current_ppd(&cfg);
    if (!p || !p->npapers || !h || !rd32(h))
        return false;
    gaddr rec = rd32(h);
    const ppd_paper *cur = paper_of(p, rec);
    machine_page_setup was;
    print_get_setup(rec, &was);
    char printer[200], nbp[200] = "";
    chooser_laserwriter(nbp, sizeof nbp);
    char *colon = strchr(nbp, ':');
    snprintf(printer, sizeof printer, "Format for: \xD2%.*s\xD3", colon ? (int)(colon - nbp) : 60, nbp);
    char scale[8];
    snprintf(scale, sizeof scale, "%d", record_scale(rec));
    bool landscape = was.landscape;
    int flags = ps_options(rec), panel = 0, hit;
    for (;;) {
        hit = panel ? postscript_options(printer, &flags)
                    : page_attributes(p, rec, printer, &cur, &landscape, scale, sizeof scale, &cfg);
        if (hit >= 0 || g_cpu->halted)
            break;
        panel = -1 - hit;
    }
    bool ok = hit == 1;
    if (ok) {
        int s = atoi(scale);
        if (s < 25)
            s = 25;
        if (s > 400)
            s = 400;
        machine_page_setup ps;
        paper_setup(cur, landscape, &ps);
        /* the scale as the resolution the page is drawn at */
        int res = (int)(72.0 * 100 / s + 0.5);
        print_put_setup(rec, &ps, res, res);
        set_record_paper(rec, cur->name, s);
        set_ps_options(rec, flags);
        LOGF(LOG_TRAPS, "  LaserWriter Page Setup: %s, %s, %d%%, options %#x\n", cur->name,
             landscape ? "landscape" : "portrait", s, flags);
    }
    return ok;
}

/* ---- Print ---- */

/* The UIs the Print dialog shows as options: not paper (Page Setup's),
 * not installable (Configure's), not the paper source (its own). */
static bool option_ui(const ppd_ui *u)
{
    return !u->installable && strcmp(u->key, "PageSize") && strcmp(u->key, "PageRegion") &&
           strcmp(u->key, "InputSlot") && strcmp(u->key, "ManualFeed") && strcmp(u->section, "JCLSetup") &&
           strcmp(u->section, "ExitServer");
}

/* Those of them Imaging Options shows (the printer's resolution and its
 * imaging enhancements: FinePrint, PhotoGrade, the toner's darkness);
 * Printer Specific Options the rest. */
static bool imaging_ui(const ppd_ui *u)
{
    static const char *const keys[] = { "Resolution", "Smoothing", "BitsPerPixel", "TonerDensity", "Darkness",
                                        "PhotoGrade", "FinePrint", "Halftone", "Screening", "EconoMode" };
    for (size_t i = 0; i < sizeof keys / sizeof keys[0]; i++)
        if (!strcmp(u->key, keys[i]))
            return true;
    return false;
}

static void add_choice(char *out, size_t size, const char *key, const char *opt)
{
    size_t k = strlen(out);
    snprintf(out + k, size > k ? size - k : 0, "%s=%s\n", key, opt);
}

/* The Print dialog's panels, as LaserWriter 8.6 had them (its panel
 * names, STR# -8173, and its dialogs' items): a pop-up under the
 * printer's name picks one; each panel is its own set of items, the
 * choices of the others kept while it is shown. */
static const char *const panel_names[LW_PANELS] = {
    "General", "Background Printing", "Color Matching", "Cover Page", "Font Settings", "Imaging Options",
    "Job Logging", "Layout", "Save as File", "Printer Specific Options",
};
static int last_panel;
static lw_layout layout = { 1, false, false, LW_BORDER_NONE, LW_COLOR_COLOR, LW_INTENT_AUTO, "" };
/* The other panels' choices: kept from job to job, Save Settings keeping
 * them in LaserWriter 8 Prefs for later runs. */
static lw_options opts = { LW_PRINT_IN_CHOOSER, LW_TIME_NORMAL, 0, "", "", 0, false, LW_FONTS_NONE, false, false,
                           false, false, LW_ERRORS_NONE, false, false, "", false };
static bool opts_loaded;

static void options_reset(void)
{
    memset(&opts, 0, sizeof opts);
    opts_loaded = false;
}

void lw_job_set_panel(int panel) { last_panel = panel >= 0 && panel < LW_PANELS ? panel : LW_PANEL_GENERAL; }

/* ---- The settings kept ---- */

static const char LW_PREFS[] = "LaserWriter 8 Prefs", OPTS_NAME[] = "Blue Box Print Settings";
uint32_t mac_now(void); /* osutil.c */

static void save_settings(void)
{
    char t[2048];
    snprintf(t, sizeof t,
             "print-in=%d\ncover-slot=%s\nfirst-slot=%s\nlevel=%d\nbinary=%d\nfonts=%d\ntruetype=%d\nalways=%d\n"
             "never42=%d\nannotate=%d\nerrors=%d\nlog=%d\ncopy=%d\nlog-folder=%s\ncollate=%d\nper-sheet=%d\n"
             "down=%d\nrtl=%d\nborder=%d\ncolor=%d\nintent=%d\nprofile=%s\n",
             opts.print_in, opts.cover_slot, opts.first_slot, opts.ps_level, opts.binary, opts.font_inclusion,
             opts.truetype_preferred, opts.always_download, opts.never_type42, opts.annotate_fonts, opts.errors,
             opts.job_log, opts.job_copy, opts.log_folder, opts.collate, layout.per_sheet, layout.down_first,
             layout.right_to_left, layout.border, layout.color, layout.intent, layout.profile);
    kit_prefs_put(LW_PREFS, fourcc("BBpr"), 0, OPTS_NAME, t, strlen(t));
    LOGF(LOG_TRAPS, "  LaserWriter Print: settings saved\n");
}

static void load_settings(void)
{
    if (opts_loaded)
        return;
    opts_loaded = true;
    size_t n = 0;
    char *t = (char *)kit_prefs_get(LW_PREFS, fourcc("BBpr"), 0, OPTS_NAME, &n);
    for (char *s = t, *e; s && s < t + n; s = e + 1) {
        e = memchr(s, '\n', (size_t)(t + n - s));
        if (!e)
            e = t + n;
        char line[PATH_MAX + 32];
        snprintf(line, sizeof line, "%.*s", (int)(e - s), s);
        char *eq = strchr(line, '=');
        if (!eq)
            continue;
        *eq = 0;
        const char *v = eq + 1;
        int i = atoi(v);
        if (!strcmp(line, "print-in")) opts.print_in = i;
        else if (!strcmp(line, "cover-slot")) snprintf(opts.cover_slot, sizeof opts.cover_slot, "%s", v);
        else if (!strcmp(line, "first-slot")) snprintf(opts.first_slot, sizeof opts.first_slot, "%s", v);
        else if (!strcmp(line, "level")) opts.ps_level = i;
        else if (!strcmp(line, "binary")) opts.binary = i;
        else if (!strcmp(line, "fonts")) opts.font_inclusion = i;
        else if (!strcmp(line, "truetype")) opts.truetype_preferred = i;
        else if (!strcmp(line, "always")) opts.always_download = i;
        else if (!strcmp(line, "never42")) opts.never_type42 = i;
        else if (!strcmp(line, "annotate")) opts.annotate_fonts = i;
        else if (!strcmp(line, "errors")) opts.errors = i;
        else if (!strcmp(line, "log")) opts.job_log = i;
        else if (!strcmp(line, "copy")) opts.job_copy = i;
        else if (!strcmp(line, "log-folder")) snprintf(opts.log_folder, sizeof opts.log_folder, "%s", v);
        else if (!strcmp(line, "collate")) opts.collate = i;
        else if (!strcmp(line, "per-sheet")) layout.per_sheet = i;
        else if (!strcmp(line, "down")) layout.down_first = i;
        else if (!strcmp(line, "rtl")) layout.right_to_left = i;
        else if (!strcmp(line, "border")) layout.border = i;
        else if (!strcmp(line, "color")) layout.color = i;
        else if (!strcmp(line, "intent")) layout.intent = i;
        else if (!strcmp(line, "profile")) snprintf(layout.profile, sizeof layout.profile, "%s", v);
    }
    bb_free(t);
    lw_job_choose_layout(&layout);
    job_laid_out = false;
}

/* What the General panel shows, kept while another panel is shown. */
typedef struct {
    char copies[8], from[8], to[8];
    bool range, collate, first_from;
    int slot, first, dest, format;
    int opt[16];
} general;

typedef struct {
    const ppd_file *p;
    lw_config cfg;
    char printer[200];
    int opts[16], nopt;      /* the PPD's options: imaging ones, then the rest */
    int nimaging;
    const ppd_ui *slot, *manual;
    bool has_manual;
    const char *slots[PPD_MAX_CHOICES + 2];
    int nslots;
    general g;
} job_ctx;

/* The n-th paper source offered (0 Auto Select) as the PPD's name, "" for
 * Auto Select, "ManualFeed" for Manual Feed. */
static void slot_name(const job_ctx *x, int v, char *out, size_t size)
{
    out[0] = 0;
    if (x->has_manual && v == x->nslots - 1) {
        snprintf(out, size, "ManualFeed");
        return;
    }
    int seen = 0;
    for (int i = 0; v > 0 && x->slot && i < x->slot->nchoices; i++) {
        if (!offered(x->p, "InputSlot", x->slot->choices[i].name, x->cfg.installed))
            continue;
        if (++seen == v)
            snprintf(out, size, "%s", x->slot->choices[i].name);
    }
}

static int slot_index(const job_ctx *x, const char *name)
{
    if (!name[0])
        return 0;
    if (!strcmp(name, "ManualFeed"))
        return x->has_manual ? x->nslots - 1 : 0;
    int seen = 0;
    for (int i = 0; x->slot && i < x->slot->nchoices; i++) {
        if (!offered(x->p, "InputSlot", x->slot->choices[i].name, x->cfg.installed))
            continue;
        seen++;
        if (!strcmp(x->slot->choices[i].name, name))
            return seen;
    }
    return 0;
}

/* The panel pop-up: Print 1, Cancel 2, the printer's name 3 and Save
 * Settings 4 are every panel's first items. */
static int panel_popup(gaddr d, int panel)
{
    return kit_popup(d, (qrect){ 32, 20, 51, 250 }, "", panel_names, LW_PANELS, panel);
}

enum { W = 480 };

/* A panel's dialog with its own items after the four every one has. */
static gaddr panel_dialog(const job_ctx *x, const kit_item *own, int n, int height, int *panel_pop, int panel)
{
    kit_item items[40];
    bool file = x->g.dest == 1;
    items[0] = (kit_item){ (int16_t)(height - 32), 390, (int16_t)(height - 12), 460, KIT_BUTTON, file ? "Save" : "Print" };
    items[1] = (kit_item){ (int16_t)(height - 32), 300, (int16_t)(height - 12), 370, KIT_BUTTON, "Cancel" };
    items[2] = (kit_item){ 12, 20, 28, 460, KIT_STATIC, x->printer };
    items[3] = (kit_item){ (int16_t)(height - 32), 20, (int16_t)(height - 12), 140, KIT_BUTTON, "Save Settings" };
    for (int i = 0; i < n && i < 36; i++)
        items[4 + i] = own[i];
    gaddr d = kit_dialog(items, 4 + (n < 36 ? n : 36), W, height);
    if (d)
        *panel_pop = panel_popup(d, panel);
    return d;
}

/* Whether a hit leaves the panel: Print, Cancel, or another panel picked
 * (-1 - its number); Save Settings is done here. */
static bool panel_hit(int *hit, int panel_pop, int panel)
{
    if (*hit == 4) {
        save_settings();
        return false;
    }
    if (*hit == 1 || *hit == 2 || g_cpu->halted)
        return true;
    if (*hit == 1000 + panel_pop) {
        int v = kit_popup_value(panel_pop);
        if (v == panel || v < 0)
            return false;
        *hit = -1 - v;
        return true;
    }
    return false;
}

/* General: copies, collated, the pages, the paper source (all pages from
 * one, or the first page from one and the rest from another) and the
 * destination. */
static int general_panel(job_ctx *x)
{
    general *g = &x->g;
    kit_item items[] = {
        { 72, 20, 88, 76, KIT_STATIC, "Copies:" },              /* 5 */
        { 72, 80, 88, 116, KIT_EDIT, g->copies },               /* 6 */
        { 72, 140, 88, 230, KIT_CHECK, "Collated" },            /* 7 */
        { 100, 20, 116, 76, KIT_STATIC, "Pages:" },             /* 8 */
        { 100, 80, 116, 130, KIT_RADIO, "All" },                /* 9 */
        { 100, 134, 116, 190, KIT_RADIO, "From:" },             /* 10 */
        { 100, 195, 116, 227, KIT_EDIT, g->from },              /* 11 */
        { 100, 240, 116, 264, KIT_STATIC, "To:" },              /* 12 */
        { 100, 270, 116, 302, KIT_EDIT, g->to },                /* 13 */
        { 130, 20, 146, 120, KIT_STATIC, "Paper Source:" },     /* 14 */
        { 130, 122, 146, 250, KIT_RADIO, "All pages from:" },   /* 15 */
        { 154, 122, 170, 250, KIT_RADIO, "First page from:" },  /* 16 */
    };
    int panel_pop, height = 276;
    gaddr port = qd_port();
    gaddr d = panel_dialog(x, items, 12, height, &panel_pop, LW_PANEL_GENERAL);
    if (!d)
        return 2;
    tb_SelectDialogItemText(d, 6, 0, 32767);
    int all_pop = kit_popup(d, (qrect){ 128, 256, 147, 460 }, "", x->slots, x->nslots, g->slot);
    int first_pop = kit_popup(d, (qrect){ 152, 256, 171, 460 }, "", x->slots, x->nslots, g->first);
    int rest_pop = kit_popup(d, (qrect){ 176, 122, 195, 460 }, "Remaining from:", x->slots, x->nslots, g->slot);
    static const char *const dests[2] = { "Printer", "File" };
    int dest_pop = kit_popup(d, (qrect){ 204, 20, 223, 250 }, "Destination:", dests, 2, g->dest);
    int hit;
    for (;;) {
        kit_set_value(d, 7, g->collate);
        kit_set_value(d, 9, !g->range);
        kit_set_value(d, 10, g->range);
        kit_set_value(d, 15, !g->first_from);
        kit_set_value(d, 16, g->first_from);
        kit_popup_dim(all_pop, g->first_from);
        kit_popup_dim(first_pop, !g->first_from);
        kit_popup_dim(rest_pop, !g->first_from);
        hit = kit_run(d, 1, 2);
        if (panel_hit(&hit, panel_pop, LW_PANEL_GENERAL))
            break;
        if (hit == 7)
            g->collate = !g->collate;
        else if (hit == 9 || hit == 10)
            g->range = hit == 10;
        else if (hit == 11 || hit == 13)
            g->range = true;
        else if (hit == 15 || hit == 16)
            g->first_from = hit == 16;
        else if (hit == 1000 + all_pop)
            kit_popup_set(rest_pop, kit_popup_value(all_pop));
        else if (hit == 1000 + rest_pop)
            kit_popup_set(all_pop, kit_popup_value(rest_pop));
        else if (hit == 1000 + dest_pop && (kit_popup_value(dest_pop) == 1) != (g->dest == 1)) {
            /* the default button says Save for a file */
            g->dest = kit_popup_value(dest_pop);
            gaddr h = tb_NewPtr(4, false, true), r = tb_NewPtr(8, false, true), t = tb_NewPtr(2, false, true);
            if (h && r && t) {
                tb_GetDialogItem(d, 1, t, h, r);
                if (rd32(h))
                    tb_SetControlTitle(rd32(h), kit_pstr(g->dest == 1 ? "Save" : "Print"));
            }
            tb_DisposePtr(h);
            tb_DisposePtr(r);
            tb_DisposePtr(t);
        }
    }
    kit_get_text(d, 6, g->copies, sizeof g->copies);
    kit_get_text(d, 11, g->from, sizeof g->from);
    kit_get_text(d, 13, g->to, sizeof g->to);
    g->slot = kit_popup_value(g->first_from ? rest_pop : all_pop);
    g->first = kit_popup_value(first_pop);
    g->dest = kit_popup_value(dest_pop);
    kit_close(d, port);
    return hit;
}

/* Background Printing: in the foreground (no spool file) or the
 * background, and when: urgent (before the others waiting), normal, at a
 * time, or put on hold (PrintMonitor's Resume prints it). */
static int background_panel(job_ctx *x)
{
    char hm[16] = "", date[16] = "";
    uint32_t now = mac_now(), at = opts.print_time == LW_TIME_AT && opts.print_at ? opts.print_at : now + 3600;
    gaddr dt = tb_NewPtr(16, false, true);
    if (dt) {
        tb_SecondsToDate(at, dt);
        snprintf(hm, sizeof hm, "%d:%02d", rd16(dt + 6), rd16(dt + 8));
        snprintf(date, sizeof date, "%d/%d/%d", rd16(dt + 2), rd16(dt + 4), rd16(dt));
    }
    kit_item items[] = {
        { 72, 20, 88, 100, KIT_STATIC, "Print in:" },                      /* 5 */
        { 72, 104, 88, 320, KIT_RADIO, "Foreground (no spool file)" },     /* 6 */
        { 94, 104, 110, 220, KIT_RADIO, "Background" },                    /* 7 */
        { 124, 20, 140, 100, KIT_STATIC, "Print Time:" },                  /* 8 */
        { 124, 104, 140, 180, KIT_RADIO, "Urgent" },                       /* 9 */
        { 146, 104, 162, 180, KIT_RADIO, "Normal" },                       /* 10 */
        { 168, 104, 184, 180, KIT_RADIO, "Print at:" },                    /* 11 */
        { 168, 186, 184, 240, KIT_EDIT, hm },                              /* 12 */
        { 168, 250, 184, 340, KIT_EDIT, date },                            /* 13 */
        { 190, 104, 206, 300, KIT_RADIO, "Put Document on Hold" },         /* 14 */
    };
    int panel_pop, height = 254;
    gaddr port = qd_port();
    gaddr d = panel_dialog(x, items, 10, height, &panel_pop, LW_PANEL_BACKGROUND);
    if (!d) {
        tb_DisposePtr(dt);
        return 2;
    }
    bool bg = opts.print_in == LW_PRINT_IN_BACKGROUND || (opts.print_in == LW_PRINT_IN_CHOOSER && lw_background());
    int when = opts.print_time;
    int hit;
    for (;;) {
        kit_set_value(d, 6, !bg);
        kit_set_value(d, 7, bg);
        kit_set_value(d, 9, when == LW_TIME_URGENT);
        kit_set_value(d, 10, when == LW_TIME_NORMAL);
        kit_set_value(d, 11, when == LW_TIME_AT);
        kit_set_value(d, 14, when == LW_TIME_HOLD);
        for (int i = 9; i <= 14; i++)
            kit_enable(d, i, bg);
        hit = kit_run(d, 1, 2);
        if (panel_hit(&hit, panel_pop, LW_PANEL_BACKGROUND))
            break;
        if (hit == 6 || hit == 7) {
            bg = hit == 7;
            opts.print_in = bg ? LW_PRINT_IN_BACKGROUND : LW_PRINT_IN_FOREGROUND;
        } else if (hit == 9 || hit == 10 || hit == 11 || hit == 14) {
            when = hit == 9 ? LW_TIME_URGENT : hit == 10 ? LW_TIME_NORMAL : hit == 11 ? LW_TIME_AT : LW_TIME_HOLD;
        } else if (hit == 12 || hit == 13) {
            when = LW_TIME_AT;
        }
    }
    opts.print_time = when;
    if (when == LW_TIME_AT && dt) {
        /* the time and date typed: h:mm, m/d/y */
        char t[16], dd[16];
        kit_get_text(d, 12, t, sizeof t);
        kit_get_text(d, 13, dd, sizeof dd);
        int h = 0, mi = 0, mo = rd16(dt + 2), da = rd16(dt + 4), y = rd16(dt);
        sscanf(t, "%d:%d", &h, &mi);
        sscanf(dd, "%d/%d/%d", &mo, &da, &y);
        if (y < 100)
            y += y < 40 ? 2000 : 1900;
        wr16(dt, (uint16_t)y);
        wr16(dt + 2, (uint16_t)mo);
        wr16(dt + 4, (uint16_t)da);
        wr16(dt + 6, (uint16_t)h);
        wr16(dt + 8, (uint16_t)mi);
        wr16(dt + 10, 0);
        uint32_t secs = 0;
        tb_DateToSeconds(dt, &secs);
        opts.print_at = secs;
    }
    tb_DisposePtr(dt);
    kit_close(d, port);
    return hit;
}

/* The ColorSync profiles in the System Folder (ColorSync Profiles, or
 * Preferences:ColorSync Profiles before ColorSync 2.5): their names. */
static const char *const profile_dirs[2] = { "ColorSync Profiles", "Preferences/ColorSync Profiles" };

/* (its real path, as the File Manager lists by) */
static void profile_dir(int w, char *out, size_t size)
{
    char given[1024], real[PATH_MAX];
    da_system_path(NULL, profile_dirs[w], given, sizeof given);
    snprintf(out, size, "%s", realpath(given, real) ? real : given);
}

static int profiles(char (*out)[64], int max)
{
    int n = 0;
    for (int w = 0; w < 2 && n < max; w++) {
        char dir[1024];
        profile_dir(w, dir, sizeof dir);
        fm_menu_entry e[32];
        int k = fm_menu_folder(dir, e, 32);
        for (int i = 0; i < k && n < max; i++)
            if (!e[i].folder)
                snprintf(out[n++], sizeof out[0], "%s", e[i].name);
    }
    return n;
}

bool lw_profile_path(const char *name, char *out, size_t size)
{
    if (!name || !name[0])
        return false;
    for (int w = 0; w < 2; w++) {
        char dir[1024];
        profile_dir(w, dir, sizeof dir);
        fm_menu_entry e[32];
        int k = fm_menu_folder(dir, e, 32);
        for (int i = 0; i < k; i++)
            if (!e[i].folder && !strcmp(e[i].name, name)) {
                snprintf(out, size, "%s", e[i].path);
                return true;
            }
    }
    return false;
}

static int color_panel(job_ctx *x)
{
    int panel_pop, height = 210;
    gaddr port = qd_port();
    gaddr d = panel_dialog(x, NULL, 0, height, &panel_pop, LW_PANEL_COLOR);
    if (!d)
        return 2;
    static const char *const modes[5] = { "Black and White", "Grayscale", "Color/Grayscale", "ColorSync Color Matching",
                                          "PostScript Color Matching" };
    int mode_pop = kit_popup(d, (qrect){ 68, 20, 87, 360 }, "Print:", modes, 5, layout.color);
    /* PostScript Color Matching wants a Level 2 printer */
    if (x->p->level < 2)
        kit_popup_enable(mode_pop, LW_COLOR_POSTSCRIPT, false);
    static const char *const intents[5] = { "Auto selection", "Perceptual matching", "Relative colorimetric",
                                            "Saturation matching", "Absolute colorimetric" };
    int intent_pop = kit_popup(d, (qrect){ 100, 20, 119, 360 }, "Intent:", intents, 5, layout.intent);
    char names[17][64];
    snprintf(names[0], sizeof names[0], "Printer\xD5s Default");
    int np = 1 + profiles(names + 1, 16), psel = 0;
    const char *pn[17];
    for (int i = 0; i < np; i++) {
        pn[i] = names[i];
        if (i && !strcmp(names[i], layout.profile))
            psel = i;
    }
    int profile_pop = kit_popup(d, (qrect){ 132, 20, 151, 360 }, "Printer Profile:", pn, np, psel);
    int hit;
    for (;;) {
        int m = kit_popup_value(mode_pop);
        bool matching = m == LW_COLOR_COLORSYNC || m == LW_COLOR_POSTSCRIPT;
        kit_popup_dim(intent_pop, !matching);
        kit_popup_dim(profile_pop, !matching);
        hit = kit_run(d, 1, 2);
        layout.color = kit_popup_value(mode_pop);
        layout.intent = kit_popup_value(intent_pop);
        int pv = kit_popup_value(profile_pop);
        snprintf(layout.profile, sizeof layout.profile, "%s", pv > 0 && pv < np ? names[pv] : "");
        if (panel_hit(&hit, panel_pop, LW_PANEL_COLOR))
            break;
    }
    kit_close(d, port);
    return hit;
}

/* Cover Page: none, before the document or after it, and its own paper
 * source. */
static int cover_panel(job_ctx *x)
{
    kit_item items[] = {
        { 72, 20, 88, 140, KIT_STATIC, "Print Cover Page:" },   /* 5 */
        { 72, 144, 88, 220, KIT_RADIO, "None" },                /* 6 */
        { 94, 144, 110, 300, KIT_RADIO, "Before Document" },    /* 7 */
        { 116, 144, 132, 300, KIT_RADIO, "After Document" },    /* 8 */
    };
    int panel_pop, height = 254;
    gaddr port = qd_port();
    gaddr d = panel_dialog(x, items, 4, height, &panel_pop, LW_PANEL_COVER);
    if (!d)
        return 2;
    const char *srcs[PPD_MAX_CHOICES + 2];
    srcs[0] = "Same as document";
    for (int i = 1; i < x->nslots; i++)
        srcs[i] = x->slots[i];
    int src_pop = kit_popup(d, (qrect){ 148, 20, 167, 400 }, "Cover Page Paper Source:", srcs, x->nslots,
                            slot_index(x, opts.cover_slot));
    static const char *const kinds[1] = { "Default Cover Page" };
    kit_popup(d, (qrect){ 176, 20, 195, 400 }, "", kinds, 1, 0);
    int cover = job.cover, hit;
    for (;;) {
        for (int i = 0; i < 3; i++)
            kit_set_value(d, 6 + i, cover == i);
        kit_popup_dim(src_pop, cover == LW_COVER_NONE);
        hit = kit_run(d, 1, 2);
        if (panel_hit(&hit, panel_pop, LW_PANEL_COVER))
            break;
        if (hit >= 6 && hit <= 8)
            cover = hit - 6;
    }
    job.cover = cover;
    int v = kit_popup_value(src_pop);
    slot_name(x, v, opts.cover_slot, sizeof opts.cover_slot);
    kit_close(d, port);
    return hit;
}

/* Font Settings: how fonts the printer hasn't are sent (as outlines of
 * Type 42, TrueType's form, or Type 1's way, drawn from the outlines),
 * and whether the printer's own are used. */
static int fonts_panel(job_ctx *x)
{
    kit_item items[] = {
        { 72, 20, 88, 300, KIT_CHECK, "Annotate Font Keys" },             /* 5 */
        { 104, 20, 120, 300, KIT_STATIC, "Font Downloading" },            /* 6 */
        { 128, 30, 144, 150, KIT_STATIC, "Preferred Format:" },           /* 7 */
        { 128, 152, 144, 220, KIT_RADIO, "Type 1" },                      /* 8 */
        { 128, 224, 144, 310, KIT_RADIO, "TrueType" },                    /* 9 */
        { 150, 30, 166, 300, KIT_CHECK, "Always download needed fonts" }, /* 10 */
        { 172, 30, 188, 300, KIT_CHECK, "Never generate Type 42 format" },/* 11 */
        { 172, 362, 188, 452, KIT_BUTTON, "Use Defaults" },               /* 12 */
    };
    int panel_pop, height = 240;
    gaddr port = qd_port();
    gaddr d = panel_dialog(x, items, 8, height, &panel_pop, LW_PANEL_FONTS);
    if (!d)
        return 2;
    int hit;
    for (;;) {
        kit_set_value(d, 5, opts.annotate_fonts);
        kit_set_value(d, 8, !opts.truetype_preferred);
        kit_set_value(d, 9, opts.truetype_preferred);
        kit_set_value(d, 10, opts.always_download);
        kit_set_value(d, 11, opts.never_type42);
        hit = kit_run(d, 1, 2);
        if (panel_hit(&hit, panel_pop, LW_PANEL_FONTS))
            break;
        if (hit == 5)
            opts.annotate_fonts = !opts.annotate_fonts;
        else if (hit == 8 || hit == 9)
            opts.truetype_preferred = hit == 9;
        else if (hit == 10)
            opts.always_download = !opts.always_download;
        else if (hit == 11)
            opts.never_type42 = !opts.never_type42;
        else if (hit == 12)
            opts.annotate_fonts = opts.truetype_preferred = opts.always_download = opts.never_type42 = false;
    }
    kit_close(d, port);
    return hit;
}

/* The PPD's options as pop-ups, from the k-th to the n-th of x's. */
static int options_panel(job_ctx *x, int panel, int from, int to, const char *title)
{
    const ppd_file *p = x->p;
    int top = 96, n = to - from, height = top + n * 26 + 60;
    if (height < 210)
        height = 210;
    kit_item items[] = { { 68, 20, 84, 400, KIT_STATIC, n ? title : "No options." } };
    int panel_pop;
    gaddr port = qd_port();
    gaddr d = panel_dialog(x, items, 1, height, &panel_pop, panel);
    if (!d)
        return 2;
    int pops[16];
    for (int k = from; k < to; k++) {
        const ppd_ui *u = &p->ui[x->opts[k]];
        const char *names[PPD_MAX_CHOICES];
        for (int j = 0; j < u->nchoices; j++)
            names[j] = u->choices[j].text;
        qrect r = { (int16_t)(top + (k - from) * 26), 30, (int16_t)(top + 19 + (k - from) * 26), 440 };
        pops[k - from] = kit_popup(d, r, u->text, names, u->nchoices, x->g.opt[k]);
        for (int j = 0; j < u->nchoices; j++)
            if (!offered(p, u->key, u->choices[j].name, x->cfg.installed))
                kit_popup_enable(pops[k - from], j, false);
    }
    int hit;
    for (;;) {
        hit = kit_run(d, 1, 2);
        for (int k = from; k < to; k++)
            if (kit_popup_value(pops[k - from]) >= 0)
                x->g.opt[k] = kit_popup_value(pops[k - from]);
        if (panel_hit(&hit, panel_pop, panel))
            break;
    }
    kit_close(d, port);
    return hit;
}

/* Job Logging: what a PostScript error the printer reports does (nothing
 * more, a summary on the screen, or a page saying where it happened),
 * and the job's documentation: a copy of its PostScript and a log of it,
 * in the folder chosen. */
static void log_folder(char *out, size_t size)
{
    if (opts.log_folder[0])
        snprintf(out, size, "%s", opts.log_folder);
    else
        da_system_path(NULL, "Preferences/LaserWriter 8 Job Documentation", out, size);
}

static int logging_panel(job_ctx *x)
{
    char where[PATH_MAX], shown[64];
    log_folder(where, sizeof where);
    const char *base = strrchr(where, '/');
    uint8_t mac[64];
    size_t mn = utf8_to_macroman(base ? base + 1 : where, mac, 60);
    snprintf(shown, sizeof shown, "%.*s", (int)mn, (const char *)mac);
    kit_item items[] = {
        { 68, 20, 84, 240, KIT_STATIC, "If there is a PostScript\xAA error:" }, /* 5 */
        { 88, 30, 104, 230, KIT_RADIO, "No special reporting" },              /* 6 */
        { 108, 30, 124, 230, KIT_RADIO, "Summarize on screen" },              /* 7 */
        { 128, 30, 144, 230, KIT_RADIO, "Print detailed report" },            /* 8 */
        { 156, 20, 172, 230, KIT_STATIC, "Job Documentation" },               /* 9 */
        { 176, 30, 192, 230, KIT_CHECK, "Generate Job Copy" },                /* 10 */
        { 196, 30, 212, 230, KIT_CHECK, "Generate Job Log" },                 /* 11 */
        { 68, 264, 84, 460, KIT_STATIC, "Job Documentation Folder" },         /* 12 */
        { 92, 274, 124, 460, KIT_STATIC, shown },                             /* 13 */
        { 196, 333, 212, 396, KIT_BUTTON, "Change\xC9" },                     /* 14 */
    };
    int panel_pop, height = 264;
    gaddr port = qd_port();
    gaddr d = panel_dialog(x, items, 10, height, &panel_pop, LW_PANEL_LOGGING);
    if (!d)
        return 2;
    int hit;
    for (;;) {
        for (int i = 0; i < 3; i++)
            kit_set_value(d, 6 + i, opts.errors == i);
        kit_set_value(d, 10, opts.job_copy);
        kit_set_value(d, 11, opts.job_log);
        hit = kit_run(d, 1, 2);
        if (panel_hit(&hit, panel_pop, LW_PANEL_LOGGING))
            break;
        if (hit >= 6 && hit <= 8)
            opts.errors = hit - 6;
        else if (hit == 10)
            opts.job_copy = !opts.job_copy;
        else if (hit == 11)
            opts.job_log = !opts.job_log;
        else if (hit == 14) {
            machine_file_request rq;
            memset(&rq, 0, sizeof rq);
            rq.folders = true;
            snprintf(rq.prompt, sizeof rq.prompt, "Job documentation folder:");
            char path[PATH_MAX];
            if (stdfile_request(&rq, path, sizeof path)) {
                snprintf(opts.log_folder, sizeof opts.log_folder, "%s", path);
                base = strrchr(path, '/');
                mn = utf8_to_macroman(base ? base + 1 : path, mac, 60);
                snprintf(shown, sizeof shown, "%.*s", (int)mn, (const char *)mac);
                kit_set_text(d, 13, shown);
            }
        }
    }
    kit_close(d, port);
    return hit;
}

static const int per_sheet_of[] = { 1, 2, 4, 6, 9, 16, 0, 4, 6, 9, 16 };

static int layout_panel(job_ctx *x)
{
    kit_item items[] = {
        { 104, 20, 120, 150, KIT_STATIC, "Layout Direction:" }, /* 5 */
        { 104, 152, 120, 270, KIT_RADIO, "Left to Right" },     /* 6 */
        { 104, 274, 120, 400, KIT_RADIO, "Right to Left" },     /* 7 */
    };
    int panel_pop, height = 210;
    gaddr port = qd_port();
    gaddr d = panel_dialog(x, items, 3, height, &panel_pop, LW_PANEL_LAYOUT);
    if (!d)
        return 2;
    static const char *const sheets[11] = { "1", "2", "4", "6", "9", "16", "-", "4 (Down Before Across)",
                                            "6 (Down Before Across)", "9 (Down Before Across)",
                                            "16 (Down Before Across)" };
    int sel = 0;
    for (int i = 0; i < 11; i++)
        if (per_sheet_of[i] == layout.per_sheet && (i > 6) == layout.down_first && (i > 0 || !layout.down_first))
            sel = i;
    int sheet_pop = kit_popup(d, (qrect){ 68, 20, 87, 330 }, "Pages per sheet:", sheets, 11, sel);
    kit_popup_enable(sheet_pop, 6, false);
    static const char *const borders[7] = { "none", "-", "Single hairline", "Single thin line", "-",
                                            "Double hairline", "Double thin line" };
    static const int border_item[] = { 0, 2, 3, 5, 6 };
    int border_pop = kit_popup(d, (qrect){ 136, 20, 155, 330 }, "Border:", borders, 7, border_item[layout.border]);
    kit_popup_enable(border_pop, 1, false);
    kit_popup_enable(border_pop, 4, false);
    int hit;
    for (;;) {
        bool one = layout.per_sheet <= 1;
        kit_set_value(d, 6, !layout.right_to_left);
        kit_set_value(d, 7, layout.right_to_left);
        kit_enable(d, 6, !one);
        kit_enable(d, 7, !one);
        hit = kit_run(d, 1, 2);
        int v = kit_popup_value(sheet_pop);
        if (v >= 0 && v < 11 && per_sheet_of[v]) {
            layout.per_sheet = per_sheet_of[v];
            layout.down_first = v > 6;
        }
        int b = kit_popup_value(border_pop);
        layout.border = b <= 0 ? LW_BORDER_NONE : b == 2 ? LW_BORDER_HAIRLINE : b == 3 ? LW_BORDER_THIN
                      : b == 5 ? LW_BORDER_DOUBLE_HAIRLINE : LW_BORDER_DOUBLE_THIN;
        if (panel_hit(&hit, panel_pop, LW_PANEL_LAYOUT))
            break;
        if (hit == 6 || hit == 7)
            layout.right_to_left = hit == 7;
    }
    kit_close(d, port);
    return hit;
}

/* Save as File: the format (a PostScript job, EPS with a Mac preview, a
 * PICT one or none, or PDF), the PostScript's level, ASCII or binary
 * data, and the fonts it carries. */
static const int format_of[5] = { LW_FILE_PS, LW_FILE_EPS_STANDARD, LW_FILE_EPS_ENHANCED, LW_FILE_EPS, LW_FILE_PDF };

static int file_panel(job_ctx *x)
{
    kit_item items[] = {
        { 104, 20, 120, 148, KIT_STATIC, "PostScript\xAA Level:" }, /* 5 */
        { 104, 152, 120, 300, KIT_RADIO, "Level 1 Compatible" },    /* 6 */
        { 124, 152, 140, 300, KIT_RADIO, "Level 2 and 3" },         /* 7 */
        { 148, 20, 164, 148, KIT_STATIC, "Data Format:" },          /* 8 */
        { 148, 152, 164, 220, KIT_RADIO, "ASCII" },                 /* 9 */
        { 168, 152, 184, 220, KIT_RADIO, "Binary" },                /* 10 */
    };
    int panel_pop, height = 262;
    gaddr port = qd_port();
    gaddr d = panel_dialog(x, items, 6, height, &panel_pop, LW_PANEL_FILE);
    if (!d)
        return 2;
    static const char *const formats[5] = { "PostScript Job", "EPS Mac Standard Preview", "EPS Mac Enhanced Preview",
                                            "EPS No Preview", "Acrobat PDF" };
    int fsel = 0;
    for (int i = 0; i < 5; i++)
        if (format_of[i] == x->g.format)
            fsel = i;
    int format_pop = kit_popup(d, (qrect){ 68, 20, 87, 400 }, "Format:", formats, 5, fsel);
    static const char *const fonts[4] = { "None", "All", "All But Standard 13", "All But Fonts in PPD file" };
    int font_pop = kit_popup(d, (qrect){ 196, 20, 215, 400 }, "Font Inclusion:", fonts, 4, opts.font_inclusion);
    int level = opts.ps_level ? opts.ps_level : x->p->level >= 2 ? 2 : 1, hit;
    for (;;) {
        bool ps = format_of[kit_popup_value(format_pop) >= 0 ? kit_popup_value(format_pop) : 0] != LW_FILE_PDF;
        kit_set_value(d, 6, level < 2);
        kit_set_value(d, 7, level >= 2);
        kit_set_value(d, 9, !opts.binary);
        kit_set_value(d, 10, opts.binary);
        for (int i = 6; i <= 10; i++)
            kit_enable(d, i, ps);
        kit_popup_dim(font_pop, !ps);
        hit = kit_run(d, 1, 2);
        int fv = kit_popup_value(format_pop);
        x->g.format = format_of[fv >= 0 && fv < 5 ? fv : 0];
        opts.font_inclusion = kit_popup_value(font_pop) >= 0 ? kit_popup_value(font_pop) : 0;
        if (panel_hit(&hit, panel_pop, LW_PANEL_FILE))
            break;
        if (hit == 6 || hit == 7)
            level = hit == 7 ? 2 : 1;
        else if (hit == 9 || hit == 10)
            opts.binary = hit == 10;
    }
    opts.ps_level = level;
    kit_close(d, port);
    return hit;
}

bool lw_job_dialog(gaddr h)
{
    job_ctx x;
    memset(&x, 0, sizeof x);
    const ppd_file *p = x.p = lw_current_ppd(&x.cfg);
    if (!p || !h || !rd32(h))
        return false;
    load_settings();
    gaddr rec = rd32(h);
    char nbp[200] = "";
    chooser_laserwriter(nbp, sizeof nbp);
    char *colon = strchr(nbp, ':');
    snprintf(x.printer, sizeof x.printer, "Printer: \xD2%.*s\xD3", colon ? (int)(colon - nbp) : 60, nbp);
    /* the imaging options first, then the printer's others */
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < p->nui && x.nopt < 16; i++)
            if (option_ui(&p->ui[i]) && imaging_ui(&p->ui[i]) == !pass) {
                x.opts[x.nopt++] = i;
                if (!pass)
                    x.nimaging++;
            }
    /* Paper Source: the PPD's input slots, or only automatic */
    x.slot = ppd_find_ui(p, "InputSlot");
    x.manual = ppd_find_ui(p, "ManualFeed");
    x.slots[x.nslots++] = "Auto Select";
    for (int i = 0; x.slot && i < x.slot->nchoices; i++)
        if (offered(p, "InputSlot", x.slot->choices[i].name, x.cfg.installed))
            x.slots[x.nslots++] = x.slot->choices[i].text;
    x.has_manual = x.manual && ppd_find_choice(x.manual, "True") >= 0;
    if (x.has_manual) /* LaserWriter 8's last: the manual feed slot, one sheet at a time */
        x.slots[x.nslots++] = "Manual Feed";
    general *g = &x.g;
    snprintf(g->copies, sizeof g->copies, "1");
    g->collate = opts.collate;
    g->first_from = opts.first_slot[0] != 0;
    g->first = slot_index(&x, opts.first_slot);
    g->format = job.format;
    for (int k = 0; k < x.nopt; k++) {
        const ppd_ui *u = &p->ui[x.opts[k]];
        int def = ppd_find_choice(u, u->def);
        g->opt[k] = def >= 0 ? def : 0;
    }
    lw_layout was = layout;
    lw_options was_opts = opts;
    int was_cover = job.cover;
    int panel = last_panel, hit;
    for (;;) {
        switch (panel) {
        case LW_PANEL_BACKGROUND: hit = background_panel(&x); break;
        case LW_PANEL_COLOR: hit = color_panel(&x); break;
        case LW_PANEL_COVER: hit = cover_panel(&x); break;
        case LW_PANEL_FONTS: hit = fonts_panel(&x); break;
        case LW_PANEL_IMAGING: hit = options_panel(&x, panel, 0, x.nimaging, "Imaging Options:"); break;
        case LW_PANEL_LOGGING: hit = logging_panel(&x); break;
        case LW_PANEL_LAYOUT: hit = layout_panel(&x); break;
        case LW_PANEL_FILE: hit = file_panel(&x); break;
        case LW_PANEL_OPTIONS: hit = options_panel(&x, panel, x.nimaging, x.nopt, "Printer Specific Options:"); break;
        default: hit = general_panel(&x); break;
        }
        if (hit >= 0 || g_cpu->halted)
            break;
        panel = last_panel = -1 - hit;
    }
    bool ok = hit == 1;
    if (!ok) {
        layout = was; /* Cancel: as they were */
        opts = was_opts;
        job.cover = was_cover;
        return false;
    }
    int copies = atoi(g->copies);
    if (copies < 1)
        copies = 1;
    if (copies > 999)
        copies = 999;
    int first = 1, last = 9999;
    if (g->range) {
        first = atoi(g->from) > 0 ? atoi(g->from) : 1;
        last = atoi(g->to) > 0 ? atoi(g->to) : 9999;
        if (last < first)
            last = first;
    }
    wr16(rec + 62, (uint16_t)first);
    wr16(rec + 64, (uint16_t)last);
    wr16(rec + 66, (uint16_t)copies);
    opts.collate = g->collate;
    job.choices[0] = 0;
    char slot[PPD_NAME];
    slot_name(&x, g->slot, slot, sizeof slot);
    if (!strcmp(slot, "ManualFeed"))
        add_choice(job.choices, sizeof job.choices, "ManualFeed", "True");
    else if (slot[0])
        add_choice(job.choices, sizeof job.choices, "InputSlot", slot);
    if (g->first_from)
        slot_name(&x, g->first, opts.first_slot, sizeof opts.first_slot);
    else
        opts.first_slot[0] = 0;
    for (int k = 0; k < x.nopt; k++) {
        const ppd_ui *u = &p->ui[x.opts[k]];
        int v = g->opt[k];
        if (v >= 0 && v < u->nchoices)
            add_choice(job.choices, sizeof job.choices, u->key, u->choices[v].name);
    }
    job.chosen = true;
    job_laid_out = true;
    job.to_file = g->dest == 1;
    job.format = g->format;
    job.file[0] = 0;
    LOGF(LOG_TRAPS, "  LaserWriter Print: %d copies, pages %d to %d, %s; %d a sheet, colour %d\n", copies, first, last,
         job.to_file ? "to a file" : "to the printer", layout.per_sheet, layout.color);
    if (job.to_file) {
        /* Create File: the PostScript's name and place */
        machine_file_request rq;
        memset(&rq, 0, sizeof rq);
        rq.save = true;
        snprintf(rq.prompt, sizeof rq.prompt, "Create File:");
        bool eps = job.format == LW_FILE_EPS || job.format == LW_FILE_EPS_STANDARD || job.format == LW_FILE_EPS_ENHANCED;
        snprintf(rq.default_name, sizeof rq.default_name, "%s",
                 job.format == LW_FILE_PDF ? "Print.pdf" : eps ? "Print.eps" : "PostScript\xE2\x84\xA2 File");
        if (!stdfile_request(&rq, job.file, sizeof job.file)) {
            job.to_file = false;
            ok = false;
        }
    }
    return ok;
}

void lw_job_choose_layout(const lw_layout *l)
{
    layout = *l;
    if (layout.per_sheet != 1 && layout.per_sheet != 2 && layout.per_sheet != 4 && layout.per_sheet != 6 &&
        layout.per_sheet != 9 && layout.per_sheet != 16)
        layout.per_sheet = 1;
    job_laid_out = true;
}

bool lw_job_layout(lw_layout *l)
{
    if (!job_laid_out)
        return false;
    *l = layout;
    return layout.per_sheet > 1 || layout.border != LW_BORDER_NONE || layout.color != LW_COLOR_COLOR;
}

void lw_job_get_options(lw_options *o)
{
    load_settings();
    *o = opts;
}

void lw_job_set_options(const lw_options *o)
{
    opts_loaded = true;
    opts = *o;
}

bool lw_job_to_file(char *path, size_t size)
{
    if (!job.to_file || !job.file[0])
        return false;
    snprintf(path, size, "%s", job.file);
    return true;
}

int lw_job_file_format(void) { return job.to_file ? job.format : LW_FILE_PS; }

void lw_job_choose_extras(int cover, int format, const char *file)
{
    job.chosen = true;
    job.cover = cover;
    job.format = format;
    job.to_file = file && file[0];
    snprintf(job.file, sizeof job.file, "%s", file ? file : "");
}
int lw_job_cover(void) { return job.chosen ? job.cover : LW_COVER_NONE; }

void lw_job_log_folder(char *out, size_t size) { log_folder(out, size); }

void lw_job_done(void)
{
    job.chosen = job.to_file = false;
    job_laid_out = false;
    job.choices[0] = job.file[0] = 0;
    job.format = LW_FILE_PS;
    job.cover = LW_COVER_NONE;
    /* a time is the job's alone */
    opts.print_time = LW_TIME_NORMAL;
    opts.print_at = 0;
}

/* ---- Resolutions and the job's features ---- */

int lw_resolutions(int16_t *out, int max)
{
    const ppd_file *p = lw_current_ppd(NULL);
    if (!p)
        return 0;
    int n = 0;
    for (int i = 0; i < p->nres && n < max; i++)
        out[n++] = (int16_t)p->res[i];
    return n;
}

typedef struct {
    double order;
    char key[PPD_NAME], opt[PPD_NAME];
} feature;

static int by_order(const void *a, const void *b)
{
    double x = ((const feature *)a)->order, y = ((const feature *)b)->order;
    return x < y ? -1 : x > y;
}

static void choice_of(const char *lines, const char *key, char *out, size_t size)
{
    out[0] = 0;
    size_t kl = strlen(key);
    for (const char *s = lines; s && *s;) {
        const char *e = strchr(s, '\n');
        size_t n = e ? (size_t)(e - s) : strlen(s);
        if (n > kl && !memcmp(s, key, kl) && s[kl] == '=') {
            size_t vn = n - kl - 1 < size - 1 ? n - kl - 1 : size - 1;
            memcpy(out, s + kl + 1, vn);
            out[vn] = 0;
        }
        s = e ? e + 1 : s + n;
    }
}

char *lw_job_features(gaddr hprint)
{
    lw_config cfg;
    const ppd_file *p = lw_current_ppd(&cfg);
    if (!p)
        return NULL;
    feature *f = bb_malloc(sizeof *f * PPD_MAX_UI, BB_BYTES);
    if (!f)
        return NULL;
    int nf = 0;
    gaddr rec = hprint && rd32(hprint) ? rd32(hprint) : 0;
    for (int i = 0; i < p->nui; i++) {
        const ppd_ui *u = &p->ui[i];
        if (u->installable || !strcmp(u->key, "PageRegion") || !strcmp(u->section, "JCLSetup") ||
            !strcmp(u->section, "ExitServer"))
            continue;
        char opt[PPD_NAME] = "";
        if (!strcmp(u->key, "PageSize")) {
            const ppd_paper *pp = rec ? paper_of(p, rec) : ppd_find_paper(p, p->default_paper);
            if (pp)
                snprintf(opt, sizeof opt, "%s", pp->name);
        } else {
            choice_of(job.choices, u->key, opt, sizeof opt);
            /* what was not chosen is the printer's default, left as it is */
            if (!opt[0])
                continue;
        }
        if (!opt[0] || ppd_find_choice(u, opt) < 0)
            continue;
        f[nf].order = u->order;
        snprintf(f[nf].key, sizeof f[nf].key, "%s", u->key);
        snprintf(f[nf].opt, sizeof f[nf].opt, "%s", opt);
        nf++;
    }
    qsort(f, (size_t)nf, sizeof *f, by_order);
    size_t cap = 1024, len = 0;
    char *out = bb_malloc(cap, BB_BYTES);
    if (out)
        out[0] = 0;
    for (int i = 0; i < nf && out; i++) {
        char *code = ppd_value(p, f[i].key, f[i].opt);
        if (!code)
            continue;
        size_t need = strlen(code) + strlen(f[i].key) + strlen(f[i].opt) + 80;
        if (len + need >= cap) {
            cap = (len + need) * 2;
            char *g = bb_realloc(out, cap, BB_BYTES);
            if (!g) {
                bb_free(code);
                break;
            }
            out = g;
        }
        /* (a PPD's lines end in returns; the PostScript's in line feeds) */
        for (char *c = code; *c; c++)
            if (*c == '\r')
                *c = '\n';
        len += (size_t)snprintf(out + len, cap - len, "[{\n%%%%BeginFeature: *%s %s\n%s\n%%%%EndFeature\n} stopped cleartomark\n",
                                f[i].key, f[i].opt, code);
        bb_free(code);
    }
    bb_free(f);
    return out;
}

/* ---- The job as the dialogs made it ---- */

/* A choice's PostScript from the PPD as a feature (in a stopped context,
 * as the job's), malloc'd; NULL when the PPD has none. */
static char *feature_code(const ppd_file *p, const char *key, const char *opt)
{
    char *code = ppd_value(p, key, opt);
    if (!code)
        return NULL;
    for (char *c = code; *c; c++)
        if (*c == '\r')
            *c = '\n';
    size_t need = strlen(code) + strlen(key) + strlen(opt) + 80;
    char *out = bb_malloc(need, BB_BYTES);
    if (out)
        snprintf(out, need, "[{\n%%%%BeginFeature: *%s %s\n%s\n%%%%EndFeature\n} stopped cleartomark\n", key, opt, code);
    bb_free(code);
    return out;
}

/* A paper source's code: a slot, or the manual feed. */
static char *slot_code(const ppd_file *p, const char *slot)
{
    if (!strcmp(slot, "ManualFeed"))
        return feature_code(p, "ManualFeed", "True");
    char *code = feature_code(p, "InputSlot", slot);
    if (code && ppd_find_ui(p, "ManualFeed")) { /* (off again, for a page from a tray) */
        char *off = feature_code(p, "ManualFeed", "False");
        if (off) {
            size_t n = strlen(off) + strlen(code) + 1;
            char *both = bb_malloc(n, BB_BYTES);
            if (both)
                snprintf(both, n, "%s%s", off, code);
            bb_free(off);
            bb_free(code);
            code = both;
        }
    }
    return code;
}

/* The rest of the document's paper source: the job's slot, else the
 * PPD's default. */
static char *rest_code(const ppd_file *p)
{
    char slot[PPD_NAME] = "", manual[8] = "";
    choice_of(job.choices, "InputSlot", slot, sizeof slot);
    choice_of(job.choices, "ManualFeed", manual, sizeof manual);
    if (!strcmp(manual, "True"))
        return slot_code(p, "ManualFeed");
    const ppd_ui *u = ppd_find_ui(p, "InputSlot");
    if (!slot[0] && u)
        snprintf(slot, sizeof slot, "%s", u->def);
    return slot[0] ? slot_code(p, slot) : NULL;
}


struct lw_prepared {
    char *features;
    laid_out *lo;
    machine_print_page *pages;
    char *first, *rest, *cover;
    char *csa, *font_setup, *font_map, *prolog;
};

/* Job Logging's Print detailed report: an error handler that prints a
 * page saying what went wrong, where, and what was on the stack. */
static const char error_handler[] =
    "%%BeginResource: procset BlueBoxErrorHandler\n"
    "errordict begin /handleerror {\n"
    " $error begin newerror {\n"
    "  /newerror false def initgraphics /Courier-Bold findfont 12 scalefont setfont\n"
    "  /bbs {dup type /stringtype ne {{128 string cvs} stopped {pop (--nostringval--)} if} if} bind def\n"
    "  72 720 moveto (PostScript error: ) show errorname bbs show\n"
    "  72 704 moveto (Offending command: ) show /command load bbs show\n"
    "  /Courier findfont 10 scalefont setfont 72 684 moveto (Operand stack:) show\n"
    "  /bby 670 def ostack {bby 72 lt {pop exit} if 90 bby moveto bbs show /bby bby 12 sub def} forall\n"
    "  showpage\n"
    " } if end\n"
    "} bind def end\n"
    "%%EndResource\n";

lw_prepared *lw_job_prepare(machine_print_job *pj, gaddr hprint)
{
    const ppd_file *p = lw_current_ppd(NULL);
    lw_prepared *x = p ? bb_calloc(1, sizeof *x, BB_BYTES) : NULL;
    if (!x)
        return NULL;
    load_settings();
    gaddr rec = hprint && rd32(hprint) ? rd32(hprint) : 0;
    char file[PATH_MAX];
    bool to_file = lw_job_to_file(file, sizeof file);
    int format = lw_job_file_format();
    x->features = lw_job_features(hprint);
    pj->color_ps = p->color;
    pj->ps_level = p->level >= 2 ? 2 : 1;
    if (to_file && format != LW_FILE_PDF) { /* Save as File's */
        if (opts.ps_level)
            pj->ps_level = opts.ps_level;
        pj->ps_binary = opts.binary;
    }
    /* Layout and Color Matching: pages a sheet, borders, the colour, the
     * intent and the printer profile */
    lw_layout lay;
    bool laid = lw_job_layout(&lay);
    if (lay.color == LW_COLOR_COLORSYNC && lay.profile[0] && !lw_profile_path(lay.profile, pj->profile, sizeof pj->profile))
        LOGF(LOG_UNIMPL, "LaserWriter: the printer profile \"%s\" has gone; colours as drawn\n", lay.profile);
    if (laid && (x->lo = print_lay_out(pj, pj->pages, pj->npages, &lay))) {
        int n;
        pj->pages = print_laid_out_pages(x->lo, &n);
        pj->npages = n;
        snprintf(pj->options, sizeof pj->options, "%s", lw_color_option(&lay));
        if (lay.color == LW_COLOR_BW || lay.color == LW_COLOR_GRAY)
            pj->color_ps = false;
        if (pj->ps_level >= 2) { /* PostScript Color Matching: Level 2's */
            char *cf = lw_color_features(&lay);
            if (cf) {
                size_t fl = x->features ? strlen(x->features) : 0;
                char *both = bb_malloc(fl + strlen(cf) + 1, BB_BYTES);
                if (both) {
                    memcpy(both, cf, strlen(cf));
                    memcpy(both + strlen(cf), x->features ? x->features : "", fl + 1);
                    bb_free(x->features);
                    x->features = both;
                }
                bb_free(cf);
            }
            x->csa = lw_color_space(&lay);
            pj->ps_color_space = x->csa;
        }
    }
    pj->features = x->features;
    /* the paper sources: the first page's, then the rest's again; the
     * cover page's */
    if (opts.first_slot[0] || opts.cover_slot[0])
        x->rest = rest_code(p);
    if (opts.first_slot[0] && pj->npages > 0 && (x->pages = bb_malloc(sizeof *x->pages * (size_t)pj->npages, BB_BYTES))) {
        memcpy(x->pages, pj->pages, sizeof *x->pages * (size_t)pj->npages);
        x->first = slot_code(p, opts.first_slot);
        x->pages[0].setup = x->first;
        if (pj->npages > 1)
            x->pages[1].setup = x->rest;
        pj->pages = x->pages;
    }
    if (opts.cover_slot[0])
        x->cover = slot_code(p, opts.cover_slot);
    /* Page Setup's PostScript Options */
    int pso = ps_options(rec);
    pj->flip_h = pso & PSO_FLIP_H;
    pj->flip_v = (pso & PSO_FLIP_V) != 0;
    pj->invert = (pso & PSO_INVERT) != 0;
    pj->precision = (pso & PSO_PRECISION) != 0;
    pj->fonts_per_page = (pso & PSO_UNLIMITED) != 0;
    /* the fonts it carries, for PostScript */
    if (!pj->save_pdf && !(to_file && format == LW_FILE_PDF)) {
        print_font_rules r = { to_file, opts.font_inclusion, opts.always_download, opts.truetype_preferred,
                               opts.never_type42, !(pso & PSO_NO_SUBSTITUTE), opts.annotate_fonts, pj->ps_level, p };
        print_fonts(pj, &r, &x->font_setup, &x->font_map);
        pj->font_setup = x->font_setup;
        pj->font_map = x->font_map;
    }
    /* Job Logging's detailed report of a PostScript error */
    if (opts.errors == LW_ERRORS_DETAIL)
        pj->prolog = error_handler;
    return x;
}

const char *lw_job_cover_setup(const lw_prepared *x) { return x ? x->cover : NULL; }
const char *lw_job_rest_setup(const lw_prepared *x) { return x ? x->rest : NULL; }
bool lw_job_collated(void) { return opts.collate; }

void lw_job_release(lw_prepared *x)
{
    if (!x)
        return;
    bb_free(x->features);
    print_layout_free(x->lo);
    bb_free(x->pages);
    bb_free(x->first);
    bb_free(x->rest);
    bb_free(x->cover);
    bb_host_free(x->csa);
    bb_free(x->font_setup);
    bb_free(x->font_map);
    bb_free(x);
}

/* Background Printing's Print Time for the spool file just written:
 * urgent (before the others), at a time, or on hold. */
void lw_job_spooled(const char *path)
{
    if (!path || !path[0])
        return;
    if (opts.print_time == LW_TIME_URGENT)
        spool_set_print_time(path, SPOOL_URGENT);
    else if (opts.print_time == LW_TIME_AT && opts.print_at)
        spool_set_print_time(path, opts.print_at);
    else if (opts.print_time == LW_TIME_HOLD)
        spool_set_print_time(path, SPOOL_HELD);
}

int lw_job_print_in(void)
{
    if (!lw_current_ppd(NULL))
        return LW_PRINT_IN_CHOOSER;
    load_settings();
    return opts.print_in;
}

/* ---- Job Logging ---- */

/* The job documentation: a copy of the job's PostScript and a log of it
 * (who, what, when, where, its pages, fonts and how it went), in Job
 * Logging's folder, named for the document. */
void lw_job_document(const lw_prepared *x, const machine_print_job *pj, const char *ps, size_t len, const char *result)
{
    if (!x || (!opts.job_copy && !opts.job_log))
        return;
    char dir[PATH_MAX];
    log_folder(dir, sizeof dir);
    for (char *c = dir + 1;; c++) /* made when missing */
        if (*c == '/' || !*c) {
            char was = *c;
            *c = 0;
            mkdir(dir, 0755);
            *c = was;
            if (!was)
                break;
        }
    char base[200];
    snprintf(base, sizeof base, "%s", pj->title[0] ? pj->title : "Untitled");
    for (char *c = base; *c; c++)
        if (*c == '/')
            *c = ':';
    char path[PATH_MAX * 2];
    if (opts.job_copy) {
        char *own = NULL;
        if (!ps)
            ps = own = machine_postscript(pj, &len);
        snprintf(path, sizeof path, "%s/%s.ps", dir, base);
        FILE *f = ps ? fopen(path, "wb") : NULL;
        if (f) {
            fwrite(ps, 1, len, f);
            fclose(f);
            uint8_t finfo[16] = { 'T', 'E', 'X', 'T', 'v', 'g', 'r', 'd' };
            fm_set_info(path, finfo, NULL, 0, 0);
        }
        bb_free(own);
    }
    if (opts.job_log) {
        snprintf(path, sizeof path, "%s/%s Log", dir, base);
        FILE *f = fopen(path, "w");
        if (f) {
            char app[64] = "", printer[200] = "", when[64] = "";
            pstr_to_c(LM_CurApName, app, sizeof app);
            chooser_laserwriter(printer, sizeof printer);
            gaddr dt = tb_NewPtr(16, false, true);
            if (dt) {
                tb_SecondsToDate(mac_now(), dt);
                snprintf(when, sizeof when, "%d/%d/%d %d:%02d:%02d", rd16(dt + 2), rd16(dt + 4), rd16(dt), rd16(dt + 6),
                         rd16(dt + 8), rd16(dt + 10));
                tb_DisposePtr(dt);
            }
            char u_app[200], u_printer[400];
            macroman_to_utf8((const uint8_t *)app, strlen(app), u_app, sizeof u_app);
            macroman_to_utf8((const uint8_t *)printer, strlen(printer), u_printer, sizeof u_printer);
            fprintf(f, "Document: %s\nApplication: %s\nUser: %s\nPrinter: %s\nDate: %s\nPages: %d\nCopies: %d\n",
                    pj->title[0] ? pj->title : "Untitled", u_app, g_chooser.user, u_printer, when, pj->npages, pj->copies);
            fprintf(f, "Fonts:\n");
            for (const char *s = pj->font_map; s && *s;) {
                const char *e = strchr(s, '\n');
                size_t n = e ? (size_t)(e - s) : strlen(s);
                const char *name = memchr(s, ' ', n) ? strchr(strchr(s, ' ') + 1, ' ') : NULL;
                if (name && name < s + n)
                    fprintf(f, "  %.*s\n", (int)(s + n - name - 1), name + 1);
                s = e ? e + 1 : s + n;
            }
            fprintf(f, "Result: %s\n", result);
            fclose(f);
            uint8_t finfo[16] = { 'T', 'E', 'X', 'T', 't', 't', 'x', 't' };
            fm_set_info(path, finfo, NULL, 0, 0);
        }
    }
    LOGF(LOG_TRAPS, "  LaserWriter: job documentation for \"%s\" in %s\n", base, dir);
}

/* What the printer said of a PostScript error ("%%[ Error: ...;
 * OffendingCommand: ... ]%%"): with Summarize on screen, an alert
 * saying so; always the log's. */
void lw_job_ps_error(const char *said)
{
    const char *e = said ? strstr(said, "%%[ Error:") : NULL;
    if (!e)
        return;
    char err[80] = "", cmd[80] = "";
    sscanf(e, "%%%%[ Error: %79[^;]; OffendingCommand: %79[^ ]", err, cmd);
    LOGF(LOG_UNIMPL, "LaserWriter: PostScript error %s, offending command %s\n", err, cmd);
    load_settings();
    if (opts.errors == LW_ERRORS_SUMMARY) {
        char text[300];
        snprintf(text, sizeof text, "A PostScript\xAA error has occurred: \xD2%s\xD3, the offending command \xD2%s\xD3.", err,
                 cmd);
        kit_message(text);
    }
}

/* ---- Save as File's EPS previews ---- */

static gaddr preview_pic; /* the first page's picture, while it is drawn and after */

static bool wants_preview(void)
{
    return job.to_file && (job.format == LW_FILE_EPS_STANDARD || job.format == LW_FILE_EPS_ENHANCED);
}

void lw_page_opened(gaddr port, int page)
{
    if (page != 1 || !wants_preview() || !lw_current_ppd(NULL))
        return;
    if (preview_pic)
        tb_KillPicture(preview_pic);
    preview_pic = tb_OpenPicture(port + GrafPort_portRect_off);
    tb_ShowPen(); /* (OpenPicture hides it: the port's own drawing goes on) */
}

void lw_page_closed(gaddr port)
{
    if (preview_pic && qd_pic_of(port) == preview_pic)
        tb_ClosePicture();
}

/* A 1-bit bitmap as a version 2 PICT (BitsRect), for Mac Standard
 * Preview. */
static uint8_t *bitmap_pict(const uint8_t *bits, int row, int w, int h, size_t *len)
{
    size_t n = 10 + 4 + 26 + 2 + 12 + 2 + 2 + 8 * 3 + 2 + (size_t)row * (size_t)h + 2 + 2;
    uint8_t *p = bb_calloc(n, 1, BB_BYTES), *q = p;
    if (!p)
        return NULL;
#define W16(v) (q[0] = (uint8_t)((v) >> 8), q[1] = (uint8_t)(v), q += 2)
#define RECT(t, l, b, r) (W16(t), W16(l), W16(b), W16(r))
    W16(0);
    RECT(0, 0, h, w);
    W16(0x0011), W16(0x02FF);                         /* version 2 */
    W16(0x0C00), W16(0xFFFE), W16(0), W16(72), W16(0), W16(72), W16(0); /* header: 72 dpi */
    RECT(0, 0, h, w);
    W16(0), W16(0);
    W16(0x001E);                                      /* DefHilite */
    W16(0x0001), W16(10), RECT(0, 0, h, w);           /* the clip */
    W16(0x0090), W16(row);                            /* BitsRect */
    RECT(0, 0, h, w), RECT(0, 0, h, w), RECT(0, 0, h, w);
    W16(0);                                           /* srcCopy */
    memcpy(q, bits, (size_t)row * (size_t)h);
    q += (size_t)row * (size_t)h;
    if ((q - p) & 1)
        q++;
    W16(0x00FF);
#undef RECT
#undef W16
    *len = (size_t)(q - p);
    p[0] = (uint8_t)(*len >> 8), p[1] = (uint8_t)*len;
    return p;
}

void lw_eps_preview(const char *file, bool enhanced, const machine_print_job *pj)
{
    gaddr pic = preview_pic;
    preview_pic = 0;
    if (!pic || !rd32(pic))
        return;
    uint8_t *data = NULL;
    size_t len = 0;
    if (enhanced) { /* the page's QuickDraw drawing, as a picture */
        len = (size_t)tb_GetHandleSize(pic);
        data = bb_malloc(len ? len : 1, BB_BYTES);
        if (data)
            gget(data, rd32(pic), (uint32_t)len);
    } else { /* the page at 72 dpi, black and white */
        double sx = pj->hres > 0 ? 72.0 / pj->hres : 1, sy = pj->vres > 0 ? 72.0 / pj->vres : 1;
        int w = (int)lround((pj->page.right - pj->page.left) * sx), h = (int)lround((pj->page.bottom - pj->page.top) * sy);
        int row = (w + 15) / 16 * 2;
        gaddr bits = w > 0 && h > 0 ? tb_NewPtr(row * h, false, true) : 0;
        gaddr bp = bits ? tb_NewPtr(GrafPort_SIZEOF, false, true) : 0, dst = tb_NewPtr(8, false, true);
        if (bp && dst) {
            gaddr saved = qd_port();
            tb_OpenPort(bp);
            qrect r = { 0, 0, (int16_t)h, (int16_t)w };
            wr32(bp + GrafPort_portBits_off, bits);
            wr16(bp + GrafPort_portBits_off + 4, (uint16_t)row);
            qrect_put(bp + GrafPort_portBits_off + 6, r);
            qrect_put(bp + GrafPort_portRect_off, r);
            tb_RectRgn(GrafPort_visRgn(bp), bp + GrafPort_portRect_off);
            tb_RectRgn(GrafPort_clipRgn(bp), bp + GrafPort_portRect_off);
            qrect_put(dst, r);
            qd_rec_suppress(true); /* (not a page of the job's) */
            tb_DrawPicture(pic, dst);
            qd_rec_suppress(false);
            uint8_t *host = bb_malloc((size_t)row * (size_t)h, BB_BYTES);
            if (host) {
                gget(host, bits, (uint32_t)(row * h));
                data = bitmap_pict(host, row, w, h, &len);
                bb_free(host);
            }
            tb_ClosePort(bp);
            tb_SetPort(saved);
        }
        if (bp)
            tb_DisposePtr(bp);
        if (dst)
            tb_DisposePtr(dst);
        if (bits)
            tb_DisposePtr(bits);
    }
    tb_KillPicture(pic);
    if (!data)
        return;
    /* 'PICT' 256 in the file's resource fork, as EPS files' previews are */
    rm_create_path(file, fourcc("EPSF"), fourcc("vgrd"));
    int16_t cur = tb_CurResFile();
    int16_t rn = rm_open_path(file, 3 /* fsRdWrPerm */);
    if (rn > 0) {
        tb_UseResFile(rn);
        gaddr h = tb_NewHandle((int32_t)len, false, true);
        if (h && rd32(h)) {
            gput(rd32(h), data, (uint32_t)len);
            tb_AddResource(h, (int32_t)fourcc("PICT"), 256, kit_pstr(""));
        }
        tb_UpdateResFile(rn);
        tb_CloseResFile(rn);
        LOGF(LOG_TRAPS, "  LaserWriter: EPS %s preview, %zu bytes\n", enhanced ? "PICT" : "1-bit", len);
    }
    tb_UseResFile(cur);
    uint8_t finfo[16] = { 'E', 'P', 'S', 'F', 'v', 'g', 'r', 'd' };
    fm_set_info(file, finfo, NULL, 0, 0);
    bb_free(data);
}
