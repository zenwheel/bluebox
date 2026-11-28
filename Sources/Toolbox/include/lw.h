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
enum { LW_FILE_PS, LW_FILE_EPS, LW_FILE_PDF };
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
laid_out *print_lay_out(const machine_print_job *job, const machine_print_page *pages, int n, const lw_layout *l);
const machine_print_page *print_laid_out_pages(const laid_out *k, int *n);
void print_layout_free(laid_out *k);
const char *lw_color_option(const lw_layout *l);
char *lw_color_features(const lw_layout *l);
/* The panel the Print dialog opens on (0 General, 1 Layout, 2 Color
 * Matching): the one last shown, as LaserWriter 8 kept it. */
void lw_job_set_panel(int panel);
/* Destination: File: where the job's PostScript goes. */
bool lw_job_to_file(char *path, size_t size);
void lwprint_reset(void);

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
