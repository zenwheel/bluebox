/*
 * The Note Pad: notes kept in the System Folder's "Note Pad File", as
 * System 7.5's Note Pad keeps them.  A note fills the window, with a
 * scroll bar at the right; its bottom left corner is turned up, with the
 * note's number in the middle below: a click on the turned-up corner goes
 * back a note, on the next note showing under it forward.  The window
 * grows and zooms.  Typing and the Edit commands work on the note shown;
 * the notes are written out when one is turned, a few seconds after
 * typing stops, and when it closes or the program quits.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "deskacc_internal.h"
#include "m68k.h"
#include "trap.h"

/* ---------------------------------------------------------------------- */
/* The file */

enum { PREF_LEN = 146, PREF_VERSION = 3, OLD_PAGE = 256 };
#define TEXT_TYPE 0x54455854u
#define PREF_TYPE 0x70726566u

/* What a Note Pad older than 7.5 shows on its first page. */
static const char older_note[] = "These notes were written by a newer Note Pad (System 7.5's, or Blue Box's), "
                                 "which keeps them where this one cannot read them. Open them with it.";

void notepad_blank(notepad_doc *d)
{
    memset(d, 0, sizeof *d);
    d->pages = NOTEPAD_OLD_PAGES;
    d->font = 3; /* Geneva 12, Note Pad 7.5's own */
    d->size = 12;
}

void notepad_free(notepad_doc *d)
{
    for (int i = 0; i < NOTEPAD_MAX_PAGES; i++)
        bb_free(d->text[i]);
    notepad_blank(d);
}

