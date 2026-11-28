/*
 * The Note Pad: eight pages of text kept in the System Folder's "Note Pad
 * File".  A page fills the window; its bottom left corner is turned up
 * with the page's number beside it: a click on the turned-up corner goes
 * to the next page, below the fold to the one before.  Typing and the Edit
 * commands work on the page shown.  The pages are written out when a page
 * is turned, a few seconds after typing stops, and when it closes or the
 * program quits.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "deskacc_internal.h"

/* ---------------------------------------------------------------------- */
/* The file */

void notepad_blank(notepad_doc *d)
{
    memset(d->len, 0, sizeof d->len);
    d->pages = NOTEPAD_PAGES;
    d->current = 0;
}

static uint16_t be16_at(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }

bool notepad_read(const uint8_t *data, size_t len, notepad_doc *d)
{
    notepad_blank(d);
    if (len < 8 || memcmp(data, "BBnp", 4))
        return false;
    int pages = be16_at(data + 4), current = be16_at(data + 6);
    if (pages < 1 || pages > NOTEPAD_PAGES)
        return false;
    size_t at = 8;
    for (int i = 0; i < pages; i++) {
        if (at + 2 > len)
            return false;
        size_t n = be16_at(data + at);
        at += 2;
        if (n > NOTEPAD_PAGE_MAX || at + n > len)
            return false;
        memcpy(d->text[i], data + at, n);
        d->len[i] = (uint16_t)n;
        at += n;
    }
    d->current = current < NOTEPAD_PAGES ? current : 0;
    return true;
}

size_t notepad_write(const notepad_doc *d, uint8_t *out, size_t max)
{
    size_t need = 8;
    for (int i = 0; i < NOTEPAD_PAGES; i++)
        need += 2 + d->len[i];
    if (need > max)
        return 0;
    memcpy(out, "BBnp", 4);
    out[4] = 0, out[5] = NOTEPAD_PAGES;
    out[6] = (uint8_t)(d->current >> 8), out[7] = (uint8_t)d->current;
    size_t at = 8;
    for (int i = 0; i < NOTEPAD_PAGES; i++) {
        out[at++] = (uint8_t)(d->len[i] >> 8);
        out[at++] = (uint8_t)d->len[i];
        memcpy(out + at, d->text[i], d->len[i]);
        at += d->len[i];
    }
    return at;
}

void notepad_set_page(notepad_doc *d, int page, const char *text, size_t len)
{
    if (page < 0 || page >= NOTEPAD_PAGES)
        return;
    if (len > NOTEPAD_PAGE_MAX)
        len = NOTEPAD_PAGE_MAX;
    memcpy(d->text[page], text, len);
    d->len[page] = (uint16_t)len;
}

const char *notepad_page(const notepad_doc *d, int page, size_t *len)
{
    *len = page >= 0 && page < NOTEPAD_PAGES ? d->len[page] : 0;
    return page >= 0 && page < NOTEPAD_PAGES ? d->text[page] : "";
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

enum { WIN_W = 216, WIN_H = 184, FOLD = 20 };
static const qrect text_view = { 4, 6, WIN_H - FOLD - 2, WIN_W - 6 };

static struct {
    gaddr window, te;
    gaddr pages[NOTEPAD_PAGES]; /* handles of each page's text (the shown one is in the TERec) */
    int current;
    bool dirty, active;
    uint32_t typed_ticks;
} np;

static void file_path(char *out, size_t size) { da_system_path(NULL, "Note Pad File", out, size); }

/* The shown page's text back in its handle. */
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
    uint8_t *buf = bb_malloc(sizeof *d + 64, BB_BYTES);
    if (d && buf) {
        notepad_blank(d);
        d->current = np.current;
        for (int i = 0; i < NOTEPAD_PAGES; i++) {
            int32_t n = tb_GetHandleSize(np.pages[i]);
            if (n > NOTEPAD_PAGE_MAX)
                n = NOTEPAD_PAGE_MAX;
            gget(d->text[i], rd32(np.pages[i]), (uint32_t)n);
            d->len[i] = (uint16_t)n;
        }
        size_t len = notepad_write(d, buf, sizeof *d + 64);
        char path[1024];
        file_path(path, sizeof path);
        if (len && da_write_file(path, buf, len, NULL, 0, fourcc("npad"), fourcc("bbNP")))
            np.dirty = false;
    }
    bb_free(d);
    bb_free(buf);
}

