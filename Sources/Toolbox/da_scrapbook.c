/*
 * The Scrapbook: things kept to be pasted again, one shown at a time, in
 * the System Folder's "Scrapbook File".  The window shows the item (a
 * picture scaled to fit, text, a sound with Play Sound), a scroll bar to
 * go through them, and below it the item's number and the kinds of data
 * it holds.  It works through the Scrap Manager: Copy puts every kind of
 * the item shown in the scrap, Cut does that and takes it out, Paste makes
 * a new item of what the scrap holds (in front of the one shown), Clear
 * takes the item out.  The arrow keys go to the item before and after.
 *
 * The file is a resource file: each item's kinds as resources of those
 * types, all with the item's ID, and 'SMAP' 0 the IDs in the order shown.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "deskacc_internal.h"
#include "m68k.h"
#include "trap.h"

/* ---------------------------------------------------------------------- */
/* The file */

#define SMAP 0x534D4150u
#define PREF 0x70726566u
#define VERS 0x76657273u

enum { SMAP_LEN = 256, FIRST_ID = -32768 };

/* What is not an item: the map, and 7.5's settings and versions. */
static bool not_item(uint32_t type) { return type == SMAP || type == PREF || type == VERS; }

/* Apple's map (System 6 to 7.5's): 256 bytes, each item's number from 1
 * in the order shown, its resources' ID -32769 plus it, 0 after the last.
 * Blue Box's own before: the IDs (from 1) as words. */
static bool apple_map(const uint8_t *fork, const rsrc_index *idx, const rsrc_entry **map)
{
    *map = NULL;
    bool positive = false;
    for (size_t i = 0; i < idx->count; i++) {
        const rsrc_entry *e = &idx->entries[i];
        if (e->type == SMAP && e->id == 0)
            *map = e;
        else if (!not_item(e->type) && e->id > 0)
            positive = true;
    }
    (void)fork;
    return !positive || (*map && (*map)->data_len == SMAP_LEN);
}

bool scrapbook_read_map(const uint8_t *fork, size_t len, scrapbook_map *m)
{
    m->count = 0;
    if (!fork || !len)
        return true;
    rsrc_index idx;
    char err[128];
    if (!rsrc_parse(fork, len, &idx, err, sizeof err))
        return false;
    const rsrc_entry *e;
    bool apple = apple_map(fork, &idx, &e);
    if (e) {
        const uint8_t *d = rsrc_data(fork, &idx, e);
        if (apple) {
            for (uint32_t k = 0; k < e->data_len && d[k] && m->count < SCRAP_MAX_ITEMS; k++)
                m->ids[m->count++] = (int16_t)(FIRST_ID - 1 + d[k]);
        } else {
            for (uint32_t k = 0; k + 1 < e->data_len && m->count < SCRAP_MAX_ITEMS; k += 2)
                m->ids[m->count++] = (int16_t)(d[k] << 8 | d[k + 1]);
        }
    } else { /* no map: the IDs there, in order */
        for (size_t i = 0; i < idx.count; i++) {
            if (not_item(idx.entries[i].type))
                continue;
            int16_t id = idx.entries[i].id;
            bool seen = false;
            for (int k = 0; k < m->count; k++)
                seen |= m->ids[k] == id;
            if (!seen && m->count < SCRAP_MAX_ITEMS)
                m->ids[m->count++] = id;
        }
        for (int a = 1; a < m->count; a++)
            for (int b = a; b > 0 && m->ids[b] < m->ids[b - 1]; b--) {
                int16_t t = m->ids[b];
                m->ids[b] = m->ids[b - 1];
                m->ids[b - 1] = t;
            }
    }
    rsrc_index_free(&idx);
    return true;
}

int scrapbook_item(const uint8_t *fork, size_t len, int16_t id, uint32_t types[SCRAP_MAX_KINDS],
                   const uint8_t *data[SCRAP_MAX_KINDS], uint32_t lens[SCRAP_MAX_KINDS])
{
    rsrc_index idx;
    char err[128];
    if (!fork || !len || !rsrc_parse(fork, len, &idx, err, sizeof err))
        return 0;
    int n = 0;
    for (size_t i = 0; i < idx.count && n < SCRAP_MAX_KINDS; i++) {
        rsrc_entry *e = &idx.entries[i];
        if (e->id != id || not_item(e->type))
            continue;
        types[n] = e->type;
        data[n] = rsrc_data(fork, &idx, e);
        lens[n] = e->data_len;
        n++;
    }
    rsrc_index_free(&idx);
    return n;
}

/* A fork in Apple's form with the items of map m in its order (each
 * renumbered to its number in old, Blue Box's own, when renumber), drop's
 * resources left out and more added under new_id. */
