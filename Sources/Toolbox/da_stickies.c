/*
 * Stickies: notes in colours that stay where they are put.  Each note is a
 * window of its own: a narrow bar along its top in a deeper shade of its
 * colour, with a close box at the left (closing a note with text in it
 * asks first whether to save the text as a file; Option skips asking)
 * and a zoom box at the right (the note shrinks to its bar and back), the
 * text below, a grow box at the bottom right corner.  The Note menu, in
 * the bar while a note is in front, makes a new note and gives the front
 * one another colour, finds text in the notes (Find…, Find Again) and
 * takes a text file in as a new note or writes the front one out as one
 * (Import Text…, Export Text…, as Stickies' File menu did).  The notes are
 * kept in the System Folder's Preferences, "Stickies file", as System
 * 7.5's Stickies keeps them (type and creator 'notz'), written when they
 * change and when the program quits; opening Stickies again brings them
 * all back.  The look is 7.5's, as measured: a frame and a dotted bar in
 * a deeper shade of the note's colour, the boxes in a deeper one still.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "deskacc_internal.h"
#include "lw.h"

static const char *const icon[32] = {
    "                                ",
    "                                ",
    " ##################             ",
    " #                #             ",
    " ##################             ",
    " #                #             ",
    " #  ##########    #             ",
    " #                #             ",
    " #  ########  ##################",
    " #            #                #",
    " #  ######### ##################",
    " #            #                #",
    " #            #  ###########   #",
    " #            #                #",
    " ##############  ##########    #",
    "              #                #",
    "              #  ############  #",
    "              #                #",
    "              #  #######       #",
    "              #                #",
    "              #                #",
    "              #                #",
    "              ##################",
    "                                ",
    "                                ",
    "                                ",
    "                                ",
    "                                ",
    "                                ",
    "                                ",
    "                                ",
    "                                ",
};

/* A note's window holds 7.5's whole note: the frame (1), the bar (9) and a
 * line of the note's colour above the text, the frame below and beside
 * it.  A new note's text is 100 by 50, as 7.5's first is. */
enum { MAX_NOTES = 32, BAR = 11, MENU_ID = -15801, NEW_W = 100 + 2, NEW_H = 50 + BAR + 1, MAX_TEXT = 32000 };
enum { COLORS = 6 };
static const char *const color_names[COLORS] = { "Yellow", "Blue", "Green", "Pink", "Purple", "Gray" };
/* Each colour: the note, its frame and bar, and its boxes. */
static const uint16_t colors[COLORS][3][3] = {
    { { 0xFFFF, 0xFFFF, 0x9999 }, { 0xFFFF, 0xCCCC, 0x0000 }, { 0xFFFF, 0x9999, 0x0000 } },
    { { 0x9999, 0xFFFF, 0xFFFF }, { 0x0000, 0xCCCC, 0xFFFF }, { 0x0000, 0x9999, 0xFFFF } },
    { { 0xCCCC, 0xFFFF, 0xCCCC }, { 0x6666, 0xFFFF, 0x6666 }, { 0x0000, 0xEEEE, 0x0000 } },
    { { 0xFFFF, 0xCCCC, 0xCCCC }, { 0xFFFF, 0x9999, 0x9999 }, { 0xFFFF, 0x6666, 0xFFFF } },
    { { 0xCCCC, 0xCCCC, 0xFFFF }, { 0x9999, 0x9999, 0xFFFF }, { 0x9999, 0x9999, 0xFFFF } },
    { { 0xEEEE, 0xEEEE, 0xEEEE }, { 0xBBBB, 0xBBBB, 0xBBBB }, { 0x7777, 0x7777, 0x7777 } },
};
enum { ITEM_NEW = 1, ITEM_FIND = 3, ITEM_FIND_AGAIN = 4, ITEM_IMPORT = 6, ITEM_EXPORT = 7, ITEM_FIRST_COLOR = 9 };

typedef struct {
    gaddr window, te;
    int color;
    int16_t font, size, face; /* its text's */
    uint32_t created;
    bool zoomed_in;     /* shrunk to its bar */
    int16_t full_h;     /* its height before */
} note;

static struct {
    note notes[MAX_NOTES];
    int count;
    bool dirty, active;
    uint32_t changed_ticks;
    int16_t next_v, next_h;
} st;
/* What Find… looks for (MacRoman), and Case Sensitive. */
static struct {
    char text[256];
    bool match_case;
} finding;

