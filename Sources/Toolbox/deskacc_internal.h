/* The desk accessories' common part (deskacc.c), for the desk
 * accessories themselves (da_*.c). */
#ifndef DESKACC_INTERNAL_H
#define DESKACC_INTERNAL_H

#include <stdbool.h>
#include <stdint.h>

#include "deskacc.h"
#include "forks.h"
#include "qd_internal.h"
#include "tb_internal.h"

enum {
    da_nullEvent = 0, da_mouseDown = 1, da_mouseUp = 2, da_keyDown = 3, da_keyUp = 4, da_autoKey = 5,
    da_updateEvt = 6, da_diskEvt = 7, da_activateEvt = 8,
};
enum { da_accUndo = 68, da_accCut = 70, da_accCopy = 71, da_accPaste = 72, da_accClear = 73 };
enum { da_cmdKey = 0x0100, da_shiftKey = 0x0200, da_alphaLock = 0x0400, da_optionKey = 0x0800,
       da_controlKey = 0x1000, da_activeFlag = 1 };

/* The System file's 'bbDA' 0, where their files' glue goes on into. */
size_t da_system_resources(rsrc_spec *specs, size_t n, size_t max);
/* The resources added to the System file (System Additions), after ours;
 * the specs point into the file read, until da_system_additions_done. */
size_t da_system_additions(rsrc_spec *specs, size_t n, size_t max);
void da_system_additions_done(void);
void da_additions_path(char *out, size_t size);

/* One desk accessory: what its DRVR says and its routines. */
typedef struct {
    const char *name;   /* MacRoman: the file's, the DRVR's (after its NUL) */
    uint32_t creator;   /* the file's creator, and how its DRVR is known */
    uint16_t emask;     /* the events its windows take */
    int16_t delay;      /* ticks between accRun calls; negative: none */
    int16_t menu_id;    /* its menu's ID (negative), 0 for none */
    const char *const *icon; /* its icon: 32 rows of 32 ('#' black) */
    bool (*open)(void);           /* make its window (the port is saved round it) */
    void (*close)(void);          /* put everything away */
    void (*event)(gaddr evt);     /* an event for one of its windows */
    void (*run)(void);            /* time (accRun) */
    void (*edit)(int cmd);        /* da_accUndo .. da_accClear */
    void (*menu)(int item);       /* an item of its menu */
    void (*goodbye)(void);        /* the program is quitting: keep what needs keeping */
    void (*reopen)(void);         /* opened again while open (NULL: its window comes forward) */
    void (*select_all)(void);     /* Select All (NULL: it has nothing to select) */
} da_class;

extern const da_class da_calculator, da_notepad, da_scrapbook, da_keycaps, da_stickies, da_jigsaw,
    da_simplesound, da_alarmclock, da_printmonitor;

/* Inside a desk accessory's routine: its driver refnum, its entry. */
int16_t da_refnum(void);
gaddr da_dce(void);
/* Guest scratch: Pascal strings and rectangles in turn, longs, and a
 * block of n bytes (up to 4K, until the next call of da_block). */
gaddr da_pstr(const char *mac);
gaddr da_rect(qrect r);
gaddr da_long(void);
gaddr da_block(uint32_t n);
/* A window of the desk accessory's own (windowKind its refnum), made
 * hidden; the first is the entry's dCtlWindow. */
gaddr da_new_window(qrect bounds, const char *title, int16_t proc, bool goaway, bool color);
void da_dispose_window(gaddr w);
/* The desk accessory's menu: made at open (NewMenu with menu_id),
 * shown while one of its windows is in front. */
void da_set_menu(gaddr mh);
gaddr da_menu(void);
/* Closing itself, as its close box would. */
void da_close_self(void);
/* The text font, size and face. */
void da_font(int font, int size, int face);
int da_text_width(const char *mac);
void da_draw_text(int h, int v, const char *mac);
void da_rgb_fore(uint16_t r, uint16_t g, uint16_t b);
void da_rgb_back(uint16_t r, uint16_t g, uint16_t b);
/* A pixel pattern of two colours (rows: a bit set for the second), its
 * rows as they are for black and white. */
gaddr da_two_colour_pattern(const uint8_t rows[8], const uint16_t colours[2][3]);
/* One level of Undo for a desk accessory's TextEdit text: kept before a
 * change (typing: before the first key of a run), put back by da_undo,
 * which keeps what it replaced, so a second Undo redoes; forgotten when
 * the text is another (a page turned) or the record goes. */
void da_undo_mark(gaddr te, bool typing);
void da_undo_end_typing(void);
bool da_undo(gaddr te);
void da_undo_forget(gaddr te);
/* An event's point in the current port's coordinates. */
uint32_t da_local_where(gaddr evt);
/* A host path in the System Folder (sub NULL) or a folder in it. */
void da_system_path(const char *sub, const char *name, char *out, size_t size);
/* Reading and writing a whole file's data or resource fork on the host. */
bool da_read_fork(const char *path, bool rsrc, uint8_t **buf, size_t *len);
bool da_write_file(const char *path, const uint8_t *data, size_t dlen, const uint8_t *rsrc, size_t rlen, uint32_t type,
                   uint32_t creator);
/* An ICN# from 32 rows of art, its mask the outline filled. */
void da_make_icn(const char *const *art, uint8_t out[256]);

#endif