static bool rebuild(const uint8_t *fork, size_t len, const scrapbook_map *m, bool renumber, int16_t drop, int nmore,
                    const uint32_t *types, const uint8_t *const *data, const uint32_t *lens, int16_t new_id,
                    uint8_t **out, size_t *out_len)
{
    rsrc_index idx = { 0 };
    char err[128];
    if (fork && len && !rsrc_parse(fork, len, &idx, err, sizeof err))
        return false;
    rsrc_spec *specs = bb_malloc((idx.count + (size_t)nmore + 1) * sizeof *specs, BB_BYTES);
    uint8_t *map = bb_malloc(SMAP_LEN, BB_BYTES);
    if (!specs || !map) {
        bb_free(specs);
        bb_free(map);
        rsrc_index_free(&idx);
        return false;
    }
    memset(map, 0, SMAP_LEN);
    size_t n = 0;
    for (size_t i = 0; i < idx.count; i++) {
        rsrc_entry *e = &idx.entries[i];
        if (e->type == SMAP || (e->id == drop && !not_item(e->type)))
            continue;
        int16_t id = e->id;
        if (renumber && !not_item(e->type)) {
            int k = 0;
            while (k < m->count && m->ids[k] != id)
                k++;
            if (k == m->count)
                continue; /* not in the map: not kept */
            id = (int16_t)(FIRST_ID + k);
        }
        specs[n++] = (rsrc_spec){ e->type, id, e->name, e->attrs, rsrc_data(fork, &idx, e), e->data_len, 0 };
    }
    for (int k = 0; k < nmore; k++)
        specs[n++] = (rsrc_spec){ types[k], new_id, NULL, 0, data[k], lens[k], 0 };
    for (int k = 0; k < m->count && k < SMAP_LEN - 1; k++)
        map[k] = (uint8_t)(renumber ? k + 1 : m->ids[k] - (FIRST_ID - 1));
    specs[n++] = (rsrc_spec){ SMAP, 0, NULL, 0, map, SMAP_LEN, 0 };
    bool ok = rsrc_build(specs, n, out, out_len);
    bb_free(specs);
    bb_free(map);
    rsrc_index_free(&idx);
    return ok;
}

/* The fork in Apple's form: Blue Box's own before renumbered (a copy,
 * malloc'd, in *own; NULL when it is Apple's already). */
static bool apple_form(const uint8_t **fork, size_t *len, uint8_t **own)
{
    *own = NULL;
    rsrc_index idx;
    char err[128];
    if (!*fork || !*len || !rsrc_parse(*fork, *len, &idx, err, sizeof err))
        return true;
    const rsrc_entry *e;
    bool apple = apple_map(*fork, &idx, &e);
    rsrc_index_free(&idx);
    if (apple)
        return true;
    scrapbook_map *m = bb_malloc(sizeof *m, BB_BYTES);
    size_t n = 0;
    bool ok = m && scrapbook_read_map(*fork, *len, m);
    if (ok && m->count > SMAP_LEN - 1)
        m->count = SMAP_LEN - 1;
    ok = ok && rebuild(*fork, *len, m, true, 0, 0, NULL, NULL, NULL, 0, own, &n);
    bb_free(m);
    if (ok) {
        *fork = *own;
        *len = n;
    }
    return ok;
}

bool scrapbook_add(const uint8_t *fork, size_t len, int at, int n, const uint32_t *types, const uint8_t *const *data,
                   const uint32_t *lens, uint8_t **out, size_t *out_len)
{
    uint8_t *own;
    if (n < 1 || !apple_form(&fork, &len, &own))
        return false;
    scrapbook_map *m = bb_malloc(sizeof *m, BB_BYTES);
    if (!m || !scrapbook_read_map(fork, len, m) || m->count >= SMAP_LEN - 1) {
        bb_free(m);
        bb_free(own);
        return false;
    }
    /* the lowest number no item has, as the Scrapbook gave them */
    int16_t id = FIRST_ID;
    for (int k = 0; k < m->count; k++)
        if (m->ids[k] == id)
            id++, k = -1;
    if (at < 0 || at > m->count)
        at = m->count;
    memmove(m->ids + at + 1, m->ids + at, (size_t)(m->count - at) * sizeof m->ids[0]);
    m->ids[at] = id;
    m->count++;
    bool ok = rebuild(fork, len, m, false, id, n, types, data, lens, id, out, out_len);
    bb_free(m);
    bb_free(own);
    return ok;
}