static void file_path(char *out, size_t size) { da_system_path("Preferences", "Stickies file", out, size); }

static int note_of(gaddr w)
{
    for (int i = 0; i < st.count; i++)
        if (st.notes[i].window == w)
            return i;
    return -1;
}

static qrect content_size(gaddr w) { return qrect_get(w + GrafPort_portRect_off); }

static qrect text_rect(gaddr w)
{
    qrect r = content_size(w);
    return (qrect){ BAR, 4, (int16_t)(r.bottom - 1), (int16_t)(r.right - 4) };
}

static void fore(const uint16_t c[3]) { da_rgb_fore(c[0], c[1], c[2]); }

static void line(int h0, int v0, int h1, int v1)
{
    tb_MoveTo((int16_t)h0, (int16_t)v0);
    tb_LineTo((int16_t)h1, (int16_t)v1);
}

static void draw_note(note *n)
{
    gaddr w = n->window;
    tb_SetPort(w);
    qrect r = content_size(w);
    const uint16_t(*c)[3] = colors[n->color];
    bool front = st.active && tb_FrontWindow() == w;
    da_rgb_back(c[0][0], c[0][1], c[0][2]);
    tb_EraseRect(da_rect(r));
    /* the frame: in front all of the frame's colour, behind lit white at
     * the top and left; in front the bar is dotted with the frame's colour
     * on the screen's grid, with the close box at the left, the zoom box
     * at the right and the grow box in the corner */
    fore(c[1]);
    tb_FrameRect(da_rect(r));
    if (!front) {
        da_rgb_fore(0xFFFF, 0xFFFF, 0xFFFF);
        line(0, 0, r.right - 2, 0);
        line(0, 0, 0, r.bottom - 2);
    }
    if (front) {
        qrect b = qrect_get(w + GrafPort_portBits_off + BitMap_bounds_off);
        for (int y = 1; y < BAR - 1; y++)
            for (int x = 1 + ((1 + y - b.left - b.top) & 1); x < r.right - 1; x += 2)
                line(x, y, x, y);
        fore(c[2]);
        int l = 5, t = 2; /* the close box: shaded at the bottom right, a corner inside */
        da_rgb_fore(c[0][0], c[0][1], c[0][2]);
        tb_PaintRect(da_rect((qrect){ (int16_t)t, (int16_t)l, (int16_t)(t + 6), (int16_t)(l + 6) }));
        fore(c[2]);
        line(l + 6, t, l + 6, t + 6);
        line(l, t + 6, l + 6, t + 6);
        line(l + 1, t + 1, l + 4, t + 1);
        line(l + 1, t + 1, l + 1, t + 4);
        l = r.right - 12; /* the zoom box: shaded likewise, split on its diagonal */
        da_rgb_fore(c[0][0], c[0][1], c[0][2]);
        tb_PaintRect(da_rect((qrect){ (int16_t)t, (int16_t)l, (int16_t)(t + 6), (int16_t)(l + 6) }));
        fore(c[2]);
        line(l + 6, t, l + 6, t + 6);
        line(l, t + 6, l + 6, t + 6);
        line(l + 4, t + 1, l + 1, t + 4);
    }
    da_rgb_fore(0, 0, 0);
    if (!n->zoomed_in) {
        qrect body = { BAR, 1, (int16_t)(r.bottom - 1), (int16_t)(r.right - 1) };
        tb_TEUpdate(da_rect(body), n->te);
        if (front) { /* two squares, as the grow icon */
            int R = r.right - 1, B = r.bottom - 1;
            fore(c[2]);
            line(R - 3, B - 7, R, B - 7);
            line(R - 3, B - 7, R - 3, B - 3);
            line(R - 7, B - 3, R, B - 3);
            line(R - 7, B - 3, R - 7, B);
            line(R - 7, B, R, B);
            line(R, B - 7, R, B);
            da_rgb_fore(0, 0, 0);
        }
    }
}

/* ---- The file ---- */

/* System 7.5's Stickies file: 3, 3, the number of notes, and each note:
 * its text's rectangle (global, without the bar and frame), a second
 * rectangle (0 here), when it was made and last changed, the font, size
 * and style, the colour (0 yellow to 5 grey), the text's length and the
 * text. */
enum { FILE_HEAD = 6, NOTE_HEAD = 32 };

static void put16(uint8_t *p, int v) { p[0] = (uint8_t)(v >> 8), p[1] = (uint8_t)v; }
static int16_t get16(const uint8_t *p) { return (int16_t)(p[0] << 8 | p[1]); }

