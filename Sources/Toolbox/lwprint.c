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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "chooser.h"
#include "deskacc_internal.h"
#include "lw.h"
#include "ppd.h"
#include "tb_internal.h"

enum { PRINTX = 82, SIG = 0x62624C57 /* 'bbLW' */, PAPER_NAME = 86, SCALE = 118 };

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

void lwprint_reset(void)
{
    memset(&job, 0, sizeof job);
    job_laid_out = false;
}

/* ---- The paper in the print record ---- */

static void record_paper(gaddr p, char *out, size_t size)
{
    out[0] = 0;
    if (rd32(p + PRINTX) != SIG)
        return;
    int n = rd8(p + PAPER_NAME);
    if (n > 31)
        n = 31;
    if ((size_t)n >= size)
        n = (int)size - 1;
    gget(out, p + PAPER_NAME + 1, (uint32_t)n);
    out[n] = 0;
}

static void set_record_paper(gaddr p, const char *name, int scale)
{
    wr32(p + PRINTX, SIG);
    size_t n = strlen(name) > 31 ? 31 : strlen(name);
    wr8(p + PAPER_NAME, (uint8_t)n);
    gput(p + PAPER_NAME + 1, name, (uint32_t)n);
    wr16(p + SCALE, (uint16_t)scale);
}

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
    kit_item items[] = {
        { 160, 330, 180, 400, KIT_BUTTON, "OK" },
        { 160, 240, 180, 310, KIT_BUTTON, "Cancel" },
        { 12, 20, 28, 400, KIT_STATIC, printer },
        { 76, 20, 92, 110, KIT_STATIC, "Orientation:" },
        { 76, 112, 92, 200, KIT_RADIO, "Portrait" },
        { 76, 204, 92, 300, KIT_RADIO, "Landscape" },
        { 110, 20, 126, 110, KIT_STATIC, "Scale:" },
        { 110, 115, 126, 155, KIT_EDIT, scale },
        { 110, 162, 126, 190, KIT_STATIC, "%" },
    };
    gaddr port = qd_port();
    gaddr d = kit_dialog(items, 9, 420, 196);
    if (!d)
        return false;
    /* the papers offered: those the installed options allow, once each by name */
    const char *names[PPD_MAX_PAPERS];
    int index[PPD_MAX_PAPERS], n = 0, sel = 0;
    for (int i = 0; i < p->npapers; i++) {
        const ppd_paper *pp = &p->papers[i];
        if (!offered(p, "PageSize", pp->name, cfg.installed) && pp != cur)
            continue;
        bool dup = false;
        for (int k = 0; k < n && !dup; k++)
            dup = !strcmp(names[k], pp->text);
        if (dup && pp != cur)
            continue;
        if (pp == cur)
            sel = n;
        index[n] = i;
        names[n++] = pp->text;
    }
    int paper_pop = kit_popup(d, (qrect){ 44, 20, 63, 340 }, "Paper:", names, n, sel);
    bool landscape = was.landscape;
    kit_set_value(d, 5, !landscape);
    kit_set_value(d, 6, landscape);
    tb_SelectDialogItemText(d, 8, 0, 32767);
    int hit;
    for (;;) {
        hit = kit_run(d, 1, 2);
        if (hit == 1 || hit == 2 || g_cpu->halted)
            break;
        if (hit == 5 || hit == 6) {
            landscape = hit == 6;
            kit_set_value(d, 5, !landscape);
            kit_set_value(d, 6, landscape);
        }
    }
    bool ok = hit == 1;
    if (ok) {
        int v = kit_popup_value(paper_pop);
        const ppd_paper *pp = v >= 0 && v < n ? &p->papers[index[v]] : cur;
        char t[16];
        kit_get_text(d, 8, t, sizeof t);
        int s = atoi(t);
        if (s < 25)
            s = 25;
        if (s > 400)
            s = 400;
        machine_page_setup ps;
        paper_setup(pp, landscape, &ps);
        /* the scale as the resolution the page is drawn at */
        int res = (int)(72.0 * 100 / s + 0.5);
        print_put_setup(rec, &ps, res, res);
        set_record_paper(rec, pp->name, s);
        LOGF(LOG_TRAPS, "  LaserWriter Page Setup: %s, %s, %d%%\n", pp->name, landscape ? "landscape" : "portrait", s);
    }
    kit_close(d, port);
    return ok;
}