bool scrapbook_remove(const uint8_t *fork, size_t len, int at, uint8_t **out, size_t *out_len)
{
    uint8_t *own;
    if (!apple_form(&fork, &len, &own))
        return false;
    scrapbook_map *m = bb_malloc(sizeof *m, BB_BYTES);
    if (!m || !scrapbook_read_map(fork, len, m) || at < 0 || at >= m->count) {
        bb_free(m);
        bb_free(own);
        return false;
    }
    int16_t id = m->ids[at];
    memmove(m->ids + at, m->ids + at + 1, (size_t)(m->count - at - 1) * sizeof m->ids[0]);
    m->count--;
    bool ok = rebuild(fork, len, m, false, id, 0, NULL, NULL, NULL, 0, out, out_len);
    bb_free(m);
    bb_free(own);
    return ok;
}

/* ---------------------------------------------------------------------- */
/* The window */

static const char *const icon[32] = {
    "                                ",
    "                                ",
    "   ##########################   ",
    "   #                        #   ",
    "   #  ####################  #   ",
    "   #  #                  #  #   ",
    "   #  #     ###          #  #   ",
    "   #  #    #####         #  #   ",
    "   #  #     ###     #    #  #   ",
    "   #  #            ###   #  #   ",
    "   #  #     #     #####  #  #   ",
    "   #  #    ###   ####### #  #   ",
    "   #  #   ##### ######## #  #   ",
    "   #  #  #################  #   ",
    "   #  ####################  #   ",
    "   #                        #   ",
    "   #  ####################  #   ",
    "   #                        #   ",
    "   #  ###############       #   ",
    "   #                        #   ",
    "   #  ####################  #   ",
    "   #                        #   ",
    "   ##########################   ",
    "    #                      #    ",
    "    ########################    ",
    "     #                    #     ",
    "     ######################     ",
    "                                ",
    "                                ",
    "                                ",
    "                                ",
    "                                ",
};

/* Scrapbook 7.5's window, as measured: grey, the item in a white panel
 * sunk 4 pixels into it, the scroll bar below, and a white box sunk 2
 * with the item's number, kind and size (and a picture's dimensions). */
enum { WIN_W = 359, WIN_H = 192, MIN_W = 359, MIN_H = 192, PANEL = 10, BEVEL = 4, BOX_BEVEL = 2, GROW = 15 };

static struct {
    gaddr window, bar, play, sound;
    int count, current;
    uint32_t size;
} sbw;

static void file_path(char *out, size_t size) { da_system_path(NULL, "Scrapbook File", out, size); }

static bool sb_read_file(uint8_t **fork, size_t *len)
{
    char path[1024];
    file_path(path, sizeof path);
    return da_read_fork(path, true, fork, len);
}

static bool sb_write_file(const uint8_t *fork, size_t len)
{
    char path[1024];
    file_path(path, sizeof path);
    return da_write_file(path, NULL, 0, fork, len, fourcc("sbkt"), fourcc("sbkt")); /* 7.5's */
}

static int count_items(void)
{
    uint8_t *fork;
    size_t len;
    scrapbook_map *m = bb_malloc(sizeof *m, BB_BYTES);
    int n = 0;
    if (m && sb_read_file(&fork, &len)) {
        if (scrapbook_read_map(fork, len, m))
            n = m->count;
        bb_free(fork);
    }
    bb_free(m);
    return n;
}

/* The window's content and the parts in it. */
static qrect content(void) { return qrect_get(sbw.window + GrafPort_portRect_off); }
static qrect panel(void)
{
    qrect c = content();
    return (qrect){ PANEL, PANEL, (int16_t)(c.bottom - 87), (int16_t)(c.right - PANEL) };
}
static qrect inner(void)
{
    qrect p = panel();
    return (qrect){ (int16_t)(p.top + BEVEL + 1), (int16_t)(p.left + BEVEL + 1), (int16_t)(p.bottom - BEVEL - 1),
                    (int16_t)(p.right - BEVEL - 1) };
}
static qrect bar_rect(void)
{
    qrect c = content();
    return (qrect){ (int16_t)(c.bottom - 77), 19, (int16_t)(c.bottom - 61), (int16_t)(c.right - 19) };
}
static qrect info_box(void)
{
    qrect c = content();
    return (qrect){ (int16_t)(c.bottom - 51), 19, (int16_t)(c.bottom - 10), (int16_t)(c.right - 19) };
}

static void fore(uint16_t g) { da_rgb_fore(g, g, g); }
static void line(int h0, int v0, int h1, int v1)
{
    tb_MoveTo((int16_t)h0, (int16_t)v0);
    tb_LineTo((int16_t)h1, (int16_t)v1);
}

/* A frame sunk w pixels: dark above and left, light below and right,
 * meeting on the diagonals, the top left and bottom right corners darker
 * and lighter still. */
