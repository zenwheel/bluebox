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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "deskacc_internal.h"
#include "m68k.h"
#include "trap.h"

/* ---------------------------------------------------------------------- */
/* The file */

#define SMAP 0x534D4150u

bool scrapbook_read_map(const uint8_t *fork, size_t len, scrapbook_map *m)
{
    m->count = 0;
    if (!fork || !len)
        return true;
    rsrc_index idx;
    char err[128];
    if (!rsrc_parse(fork, len, &idx, err, sizeof err))
        return false;
    bool have_map = false;
    for (size_t i = 0; i < idx.count; i++) {
        rsrc_entry *e = &idx.entries[i];
        if (e->type != SMAP || e->id != 0)
            continue;
        const uint8_t *d = rsrc_data(fork, &idx, e);
        for (uint32_t k = 0; k + 1 < e->data_len && m->count < SCRAP_MAX_ITEMS; k += 2)
            m->ids[m->count++] = (int16_t)(d[k] << 8 | d[k + 1]);
        have_map = true;
    }
    if (!have_map) { /* no map: the IDs there, in order */
        for (size_t i = 0; i < idx.count; i++) {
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
        if (e->id != id || e->type == SMAP)
            continue;
        types[n] = e->type;
        data[n] = rsrc_data(fork, &idx, e);
        lens[n] = e->data_len;
        n++;
    }
    rsrc_index_free(&idx);
    return n;
}

/* A fork of the entries kept (keep says which), more added, and the map. */
static bool rebuild(const uint8_t *fork, size_t len, const scrapbook_map *m, int16_t drop, int nmore,
                    const uint32_t *types, const uint8_t *const *data, const uint32_t *lens, int16_t new_id,
                    uint8_t **out, size_t *out_len)
{
    rsrc_index idx = { 0 };
    char err[128];
    if (fork && len && !rsrc_parse(fork, len, &idx, err, sizeof err))
        return false;
    rsrc_spec *specs = bb_malloc((idx.count + (size_t)nmore + 1) * sizeof *specs, BB_BYTES);
    uint8_t *map = bb_malloc((size_t)m->count * 2 + 2, BB_BYTES);
    if (!specs || !map) {
        bb_free(specs);
        bb_free(map);
        rsrc_index_free(&idx);
        return false;
    }
    size_t n = 0;
    for (size_t i = 0; i < idx.count; i++) {
        rsrc_entry *e = &idx.entries[i];
        if (e->type == SMAP || e->id == drop)
            continue;
        specs[n++] = (rsrc_spec){ e->type, e->id, e->name, e->attrs, rsrc_data(fork, &idx, e), e->data_len, 0 };
    }
    for (int k = 0; k < nmore; k++)
        specs[n++] = (rsrc_spec){ types[k], new_id, NULL, 0, data[k], lens[k], 0 };
    for (int k = 0; k < m->count; k++) {
        map[2 * k] = (uint8_t)((uint16_t)m->ids[k] >> 8);
        map[2 * k + 1] = (uint8_t)m->ids[k];
    }
    specs[n++] = (rsrc_spec){ SMAP, 0, NULL, 0, map, (uint32_t)m->count * 2, 0 };
    bool ok = rsrc_build(specs, n, out, out_len);
    bb_free(specs);
    bb_free(map);
    rsrc_index_free(&idx);
    return ok;
}

bool scrapbook_add(const uint8_t *fork, size_t len, int at, int n, const uint32_t *types, const uint8_t *const *data,
                   const uint32_t *lens, uint8_t **out, size_t *out_len)
{
    scrapbook_map *m = bb_malloc(sizeof *m, BB_BYTES);
    if (!m || !scrapbook_read_map(fork, len, m) || m->count >= SCRAP_MAX_ITEMS || n < 1) {
        bb_free(m);
        return false;
    }
    int16_t id = 1;
    rsrc_index idx;
    char err[128];
    if (fork && len && rsrc_parse(fork, len, &idx, err, sizeof err)) {
        for (size_t i = 0; i < idx.count; i++)
            if (idx.entries[i].type != SMAP && idx.entries[i].id >= id)
                id = (int16_t)(idx.entries[i].id + 1);
        rsrc_index_free(&idx);
    }
    for (int k = 0; k < m->count; k++)
        if (m->ids[k] >= id)
            id = (int16_t)(m->ids[k] + 1);
    if (at < 0 || at > m->count)
        at = m->count;
    memmove(m->ids + at + 1, m->ids + at, (size_t)(m->count - at) * sizeof m->ids[0]);
    m->ids[at] = id;
    m->count++;
    bool ok = rebuild(fork, len, m, -32768, n, types, data, lens, id, out, out_len);
    bb_free(m);
    return ok;
}

bool scrapbook_remove(const uint8_t *fork, size_t len, int at, uint8_t **out, size_t *out_len)
{
    scrapbook_map *m = bb_malloc(sizeof *m, BB_BYTES);
    if (!m || !scrapbook_read_map(fork, len, m) || at < 0 || at >= m->count) {
        bb_free(m);
        return false;
    }
    int16_t id = m->ids[at];
    memmove(m->ids + at, m->ids + at + 1, (size_t)(m->count - at - 1) * sizeof m->ids[0]);
    m->count--;
    bool ok = rebuild(fork, len, m, id, 0, NULL, NULL, NULL, 0, out, out_len);
    bb_free(m);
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

enum { WIN_W = 336, WIN_H = 226 };
static const qrect view = { 0, 0, 186, WIN_W };
static const qrect bar_rect = { 186, -1, 202, WIN_W + 1 };
static const qrect play_rect = { 150, 128, 170, 208 };

static struct {
    gaddr window, bar, play, sound;
    int count, current;
    char kinds[64];          /* what the shown item holds, as shown */
    uint32_t size;
} sb;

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
    return da_write_file(path, NULL, 0, fork, len, fourcc("zsys"), fourcc("bbSB"));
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
 * one each of picture, text and sound. */
typedef struct {
    gaddr pict, text, snd;
    uint32_t other;
} shown_item;

static void free_shown(shown_item *s)
{
    if (s->pict)
        tb_DisposeHandle(s->pict);
    if (s->text)
        tb_DisposeHandle(s->text);
    if (s->snd)
        tb_DisposeHandle(s->snd);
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
    int n = load_item(sb.current, types, data, lens);
    sb.kinds[0] = 0;
    sb.size = 0;
    for (int k = 0; k < n; k++) {
        sb.size += lens[k];
        if (types[k] == 0x50494354u && !s->pict)
            s->pict = handle_of(data[k], lens[k]);
        else if (types[k] == 0x54455854u && !s->text)
            s->text = handle_of(data[k], lens[k]);
        else if (types[k] == 0x736E6420u && !s->snd)
            s->snd = handle_of(data[k], lens[k]);
        else if (!s->other && types[k] != 0x7374796Cu)
            s->other = types[k];
        char t[8];
        snprintf(t, sizeof t, "%c%c%c%c", (char)(types[k] >> 24), (char)(types[k] >> 16), (char)(types[k] >> 8),
                 (char)types[k]);
        if (strlen(sb.kinds) + 8 < sizeof sb.kinds) {
            if (sb.kinds[0])
                strcat(sb.kinds, ", ");
            strcat(sb.kinds, t);
        }
        bb_free(data[k]);
    }
}

static void draw_item(void)
{
    tb_EraseRect(da_rect(view));
    shown_item s;
    get_shown(&s);
    bool sound = s.snd && !s.pict && !s.text;
    if (s.pict && rd32(s.pict)) {
        gaddr p = rd32(s.pict);
        qrect f = { (int16_t)rd16(p + 2), (int16_t)rd16(p + 4), (int16_t)rd16(p + 6), (int16_t)rd16(p + 8) };
        int w = f.right - f.left, h = f.bottom - f.top;
        int vw = view.right - view.left - 16, vh = view.bottom - view.top - 16;
        if (w > 0 && h > 0) {
            if (w > vw || h > vh) { /* scaled down to fit, as it was shown */
                if (w * vh > h * vw) {
                    h = h * vw / w;
                    w = vw;
                } else {
                    w = w * vh / h;
                    h = vh;
                }
            }
            int left = (view.left + view.right - w) / 2, top = (view.top + view.bottom - h) / 2;
            tb_DrawPicture(s.pict, da_rect((qrect){ (int16_t)top, (int16_t)left, (int16_t)(top + h), (int16_t)(left + w) }));
        }
    } else if (s.text && rd32(s.text)) {
        qrect r = { (int16_t)(view.top + 8), (int16_t)(view.left + 8), (int16_t)(view.bottom - 8),
                    (int16_t)(view.right - 8) };
        da_font(3, 9, 0);
        tb_HLock(s.text);
        tb_TETextBox(rd32(s.text), tb_GetHandleSize(s.text), da_rect(r), 0);
        tb_HUnlock(s.text);
        da_font(0, 0, 0);
    } else if (sound) {
        /* a speaker, and Play Sound below it */
        static const char *const speaker[] = {
            "        ##", "      ## #", "    ##   #", "#####    #", "#   #    #", "#   #    #", "#   #    #",
            "#####    #", "    ##   #", "      ## #", "        ##",
        };
        int x0 = WIN_W / 2 - 10, y0 = 90;
        for (int y = 0; y < 11; y++)
            for (int x = 0; speaker[y][x]; x++)
                if (speaker[y][x] == '#')
                    tb_PaintRect(da_rect((qrect){ (int16_t)(y0 + 2 * y), (int16_t)(x0 + 2 * x), (int16_t)(y0 + 2 * y + 2),
                                                  (int16_t)(x0 + 2 * x + 2) }));
    } else if (s.other) {
        char t[80];
        const char *k = kind_name(s.other);
        if (k)
            snprintf(t, sizeof t, "This item holds a %s.", k);
        else
            snprintf(t, sizeof t, "This item holds data of type \xD2%c%c%c%c\xD3.", (char)(s.other >> 24),
                     (char)(s.other >> 16), (char)(s.other >> 8), (char)s.other);
        da_draw_text((WIN_W - da_text_width(t)) / 2, 96, t);
    }
    if (sb.play) {
        if (sound)
            tb_ShowControl(sb.play);
        else
            tb_HideControl(sb.play);
    }
    free_shown(&s);
}

static void draw_info(void)
{
    qrect r = { (int16_t)(bar_rect.bottom), 0, WIN_H, WIN_W };
    tb_EraseRect(da_rect(r));
    da_font(3, 9, 0);
    char t[80];
    if (sb.count)
        snprintf(t, sizeof t, "%d/%d", sb.current + 1, sb.count);
    else
        snprintf(t, sizeof t, "Empty Scrapbook");
    da_draw_text(8, WIN_H - 8, t);
    if (sb.count) {
        char k[96];
        snprintf(k, sizeof k, "%s", sb.kinds);
        da_draw_text(WIN_W - 8 - da_text_width(k), WIN_H - 8, k);
    }
    da_font(0, 0, 0);
}

static void update_bar(void)
{
    tb_SetControlMaximum(sb.bar, (int16_t)(sb.count > 1 ? sb.count - 1 : 0));
    tb_SetControlValue(sb.bar, (int16_t)sb.current);
}

static void show(int at)
{
    sb.count = count_items();
    if (at >= sb.count)
        at = sb.count - 1;
    if (at < 0)
        at = 0;
    sb.current = at;
    update_bar();
    draw_item();
    draw_info();
}

static void draw_all(void)
{
    tb_MoveTo(0, view.bottom);
    draw_item();
    tb_DrawControls(sb.window);
    draw_info();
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
    if (step && sb.current + step >= 0 && sb.current + step < sb.count)
        show(sb.current + step);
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

static void click(gaddr evt)
{
    uint32_t where = da_local_where(evt);
    gaddr chp = da_long();
    int16_t part = tb_FindControl(where, sb.window, chp);
    gaddr ctl = rd32(chp);
    if (part && ctl == sb.bar) {
        if (part == 129) { /* the thumb */
            tb_TrackControl(ctl, where, 0);
            show(tb_GetControlValue(ctl));
        } else {
            tb_TrackControl(ctl, where, native_stub_for(bar_action, "Scrapbook scroll", 0));
        }
    } else if (part && ctl == sb.play) {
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
        if (ch == 0x1C && sb.current > 0)
            show(sb.current - 1);
        else if (ch == 0x1D && sb.current + 1 < sb.count)
            show(sb.current + 1);
        break;
    }
    case da_updateEvt:
        tb_BeginUpdate(sb.window);
        draw_all();
        tb_EndUpdate(sb.window);
        break;
    case da_activateEvt: {
        bool on = rd16(evt + EventRecord_modifiers_off) & da_activeFlag;
        tb_HiliteControl(sb.bar, (int16_t)(on && sb.count > 1 ? 0 : 255));
        break;
    }
    default: break;
    }
}

static void copy_item(void)
{
    uint32_t types[SCRAP_MAX_KINDS], lens[SCRAP_MAX_KINDS];
    uint8_t *data[SCRAP_MAX_KINDS];
    int n = load_item(sb.current, types, data, lens);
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
    if (scrapbook_remove(fork, len, sb.current, &out, &olen)) {
        sb_write_file(out, olen);
        bb_free(out);
    }
    bb_free(fork);
    tb_InvalRect(da_rect((qrect){ 0, 0, WIN_H, WIN_W }));
    show(sb.current);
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
        if (scrapbook_add(fork, len, sb.count ? sb.current : 0, n, types, (const uint8_t *const *)data, lens, &out,
                          &olen)) {
            sb_write_file(out, olen);
            bb_free(out);
        }
        bb_free(fork);
    }
    for (int k = 0; k < n; k++)
        bb_free(data[k]);
    tb_InvalRect(da_rect((qrect){ 0, 0, WIN_H, WIN_W }));
    show(sb.current);
    tb_HiliteControl(sb.bar, (int16_t)(sb.count > 1 ? 0 : 255));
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
    tb_HiliteControl(sb.bar, (int16_t)(sb.count > 1 ? 0 : 255));
}

static bool sb_open(void)
{
    memset(&sb, 0, sizeof sb);
    qrect b = { 60, 120, 60 + WIN_H, 120 + WIN_W };
    sb.window = da_new_window(b, "Scrapbook", 4 /* noGrowDocProc */, true, true);
    if (!sb.window)
        return false;
    tb_SetPort(sb.window);
    sb.bar = tb_NewControl(sb.window, da_rect(bar_rect), da_pstr(""), 1, 0, 0, 0, 16 /* scrollBarProc */, 0);
    sb.play = tb_NewControl(sb.window, da_rect(play_rect), da_pstr("Play Sound"), 0, 0, 0, 1, 0 /* pushButProc */, 0);
    sb.count = count_items();
    sb.current = 0;
    update_bar();
    tb_ShowWindow(sb.window);
    tb_SelectWindow(sb.window);
    return true;
}

static void sb_close(void)
{
    da_dispose_window(sb.window);
    memset(&sb, 0, sizeof sb);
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