static uint16_t be16_at(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static void put16(uint8_t *p, int v) { p[0] = (uint8_t)(v >> 8), p[1] = (uint8_t)v; }

void notepad_set_page(notepad_doc *d, int page, const char *text, size_t len)
{
    if (page < 0 || page >= NOTEPAD_MAX_PAGES)
        return;
    if (len > NOTEPAD_PAGE_MAX)
        len = NOTEPAD_PAGE_MAX;
    if (page >= d->pages)
        d->pages = page + 1;
    bb_free(d->text[page]);
    d->text[page] = NULL;
    d->len[page] = 0;
    if (!len)
        return;
    d->text[page] = bb_malloc(len, BB_BYTES);
    if (!d->text[page])
        return;
    memcpy(d->text[page], text, len);
    d->len[page] = (uint16_t)len;
}

const char *notepad_page(const notepad_doc *d, int page, size_t *len)
{
    bool in = page >= 0 && page < d->pages && d->text[page];
    *len = in ? d->len[page] : 0;
    return in ? d->text[page] : "";
}

/* Blue Box's own file before: 'BBnp', the page count, the page shown, and
 * each page's length and text. */
static bool read_bbnp(const uint8_t *data, size_t len, notepad_doc *d)
{
    if (len < 8 || memcmp(data, "BBnp", 4))
        return false;
    int pages = be16_at(data + 4), current = be16_at(data + 6);
    if (pages < 1 || pages > NOTEPAD_MAX_PAGES)
        return false;
    size_t at = 8;
    for (int i = 0; i < pages; i++) {
        if (at + 2 > len)
            return false;
        size_t n = be16_at(data + at);
        at += 2;
        if (n > NOTEPAD_PAGE_MAX || at + n > len)
            return false;
        notepad_set_page(d, i, (const char *)data + at, n);
        at += n;
    }
    d->pages = pages < NOTEPAD_OLD_PAGES ? NOTEPAD_OLD_PAGES : pages;
    d->current = current < d->pages ? current : 0;
    return true;
}

/* System 6's and 7's: eight pages of 256 bytes, the text up to a NUL. */
static bool read_pages(const uint8_t *data, size_t len, notepad_doc *d)
{
    if (len != NOTEPAD_OLD_PAGES * OLD_PAGE)
        return false;
    for (int i = 0; i < NOTEPAD_OLD_PAGES; i++) {
        const uint8_t *p = data + i * OLD_PAGE;
        size_t n = 0;
        while (n < OLD_PAGE && p[n])
            n++;
        notepad_set_page(d, i, (const char *)p, n);
    }
    return true;
}

/* Note Pad 7.5's: 'TEXT' n the nth note, 'pref' 128 the rest: the
 * version (3), the font, its style and size, the number of notes, the
 * selection in the one shown (at 12), the window's content rectangle (at
 * 136) and the note shown, from 1 (at 144). */
static bool read_75(const uint8_t *rsrc, size_t rlen, notepad_doc *d)
{
    rsrc_index idx;
    char err[128];
    if (!rsrc || !rlen || !rsrc_parse(rsrc, rlen, &idx, err, sizeof err))
        return false;
    bool found = false;
    for (size_t i = 0; i < idx.count; i++) {
        rsrc_entry *e = &idx.entries[i];
        const uint8_t *p = rsrc_data(rsrc, &idx, e);
        if (e->type == PREF_TYPE && e->id == 128 && e->data_len >= 12) {
            found = true;
            d->font = (int16_t)be16_at(p + 2);
            d->size = (int16_t)be16_at(p + 6);
            int n = (int16_t)be16_at(p + 8);
            if (n > d->pages)
                d->pages = n > NOTEPAD_MAX_PAGES ? NOTEPAD_MAX_PAGES : n;
            if (e->data_len >= 16) {
                d->sel_start = be16_at(p + 12);
                d->sel_end = be16_at(p + 14);
            }
            if (e->data_len >= PREF_LEN) {
                for (int k = 0; k < 4; k++)
                    d->window[k] = (int16_t)be16_at(p + 136 + 2 * k);
                d->current = (int16_t)be16_at(p + 144) - 1;
            }
        } else if (e->type == TEXT_TYPE && e->id >= 1 && e->id <= NOTEPAD_MAX_PAGES) {
            found = true;
            notepad_set_page(d, e->id - 1, (const char *)p, e->data_len);
        }
    }
    rsrc_index_free(&idx);
    if (d->size < 6 || d->size > 127)
        d->size = 12;
    if (d->current < 0 || d->current >= d->pages)
        d->current = 0;
    return found;
}

bool notepad_read(const uint8_t *data, size_t dlen, const uint8_t *rsrc, size_t rlen, notepad_doc *d)
{
    notepad_blank(d);
    if (read_75(rsrc, rlen, d))
        return true;
    notepad_free(d);
    if (data && read_bbnp(data, dlen, d))
        return true;
    notepad_free(d);
    return data && read_pages(data, dlen, d);
}

bool notepad_write(const notepad_doc *d, uint8_t **data, size_t *dlen, uint8_t **rsrc, size_t *rlen)
{
    *data = bb_malloc(NOTEPAD_OLD_PAGES * OLD_PAGE, BB_BYTES);
    rsrc_spec *specs = bb_malloc((NOTEPAD_MAX_PAGES + 1) * sizeof *specs, BB_BYTES);
    uint8_t pref[PREF_LEN];
    if (!*data || !specs) {
        bb_free(*data);
        bb_free(specs);
        *data = NULL;
        return false;
    }
    memset(*data, 0, NOTEPAD_OLD_PAGES * OLD_PAGE);
    memcpy(*data, older_note, sizeof older_note - 1);
    *dlen = NOTEPAD_OLD_PAGES * OLD_PAGE;
    size_t n = 0;
    for (int i = 0; i < d->pages && i < NOTEPAD_MAX_PAGES; i++)
        if (d->len[i] && d->text[i]) /* an empty note has none, as 7.5's */
            specs[n++] = (rsrc_spec){ TEXT_TYPE, (int16_t)(i + 1), NULL, 0, (const uint8_t *)d->text[i], d->len[i], 0 };
    memset(pref, 0, sizeof pref);
    put16(pref, PREF_VERSION);
    put16(pref + 2, d->font);
    put16(pref + 6, d->size);
    put16(pref + 8, d->pages);
    put16(pref + 12, d->sel_start);
    put16(pref + 14, d->sel_end);
    for (int k = 0; k < 4; k++)
        put16(pref + 136 + 2 * k, d->window[k]);
    put16(pref + 144, d->current + 1);
    specs[n++] = (rsrc_spec){ PREF_TYPE, 128, NULL, 0, pref, PREF_LEN, 0 };
    bool ok = rsrc_build(specs, n, rsrc, rlen);
    bb_free(specs);
    if (!ok) {
        bb_free(*data);
        *data = NULL;
    }
    return ok;
}

/* ---------------------------------------------------------------------- */
/* The window */


static const char *const icon[32] = {
    "                                ",
    "                                ",
    "      #####################     ",
    "      #                   ##    ",
    "      #                   # #   ",
    "      #  ##############   #  #  ",
    "      #                   #####  ",
    "      #  ################     # ",
    "      #                       # ",
    "      #  ###########          # ",
    "      #                       # ",
    "      #  ##############       # ",
    "      #                       # ",
    "      #  ################     # ",
    "      #                       # ",
    "      #  ########             # ",
    "      #                       # ",
    "      #                       # ",
    "      #                       # ",
    "      #                       # ",
    "      #                       # ",
    "      #                       # ",
    "      #                       # ",
    "      #                       # ",
    "      #     #                 # ",
    "      #    ##                 # ",
    "      #   # #                 # ",
    "      #  #  #                 # ",
    "      # #####                 # ",
    "      ##                      # ",
    "      ######################### ",
    "                                ",
};


/* Note Pad 7.5's window, as measured: 220 by 270, the scroll bar on the
 * right above the grow box, the corner (24 square) turned up 30 from the
 * bottom, the note's edge under the text and the edges of the notes below
 * it as five lines, light and dark in turn. */
enum { WIN_W = 220, WIN_H = 270, BAR_W = 15, CORNER = 24, EDGES = 5, MIN_W = 160, MIN_H = 200 };

static struct {
    gaddr window, te, bar;
    gaddr pages[NOTEPAD_MAX_PAGES]; /* handles of each note's text (the shown one is in the TERec) */
    int count, current, font, size;
    bool dirty, active;
    uint32_t typed_ticks;
} np;

static void file_path(char *out, size_t size) { da_system_path(NULL, "Note Pad File", out, size); }

static qrect content(void) { return qrect_get(np.window + GrafPort_portRect_off); }

/* Where the text goes: the note above its turned-up corner. */
static qrect text_view(void)
{
    qrect c = content();
    return (qrect){ 4, 4, (int16_t)(c.bottom - CORNER - EDGES - 2), (int16_t)(c.right - BAR_W - 4) };
}

/* The shown note's text back in its handle. */
static void keep_page(void)
{
    if (!np.te)
        return;
    gaddr th = tb_TEGetText(np.te);
    int32_t n = (int16_t)rd16(rd32(np.te) + TERec_teLength_off);
    if (n < 0)
        n = 0;
    tb_SetHandleSize(np.pages[np.current], n);
    gmemcpy(rd32(np.pages[np.current]), rd32(th), (uint32_t)n);
}

static void save(void)
{
    if (!np.dirty)
        return;
    keep_page();
    notepad_doc *d = bb_malloc(sizeof *d, BB_BYTES);
    if (!d)
        return;
    notepad_blank(d);
    d->pages = np.count;
    d->current = np.current;
    d->font = np.font;
    d->size = np.size;
    gaddr te = rd32(np.te);
    d->sel_start = rd16(te + TERec_selStart_off);
    d->sel_end = rd16(te + TERec_selEnd_off);
    /* the content in global coordinates */
    gaddr pm = np.window + GrafPort_portBits_off;
    qrect c = content(), b = qrect_get(pm + BitMap_bounds_off);
    d->window[0] = (int16_t)(c.top - b.top), d->window[1] = (int16_t)(c.left - b.left);
    d->window[2] = (int16_t)(c.bottom - b.top), d->window[3] = (int16_t)(c.right - b.left);
    char *buf = bb_malloc(NOTEPAD_PAGE_MAX, BB_BYTES);
    for (int i = 0; i < np.count && buf; i++) {
        int32_t n = tb_GetHandleSize(np.pages[i]);
        if (n > NOTEPAD_PAGE_MAX)
            n = NOTEPAD_PAGE_MAX;
        gget(buf, rd32(np.pages[i]), (uint32_t)n);
        notepad_set_page(d, i, buf, (size_t)n);
    }
    bb_free(buf);
    uint8_t *data, *rsrc;
    size_t dlen, rlen;
    if (notepad_write(d, &data, &dlen, &rsrc, &rlen)) {
        char path[1024];
        file_path(path, sizeof path);
        if (da_write_file(path, data, dlen, rsrc, rlen, fourcc("npdt"), fourcc("npdt")))
            np.dirty = false;
        bb_free(data);
        bb_free(rsrc);
    }
    notepad_free(d);
    bb_free(d);
}

static qrect load(void)
{
    notepad_doc *d = bb_malloc(sizeof *d, BB_BYTES);
    qrect at = { 51, 35, 51 + WIN_H, 35 + WIN_W }; /* where 7.5's first opens */
    if (!d)
        return at;
    char path[1024];
    file_path(path, sizeof path);
    uint8_t *data = NULL, *rsrc = NULL;
    size_t dlen = 0, rlen = 0;
    da_read_fork(path, false, &data, &dlen);
    da_read_fork(path, true, &rsrc, &rlen);
    if (!notepad_read(data, dlen, rsrc, rlen, d))
        notepad_blank(d);
    bb_free(data);
    bb_free(rsrc);
    np.count = d->pages;
    for (int i = 0; i < np.count; i++) {
        size_t n;
        const char *t = notepad_page(d, i, &n);
        np.pages[i] = tb_NewHandle((int32_t)n, false, false);
        if (np.pages[i])
            gput(rd32(np.pages[i]), t, (uint32_t)n);
    }
    np.current = d->current;
    np.font = d->font;
    np.size = d->size;
    int16_t *w = d->window;
    if (w[2] - w[0] >= MIN_H && w[3] - w[1] >= MIN_W && w[0] >= 20)
        at = (qrect){ w[0], w[1], w[2], w[3] };
    notepad_free(d);
    bb_free(d);
    return at;
}

/* The scroll bar: lines of text, as many as do not show. */
static int line_height(void) { return (int16_t)rd16(rd32(np.te) + TERec_lineHeight_off); }

static void adjust_bar(void)
{
    gaddr te = rd32(np.te);
    qrect v = qrect_get(te + TERec_viewRect_off), d = qrect_get(te + TERec_destRect_off);
    int lh = line_height() > 0 ? line_height() : 12;
    int lines = (int16_t)rd16(te + TERec_nLines_off);
    int teLen = (int16_t)rd16(te + TERec_teLength_off);
    if (teLen > 0 && rd8(rd32(rd32(te + TERec_hText_off)) + (uint32_t)teLen - 1) == 13)
        lines++; /* the empty line after a last Return */
    int shown = (v.bottom - v.top) / lh;
    int max = lines - shown > 0 ? lines - shown : 0;
    int value = (v.top - d.top) / lh;
    if (value > max)
        max = value;
    tb_SetControlMaximum(np.bar, (int16_t)max);
    tb_SetControlValue(np.bar, (int16_t)value);
    tb_HiliteControl(np.bar, (int16_t)(np.active ? 0 : 255)); /* arrows while in front, as 7.5's */
}

static void scroll_to(int value)
{
    gaddr te = rd32(np.te);
    qrect v = qrect_get(te + TERec_viewRect_off), d = qrect_get(te + TERec_destRect_off);
    int lh = line_height() > 0 ? line_height() : 12;
    int now = (v.top - d.top) / lh;
    if (value != now)
        tb_TEScroll(0, (int16_t)((now - value) * lh), np.te);
    tb_SetControlValue(np.bar, (int16_t)value);
}

/* pascal void action(ControlHandle, short part): a line for an arrow, a
 * windowful less a line for the grey. */
static void bar_action(cpu68k *c, uint16_t tw)
{
    (void)tw;
    uint32_t ret = cpu_pop32(c);
    int16_t part = (int16_t)cpu_pop16(c);
    cpu_pop32(c);
    qrect v = text_view();
    int lh = line_height() > 0 ? line_height() : 12;
    int page = (v.bottom - v.top) / lh - 1;
    int step = part == 20 ? -1 : part == 21 ? 1 : part == 22 ? -(page > 1 ? page : 1) : part == 23 ? (page > 1 ? page : 1) : 0;
    int value = tb_GetControlValue(np.bar) + step;
    int max = (int16_t)rd16(rd32(np.bar) + ControlRecord_contrlMax_off);
    if (value < 0)
        value = 0;
    if (value > max)
        value = max;
    scroll_to(value);
    cpu_push32(c, ret);
}

static void show_page(void)
{
    da_undo_forget(np.te); /* the text is another page's now */
    gaddr h = np.pages[np.current];
    tb_HLock(h);
    tb_TESetText(rd32(h), tb_GetHandleSize(h), np.te);
    tb_HUnlock(h);
    gaddr te = rd32(np.te);
    qrect v = qrect_get(te + TERec_viewRect_off);
    qrect_put(te + TERec_destRect_off, v);
    tb_TECalText(np.te);
    tb_TESetSelect(0, 0, np.te);
    adjust_bar();
}

/* The turned-up corner: the next note showing below its diagonal, the
 * curl above it shading from dark at the fold to light. */
static void draw_corner(void)
{
    qrect c = content();
    int top = c.bottom - EDGES - CORNER - 1; /* the corner's top edge */
    static const uint8_t shade[16] = { 0x44, 0x88, 0x99, 0xAA, 0xBB, 0xBB, 0xBB, 0xCC,
                                       0xCC, 0xCC, 0xDD, 0xDD, 0xDD, 0xDD, 0xDD, 0xEE };
    gaddr rgb = da_block(6);
    for (int v = top + 1; v < top + CORNER; v++)
        for (int h = 0; h < CORNER - 1; h++) {
            int k = h - (v - top);
            uint16_t g = k < 0 ? 0xEEEE : k < 16 ? (uint16_t)(shade[k] * 0x101) : (k + v) & 1 ? 0xFFFF : 0xEEEE;
            wr16(rgb, g), wr16(rgb + 2, g), wr16(rgb + 4, g);
            tb_SetCPixel((int16_t)h, (int16_t)v, rgb);
        }
    da_rgb_fore(0xEEEE, 0xEEEE, 0xEEEE); /* the next note below the corner */
    tb_MoveTo(0, (int16_t)(top + CORNER));
    tb_LineTo(CORNER - 1, (int16_t)(top + CORNER));
    da_rgb_fore(0, 0, 0);
    tb_MoveTo(-1, (int16_t)top);
    tb_LineTo(CORNER - 1, (int16_t)top);
    tb_LineTo(CORNER - 1, (int16_t)(top + CORNER - 1));
    tb_MoveTo(CORNER, (int16_t)(top + CORNER));
    tb_LineTo((int16_t)(c.right - BAR_W - 1), (int16_t)(top + CORNER));
}

/* The grow box alone: no line across for a horizontal scroll bar. */
static void draw_grow_box(void)
{
    qrect c = content();
    gaddr clip = tb_NewRgn();
    tb_GetClip(clip);
    tb_ClipRect(da_rect((qrect){ (int16_t)(c.bottom - BAR_W), (int16_t)(c.right - BAR_W), c.bottom, c.right }));
    tb_DrawGrowIcon(np.window);
    tb_SetClip(clip);
    tb_DisposeRgn(clip);
}

/* Below the note: the edges of the ones under it, light and dark. */
static void draw_edges(void)
{
    qrect c = content();
    for (int i = 0; i < EDGES; i++) {
        uint16_t g = i & 1 ? 0x4444 : 0xEEEE;
        da_rgb_fore(g, g, g);
        int v = c.bottom - EDGES + i;
        tb_MoveTo(0, (int16_t)v);
        tb_LineTo((int16_t)(c.right - BAR_W - 1), (int16_t)v);
    }
    da_rgb_fore(0, 0, 0);
}

static void draw_number(void)
{
    qrect c = content();
    char num[8];
    snprintf(num, sizeof num, "%d", np.current + 1);
    da_font(3, 12, 0); /* Geneva 12 */
    qrect r = { (int16_t)(c.bottom - EDGES - CORNER), CORNER, (int16_t)(c.bottom - EDGES - 1),
                (int16_t)(c.right - BAR_W - 1) };
    tb_EraseRect(da_rect(r));
    da_draw_text((c.right - da_text_width(num)) / 2, c.bottom - 14, num);
    da_font(np.font, np.size, 0);
}

static void draw(void)
{
    qrect c = content();
    qrect page = { 0, 0, (int16_t)(c.bottom - EDGES - CORNER - 1), (int16_t)(c.right - BAR_W) };
    tb_EraseRect(da_rect(page));
    tb_TEUpdate(da_rect(page), np.te);
    draw_corner();
    draw_number();
    draw_edges();
    tb_DrawControls(np.window);
    draw_grow_box();
}

static void turn(int by)
{
    keep_page();
    np.current = (np.current + by + np.count) % np.count;
    show_page();
    tb_InvalRect(da_rect((qrect){ 0, 0, 2000, 2000 }));
    np.dirty = true;
    save();
}

/* The window's size changed: the text, the scroll bar and the corner. */
static void resized(void)
{
    qrect c = content();
    qrect v = text_view();
    gaddr te = rd32(np.te);
    qrect d = qrect_get(te + TERec_destRect_off);
    qrect_put(te + TERec_viewRect_off, v);
    qrect_put(te + TERec_destRect_off, (qrect){ d.top, v.left, (int16_t)(d.top + v.bottom - v.top), v.right });
    tb_TECalText(np.te);
    tb_MoveControl(np.bar, (int16_t)(c.right - BAR_W), -1);
    tb_SizeControl(np.bar, BAR_W + 1, (int16_t)(c.bottom - 13));
    scroll_to(0);
    adjust_bar();
    tb_InvalRect(da_rect((qrect){ 0, 0, 2000, 2000 }));
    np.dirty = true;
}

static void click(gaddr evt)
{
    uint32_t global = rd32(evt + EventRecord_where_off);
    gaddr wp = da_long();
    int16_t part = tb_FindWindow(global, wp);
    if (part == 7 || part == 8) { /* inZoomIn, inZoomOut */
        if (tb_TrackBox(np.window, global, part)) {
            tb_SetPort(np.window);
            tb_EraseRect(da_rect((qrect){ 0, 0, 2000, 2000 }));
            tb_ZoomWindow(np.window, part, 0);
            resized();
        }
        return;
    }
    uint32_t where = da_local_where(evt);
    int h = pt_h(where), v = pt_v(where);
    qrect c = content();
    int16_t mods = (int16_t)rd16(evt + EventRecord_modifiers_off);
    if (part == 5 || (h >= c.right - BAR_W && v >= c.bottom - BAR_W)) { /* inGrow */
        qrect limits = { MIN_H, MIN_W, 2000, 2000 };
        int32_t size = tb_GrowWindow(np.window, global, da_rect(limits));
        if (size) {
            tb_SizeWindow(np.window, (int16_t)(size & 0xFFFF), (int16_t)(size >> 16), 1);
            resized();
        }
        return;
    }
    gaddr chp = da_long();
    int16_t cp = tb_FindControl(where, np.window, chp);
    if (cp && rd32(chp) == np.bar) {
        if (cp == 129) { /* the thumb */
            tb_TrackControl(np.bar, where, 0);
            scroll_to(tb_GetControlValue(np.bar));
        } else {
            tb_TrackControl(np.bar, where, native_stub_for(bar_action, "Note Pad scroll", 0));
        }
        return;
    }
    int top = c.bottom - EDGES - CORNER - 1;
    if (v > top && v < top + CORNER && h < CORNER - 1) {
        /* the curl above the diagonal back, the next note below it on */
        turn(h - (v - top) >= 0 ? -1 : 1);
        return;
    }
    if (v < top && h < c.right - BAR_W) {
        da_undo_end_typing();
        tb_TEClick(where, (int8_t)((mods & da_shiftKey) != 0), np.te);
        adjust_bar();
    }
}

static void np_event(gaddr evt)
{
    switch ((int16_t)rd16(evt + EventRecord_what_off)) {
    case da_mouseDown: click(evt); break;
    case da_keyDown:
    case da_autoKey: {
        uint8_t ch = (uint8_t)rd32(evt + EventRecord_message_off);
        int32_t len = (int16_t)rd16(rd32(np.te) + TERec_teLength_off);
        if (ch >= 32 && ch != 127 && len >= NOTEPAD_PAGE_MAX - 1) {
            tb_SysBeep(1);
            break;
        }
        if (ch >= 0x1C && ch <= 0x1F) /* the arrows only move */
            da_undo_end_typing();
        else
            da_undo_mark(np.te, true);
        tb_TEKey(ch, np.te);
        adjust_bar();
        np.dirty = true;
        np.typed_ticks = rd32(LM_Ticks);
        break;
    }
    case da_updateEvt:
        tb_BeginUpdate(np.window);
        draw();
        tb_EndUpdate(np.window);
        break;
    case da_activateEvt:
        np.active = rd16(evt + EventRecord_modifiers_off) & da_activeFlag;
        if (np.active)
            tb_TEActivate(np.te);
        else
            tb_TEDeactivate(np.te);
        adjust_bar();
        draw_grow_box();
        break;
    default: break;
    }
}

static void np_run(void)
{
    if (np.active)
        tb_TEIdle(np.te);
    if (np.dirty && rd32(LM_Ticks) - np.typed_ticks > 5 * 60)
        save();
}

static void np_edit(int cmd)
{
    if (cmd == da_accCut || cmd == da_accPaste || cmd == da_accClear)
        da_undo_mark(np.te, false);
    switch (cmd) {
    case da_accUndo:
        if (!da_undo(np.te))
            return;
        tb_InvalRect(da_rect(text_view()));
        break;
    case da_accCut:
        tb_TECut(np.te);
        tb_ZeroScrap();
        tb_TEToScrap();
        break;
    case da_accCopy:
        tb_TECopy(np.te);
        tb_ZeroScrap();
        tb_TEToScrap();
        return;
    case da_accPaste:
        tb_TEFromScrap();
        tb_TEPaste(np.te);
        break;
    case da_accClear: tb_TEDelete(np.te); break;
    default: return;
    }
    adjust_bar();
    np.dirty = true;
    np.typed_ticks = rd32(LM_Ticks);
}

static void np_select_all(void) { tb_TESetSelect(0, 32767, np.te); }

static bool np_open(void)
{
    memset(&np, 0, sizeof np);
    qrect b = load();
    np.window = da_new_window(b, "Note Pad", 8 /* zoomDocProc */, true, true);
    if (!np.window)
        return false;
    tb_SetPort(np.window);
    da_font(np.font, np.size, 0);
    qrect v = text_view();
    np.te = tb_TENew(da_rect(v), da_rect(v));
    if (!np.te)
        return false;
    tb_TEAutoView(1, np.te);
    qrect c = content();
    qrect br = { -1, (int16_t)(c.right - BAR_W), (int16_t)(c.bottom - BAR_W + 1), (int16_t)(c.right + 1) };
    np.bar = tb_NewControl(np.window, da_rect(br), da_pstr(""), 1, 0, 0, 0, 16 /* scrollBarProc */, 0);
    show_page();
    tb_ShowWindow(np.window);
    tb_SelectWindow(np.window);
    return true;
}

static void np_close(void)
{
    save();
    da_undo_forget(np.te);
    if (np.te)
        tb_TEDispose(np.te);
    for (int i = 0; i < np.count; i++)
        if (np.pages[i])
            tb_DisposeHandle(np.pages[i]);
    da_dispose_window(np.window);
    memset(&np, 0, sizeof np);
}

static void np_goodbye(void) { save(); }

const da_class da_notepad = {
    .name = "Note Pad",
    .creator = 0x62624E50u, /* 'bbNP' */
    .emask = (1 << da_mouseDown) | (1 << da_keyDown) | (1 << da_autoKey) | (1 << da_updateEvt) | (1 << da_activateEvt),
    .delay = 15,
    .icon = icon,
    .open = np_open,
    .close = np_close,
    .event = np_event,
    .run = np_run,
    .edit = np_edit,
    .goodbye = np_goodbye,
    .select_all = np_select_all,
};