static void sunk(qrect r, int w)
{
    for (int i = 0; i < w; i++) {
        int t = r.top + i, l = r.left + i, b = r.bottom - 1 - i, rt = r.right - 1 - i;
        fore(0x3F3F);
        line(l, t, rt, t);
        line(l, t, l, b);
        fore(0xC8C8);
        line(l + 1, b, rt, b);
        line(rt, t + 1, rt, b);
        fore(0x1D1D);
        line(l, t, l, t);
        fore(0xE6E6);
        line(rt, b, rt, b);
    }
    fore(0);
}

static void draw_frame(void)
{
    qrect c = content();
    fore(0x8888);
    tb_PaintRect(da_rect(c));
    fore(0xC8C8); /* lit from the top left */
    line(0, 0, c.right - 1, 0);
    line(0, 0, 0, c.bottom - 1);
    fore(0xE6E6);
    line(0, 0, 0, 0);
    sunk(panel(), BEVEL);
    sunk(info_box(), BOX_BEVEL);
    fore(0);
}

static const char *kind_name(uint32_t t)
{
    switch (t) {
    case 0x50494354u: return "picture";
    case 0x54455854u: return "text";
    case 0x736E6420u: return "sound";
    case 0x7374796Cu: return "style";
    case 0x6D6F6F76u: return "movie";
    default: return NULL;
    }
}

/* Something of the shown item: its kinds into guest handles for drawing,
 * one each of picture, text, its styles and sound. */
typedef struct {
    gaddr pict, text, styl, snd;
    uint32_t other;
} shown_item;

static void free_shown(shown_item *s)
{
    gaddr *hs[] = { &s->pict, &s->text, &s->styl, &s->snd };
    for (int i = 0; i < 4; i++)
        if (*hs[i])
            tb_DisposeHandle(*hs[i]);
    memset(s, 0, sizeof *s);
}

static gaddr handle_of(const uint8_t *data, uint32_t len)
{
    gaddr h = tb_NewHandle((int32_t)len, false, false);
    if (h && rd32(h))
        gput(rd32(h), data, len);
    return h;
}

/* The shown item's kinds: types and data copied for the caller. */
static int load_item(int at, uint32_t *types, uint8_t **data, uint32_t *lens)
{
    uint8_t *fork;
    size_t len;
    int n = 0;
    scrapbook_map *m = bb_malloc(sizeof *m, BB_BYTES);
    if (m && sb_read_file(&fork, &len)) {
        if (scrapbook_read_map(fork, len, m) && at >= 0 && at < m->count) {
            const uint8_t *d[SCRAP_MAX_KINDS];
            n = scrapbook_item(fork, len, m->ids[at], types, d, lens);
            for (int k = 0; k < n; k++) {
                data[k] = bb_malloc(lens[k] ? lens[k] : 1, BB_BYTES);
                if (data[k])
                    memcpy(data[k], d[k], lens[k]);
            }
        }
        bb_free(fork);
    }
    bb_free(m);
    return n;
}

static void get_shown(shown_item *s)
{
    memset(s, 0, sizeof *s);
    uint32_t types[SCRAP_MAX_KINDS], lens[SCRAP_MAX_KINDS];
    uint8_t *data[SCRAP_MAX_KINDS];
    int n = load_item(sbw.current, types, data, lens);
    sbw.size = 0;
    for (int k = 0; k < n; k++) {
        sbw.size += lens[k];
        if (types[k] == 0x50494354u && !s->pict)
            s->pict = handle_of(data[k], lens[k]);
        else if (types[k] == 0x54455854u && !s->text)
            s->text = handle_of(data[k], lens[k]);
        else if (types[k] == 0x7374796Cu && !s->styl)
            s->styl = handle_of(data[k], lens[k]);
        else if (types[k] == 0x736E6420u && !s->snd)
            s->snd = handle_of(data[k], lens[k]);
        else if (!s->other)
            s->other = types[k];
        bb_free(data[k]);
    }
}

/* A message in the middle of the panel, in the system font. */
static void panel_message(const char *t)
{
    qrect in = inner();
    da_font(0, 12, 0);
    da_draw_text((in.left + in.right - da_text_width(t)) / 2, (in.top + in.bottom) / 2 + 4, t);
}

/* What the info box says about the item shown. */
static struct {
    const char *kind;
    int pw, ph, percent; /* a picture's size and the share of it shown */
} shown_info;