static void save(void)
{
    size_t size = FILE_HEAD;
    for (int i = 0; i < st.count; i++)
        size += NOTE_HEAD + MAX_TEXT;
    uint8_t *buf = bb_malloc(size, BB_BYTES), *p = buf;
    if (!buf)
        return;
    put16(p, 3), put16(p + 2, 3), put16(p + 4, st.count);
    p += FILE_HEAD;
    uint32_t now = rd32(LM_Time);
    /* front to back, as the windows are */
    int order[MAX_NOTES], k = 0;
    for (gaddr w = rd32(LM_WindowList); w && k < st.count; w = rd32(w + WindowRecord_nextWindow_off))
        if (note_of(w) >= 0)
            order[k++] = note_of(w);
    for (int i = 0; i < st.count; i++) {
        bool listed = false;
        for (int j = 0; j < k; j++)
            listed |= order[j] == i;
        if (!listed)
            order[k++] = i;
    }
    for (int i = 0; i < st.count; i++) {
        note *n = &st.notes[order[i]];
        gaddr pt = da_long();
        tb_SetPort(n->window);
        wr32(pt, 0);
        tb_LocalToGlobal(pt);
        qrect r = content_size(n->window);
        int top = (int16_t)rd16(pt), left = (int16_t)rd16(pt + 2);
        int h = n->zoomed_in ? n->full_h : r.bottom - r.top;
        memset(p, 0, NOTE_HEAD);
        put16(p, top + BAR), put16(p + 2, left + 1), put16(p + 4, top + h - 1), put16(p + 6, left + r.right - 1);
        uint32_t made = n->created ? n->created : now;
        for (int k = 0; k < 4; k++) {
            p[16 + k] = (uint8_t)(made >> (24 - 8 * k));
            p[20 + k] = (uint8_t)(now >> (24 - 8 * k));
        }
        put16(p + 24, n->font);
        p[26] = (uint8_t)n->size, p[27] = (uint8_t)n->face;
        put16(p + 28, n->color);
        gaddr te = rd32(n->te);
        int32_t len = (int16_t)rd16(te + TERec_teLength_off);
        if (len < 0)
            len = 0;
        put16(p + 30, (int)len);
        p += NOTE_HEAD;
        gget(p, rd32(rd32(te + TERec_hText_off)), (uint32_t)len);
        p += len;
    }
    char path[1024];
    file_path(path, sizeof path);
    if (da_write_file(path, buf, (size_t)(p - buf), NULL, 0, fourcc("notz"), fourcc("notz")))
        st.dirty = false;
    bb_free(buf);
}

static note *new_note(qrect bounds, int color, const char *text, size_t len);

static void load(void)
{
    char path[1024];
    file_path(path, sizeof path);
    uint8_t *buf;
    size_t len;
    if (!da_read_fork(path, false, &buf, &len))
        return;
    if (len >= 8 && !memcmp(buf, "BBst", 4)) {
        /* Blue Box's own before: 'BBst', the count, then each note's
         * colour, window place and size and text */
        int count = buf[6] << 8 | buf[7];
        size_t at = 8;
        for (int i = 0; i < count && at + 14 <= len; i++) {
            const uint8_t *p = buf + at;
            int16_t v[5];
            for (int k = 0; k < 5; k++)
                v[k] = get16(p + 2 * k);
            uint32_t n = (uint32_t)p[10] << 24 | (uint32_t)p[11] << 16 | (uint32_t)p[12] << 8 | p[13];
            at += 14;
            if (n > MAX_TEXT || at + n > len)
                break;
            qrect b = { v[1], v[2], (int16_t)(v[1] + v[4]), (int16_t)(v[2] + v[3]) };
            new_note(b, v[0] >= 0 && v[0] < COLORS ? v[0] : 0, (const char *)buf + at, n);
            at += n;
        }
    } else if (len >= FILE_HEAD && get16(buf) == 3) {
        /* the front note first: made last to first, so it ends in front */
        int count = get16(buf + 4);
        size_t starts[MAX_NOTES], at = FILE_HEAD;
        int found = 0;
        for (int i = 0; i < count && found < MAX_NOTES && at + NOTE_HEAD <= len; i++) {
            uint32_t n = (uint16_t)get16(buf + at + 30);
            if (n > MAX_TEXT || at + NOTE_HEAD + n > len)
                break;
            starts[found++] = at;
            at += NOTE_HEAD + n;
        }
        for (int i = found - 1; i >= 0; i--) {
            const uint8_t *p = buf + starts[i];
            uint32_t n = (uint16_t)get16(p + 30);
            at = starts[i] + NOTE_HEAD;
            qrect t = { get16(p), get16(p + 2), get16(p + 4), get16(p + 6) };
            qrect b = { (int16_t)(t.top - BAR), (int16_t)(t.left - 1), (int16_t)(t.bottom + 1), (int16_t)(t.right + 1) };
            int color = get16(p + 28);
            note *nt = new_note(b, color >= 0 && color < COLORS ? color : 0, NULL, 0);
            if (nt) {
                nt->created = (uint32_t)p[16] << 24 | (uint32_t)p[17] << 16 | (uint32_t)p[18] << 8 | p[19];
                nt->font = get16(p + 24), nt->size = p[26] ? p[26] : 9, nt->face = p[27];
                tb_SetPort(nt->window);
                da_font(nt->font, nt->size, nt->face);
                gaddr te = rd32(nt->te);
                wr16(te + TERec_txFont_off, (uint16_t)nt->font);
                wr16(te + TERec_txSize_off, (uint16_t)nt->size);
                wr8(te + TERec_txFace_off, (uint8_t)nt->face);
                gaddr h = tb_NewHandle((int32_t)n, false, false);
                if (h) {
                    gput(rd32(h), buf + at, n);
                    tb_HLock(h);
                    tb_TESetText(rd32(h), (int32_t)n, nt->te);
                    tb_DisposeHandle(h);
                }
            }
        }
    }
    bb_free(buf);
}

