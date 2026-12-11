/* LaserWriter 8's Setup and PPDs (lwsetup.c), its Page Setup and Print
 * dialogs and the jobs' PostScript features (lwprint.c), Background
 * Printing (print_spool.c) and the ImageWriter on a serial port
 * (imagewriter.c). */
#ifndef LW_H
#define LW_H

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "machine.h"
#include "ppd.h"
#include "qd_internal.h"

/* A page as QuickDraw drew it in the printing port: 1 bit a pixel, black 1. */
typedef struct {
    int width, height, rowbytes;
    uint8_t *bits;
} iw_page;

/* ---- The dialog kit (lwsetup.c) ---- */
enum { KIT_USER = 0 | 128, KIT_BUTTON = 4, KIT_CHECK = 5, KIT_RADIO = 6, KIT_STATIC = 8 | 128, KIT_EDIT = 16 };
typedef struct {
    int16_t top, left, bottom, right;
    uint8_t type;
    const char *text; /* MacRoman */
} kit_item;
/* A dialog of items (a 32-pixel user item shows the icon given); its
 * pop-ups are hit as 1000 + their number. */
gaddr kit_dialog(const kit_item *items, int n, int width, int height);
int kit_popup(gaddr d, qrect r, const char *title, const char *const *choices, int n, int selected);
int kit_popup_value(int k);
void kit_popup_set(int k, int v);
void kit_popup_enable(int k, int item, bool on);
void kit_popup_dim(int k, bool dim);
int kit_run(gaddr d, int default_item, int cancel_item);
void kit_close(gaddr d, gaddr port);
void kit_set_text(gaddr d, int item, const char *mac);
void kit_get_text(gaddr d, int item, char *out, size_t size);
int kit_value(gaddr d, int item);
void kit_set_value(gaddr d, int item, int v);
void kit_enable(gaddr d, int item, bool on);
void kit_message(const char *mac);
void kit_set_icon(int16_t id); /* the ICN# the 32-pixel user items show (0: none) */
/* A resource of a file in the Preferences folder (made when written):
 * by name, or by ID when name is NULL; read back malloc'd, or NULL. */
void kit_prefs_put(const char *file, uint32_t type, int16_t id, const char *name, const void *data, size_t len);
uint8_t *kit_prefs_get(const char *file, uint32_t type, int16_t id, const char *name, size_t *len);
gaddr kit_pstr(const char *mac);
gaddr kit_rect(qrect r);

/* ---- A LaserWriter's setup (lwsetup.c) ---- */
typedef struct {
    char ppd[256];        /* the PPD's name in the Printer Descriptions folder (UTF-8); "" Generic */
    char installed[1024]; /* its installed options, "key=option" lines */
    bool set_up;          /* the printer has a setup */
} lw_config;

typedef struct {
    char product[128], version[64];
    int revision, level, nfonts;
    long freevm;
    char installed[1024]; /* what the installable options' queries said */
} lw_info;

bool lw_get_config(const char *nbp, lw_config *c); /* false: none yet */
void lw_put_config(const char *nbp, const lw_config *c);
bool lw_ppd_folder(char *out, size_t size);
/* The PPD a LaserWriter is set up with (Generic when none); kept until
 * the setup changes, not to be freed.  lw_current_ppd: the one of the
 * LaserWriter chosen, NULL when the printer chosen is no LaserWriter. */
const ppd_file *lw_printer_ppd(const char *nbp, lw_config *c);
const ppd_file *lw_current_ppd(lw_config *c);
bool lw_query(const char *nbp, const ppd_file *p, lw_info *info, char *err, size_t errlen);
bool lw_auto_setup(const char *nbp, lw_config *c, char *err, size_t errlen);
bool lw_setup_dialog(const char *nbp);
bool lw_create(const char *nbp);
bool lw_background(void);
void lw_set_background(bool on);
void lw_reset(void);

/* ---- Page Setup, Print and the jobs' features (lwprint.c) ---- */
/* The classic LaserWriter 8 dialogs for the chosen LaserWriter's PPD
 * (false: cancelled). */
bool lw_style_dialog(gaddr hprint);
bool lw_job_dialog(gaddr hprint);
/* A print record set to the PPD's default paper. */
void lw_default_paper(const ppd_file *p, machine_page_setup *ps);
/* The PPD's resolutions, for PrGeneral (count). */
int lw_resolutions(int16_t *out, int max);
/* The job's PostScript feature code (malloc'd, or NULL): the choices the
 * Print and Page Setup dialogs made, the installed options and the PPD's
 * defaults, in the PPD's order. */