static void draw_item(void)
{
    qrect in = inner();
    tb_EraseRect(da_rect(in));
    memset(&shown_info, 0, sizeof shown_info);
    if (!sbw.count) {
        panel_message("Empty Scrapbook.");
        if (sbw.play)
            tb_HideControl(sbw.play);
        return;
    }
    shown_item s;
    get_shown(&s);
    bool sound = s.snd && !s.pict && !s.text;
    gaddr clip = tb_NewRgn();
    tb_GetClip(clip);
    tb_ClipRect(da_rect(in));
    if (s.pict && rd32(s.pict)) {
        /* centred, and made smaller to fit inside 2 pixels of the panel */
        gaddr p = rd32(s.pict);
        qrect f = { (int16_t)rd16(p + 2), (int16_t)rd16(p + 4), (int16_t)rd16(p + 6), (int16_t)rd16(p + 8) };
        int w = f.right - f.left, h = f.bottom - f.top;
        int vw = in.right - in.left - 4, vh = in.bottom - in.top - 4;
        shown_info.kind = "picture";
        shown_info.pw = w, shown_info.ph = h, shown_info.percent = 100;
        if (w > 0 && h > 0) {
            double scale = 1;
            if (w > vw || h > vh)
                scale = w * vh > h * vw ? (double)vw / w : (double)vh / h;
            /* the share shown a whole percent, rounded up (92.06 is 93); the
             * picture centred, its edges rounded outward */
            shown_info.percent = (int)ceil(scale * 100 - 1e-9);
            double cx = (in.left + in.right) / 2.0, cy = (in.top + in.bottom) / 2.0;
            int left = (int)floor(cx - w * scale / 2), right = (int)ceil(cx + w * scale / 2);
            int top = (int)floor(cy - h * scale / 2), bottom = (int)ceil(cy + h * scale / 2);
            tb_DrawPicture(s.pict, da_rect((qrect){ (int16_t)top, (int16_t)left, (int16_t)bottom, (int16_t)right }));
        }
    } else if (s.text && rd32(s.text)) {
        /* styled text with its 'styl', from 4 inside the panel */
        qrect r = { (int16_t)(in.top + 4), (int16_t)(in.left + 4), (int16_t)(in.bottom - 4), (int16_t)(in.right - 4) };
        da_font(3, 9, 0);
        gaddr te = tb_TEStyleNew(da_rect(r), da_rect(in));
        if (te) {
            tb_HLock(s.text);
            tb_TEStyleInsert(rd32(s.text), tb_GetHandleSize(s.text), s.styl, te);
            tb_HUnlock(s.text);
            tb_TEUpdate(da_rect(in), te);
            tb_TEDispose(te);
        }
        shown_info.kind = s.styl ? "styled text" : "text";
    } else if (sound) {
        /* a speaker, and Play Sound below it */
        static const char *const speaker[] = {
            "        ##", "      ## #", "    ##   #", "#####    #", "#   #    #", "#   #    #", "#   #    #",
            "#####    #", "    ##   #", "      ## #", "        ##",
        };
        int x0 = (in.left + in.right) / 2 - 10, y0 = (in.top + in.bottom) / 2 - 40;
        for (int y = 0; y < 11; y++)
            for (int x = 0; speaker[y][x]; x++)
                if (speaker[y][x] == '#')
                    tb_PaintRect(da_rect((qrect){ (int16_t)(y0 + 2 * y), (int16_t)(x0 + 2 * x), (int16_t)(y0 + 2 * y + 2),
                                                  (int16_t)(x0 + 2 * x + 2) }));
        shown_info.kind = "sound";
    } else {
        uint32_t t = s.other;
        const char *k = kind_name(t);
        static char other[8];
        snprintf(other, sizeof other, "%c%c%c%c", (char)(t >> 24), (char)(t >> 16), (char)(t >> 8), (char)t);
        shown_info.kind = k ? k : other;
        panel_message("This item has no text, picture, sound, or movie.");
    }
    tb_SetClip(clip);
    tb_DisposeRgn(clip);
    if (sbw.play) {
        qrect pr = { (int16_t)((in.top + in.bottom) / 2 + 8), (int16_t)((in.left + in.right) / 2 - 40),
                     (int16_t)((in.top + in.bottom) / 2 + 28), (int16_t)((in.left + in.right) / 2 + 40) };
        tb_MoveControl(sbw.play, pr.left, pr.top);
        if (sound)
            tb_ShowControl(sbw.play);
        else
            tb_HideControl(sbw.play);
    }
    free_shown(&s);
    da_font(0, 0, 0);
}

/* A label in bold, 6 before the value, as 7.5's info box has. */
static void info_line(int value_h, int v, const char *label, const char *value)
{
    da_font(3, 9, 1);
    da_draw_text(value_h - 6 - da_text_width(label), v, label);
    da_font(3, 9, 0);
    da_draw_text(value_h, v, value);
}