/* ---- Notes ---- */

static note *new_note(qrect bounds, int color, const char *text, size_t len)
{
    if (st.count >= MAX_NOTES)
        return NULL;
    gaddr w = da_new_window(bounds, "", 2 /* plainDBox */, false, true);
    if (!w)
        return NULL;
    note *n = &st.notes[st.count++];
    memset(n, 0, sizeof *n);
    n->window = w;
    n->color = color;
    n->font = 3, n->size = 9; /* Geneva 9 */
    tb_SetPort(w);
    da_font(n->font, n->size, n->face);
    qrect tr = text_rect(w);
    n->te = tb_TENew(da_rect(tr), da_rect(tr));
    if (n->te) {
        tb_TEAutoView(1, n->te);
        if (len) {
            gaddr h = tb_NewHandle((int32_t)len, false, false);
            if (h) {
                gput(rd32(h), text, (uint32_t)len);
                tb_HLock(h);
                tb_TESetText(rd32(h), (int32_t)len, n->te);
                tb_DisposeHandle(h);
            }
        }
    }
    tb_ShowWindow(w);
    return n;
}

static void remove_note(int i)
{
    note *n = &st.notes[i];
    da_undo_forget(n->te);
    if (n->te)
        tb_TEDispose(n->te);
    gaddr w = n->window;
    gaddr dce = da_dce();
    bool main_window = rd32(dce + DCtlEntry_dCtlWindow_off) == w;
    da_dispose_window(w);
    memmove(&st.notes[i], &st.notes[i + 1], (size_t)(st.count - i - 1) * sizeof st.notes[0]);
    st.count--;
    if (main_window && st.count)
        wr32(dce + DCtlEntry_dCtlWindow_off, st.notes[0].window);
}

/* A note's text (MacRoman, malloc'd; its length in *len). */
static char *note_text(const note *n, size_t *len)
{
    gaddr te = rd32(n->te);
    int32_t tl = (int16_t)rd16(te + TERec_teLength_off);
    gaddr th = rd32(te + TERec_hText_off);
    char *out = bb_malloc((size_t)(tl > 0 ? tl : 0) + 1, BB_BYTES);
    if (!out)
        return NULL;
    if (tl > 0 && th && rd32(th))
        gget(out, rd32(th), (uint32_t)tl);
    out[tl > 0 ? tl : 0] = 0;
    *len = (size_t)(tl > 0 ? tl : 0);
    return out;
}

static bool st_save_text(const char *path, const char *text, size_t len)
{
    return da_write_file(path, (const uint8_t *)text, len, NULL, 0, fourcc("TEXT"), fourcc("ttxt"));
}

/* Closing a note with text in it, as Stickies asked: Save… (a text file
 * chosen now), Cancel, or Don't Save.  True if it may be thrown away. */