char *lw_job_features(gaddr hprint);
void lw_job_done(void);
/* Save as File's Format and the Cover Page the Print dialog chose. */
enum { LW_FILE_PS, LW_FILE_EPS, LW_FILE_PDF, LW_FILE_EPS_STANDARD, LW_FILE_EPS_ENHANCED };
enum { LW_COVER_NONE, LW_COVER_FIRST, LW_COVER_LAST };
int lw_job_file_format(void);
int lw_job_cover(void);
/* As the Print dialog chooses them (scripts, tests): the cover page, and
 * Destination: File with its format (file NULL: the printer). */
void lw_job_choose_extras(int cover, int format, const char *file);
/* The Print dialog's Layout panel: pages per sheet (1, 2, 4, 6, 9, 16),
 * across first or down first, left to right or right to left, and the
 * border round each page; its Color Matching panel: what is printed in
 * colour, the ColorSync intent and the printer profile.  As the dialog
 * chooses them (scripts, tests), and as the job has them. */
enum { LW_BORDER_NONE, LW_BORDER_HAIRLINE, LW_BORDER_THIN, LW_BORDER_DOUBLE_HAIRLINE, LW_BORDER_DOUBLE_THIN };
enum { LW_COLOR_BW, LW_COLOR_GRAY, LW_COLOR_COLOR, LW_COLOR_COLORSYNC, LW_COLOR_POSTSCRIPT };
enum { LW_INTENT_AUTO, LW_INTENT_PERCEPTUAL, LW_INTENT_RELATIVE, LW_INTENT_SATURATION, LW_INTENT_ABSOLUTE };
typedef struct {
    int per_sheet;       /* 1, 2, 4, 6, 9 or 16 */
    bool down_first;     /* the small pages down before across */
    bool right_to_left;
    int border;          /* LW_BORDER_... */
    int color;           /* LW_COLOR_... */
    int intent;          /* LW_INTENT_... */
    char profile[64];    /* the printer profile's name (MacRoman); "" the printer's default */
} lw_layout;
void lw_job_choose_layout(const lw_layout *l);
/* The job's (false: one page a sheet, colour as drawn, nothing to do). */
bool lw_job_layout(lw_layout *l);
/* The pages laid out as the job's Layout and Color Matching say
 * (print_layout.c): a sheet for every per_sheet pages, freed with
 * print_layout_free; the option for the host's drawing and the PostScript
 * for the job's colour. */
typedef struct laid_out laid_out;
laid_out *print_lay_out(machine_print_job *job, const machine_print_page *pages, int n, const lw_layout *l);
const machine_print_page *print_laid_out_pages(const laid_out *k, int *n);
void print_layout_free(laid_out *k);
const char *lw_color_option(const lw_layout *l);
char *lw_color_features(const lw_layout *l);
char *lw_color_space(const lw_layout *l);
/* A ColorSync profile in the System Folder by its name (MacRoman), as
 * the Color Matching panel lists them: its host path. */
bool lw_profile_path(const char *name, char *out, size_t size);
/* The panel the Print dialog opens on: the one last shown, as
 * LaserWriter 8 kept it. */
enum { LW_PANEL_GENERAL, LW_PANEL_BACKGROUND, LW_PANEL_COLOR, LW_PANEL_COVER, LW_PANEL_FONTS, LW_PANEL_IMAGING,
       LW_PANEL_LOGGING, LW_PANEL_LAYOUT, LW_PANEL_FILE, LW_PANEL_OPTIONS, LW_PANELS };
void lw_job_set_panel(int panel);
/* The other panels' choices: Background Printing's (where and when),
 * Cover Page's paper source, General's first page's paper source and
 * Collated, Save as File's level, data format and fonts, Font Settings',
 * Job Logging's.  As the dialog chooses them (scripts, tests), and as the
 * job has them. */