/* ---- Print ---- */

/* The UIs the Print dialog shows as options: not paper (Page Setup's),
 * not installable (Configure's), not the paper source (its own). */
static bool option_ui(const ppd_ui *u)
{
    return !u->installable && strcmp(u->key, "PageSize") && strcmp(u->key, "PageRegion") &&
           strcmp(u->key, "InputSlot") && strcmp(u->section, "JCLSetup") && strcmp(u->section, "ExitServer");
}

static void add_choice(char *out, size_t size, const char *key, const char *opt)
{
    size_t k = strlen(out);
    snprintf(out + k, size > k ? size - k : 0, "%s=%s\n", key, opt);
}

/* The Print dialog's panels, as LaserWriter 8.4 to 8.6 had them: a
 * pop-up under the printer's name picks General (copies, pages, paper
 * source, destination, cover page and the PPD's options), Layout or
 * Color Matching; each panel is its own set of items, the choices of
 * the others kept while it is shown. */
enum { PANEL_GENERAL, PANEL_LAYOUT, PANEL_COLOR, PANELS };
static const char *const panel_names[PANELS] = { "General", "Layout", "Color Matching" };
static int last_panel;
static lw_layout layout = { 1, false, false, LW_BORDER_NONE, LW_COLOR_COLOR, LW_INTENT_AUTO, "" };

void lw_job_set_panel(int panel) { last_panel = panel >= 0 && panel < PANELS ? panel : PANEL_GENERAL; }

/* What the General panel shows, kept while another panel is shown. */
typedef struct {
    char copies[8], from[8], to[8];
    bool range;
    int slot, dest, format, cover;
    int opt[8];
} general;

typedef struct {
    const ppd_file *p;
    lw_config cfg;
    char printer[200];
    int opts[8], nopt;
    const ppd_ui *slot, *manual;
    bool has_manual;
    const char *slots[PPD_MAX_CHOICES + 2];
    int nslots;
} job_ctx;

/* The panel pop-up and the buttons every panel has: Print 1, Cancel 2,
 * the printer's name 3. */
static int panel_popup(gaddr d, int panel)
{
    return kit_popup(d, (qrect){ 32, 20, 51, 250 }, "", panel_names, PANELS, panel);
}