static bool confirm_close(note *n)
{
    size_t len = 0;
    char *text = note_text(n, &len);
    if (!text)
        return true;
    bool blank = true;
    for (size_t i = 0; i < len && blank; i++)
        blank = text[i] == ' ' || text[i] == '\r' || text[i] == '\t';
    if (blank) {
        bb_free(text);
        return true;
    }
    static const kit_item items[] = {
        { 92, 268, 112, 338, KIT_BUTTON, "Save\xC9" },
        { 92, 186, 112, 256, KIT_BUTTON, "Cancel" },
        { 92, 20, 112, 110, KIT_BUTTON, "Don\xD5t Save" },
        { 10, 60, 82, 340, KIT_STATIC, "Save the text of this note in a file before closing it?" },
        { 10, 14, 42, 46, KIT_USER, "" },
    };
    gaddr port = qd_port();
    kit_set_icon(2); /* the caution icon */
    gaddr d = kit_dialog(items, 5, 356, 124);
    int hit = 2;
    if (d) {
        hit = kit_run(d, 1, 2);
        kit_close(d, port);
    }
    kit_set_icon(0);
    bool ok = hit == 3;
    if (hit == 1) {
        machine_file_request rq;
        memset(&rq, 0, sizeof rq);
        rq.save = true;
        snprintf(rq.prompt, sizeof rq.prompt, "Save the note\xE2\x80\x99s text as:");
        /* the first line, as the name */
        size_t nl = 0;
        while (nl < len && nl < 31 && text[nl] != '\r')
            nl++;
        macroman_to_utf8((const uint8_t *)text, nl, rq.default_name, sizeof rq.default_name);
        if (!rq.default_name[0])
            snprintf(rq.default_name, sizeof rq.default_name, "Stickies Note");
        char path[1024];
        ok = stdfile_request(&rq, path, sizeof path) && st_save_text(path, text, len);
    }
    bb_free(text);
    return ok;
}

static void make_note(void)
{
    /* each new one a little below and right of the last */
    if (!st.next_v) /* 7.5's first is at 100, 100 */
        st.next_v = 100 - BAR, st.next_h = 100 - 1;
    qrect b = { st.next_v, st.next_h, (int16_t)(st.next_v + NEW_H), (int16_t)(st.next_h + NEW_W) };
    st.next_v = (int16_t)(st.next_v + 20);
    st.next_h = (int16_t)(st.next_h + 20);
    if (st.next_v > 300)
        st.next_v = 100 - BAR, st.next_h = 100 - 1;
    note *n = new_note(b, st.count ? st.notes[st.count - 1].color : 0, NULL, 0);
    if (n) {
        tb_SelectWindow(n->window);
        st.dirty = true;
        save();
    }
}

static void check_color(void)
{
    gaddr m = da_menu();
    int i = note_of(tb_FrontWindow());
    for (int c = 0; m && c < COLORS; c++)
        tb_CheckItem(m, (int16_t)(ITEM_FIRST_COLOR + c), i >= 0 && st.notes[i].color == c);
}

static void zoom(note *n)
{
    qrect r = content_size(n->window);
    if (n->zoomed_in) {
        tb_SizeWindow(n->window, r.right, n->full_h, 1);
        n->zoomed_in = false;
    } else {
        n->full_h = (int16_t)(r.bottom - r.top);
        tb_SizeWindow(n->window, r.right, BAR + 1, 1);
        n->zoomed_in = true;
    }
    tb_InvalRect(da_rect((qrect){ 0, 0, 2000, 2000 }));
    st.dirty = true;
    save();
}