enum { LW_PRINT_IN_CHOOSER, LW_PRINT_IN_FOREGROUND, LW_PRINT_IN_BACKGROUND };
enum { LW_TIME_NORMAL, LW_TIME_URGENT, LW_TIME_AT, LW_TIME_HOLD };
enum { LW_ERRORS_NONE, LW_ERRORS_SUMMARY, LW_ERRORS_DETAIL };
enum { LW_FONTS_NONE, LW_FONTS_ALL, LW_FONTS_ALL_BUT_13, LW_FONTS_ALL_BUT_PPD };
typedef struct {
    int print_in;              /* LW_PRINT_IN_...: as the Chooser says, or chosen */
    int print_time;            /* LW_TIME_... */
    uint32_t print_at;         /* LW_TIME_AT: when (a Mac time) */
    char cover_slot[PPD_NAME]; /* the cover page's paper source ("" the document's) */
    char first_slot[PPD_NAME]; /* the first page's ("" as the rest) */
    int ps_level;              /* Save as File: 1 Level 1 Compatible, 2 Level 2 and 3; 0 the printer's */
    bool binary;               /* Data Format: Binary */
    int font_inclusion;        /* LW_FONTS_...: the fonts a file carries */
    bool truetype_preferred, always_download, never_type42, annotate_fonts;
    int errors;                /* LW_ERRORS_...: what a PostScript error does */
    bool job_log, job_copy;    /* Job Documentation */
    char log_folder[PATH_MAX]; /* its folder ("" the default) */
    bool collate;              /* copies collated */
} lw_options;
void lw_job_get_options(lw_options *o);
void lw_job_set_options(const lw_options *o);
/* Job Documentation's folder. */
void lw_job_log_folder(char *out, size_t size);
/* Destination: File: where the job's PostScript goes. */
bool lw_job_to_file(char *path, size_t size);
void lwprint_reset(void);

/* ---- The jobs' PostScript (print_ps.c) and fonts (print_fonts.c) ---- */
/* The printer's font the LaserWriter puts a classic family's text in
 * (static): kind says whether the family is one it substitutes (New
 * York, Geneva, Monaco, Chicago), one of the printer's own, or another
 * (Helvetica standing in). */
enum { PS_FONT_CLASSIC, PS_FONT_PRINTER, PS_FONT_OTHER };
const char *print_ps_font(const machine_print_op *op, bool *mac_encoded, int *kind);
/* The fonts a job carries, made from the families' TrueType outlines
 * (Type 42, or Type 3 for a Level 1 printer or Never generate Type 42):
 * for the printer, those it hasn't (all, Always download needed fonts;
 * with the Mac's TrueType rather than its own, TrueType preferred); for
 * a file, as Font Inclusion says; New York, Geneva, Monaco and Chicago
 * the printer's Times, Helvetica and Courier when Substitute Fonts is
 * on.  The PostScript for them and the job's font_map (malloc'd, NULL
 * when none). */
typedef struct {
    bool to_file;
    int inclusion;      /* LW_FONTS_..., for a file */
    bool always, truetype, never42, substitute, annotate;
    int level;
    const ppd_file *ppd;
} print_font_rules;
void print_fonts(const machine_print_job *job, const print_font_rules *r, char **setup, char **map);

/* What the LaserWriter's dialogs chose, put on a job (print.c's): its
 * features, Layout and Color Matching's sheets and colours, the paper
 * sources, Save as File's PostScript, the fonts, Page Setup's PostScript
 * Options, Job Logging's error handler; freed with lw_job_release.  The
 * cover page's paper source, and the document's again after it; whether
 * copies are collated. */
typedef struct lw_prepared lw_prepared;
lw_prepared *lw_job_prepare(machine_print_job *job, gaddr hprint);
void lw_job_release(lw_prepared *x);
const char *lw_job_cover_setup(const lw_prepared *x);
const char *lw_job_rest_setup(const lw_prepared *x);
bool lw_job_collated(void);
/* Background Printing's Print in (LW_PRINT_IN_...), and its Print Time
 * given to the spool file written. */
int lw_job_print_in(void);
void lw_job_spooled(const char *path);
/* Job Logging: the job's documentation (its PostScript when made, else
 * NULL; result in words), and a PostScript error the printer reported. */
void lw_job_document(const lw_prepared *x, const machine_print_job *job, const char *ps, size_t len, const char *result);
void lw_job_ps_error(const char *said);
/* Save as File's EPS previews: the first page recorded as a picture while
 * it is drawn, then put in the EPS file as its 'PICT' 256 (the picture,
 * or a 72 dpi black-and-white bitmap of it). */
void lw_page_opened(gaddr port, int page);
void lw_page_closed(gaddr port);
void lw_eps_preview(const char *file, bool enhanced, const machine_print_job *job);

/* ---- Background Printing (print_spool.c) ---- */
/* Whether a job goes to PrintMonitor Documents rather than out now. */
bool spool_wanted(const machine_print_job *job);
/* Spool a job; false when it couldn't be (it is then printed now). */
bool spool_job(const machine_print_job *job, const iw_page *bitmaps, int nbitmaps, const char *printer_spec,
               const char *folder, const char *features);
/* The background step: the next spool file printed when the program is
 * idle (now: every one, as when the program quits). */