/* Each panel's dialog: Print (1), Cancel (2) or another panel (-1 - it). */
static int general_panel(job_ctx *x, general *g)
{
    const ppd_file *p = x->p;
    int top = 222, height = top + (x->nopt ? 24 + x->nopt * 26 : 0) + 44;
    kit_item items[] = {
        { (int16_t)(height - 32), 390, (int16_t)(height - 12), 460, KIT_BUTTON, "Print" },
        { (int16_t)(height - 32), 300, (int16_t)(height - 12), 370, KIT_BUTTON, "Cancel" },
        { 12, 20, 28, 460, KIT_STATIC, x->printer },
        { 72, 20, 88, 76, KIT_STATIC, "Copies:" },
        { 72, 80, 88, 116, KIT_EDIT, g->copies },
        { 72, 140, 88, 190, KIT_STATIC, "Pages:" },
        { 72, 192, 88, 240, KIT_RADIO, "All" },
        { 72, 244, 88, 300, KIT_RADIO, "From:" },
        { 72, 307, 88, 339, KIT_EDIT, g->from },
        { 72, 350, 88, 374, KIT_STATIC, "To:" },
        { 72, 381, 88, 413, KIT_EDIT, g->to },
        { 196, 20, 212, 300, KIT_STATIC, x->nopt ? "Printer Specific Options:" : "" },
    };
    gaddr port = qd_port();
    gaddr d = kit_dialog(items, 12, 480, height);
    if (!d)
        return 2;
    int panel_pop = panel_popup(d, PANEL_GENERAL);
    kit_set_value(d, 7, !g->range);
    kit_set_value(d, 8, g->range);
    tb_SelectDialogItemText(d, 5, 0, 32767);
    int slot_pop = kit_popup(d, (qrect){ 100, 20, 119, 330 }, "Paper Source:", x->slots, x->nslots, g->slot);
    static const char *const dests[2] = { "Printer", "File" };
    int dest_pop = kit_popup(d, (qrect){ 132, 20, 151, 250 }, "Destination:", dests, 2, g->dest);
    /* Save as File's formats, for Destination: File */
    static const char *const formats[3] = { "PostScript Job", "EPS No Preview", "PDF" };
    int format_pop = kit_popup(d, (qrect){ 132, 262, 151, 460 }, "Format:", formats, 3, g->format);
    static const char *const covers[3] = { "No", "First Page", "Last Page" };
    int cover_pop = kit_popup(d, (qrect){ 164, 20, 183, 280 }, "Cover Page:", covers, 3, g->cover);
    int pops[8];
    for (int k = 0; k < x->nopt; k++) {
        const ppd_ui *u = &p->ui[x->opts[k]];
        const char *names[PPD_MAX_CHOICES];
        for (int j = 0; j < u->nchoices; j++)
            names[j] = u->choices[j].text;
        qrect r = { (int16_t)(top + k * 26), 30, (int16_t)(top + 19 + k * 26), 440 };
        pops[k] = kit_popup(d, r, u->text, names, u->nchoices, g->opt[k]);
        for (int j = 0; j < u->nchoices; j++)
            if (!offered(p, u->key, u->choices[j].name, x->cfg.installed))
                kit_popup_enable(pops[k], j, false);
    }
    int hit;
    for (;;) {
        hit = kit_run(d, 1, 2);
        if (hit == 1 || hit == 2 || g_cpu->halted)
            break;
        if (hit == 1000 + panel_pop && kit_popup_value(panel_pop) != PANEL_GENERAL) {
            hit = -1 - kit_popup_value(panel_pop);
            break;
        }
        if (hit == 7 || hit == 8) {
            kit_set_value(d, 7, hit == 7);
            kit_set_value(d, 8, hit == 8);
        } else if (hit == 9 || hit == 11) {
            kit_set_value(d, 7, 0);
            kit_set_value(d, 8, 1);
        }
    }
    kit_get_text(d, 5, g->copies, sizeof g->copies);
    kit_get_text(d, 9, g->from, sizeof g->from);
    kit_get_text(d, 11, g->to, sizeof g->to);
    g->range = kit_value(d, 8) != 0;
    g->slot = kit_popup_value(slot_pop);
    g->dest = kit_popup_value(dest_pop);
    g->format = kit_popup_value(format_pop);
    g->cover = kit_popup_value(cover_pop);
    for (int k = 0; k < x->nopt; k++)
        g->opt[k] = kit_popup_value(pops[k]);
    kit_close(d, port);
    return hit;
}

static const int per_sheet_of[] = { 1, 2, 4, 6, 9, 16, 0, 4, 6, 9, 16 };