static void click(gaddr evt)
{
    uint32_t global = rd32(evt + EventRecord_where_off);
    gaddr wp = da_long();
    tb_FindWindow(global, wp);
    int i = note_of(rd32(wp));
    if (i < 0)
        return;
    note *n = &st.notes[i];
    gaddr w = n->window;
    tb_SetPort(w);
    uint32_t where = da_local_where(evt);
    int h = pt_h(where), v = pt_v(where);
    qrect r = content_size(w);
    int16_t mods = (int16_t)rd16(evt + EventRecord_modifiers_off);
    if (v < BAR) {
        if (h < 13) { /* the close box: the note thrown away, once it may be */
            if (!(mods & da_optionKey) && !confirm_close(n))
                return;
            remove_note(i);
            st.dirty = true;
            save();
            if (!st.count)
                da_close_self();
            return;
        }
        if (h >= r.right - 13) {
            zoom(n);
            return;
        }
        gaddr gray = rd32(LM_GrayRgn);
        qrect limit = gray ? qrect_get(rd32(gray) + 2) : (qrect){ 20, 0, 768, 1024 };
        tb_DragWindow(w, global, da_rect(limit));
        st.dirty = true;
        save();
        return;
    }
    if (!n->zoomed_in && v >= r.bottom - 9 && h >= r.right - 9) { /* the grow box */
        qrect limits = { 40, 60, 2000, 2000 };
        int32_t size = tb_GrowWindow(w, global, da_rect(limits));
        if (size) {
            tb_SizeWindow(w, (int16_t)(size & 0xFFFF), (int16_t)(size >> 16), 1);
            qrect tr = text_rect(w);
            gaddr te = rd32(n->te);
            qrect_put(te + TERec_destRect_off, tr);
            qrect_put(te + TERec_viewRect_off, tr);
            tb_TECalText(n->te);
            tb_InvalRect(da_rect((qrect){ 0, 0, 2000, 2000 }));
            st.dirty = true;
            save();
        }
        return;
    }
    if (!n->zoomed_in) {
        da_undo_end_typing();
        tb_TEClick(where, (int8_t)((mods & da_shiftKey) != 0), n->te);
    }
}

static void st_event(gaddr evt)
{
    int16_t what = (int16_t)rd16(evt + EventRecord_what_off);
    gaddr msg = rd32(evt + EventRecord_message_off);
    switch (what) {
    case da_mouseDown: click(evt); break;
    case da_keyDown:
    case da_autoKey: {
        int i = note_of(tb_FrontWindow());
        if (i < 0 || st.notes[i].zoomed_in)
            break;
        uint8_t ch = (uint8_t)msg;
        gaddr te = st.notes[i].te;
        if (ch >= 32 && ch != 127 && (int16_t)rd16(rd32(te) + TERec_teLength_off) >= MAX_TEXT - 1) {
            tb_SysBeep(1);
            break;
        }
        tb_SetPort(st.notes[i].window);
        if (ch >= 0x1C && ch <= 0x1F) /* the arrows only move */
            da_undo_end_typing();
        else
            da_undo_mark(te, true);
        tb_TEKey(ch, te);
        st.dirty = true;
        st.changed_ticks = rd32(LM_Ticks);
        break;
    }
    case da_updateEvt: {
        int i = note_of(msg);
        if (i < 0)
            break;
        tb_BeginUpdate(msg);
        draw_note(&st.notes[i]);
        tb_EndUpdate(msg);
        break;
    }
    case da_activateEvt: {
        int i = note_of(msg);
        if (i < 0)
            break;
        bool on = rd16(evt + EventRecord_modifiers_off) & da_activeFlag;
        st.active = on || note_of(tb_FrontWindow()) >= 0;
        tb_SetPort(msg);
        if (on)
            tb_TEActivate(st.notes[i].te);
        else
            tb_TEDeactivate(st.notes[i].te);
        draw_note(&st.notes[i]);
        check_color();
        break;
    }
    default: break;
    }
}

static void st_run(void)
{
    int i = note_of(tb_FrontWindow());
    if (i >= 0) {
        tb_SetPort(st.notes[i].window);
        tb_TEIdle(st.notes[i].te);
    }
    if (st.dirty && rd32(LM_Ticks) - st.changed_ticks > 3 * 60)
        save();
}

static void st_edit(int cmd)
{
    int i = note_of(tb_FrontWindow());
    if (i < 0 || st.notes[i].zoomed_in)
        return;
    gaddr te = st.notes[i].te;
    tb_SetPort(st.notes[i].window);
    if (cmd == da_accCut || cmd == da_accPaste || cmd == da_accClear)
        da_undo_mark(te, false);
    switch (cmd) {
    case da_accUndo:
        if (!da_undo(te))
            return;
        tb_InvalRect(da_rect(text_rect(st.notes[i].window)));
        break;
    case da_accCut:
        tb_TECut(te);
        tb_ZeroScrap();
        tb_TEToScrap();
        break;
    case da_accCopy:
        tb_TECopy(te);
        tb_ZeroScrap();
        tb_TEToScrap();
        return;
    case da_accPaste:
        tb_TEFromScrap();
        tb_TEPaste(te);
        break;
    case da_accClear: tb_TEDelete(te); break;
    default: return;
    }
    st.dirty = true;
    st.changed_ticks = rd32(LM_Ticks);
}

/* ---- Find, Import and Export ---- */