static void draw_info(void)
{
    qrect b = info_box();
    qrect in = { (int16_t)(b.top + BOX_BEVEL), (int16_t)(b.left + BOX_BEVEL), (int16_t)(b.bottom - BOX_BEVEL),
                 (int16_t)(b.right - BOX_BEVEL) };
    tb_EraseRect(da_rect(in));
    if (!sbw.count)
        return;
    char t[80];
    int value_h = b.left + 40;
    tb_TextMode(0); /* srcCopy, as 7.5's: its bold comes out lighter */
    snprintf(t, sizeof t, "%d of %d", sbw.current + 1, sbw.count);
    info_line(value_h, in.top + 10, "Item:", t);
    info_line(value_h, in.top + 22, "Type:", shown_info.kind ? shown_info.kind : "");
    if (sbw.size < 1024)
        snprintf(t, sizeof t, "%u bytes", (unsigned)sbw.size);
    else
        snprintf(t, sizeof t, "%uK", (unsigned)((sbw.size + 1023) / 1024));
    info_line(value_h, in.top + 34, "Size:", t);
    if (shown_info.pw > 0) {
        int vh = b.right - 101;
        snprintf(t, sizeof t, "%d by %d pixels", shown_info.pw, shown_info.ph);
        info_line(vh, in.top + 11, "Dimensions:", t);
        snprintf(t, sizeof t, "(shown at %d%%)", shown_info.percent);
        da_draw_text(vh + 3, in.top + 23, t);
    }
    tb_TextMode(1);
    da_font(0, 0, 0);
}

static void update_bar(void)
{
    tb_SetControlMaximum(sbw.bar, (int16_t)(sbw.count > 1 ? sbw.count - 1 : 0));
    tb_SetControlValue(sbw.bar, (int16_t)sbw.current);
}

/* The grow box alone: no lines across for scroll bars. */
static void draw_grow_box(void)
{
    qrect c = content();
    gaddr clip = tb_NewRgn();
    tb_GetClip(clip);
    tb_ClipRect(da_rect((qrect){ (int16_t)(c.bottom - GROW), (int16_t)(c.right - GROW), c.bottom, c.right }));
    tb_DrawGrowIcon(sbw.window);
    tb_SetClip(clip);
    tb_DisposeRgn(clip);
}

static void show(int at)
{
    sbw.count = count_items();
    if (at >= sbw.count)
        at = sbw.count - 1;
    if (at < 0)
        at = 0;
    sbw.current = at;
    update_bar();
    draw_item();
    draw_info();
}

static void draw_all(void)
{
    draw_frame();
    draw_item();
    tb_DrawControls(sbw.window);
    draw_info();
    draw_grow_box();
}

/* pascal void action(ControlHandle, short part): the arrows and the grey
 * area go an item at a time as they are held. */
static void bar_action(cpu68k *c, uint16_t tw)
{
    (void)tw;
    uint32_t ret = cpu_pop32(c);
    int16_t part = (int16_t)cpu_pop16(c);
    cpu_pop32(c);
    int step = part == 20 || part == 22 ? -1 : part == 21 || part == 23 ? 1 : 0;
    if (step && sbw.current + step >= 0 && sbw.current + step < sbw.count)
        show(sbw.current + step);
    cpu_push32(c, ret);
}

static void play(void)
{
    shown_item s;
    get_shown(&s);
    if (s.snd)
        tb_SndPlay(0, s.snd, 0);
    free_shown(&s);
}

/* The window's size changed: the scroll bar to its new place. */
static void resized(void)
{
    qrect r = bar_rect();
    tb_MoveControl(sbw.bar, r.left, r.top);
    tb_SizeControl(sbw.bar, (int16_t)(r.right - r.left), (int16_t)(r.bottom - r.top));
    tb_InvalRect(da_rect((qrect){ 0, 0, 4000, 4000 }));
}

static void click(gaddr evt)
{
    uint32_t global = rd32(evt + EventRecord_where_off);
    gaddr wp = da_long();
    int16_t wpart = tb_FindWindow(global, wp);
    if (wpart == 7 || wpart == 8) { /* inZoomIn, inZoomOut */
        if (tb_TrackBox(sbw.window, global, wpart)) {
            tb_SetPort(sbw.window);
            tb_ZoomWindow(sbw.window, wpart, 0);
            resized();
        }
        return;
    }
    uint32_t where = da_local_where(evt);
    qrect c = content();
    if (wpart == 5 || (pt_h(where) >= c.right - GROW && pt_v(where) >= c.bottom - GROW)) { /* inGrow */
        qrect limits = { MIN_H, MIN_W, 4000, 4000 };
        int32_t size = tb_GrowWindow(sbw.window, global, da_rect(limits));
        if (size) {
            tb_SizeWindow(sbw.window, (int16_t)(size & 0xFFFF), (int16_t)(size >> 16), 1);
            resized();
        }
        return;
    }
    gaddr chp = da_long();
    int16_t part = tb_FindControl(where, sbw.window, chp);
    gaddr ctl = rd32(chp);
    if (part && ctl == sbw.bar) {
        if (part == 129) { /* the thumb */
            tb_TrackControl(ctl, where, 0);
            show(tb_GetControlValue(ctl));
        } else {
            tb_TrackControl(ctl, where, native_stub_for(bar_action, "Scrapbook scroll", 0));
        }
    } else if (part && ctl == sbw.play) {
        if (tb_TrackControl(ctl, where, 0))
            play();
    }
}

