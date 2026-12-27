/* Blue Box's own Apple menu items (deskacc.c and da_*.c): desk
 * accessories written in C, kept as files in the System Folder's Apple
 * Menu Items.  What the host and the tests reach of them: the files, and
 * the logic each keeps apart from its window. */
#ifndef DESKACC_H
#define DESKACC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* How many there are, and each one's name (MacRoman) and creator. */
int da_count(void);
const char *da_name(int i);
uint32_t da_creator(int i);
/* The desk accessory file of one (a resource fork, malloc'd): its DRVR
 * and its icons. */
bool da_file_fork(int i, uint8_t **fork, size_t *len);
/* Put the files in the Apple Menu Items folder of the System Folder at
 * sysfolder (one a user has thrown away is not put back); returns how
 * many were written. */
int da_install_into(const char *sysfolder);

/* ---- The Calculator's arithmetic (da_calc.c) ----
 * As the classic Calculator worked it: no precedence, each operator
 * finishes the one before it; C clears everything, E (Clear) the number
 * being typed; % takes the number typed as a percentage of the one before
 * it. */
typedef struct {
    double acc;         /* the result so far */
    double entry;       /* the number shown */
    char text[32];      /* the number as typed, when typing */
    char op;            /* the operator waiting: + - * / or 0 */
    bool typing;        /* a number is being typed */
    bool error;         /* division by zero or overflow: shown until cleared */
} calc_state;
void calc_reset(calc_state *s);
/* One key: digits, '.', + - * / = % , 'C' (clear), 'E' (clear entry);
 * false if the Calculator has no such key. */
bool calc_key(calc_state *s, char key);
/* The display: up to 12 characters. */
void calc_display(const calc_state *s, char *out, size_t size);

/* ---- The Note Pad's file (da_notepad.c) ----
 * "Note Pad File" in the System Folder, as System 7.5's Note Pad keeps it
 * (type and creator 'npdt'): each note's text a 'TEXT' resource numbered
 * from 1 (an empty one has none), 'pref' 128 the number of notes, the one
 * shown, its selection, the font and size and the window, and the data
 * fork eight 256-byte pages for older Note Pads, saying where the notes
 * are.  Read too: those eight pages alone (System 6's and 7's Note Pad)
 * and Blue Box's own file before ('BBnp', the page count, the page shown,
 * each page's length and text). */
enum { NOTEPAD_MAX_PAGES = 256, NOTEPAD_PAGE_MAX = 32000, NOTEPAD_OLD_PAGES = 8 };
typedef struct {
    int pages, current;   /* current from 0 */
    int font, size;       /* the text's */
    int sel_start, sel_end;
    int16_t window[4];    /* the window's content, global; all 0 when not kept */
    uint16_t len[NOTEPAD_MAX_PAGES];
    char *text[NOTEPAD_MAX_PAGES]; /* malloc'd; NULL for an empty note */
} notepad_doc;
/* Eight empty notes in Geneva 12 (d's old text is not freed). */
void notepad_blank(notepad_doc *d);
/* Its text freed, and blank again. */
void notepad_free(notepad_doc *d);
/* A file's forks read into d (blank first: free a doc read before). */
bool notepad_read(const uint8_t *data, size_t dlen, const uint8_t *rsrc, size_t rlen, notepad_doc *d);
/* The forks to write (malloc'd). */
bool notepad_write(const notepad_doc *d, uint8_t **data, size_t *dlen, uint8_t **rsrc, size_t *rlen);
void notepad_set_page(notepad_doc *d, int page, const char *text, size_t len);
const char *notepad_page(const notepad_doc *d, int page, size_t *len);
/* New Note: a blank note put in after `after` (from 0), the one shown.
 * False when the pad is full (NOTEPAD_MAX_PAGES notes). */
bool notepad_new_note(notepad_doc *d, int after);
/* Delete Note: the note at `page` taken out, the rest moved down, the one
 * before it (or the first) shown.  False for a page out of range or the
 * one note a pad always keeps. */
bool notepad_delete_note(notepad_doc *d, int page);
/* Go To Note: the note numbered `page1` (from 1) shown.  False when there
 * is no such note. */
bool notepad_goto(notepad_doc *d, int page1);

/* ---- The Scrapbook's file (da_scrapbook.c) ----
 * "Scrapbook File" in the System Folder, a resource file: each item's
 * kinds of data as resources of those types, all with the item's ID, and
 * 'SMAP' 0 the items' IDs in order. */
enum { SCRAP_MAX_ITEMS = 512, SCRAP_MAX_KINDS = 8 };
typedef struct {
    int count;
    int16_t ids[SCRAP_MAX_ITEMS];
} scrapbook_map;
/* The map of a Scrapbook file's resource fork (empty if none). */
bool scrapbook_read_map(const uint8_t *fork, size_t len, scrapbook_map *m);
/* One item's kinds of data, in the order kept: types, lengths, and the
 * data (pointers into fork). */
int scrapbook_item(const uint8_t *fork, size_t len, int16_t id, uint32_t types[SCRAP_MAX_KINDS],
                   const uint8_t *data[SCRAP_MAX_KINDS], uint32_t lens[SCRAP_MAX_KINDS]);
/* A fork with an item added at index at (0 the first), its kinds given;
 * malloc'd. */
bool scrapbook_add(const uint8_t *fork, size_t len, int at, int n, const uint32_t *types, const uint8_t *const *data,
                   const uint32_t *lens, uint8_t **out, size_t *out_len);
/* A fork with the item at index at taken out; malloc'd. */
bool scrapbook_remove(const uint8_t *fork, size_t len, int at, uint8_t **out, size_t *out_len);

/* ---- The Jigsaw Puzzle (da_jigsaw.c), for the tests ---- */
int jigsaw_groups(int *pieces);
/* PrintMonitor's rows (the documents waiting); -1 while it is shut. */
int printmonitor_rows(void);
bool jigsaw_drop(int col, int row, int dh, int dv);
bool jigsaw_offset_to_fit(int col, int row, int dir, int *dh, int *dv);
bool jigsaw_piece_place(int col, int row, int *h, int *v, int *w, int *hh);
bool jigsaw_piece_under(int h, int v, int *col, int *row);

#endif