static bool same_char(uint8_t a, uint8_t b) { return finding.match_case ? a == b : mac_upper(a) == mac_upper(b); }

/* Where `what` is in text[from..len), or -1. */
static long find_in(const char *text, size_t len, size_t from, const char *what, size_t wl)
{
    for (size_t i = from; wl && i + wl <= len; i++) {
        size_t k = 0;
        while (k < wl && same_char((uint8_t)text[i + k], (uint8_t)what[k]))
            k++;
        if (k == wl)
            return (long)i;
    }
    return -1;
}

/* The next place the Find text is, after the front note's selection,
 * then in the notes after it, round to the start of the front one; that
 * note comes forward with the text selected.  False (a beep) if nowhere. */
static bool find_next(void)
{
    size_t wl = strlen(finding.text);
    if (!wl || !st.count) {
        tb_SysBeep(1);
        return false;
    }
    int front = note_of(tb_FrontWindow());
    if (front < 0)
        front = st.count - 1;
    for (int k = 0; k <= st.count; k++) {
        int i = (front + k) % st.count;
        note *n = &st.notes[i];
        if (!n->te)
            continue;
        size_t len = 0;
        char *text = note_text(n, &len);
        if (!text)
            continue;
        /* the front note after its selection first; last, from its start */
        size_t from = k == 0 ? (size_t)(int16_t)rd16(rd32(n->te) + TERec_selEnd_off) : 0;
        long at = find_in(text, len, from, finding.text, wl);
        bb_free(text);
        if (at < 0)
            continue;
        if (n->zoomed_in)
            zoom(n);
        tb_SelectWindow(n->window);
        tb_SetPort(n->window);
        tb_TESetSelect((int32_t)at, (int32_t)(at + (long)wl), n->te);
        tb_TESelView(n->te);
        return true;
    }
    tb_SysBeep(1);
    return false;
}

static void find_dialog(void)
{
    static kit_item items[] = {
        { 70, 222, 90, 290, KIT_BUTTON, "Find" },
        { 70, 140, 90, 208, KIT_BUTTON, "Cancel" },
        { 14, 14, 30, 60, KIT_STATIC, "Find:" },
        { 14, 64, 30, 288, KIT_EDIT, "" },
        { 40, 62, 56, 200, KIT_CHECK, "Case Sensitive" },
    };
    items[3].text = finding.text;
    gaddr port = qd_port();
    gaddr d = kit_dialog(items, 5, 304, 102);
    if (!d)
        return;
    kit_set_value(d, 5, finding.match_case);
    tb_SelectDialogItemText(d, 4, 0, 255); /* typing replaces the last */
    int hit;
    while ((hit = kit_run(d, 1, 2)) != 1 && hit != 2)
        if (hit == 5)
            kit_set_value(d, 5, !kit_value(d, 5));
    if (hit == 1) {
        kit_get_text(d, 4, finding.text, sizeof finding.text);
        finding.match_case = kit_value(d, 5) != 0;
    }
    kit_close(d, port);
    if (hit == 1)
        find_next();
}

/* Import Text…: a text file chosen becomes a new note (its first 32,000
 * characters), in the colour of the last. */
static void import_text(void)
{
    machine_file_request rq;
    memset(&rq, 0, sizeof rq);
    snprintf(rq.prompt, sizeof rq.prompt, "Import the text of:");
    rq.types[0] = fourcc("TEXT");
    rq.ntypes = 1;
    char path[1024];
    if (!stdfile_request(&rq, path, sizeof path))
        return;
    uint8_t *buf;
    size_t len;
    if (!da_read_fork(path, false, &buf, &len)) {
        tb_SysBeep(1);
        return;
    }
    if (len > MAX_TEXT - 1)
        len = MAX_TEXT - 1;
    for (size_t i = 0; i < len; i++) /* a host file's line ends as the Mac's */
        if (buf[i] == '\n' && (i == 0 || buf[i - 1] != '\r'))
            buf[i] = '\r';
    size_t out = 0;
    for (size_t i = 0; i < len; i++) /* CR LF as one */
        if (!(buf[i] == '\n' && i && buf[i - 1] == '\r'))
            buf[out++] = buf[i];
    if (!st.next_v)
        st.next_v = 60, st.next_h = 60;
    qrect b = { st.next_v, st.next_h, (int16_t)(st.next_v + NEW_H), (int16_t)(st.next_h + NEW_W) };
    st.next_v = (int16_t)(st.next_v + 20), st.next_h = (int16_t)(st.next_h + 20);
    if (st.next_v > 300)
        st.next_v = 60, st.next_h = 60;
    note *n = new_note(b, st.count ? st.notes[st.count - 1].color : 0, (const char *)buf, out);
    bb_free(buf);
    if (!n) {
        tb_SysBeep(1);
        return;
    }
    tb_SelectWindow(n->window);
    st.dirty = true;
    save();
}