static int layout_panel(job_ctx *x)
{
    kit_item items[] = {
        { 178, 390, 198, 460, KIT_BUTTON, "Print" },
        { 178, 300, 198, 370, KIT_BUTTON, "Cancel" },
        { 12, 20, 28, 460, KIT_STATIC, x->printer },
        { 104, 20, 120, 150, KIT_STATIC, "Layout Direction:" },
        { 104, 152, 120, 270, KIT_RADIO, "Left to Right" },
        { 104, 274, 120, 400, KIT_RADIO, "Right to Left" },
    };
    gaddr port = qd_port();
    gaddr d = kit_dialog(items, 6, 480, 210);
    if (!d)
        return 2;
    int panel_pop = panel_popup(d, PANEL_LAYOUT);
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
    for (;;) {
        bool one = layout.per_sheet <= 1;
        kit_set_value(d, 5, !layout.right_to_left);
        kit_set_value(d, 6, layout.right_to_left);
        kit_enable(d, 5, !one);
        kit_enable(d, 6, !one);
        int hit = kit_run(d, 1, 2);
        if (hit == 1 || hit == 2 || g_cpu->halted || hit == 1000 + panel_pop) {
            int v = kit_popup_value(sheet_pop);
            if (v >= 0 && v < 11 && per_sheet_of[v]) {
                layout.per_sheet = per_sheet_of[v];
                layout.down_first = v > 6;
            }
            int b = kit_popup_value(border_pop);
            layout.border = b <= 0 ? LW_BORDER_NONE : b == 2 ? LW_BORDER_HAIRLINE : b == 3 ? LW_BORDER_THIN
                          : b == 5 ? LW_BORDER_DOUBLE_HAIRLINE : LW_BORDER_DOUBLE_THIN;
            if (hit == 1000 + panel_pop) {
                if (kit_popup_value(panel_pop) == PANEL_LAYOUT)
                    continue;
                hit = -1 - kit_popup_value(panel_pop);
            }
            kit_close(d, port);
            return hit;
        }
        if (hit == 5 || hit == 6)
            layout.right_to_left = hit == 6;
        else if (hit == 1000 + sheet_pop) {
            int v = kit_popup_value(sheet_pop);
            if (v >= 0 && v < 11 && per_sheet_of[v])
                layout.per_sheet = per_sheet_of[v];
        }
    }
}

/* The ColorSync profiles in the System Folder (ColorSync Profiles, or
 * Preferences:ColorSync Profiles before ColorSync 2.5): their names. */
static int profiles(char (*out)[64], int max)
{
    int n = 0;
    static const char *const where[2] = { "ColorSync Profiles", "Preferences/ColorSync Profiles" };
    for (int w = 0; w < 2 && n < max; w++) {
        char dir[1024];
        da_system_path(NULL, where[w], dir, sizeof dir);
        fm_menu_entry e[32];
        int k = fm_menu_folder(dir, e, 32);
        for (int i = 0; i < k && n < max; i++)
            if (!e[i].folder)
                snprintf(out[n++], sizeof out[0], "%s", e[i].name);
    }
    return n;
}

static int color_panel(job_ctx *x)
{
    kit_item items[] = {
        { 178, 390, 198, 460, KIT_BUTTON, "Print" },
        { 178, 300, 198, 370, KIT_BUTTON, "Cancel" },
        { 12, 20, 28, 460, KIT_STATIC, x->printer },
    };
    gaddr port = qd_port();
    gaddr d = kit_dialog(items, 3, 480, 210);
    if (!d)
        return 2;
    int panel_pop = panel_popup(d, PANEL_COLOR);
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
    for (;;) {
        int m = kit_popup_value(mode_pop);
        bool matching = m == LW_COLOR_COLORSYNC || m == LW_COLOR_POSTSCRIPT;
        kit_popup_dim(intent_pop, !matching);
        kit_popup_dim(profile_pop, !matching);
        int hit = kit_run(d, 1, 2);
        if (hit == 1000 + panel_pop && kit_popup_value(panel_pop) == PANEL_COLOR)
            continue;
        if (hit == 1 || hit == 2 || g_cpu->halted || hit == 1000 + panel_pop) {
            layout.color = kit_popup_value(mode_pop);
            layout.intent = kit_popup_value(intent_pop);
            int pv = kit_popup_value(profile_pop);
            snprintf(layout.profile, sizeof layout.profile, "%s", pv > 0 && pv < np ? names[pv] : "");
            if (hit == 1000 + panel_pop)
                hit = -1 - kit_popup_value(panel_pop);
            kit_close(d, port);
            return hit;
        }
    }
}