static void load(void)
{
    notepad_doc *d = bb_malloc(sizeof *d, BB_BYTES);
    if (!d)
        return;
    notepad_blank(d);
    char path[1024];
    file_path(path, sizeof path);
    uint8_t *buf;
    size_t len;
    if (da_read_fork(path, false, &buf, &len)) {
        notepad_read(buf, len, d);
        bb_free(buf);
    }
    for (int i = 0; i < NOTEPAD_PAGES; i++) {
        np.pages[i] = tb_NewHandle(d->len[i], false, false);
        if (np.pages[i])
            gput(rd32(np.pages[i]), d->text[i], d->len[i]);
    }
    np.current = d->current;
    bb_free(d);
}

static void show_page(void)
{
    gaddr h = np.pages[np.current];
    tb_HLock(h);
    tb_TESetText(rd32(h), tb_GetHandleSize(h), np.te);
    tb_HUnlock(h);
    tb_TESetSelect(0, 0, np.te);
}

static void draw_fold(void)
{
    /* the corner turned up: the page's edge across it, the fold below */
    int b = WIN_H, l = 0;
    qrect area = { (int16_t)(b - FOLD - 1), 0, (int16_t)b, (int16_t)(WIN_W) };
    tb_EraseRect(da_rect(area));
    /* the triangle under the fold: the next page showing */
    tb_MoveTo((int16_t)l, (int16_t)(b - FOLD));
    tb_LineTo((int16_t)(l + FOLD), (int16_t)b);
    tb_MoveTo((int16_t)(l + FOLD), (int16_t)(b - FOLD));
    tb_LineTo((int16_t)(l + FOLD), (int16_t)(b - 1));
    tb_MoveTo((int16_t)l, (int16_t)(b - FOLD));
    tb_LineTo((int16_t)(l + FOLD), (int16_t)(b - FOLD));
    char num[8];
    snprintf(num, sizeof num, "%d", np.current + 1);
    da_font(3, 9, 0); /* Geneva 9 */
    da_draw_text(l + FOLD + 6, b - 6, num);
}

static void draw(void)
{
    tb_EraseRect(da_rect((qrect){ 0, 0, WIN_H - FOLD - 1, WIN_W }));
    tb_TEUpdate(da_rect(text_view), np.te);
    draw_fold();
}

static void turn(int by)
{
    keep_page();
    np.current = (np.current + by + NOTEPAD_PAGES) % NOTEPAD_PAGES;
    show_page();
    tb_InvalRect(da_rect((qrect){ 0, 0, WIN_H, WIN_W }));
    np.dirty = true;
    save();
}

static void click(gaddr evt)
{
    uint32_t where = da_local_where(evt);
    int h = pt_h(where), v = pt_v(where);
    int16_t mods = (int16_t)rd16(evt + EventRecord_modifiers_off);
    if (v >= WIN_H - FOLD && h < FOLD) {
        /* above the fold's diagonal: the turned-up corner, forward */
        int dx = h, dy = v - (WIN_H - FOLD);
        turn(dx > dy ? 1 : -1);
        return;
    }
    if (v < WIN_H - FOLD - 1)
        tb_TEClick(where, (int8_t)((mods & da_shiftKey) != 0), np.te);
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
        tb_TEKey(ch, np.te);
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
    switch (cmd) {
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
    np.dirty = true;
    np.typed_ticks = rd32(LM_Ticks);
}

static bool np_open(void)
{
    memset(&np, 0, sizeof np);
    load();
    qrect b = { 50, 260, 50 + WIN_H, 260 + WIN_W };
    np.window = da_new_window(b, "Note Pad", 4 /* noGrowDocProc */, true, true);
    if (!np.window)
        return false;
    tb_SetPort(np.window);
    da_font(3, 9, 0);
    np.te = tb_TENew(da_rect(text_view), da_rect(text_view));
    if (!np.te)
        return false;
    tb_TEAutoView(1, np.te);
    show_page();
    tb_ShowWindow(np.window);
    tb_SelectWindow(np.window);
    return true;
}

static void np_close(void)
{
    save();
    if (np.te)
        tb_TEDispose(np.te);
    for (int i = 0; i < NOTEPAD_PAGES; i++)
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
};