/* Export Text…: the front note's text as a text file. */
static void export_text(void)
{
    int i = note_of(tb_FrontWindow());
    if (i < 0)
        return;
    size_t len = 0;
    char *text = note_text(&st.notes[i], &len);
    if (!text)
        return;
    machine_file_request rq;
    memset(&rq, 0, sizeof rq);
    rq.save = true;
    snprintf(rq.prompt, sizeof rq.prompt, "Export the note\xE2\x80\x99s text as:");
    size_t nl = 0;
    while (nl < len && nl < 31 && text[nl] != '\r')
        nl++;
    macroman_to_utf8((const uint8_t *)text, nl, rq.default_name, sizeof rq.default_name);
    if (!rq.default_name[0])
        snprintf(rq.default_name, sizeof rq.default_name, "Stickies Note");
    char path[1024];
    if (stdfile_request(&rq, path, sizeof path) && !st_save_text(path, text, len))
        tb_SysBeep(1);
    bb_free(text);
}

static void st_menu(int item)
{
    switch (item) {
    case ITEM_NEW: make_note(); return;
    case ITEM_FIND: find_dialog(); return;
    case ITEM_FIND_AGAIN: find_next(); return;
    case ITEM_IMPORT: import_text(); return;
    case ITEM_EXPORT: export_text(); return;
    default: break;
    }
    int c = item - ITEM_FIRST_COLOR, i = note_of(tb_FrontWindow());
    if (c >= 0 && c < COLORS && i >= 0) {
        st.notes[i].color = c;
        tb_SetPort(st.notes[i].window);
        tb_InvalRect(da_rect((qrect){ 0, 0, 2000, 2000 }));
        check_color();
        st.dirty = true;
        save();
    }
}

static bool st_open(void)
{
    memset(&st, 0, sizeof st);
    load();
    if (!st.count) {
        static const char welcome[] = "Stickies: notes that stay where you put them.\r\r"
                                      "Choose New Note from the Note menu for another; its colour is in the same "
                                      "menu. The box at the top left throws a note away (asking first, unless you hold "
                                      "down Option).";
        qrect b = { 100 - BAR, 100 - 1, 100 - BAR + 160, 100 - 1 + 202 };
        new_note(b, 0, welcome, sizeof welcome - 1);
        st.next_v = 120 - BAR, st.next_h = 120 - 1;
        st.dirty = true;
    }
    if (!st.count)
        return false;
    gaddr m = tb_NewMenu(MENU_ID, da_pstr("Note"));
    if (m) {
        tb_AppendMenu(m, da_pstr("New Note/N;(-;Find\xC9/F;Find Again/G;(-;Import Text\xC9;Export Text\xC9;(-"));
        for (int c = 0; c < COLORS; c++)
            tb_AppendMenu(m, da_pstr(color_names[c]));
        da_set_menu(m);
    }
    tb_SelectWindow(st.notes[st.count - 1].window);
    save();
    return true;
}

static void st_close(void)
{
    save();
    while (st.count)
        remove_note(st.count - 1);
}

static void st_goodbye(void) { save(); }

static void st_select_all(void)
{
    int i = note_of(tb_FrontWindow());
    if (i < 0 || st.notes[i].zoomed_in)
        return;
    tb_SetPort(st.notes[i].window);
    tb_TESetSelect(0, 32767, st.notes[i].te);
}

static void st_reopen(void)
{
    if (st.count)
        tb_SelectWindow(st.notes[st.count - 1].window);
}

const da_class da_stickies = {
    .name = "Stickies",
    .creator = 0x62625354u, /* 'bbST' */
    .emask = (1 << da_mouseDown) | (1 << da_keyDown) | (1 << da_autoKey) | (1 << da_updateEvt) | (1 << da_activateEvt),
    .delay = 15,
    .menu_id = MENU_ID,
    .icon = icon,
    .open = st_open,
    .close = st_close,
    .event = st_event,
    .run = st_run,
    .edit = st_edit,
    .menu = st_menu,
    .goodbye = st_goodbye,
    .reopen = st_reopen,
    .select_all = st_select_all,
};