static void sb_event(gaddr evt)
{
    switch ((int16_t)rd16(evt + EventRecord_what_off)) {
    case da_mouseDown: click(evt); break;
    case da_keyDown:
    case da_autoKey: {
        uint8_t ch = (uint8_t)rd32(evt + EventRecord_message_off);
        if (ch == 0x1C && sbw.current > 0)
            show(sbw.current - 1);
        else if (ch == 0x1D && sbw.current + 1 < sbw.count)
            show(sbw.current + 1);
        break;
    }
    case da_updateEvt:
        tb_BeginUpdate(sbw.window);
        draw_all();
        tb_EndUpdate(sbw.window);
        break;
    case da_activateEvt: {
        bool on = rd16(evt + EventRecord_modifiers_off) & da_activeFlag;
        tb_HiliteControl(sbw.bar, (int16_t)(on && sbw.count > 1 ? 0 : 255));
        draw_grow_box();
        break;
    }
    default: break;
    }
}

static void copy_item(void)
{
    uint32_t types[SCRAP_MAX_KINDS], lens[SCRAP_MAX_KINDS];
    uint8_t *data[SCRAP_MAX_KINDS];
    int n = load_item(sbw.current, types, data, lens);
    if (!n)
        return;
    tb_ZeroScrap();
    for (int k = 0; k < n; k++) {
        gaddr h = handle_of(data[k], lens[k]);
        if (h) {
            tb_HLock(h);
            tb_PutScrap((int32_t)lens[k], (int32_t)types[k], rd32(h));
            tb_DisposeHandle(h);
        }
        bb_free(data[k]);
    }
}

static void remove_item(void)
{
    uint8_t *fork, *out;
    size_t len, olen;
    if (!sb_read_file(&fork, &len))
        return;
    if (scrapbook_remove(fork, len, sbw.current, &out, &olen)) {
        sb_write_file(out, olen);
        bb_free(out);
    }
    bb_free(fork);
    tb_InvalRect(da_rect((qrect){ 0, 0, 4000, 4000 }));
    show(sbw.current);
}

static void paste_item(void)
{
    gaddr info = tb_InfoScrap();
    tb_LoadScrap();
    gaddr h = rd32(info + 4);
    int32_t size = (int32_t)rd32(info);
    if (!h || !rd32(h) || size <= 0)
        return;
    uint32_t types[SCRAP_MAX_KINDS], lens[SCRAP_MAX_KINDS];
    uint8_t *data[SCRAP_MAX_KINDS];
    int n = 0;
    for (int32_t at = 0; at + 8 <= size && n < SCRAP_MAX_KINDS;) {
        gaddr p = rd32(h) + (uint32_t)at;
        uint32_t t = rd32(p), l = rd32(p + 4);
        if (at + 8 + (int32_t)l > size)
            break;
        data[n] = bb_malloc(l ? l : 1, BB_BYTES);
        if (!data[n])
            break;
        gget(data[n], p + 8, l);
        types[n] = t;
        lens[n++] = l;
        at += 8 + (int32_t)((l + 1) & ~1u);
    }
    if (n) {
        uint8_t *fork = NULL, *out;
        size_t len = 0, olen;
        sb_read_file(&fork, &len);
        if (scrapbook_add(fork, len, sbw.count ? sbw.current : 0, n, types, (const uint8_t *const *)data, lens, &out,
                          &olen)) {
            sb_write_file(out, olen);
            bb_free(out);
        }
        bb_free(fork);
    }
    for (int k = 0; k < n; k++)
        bb_free(data[k]);
    tb_InvalRect(da_rect((qrect){ 0, 0, 4000, 4000 }));
    show(sbw.current);
    tb_HiliteControl(sbw.bar, (int16_t)(sbw.count > 1 ? 0 : 255));
}

static void sb_edit(int cmd)
{
    switch (cmd) {
    case da_accCopy: copy_item(); break;
    case da_accCut:
        copy_item();
        remove_item();
        break;
    case da_accClear: remove_item(); break;
    case da_accPaste: paste_item(); break;
    default: break;
    }
    tb_HiliteControl(sbw.bar, (int16_t)(sbw.count > 1 ? 0 : 255));
}

/* 7.5's settings in the file, 'pref' 128: 3, the number of items, the one
 * shown (from 1) and the window's content rectangle. */