void spool_idle(void);
void spool_drain(void);
int spool_pending(void);
void spool_reset(void);
/* PrintMonitor's view of the queue: each spool file, oldest first, with
 * its document's title (UTF-8), the printer spec, its pages, when it was
 * spooled (the host's time) and its print time (0 as soon as it can,
 * 0xFFFFFFFF postponed, else a Mac time). */
typedef struct {
    char path[1024];
    char title[256];
    char printer[256];
    int pages;
    int64_t spooled;
    uint32_t print_at;
} spool_entry;
int spool_list(spool_entry *out, int max);
bool spool_cancel(const char *path);
uint32_t spool_print_time(const char *path);
void spool_set_print_time(const char *path, uint32_t at);
/* Print times of their own: urgent (before the others) and on hold. */
enum { SPOOL_URGENT = 1, SPOOL_HELD = 0xFFFFFFFFu };
/* The spool file spool_job wrote last. */
const char *spool_last(void);
bool spool_stopped(void);
void spool_set_stopped(bool on);

/* ---- Serial printers (imagewriter.c) ---- */
/* The ImageWriter II ("imagewriter:"), the LQ ImageWriter ("lq-imagewriter:")
 * and the StyleWriter ("stylewriter:"), then "modem" or "printer": the
 * model (0, 1, 2) and the port (0 modem, 1 printer), else -1.  A job's
 * spec may go on with what its dialogs chose ("/best", "/draft", "/tall",
 * "/uni", "/hand"). */
int imagewriter_model(const char *spec);
int imagewriter_port(const char *spec);
enum { IW_BEST, IW_FASTER, IW_DRAFT };
typedef struct {
    int model, quality;
    bool tall, uni, hand;
    int hres, vres;      /* the dots an inch of the pages' bitmaps */
} iw_mode;
void imagewriter_mode(const char *spec, iw_mode *m);
/* The pages sent to an ImageWriter on its port, as its driver sent them
 * (the job's text for Draft). */
bool imagewriter_print(const iw_page *pages, int n, const machine_print_job *job, const char *spec);
/* The bytes an ImageWriter is sent for the pages (malloc'd; length in *len). */
uint8_t *imagewriter_bytes(const iw_page *pages, int n, const machine_print_job *job, const iw_mode *m, size_t *len);

/* ---- The StyleWriter on a serial port (stylewriter.c) ---- */
/* Whether the spec is a StyleWriter whose port connects to something
 * (its pages then go over the port; otherwise through the Mac). */
bool stylewriter_on_port(const char *spec);
/* The dots an inch its pages are drawn at for a quality (IW_BEST 360,
 * else 180). */
int stylewriter_res(int quality);
/* The pages sent to it, as lpstyl's protocol has them. */
bool stylewriter_print(const iw_page *pages, int n, const machine_print_job *job, const char *spec);
/* A row coded as the StyleWriters take them (dst: room for 2 * pad + 2). */
size_t stylewriter_encode_row(const uint8_t *src, int len, int pad, uint8_t *dst);
/* The printer's end, a serial port's "stylewriter[:MODEL]": the spec is
 * one; the port opened, written to (its answers read back), idle and
 * closed (the job's pages printed then). */
bool stylewriter_device_spec(const char *spec);
void stylewriter_device_open(const char *spec);
void stylewriter_device_write(const uint8_t *b, size_t n);
int stylewriter_device_reply(uint8_t *b, int max);
void stylewriter_device_idle(void);
void stylewriter_device_close(void);
void stylewriter_reset(void);
/* The first page such a printer would print from the bytes, 1 bit a dot
 * (malloc'd; NULL: none). */
uint8_t *stylewriter_decode(const uint8_t *b, size_t n, const char *model, int *width, int *rows, int *rowbytes);

/* ---- Type 1 fonts (type1.c) ---- */
typedef struct t1_font t1_font;
enum { T1_MAX_MASTERS = 16, T1_MAX_AXES = 4 };
typedef struct {
    machine_path_seg *segs;
    int n, cap;
} t1_path;
/* A font from its parts: the text before the encrypted part, the
 * encrypted part (binary; or none, the text holding it as hex after
 * eexec) and the text after; NULL if it isn't one. */
t1_font *t1_parse(const uint8_t *clear, size_t clen, const uint8_t *bin, size_t blen, const uint8_t *trailer,
                  size_t tlen);