bool lw_job_dialog(gaddr h)
{
    job_ctx x;
    memset(&x, 0, sizeof x);
    const ppd_file *p = x.p = lw_current_ppd(&x.cfg);
    if (!p || !h || !rd32(h))
        return false;
    gaddr rec = rd32(h);
    char nbp[200] = "";
    chooser_laserwriter(nbp, sizeof nbp);
    char *colon = strchr(nbp, ':');
    snprintf(x.printer, sizeof x.printer, "Printer: \xD2%.*s\xD3", colon ? (int)(colon - nbp) : 60, nbp);
    for (int i = 0; i < p->nui && x.nopt < 8; i++)
        if (option_ui(&p->ui[i]))
            x.opts[x.nopt++] = i;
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
    general g;
    memset(&g, 0, sizeof g);
    snprintf(g.copies, sizeof g.copies, "1");
    for (int k = 0; k < x.nopt; k++) {
        const ppd_ui *u = &p->ui[x.opts[k]];
        int def = ppd_find_choice(u, u->def);
        g.opt[k] = def >= 0 ? def : 0;
    }
    lw_layout was = layout;
    int panel = last_panel, hit;
    for (;;) {
        hit = panel == PANEL_LAYOUT ? layout_panel(&x) : panel == PANEL_COLOR ? color_panel(&x) : general_panel(&x, &g);
        if (hit >= 0 || g_cpu->halted)
            break;
        panel = last_panel = -1 - hit;
    }
    bool ok = hit == 1;
    if (!ok) {
        layout = was; /* Cancel: as they were */
        return false;
    }
    int copies = atoi(g.copies);
    if (copies < 1)
        copies = 1;
    if (copies > 999)
        copies = 999;
    int first = 1, last = 9999;
    if (g.range) {
        first = atoi(g.from) > 0 ? atoi(g.from) : 1;
        last = atoi(g.to) > 0 ? atoi(g.to) : 9999;
        if (last < first)
            last = first;
    }
    wr16(rec + 62, (uint16_t)first);
    wr16(rec + 64, (uint16_t)last);
    wr16(rec + 66, (uint16_t)copies);
    job.choices[0] = 0;
    int sv = g.slot;
    if (x.has_manual && sv == x.nslots - 1)
        add_choice(job.choices, sizeof job.choices, "ManualFeed", "True");
    else if (sv > 0 && x.slot) { /* the n-th offered slot */
        int seen = 0;
        for (int i = 0; i < x.slot->nchoices; i++) {
            if (!offered(p, "InputSlot", x.slot->choices[i].name, x.cfg.installed))
                continue;
            if (++seen == sv)
                add_choice(job.choices, sizeof job.choices, "InputSlot", x.slot->choices[i].name);
        }
    }
    for (int k = 0; k < x.nopt; k++) {
        const ppd_ui *u = &p->ui[x.opts[k]];
        int v = g.opt[k];
        if (v >= 0 && v < u->nchoices)
            add_choice(job.choices, sizeof job.choices, u->key, u->choices[v].name);
    }
    job.chosen = true;
    job_laid_out = true;
    job.to_file = g.dest == 1;
    job.format = g.format > 0 ? g.format : LW_FILE_PS;
    job.cover = g.cover > 0 ? g.cover : LW_COVER_NONE;
    job.file[0] = 0;
    LOGF(LOG_TRAPS, "  LaserWriter Print: %d copies, pages %d to %d, %s; %d a sheet, colour %d\n", copies, first, last,
         job.to_file ? "to a file" : "to the printer", layout.per_sheet, layout.color);
    if (job.to_file) {
        /* Create File: the PostScript's name and place */
        machine_file_request rq;
        memset(&rq, 0, sizeof rq);
        rq.save = true;
        snprintf(rq.prompt, sizeof rq.prompt, "Create File:");
        snprintf(rq.default_name, sizeof rq.default_name, "%s",
                 job.format == LW_FILE_PDF ? "Print.pdf" : job.format == LW_FILE_EPS ? "Print.eps" : "PostScript\xE2\x84\xA2 File");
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

void lw_job_done(void)
{
    job.chosen = job.to_file = false;
    job_laid_out = false;
    job.choices[0] = job.file[0] = 0;
    job.format = LW_FILE_PS;
    job.cover = LW_COVER_NONE;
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