enum { SB_PREF_LEN = 14 };

static bool read_pref(qrect *r, int *current)
{
    uint8_t *fork;
    size_t len;
    bool found = false;
    if (!sb_read_file(&fork, &len))
        return false;
    rsrc_index idx;
    char err[128];
    if (fork && len && rsrc_parse(fork, len, &idx, err, sizeof err)) {
        for (size_t i = 0; i < idx.count; i++) {
            rsrc_entry *e = &idx.entries[i];
            if (e->type != PREF || e->id != 128 || e->data_len < SB_PREF_LEN)
                continue;
            const uint8_t *p = rsrc_data(fork, &idx, e);
            *current = (int16_t)(p[4] << 8 | p[5]) - 1;
            *r = (qrect){ (int16_t)(p[6] << 8 | p[7]), (int16_t)(p[8] << 8 | p[9]), (int16_t)(p[10] << 8 | p[11]),
                          (int16_t)(p[12] << 8 | p[13]) };
            found = r->bottom - r->top >= MIN_H && r->right - r->left >= MIN_W && r->top >= 20;
        }
        rsrc_index_free(&idx);
    }
    bb_free(fork);
    return found;
}

static void write_pref(void)
{
    uint8_t *fork, *out;
    size_t len, olen;
    if (!sb_read_file(&fork, &len) || !fork || !len) {
        bb_free(fork);
        return;
    }
    rsrc_index idx;
    char err[128];
    rsrc_spec *specs = NULL;
    if (rsrc_parse(fork, len, &idx, err, sizeof err) && (specs = bb_malloc((idx.count + 1) * sizeof *specs, BB_BYTES))) {
        qrect c = content(), b = qrect_get(sbw.window + GrafPort_portBits_off + BitMap_bounds_off);
        int16_t v[7] = { 3, (int16_t)sbw.count, (int16_t)(sbw.current + 1), (int16_t)(c.top - b.top),
                         (int16_t)(c.left - b.left), (int16_t)(c.bottom - b.top), (int16_t)(c.right - b.left) };
        uint8_t pref[SB_PREF_LEN];
        for (int k = 0; k < 7; k++)
            pref[2 * k] = (uint8_t)((uint16_t)v[k] >> 8), pref[2 * k + 1] = (uint8_t)v[k];
        size_t n = 0;
        for (size_t i = 0; i < idx.count; i++) {
            rsrc_entry *e = &idx.entries[i];
            if (e->type != PREF || e->id != 128)
                specs[n++] = (rsrc_spec){ e->type, e->id, e->name, e->attrs, rsrc_data(fork, &idx, e), e->data_len, 0 };
        }
        specs[n++] = (rsrc_spec){ PREF, 128, NULL, 0, pref, SB_PREF_LEN, 0 };
        if (rsrc_build(specs, n, &out, &olen)) {
            sb_write_file(out, olen);
            bb_free(out);
        }
        bb_free(specs);
        rsrc_index_free(&idx);
    }
    bb_free(fork);
}

static bool sb_open(void)
{
    memset(&sbw, 0, sizeof sbw);
    qrect b = { 62, 18, 62 + WIN_H, 18 + WIN_W }; /* 7.5's WIND */
    int current = 0;
    if (!read_pref(&b, &current))
        current = 0;
    sbw.window = da_new_window(b, "Scrapbook", 8 /* zoomDocProc */, true, true);
    if (!sbw.window)
        return false;
    tb_SetPort(sbw.window);
    sbw.bar = tb_NewControl(sbw.window, da_rect(bar_rect()), da_pstr(""), 1, 0, 0, 0, 16 /* scrollBarProc */, 0);
    sbw.play = tb_NewControl(sbw.window, da_rect((qrect){ 0, 0, 20, 80 }), da_pstr("Play Sound"), 0, 0, 0, 1,
                            0 /* pushButProc */, 0);
    sbw.count = count_items();
    sbw.current = current >= 0 && current < sbw.count ? current : 0;
    update_bar();
    tb_ShowWindow(sbw.window);
    tb_SelectWindow(sbw.window);
    return true;
}

static void sb_close(void)
{
    if (sbw.count)
        write_pref();
    da_dispose_window(sbw.window);
    memset(&sbw, 0, sizeof sbw);
}

const da_class da_scrapbook = {
    .name = "Scrapbook",
    .creator = 0x62625342u, /* 'bbSB' */
    .emask = (1 << da_mouseDown) | (1 << da_keyDown) | (1 << da_autoKey) | (1 << da_updateEvt) | (1 << da_activateEvt),
    .delay = -1,
    .icon = icon,
    .open = sb_open,
    .close = sb_close,
    .event = sb_event,
    .edit = sb_edit,
};