t1_font *t1_load_lwfn(const char *path); /* an LWFN file's 'POST' resources */
void t1_free(t1_font *f);
const char *t1_name(const t1_font *f);
bool t1_standard_encoding(const t1_font *f);
const char *t1_postscript(const t1_font *f, size_t *len); /* the font as PostScript text (PFA) */
const char *t1_char_name(const t1_font *f, uint8_t c);  /* a MacRoman character's glyph */
bool t1_glyph(const t1_font *f, const char *name, double x0, t1_path *out, double *advance);
bool t1_text_path(const t1_font *f, const uint8_t *text, int len, t1_path *out, double *advance);
void t1_file_name(const char *ps, char *out, size_t size); /* the 5-3-3 file name */
/* The font by PostScript name in the Fonts folder (System Folder,
 * Extensions), or a family's style (by its FOND); read once a run. */
t1_font *t1_find(const char *ps);
t1_font *t1_for_family(int family, const char *family_name, int face);
/* A family's style as the Mac shows and prints it: its Type 1 font,
 * the PostScript name it goes by (a Multiple Master instance's, with its
 * design coordinates, "AdobeSerifMM_790_100", whose weights are the
 * instance's; else the font's own, with its default weights), and the
 * FOND's own glyph names for the Mac's characters, where it has them
 * (host memory: t1_style_free). False: no Type 1 font. */
typedef struct {
    t1_font *f;
    char ps[128];
    bool instance;
    double wv[T1_MAX_MASTERS];
    char *enc[256];
    bool encoded;
} t1_style;
bool t1_style_for(int family, const char *family_name, int face, t1_style *st);
void t1_style_free(t1_style *st);
/* The FOND's own glyph names alone, in st->enc (t1_style_free); false if
 * it has none. */
bool t1_family_encoding(int family, t1_style *st);
/* The family's plain style drawn at ppem pixels an em as an 'NFNT' (the
 * screen's sizes with no strike, as Adobe Type Manager drew them;
 * bb_free); false if it has no Type 1 font. */
bool t1_make_nfnt(int family, int ppem, uint8_t **nfnt, uint32_t *len);
/* A glyph by name drawn at ppem as the screen draws it (an instance's
 * weights, NULL the default): a bitmap as tt_render's (bb_free), its
 * advance in pixels; false if the font has no such glyph. */
bool t1_render(const t1_font *f, const double *wv, const char *name, int ppem, uint8_t **bits, int *w, int *h,
               int *left, int *top, int *advance);
/* The font's masters (0: it is no Multiple Master font). */
int t1_masters(const t1_font *f);
void t1_prepare_job(const machine_print_job *job);
void t1_reset(void);
/* print_ps.c: the Mac's glyph name for a MacRoman character from 128 */
const char *print_ps_mac_glyph(int c);

/* ---- The serial printers' dialogs and pages (rasterprint.c) ---- */
/* Whether the Chooser's printer is one of them (its model, else -1). */
int raster_model(void);
void raster_default(gaddr rec);
bool raster_style_dialog(gaddr h);
bool raster_job_dialog(gaddr h);
/* The job's spec: the Chooser's printer and what the dialogs chose. */
void raster_job_spec(gaddr rec, char *out, size_t size);
/* A page begun and ended in the printing port: its bitmap at the
 * printer's dots an inch (the port's own, or its picture drawn again). */
void raster_open_page(gaddr port, gaddr rec);
bool raster_close_page(gaddr port, gaddr rec, iw_page *out);
/* Hand Feed's wait for the next sheet. */
void raster_hand_feed(int page);
void raster_reset(void);

/* ---- Desktop printers (dtprint.c) ---- */
/* Each printer set up as a file on the desktop, its type its state (the
 * default 'dpcn', 'dpnn', not available 'dpna'), made or brought up to
 * date; a desktop printer file's printer spec and name (false: none). */
void dtp_update(void);
bool dtp_of_file(const char *path, char *spec, size_t size, char *name, size_t nsize);
/* Desktop PrintMonitor's window: PrintMonitor showing one printer's
 * queue (da_printmonitor.c); opened as a desk accessory. */
void printmonitor_for_printer(const char *spec, const char *name);
bool printmonitor_open_desktop(const char *spec, const char *name);

/* print.c: a job printed where a printer spec (and PDF folder) says */
bool print_dispatch(const machine_print_job *job, const char *spec, const char *folder, const iw_page *bitmaps,
                    int nbitmaps);
bool print_job_in_progress(void);
bool pap_print(const machine_print_job *job, const char *nbp);

/* pap.c */
bool pap_send_reply(const char *nbp, const char *ps, size_t len, char *reply, size_t rsize, char *err,
                    size_t errlen);

#endif
