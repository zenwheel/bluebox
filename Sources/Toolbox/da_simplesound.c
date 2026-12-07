/*
 * SimpleSound: the alert sound chosen from a list.  The window, "Alert
 * Sounds", lists the simple beep, the System file's sounds and those the
 * user has added; choosing one plays it and makes it the sound SysBeep
 * plays (sound.c).  Add... records a new one through the Sound Input
 * Manager's own dialog (SndRecord) and asks its name; it is enabled only
 * when there is a microphone to record from, which is known without
 * opening it.  Remove takes away a sound the user added.  The added sounds
 * go into the System file as named 'snd ' resources (IDs from 8192), as
 * they did: kept in the System Folder's "System Additions", which the
 * System file is given each time the machine boots (deskacc.c), and read
 * from there until then.  The choice is kept in Preferences:"Alert
 * Sounds" ('STR ' 128 the name of the one chosen, empty for the simple
 * beep); sounds an earlier Blue Box kept there are moved to the System
 * file.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "deskacc_internal.h"
#include "m68k.h"
#include "trap.h"

static const char *const icon[32] = {
    "                                ",
    "                                ",
    "                                ",
    "               ##               ",
    "              # #       #       ",
    "             #  #        #      ",
    "            #   #    #    #     ",
    "    ########    #     #    #    ",
    "    #      #    #  #   #   #    ",
    "    #      #    #   #  #    #   ",
    "    #      #    #   #   #   #   ",
    "    #      #    #   #   #   #   ",
    "    #      #    #   #   #   #   ",
    "    #      #    #   #  #    #   ",
    "    #      #    #  #   #   #    ",
    "    ########    #     #    #    ",
    "            #   #    #    #     ",
    "             #  #        #      ",
    "              # #       #       ",
    "               ##               ",
    "                                ",
    "                                ",
    "                                ",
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

#define SND 0x736E6420u
#define STR 0x53545220u
/* Mac OS 8.1's SimpleSound's window, as measured. */
enum { WIN_W = 244, WIN_H = 159, MAX_SOUNDS = 48, USER_BASE = 8192 };
static const qrect list_view = { 14, 14, 112, 215 };
static const qrect add_rect = { 125, 22, 145, 102 }, remove_rect = { 125, 142, 145, 222 };

enum { KIND_SIMPLE, KIND_SYSTEM, KIND_USER };
typedef struct {
    char name[64]; /* MacRoman */
    int kind;
    int16_t id;
} ss_sound;

/* The System's alert sound chosen, by its 'snd ' ID (0: the simple beep or
 * one of the user's), as parameter RAM's $7C keeps it for System 6's and
 * 7's Sound control panel. */
static int16_t alert_system_id;

static struct {
    gaddr window, list, add, remove;
    ss_sound sounds[MAX_SOUNDS];
    int count, chosen;
    bool active;
} ss;

static void prefs_path(char *out, size_t size) { da_system_path("Preferences", "Alert Sounds", out, size); }

/* The chosen name, and the preferences' fork (malloc'd; NULL if none). */
static uint8_t *read_prefs(size_t *len, char *chosen, size_t size)
{
    char path[1024];
    prefs_path(path, sizeof path);
    uint8_t *fork;
    if (chosen)
        chosen[0] = 0;
    if (!da_read_fork(path, true, &fork, len) || !fork)
        return NULL;
    rsrc_index idx;
    char err[128];
    if (chosen && rsrc_parse(fork, *len, &idx, err, sizeof err)) {
        for (size_t i = 0; i < idx.count; i++)
            if (idx.entries[i].type == STR && idx.entries[i].id == 128 && idx.entries[i].data_len) {
                const uint8_t *d = rsrc_data(fork, &idx, &idx.entries[i]);
                size_t n = d[0] < size - 1 ? d[0] : size - 1;
                memcpy(chosen, d + 1, n);
                chosen[n] = 0;
            }
        rsrc_index_free(&idx);
    }
    return fork;
}

/* The System file's additions' fork (malloc'd; NULL if none). */
static uint8_t *read_additions(size_t *len)
{
    char path[1024];
    da_additions_path(path, sizeof path);
    uint8_t *fork = NULL;
    if (!da_read_fork(path, true, &fork, len))
        return NULL;
    return fork;
}

/* A resource file rewritten: its resources kept, less those of type
 * drop_type (all, or the one drop_id when it is not -32768), and those
 * given added. */
static bool rewrite(const char *path, uint32_t ftype, uint32_t creator, uint32_t drop_type, int16_t drop_id,
                    const rsrc_spec *add, size_t nadd)
{
    size_t len = 0;
    uint8_t *fork = NULL;
    if (!da_read_fork(path, true, &fork, &len))
        fork = NULL;
    rsrc_index idx = { 0 };
    char err[128];
    if (fork && !rsrc_parse(fork, len, &idx, err, sizeof err)) {
        bb_free(fork);
        fork = NULL;
    }
    rsrc_spec *specs = bb_malloc((idx.count + nadd + 1) * sizeof *specs, BB_BYTES);
    if (!specs) {
        rsrc_index_free(&idx);
        bb_free(fork);
        return false;
    }
    size_t n = 0;
    for (size_t i = 0; i < idx.count; i++) {
        rsrc_entry *e = &idx.entries[i];
        if (e->type == drop_type && (drop_id == -32768 || e->id == drop_id))
            continue;
        bool replaced = false;
        for (size_t k = 0; k < nadd && !replaced; k++)
            replaced = add[k].type == e->type && add[k].id == e->id;
        if (!replaced)
            specs[n++] = (rsrc_spec){ e->type, e->id, e->name, e->attrs, rsrc_data(fork, &idx, e), e->data_len, 0 };
    }
    for (size_t k = 0; k < nadd; k++)
        specs[n++] = add[k];
    uint8_t *out;
    size_t olen;
    bool ok = rsrc_build(specs, n, &out, &olen);
    if (ok) {
        ok = da_write_file(path, NULL, 0, out, olen, ftype, creator);
        bb_free(out);
    }
    bb_free(specs);
    rsrc_index_free(&idx);
    bb_free(fork);
    return ok;
}

/* The choice kept in the preferences ('STR ' 128). */
static bool write_choice(const char *chosen)
{
    uint8_t str[256];
    size_t sl = strlen(chosen);
    if (sl > 255)
        sl = 255;
    str[0] = (uint8_t)sl;
    memcpy(str + 1, chosen, sl);
    rsrc_spec spec = { STR, 128, NULL, 0, str, (uint32_t)sl + 1, 0 };
    char path[1024];
    prefs_path(path, sizeof path);
    return rewrite(path, fourcc("pref"), fourcc("bbSS"), 0, 0, &spec, 1);
}

/* A recording added to the System file (one taken away when drop is not
 * -32768): its System Additions, put into it at each boot. */
static bool write_sounds(int16_t drop, const char *add_name, const uint8_t *add, uint32_t add_len)
{
    char path[1024];
    da_additions_path(path, sizeof path);
    int16_t next = USER_BASE;
    size_t len = 0;
    uint8_t *fork = NULL;
    rsrc_index idx;
    char err[128];
    if (da_read_fork(path, true, &fork, &len) && fork && rsrc_parse(fork, len, &idx, err, sizeof err)) {
        for (size_t i = 0; i < idx.count; i++)
            if (idx.entries[i].type == SND && idx.entries[i].id >= next)
                next = (int16_t)(idx.entries[i].id + 1);
        rsrc_index_free(&idx);
    }
    bb_free(fork);
    rsrc_spec spec = { SND, next, add_name, 0x20 /* resPurgeable */, add, add_len, 0 };
    return rewrite(path, fourcc("rsrc"), fourcc("BBox"), SND, add ? (int16_t)-32767 : drop, add ? &spec : NULL,
                   add ? 1 : 0);
}

/* Sounds an earlier Blue Box kept in the preferences, moved into the
 * System file's additions. */
static void move_old_sounds(void)
{
    size_t len = 0;
    uint8_t *fork = read_prefs(&len, NULL, 0);
    rsrc_index idx;
    char err[128];
    if (!fork || !rsrc_parse(fork, len, &idx, err, sizeof err)) {
        bb_free(fork);
        return;
    }
    bool any = false;
    for (size_t i = 0; i < idx.count; i++)
        if (idx.entries[i].type == SND) {
            write_sounds(-32768, idx.entries[i].name, rsrc_data(fork, &idx, &idx.entries[i]), idx.entries[i].data_len);
            any = true;
        }
    rsrc_index_free(&idx);
    bb_free(fork);
    if (any) {
        char path[1024];
        prefs_path(path, sizeof path);
        rewrite(path, fourcc("pref"), fourcc("bbSS"), SND, -32768, NULL, 0);
    }
}

/* A sound's 'snd ' as a handle (in the system heap when sys). */
static gaddr sound_handle(const ss_sound *s, bool sys)
{
    if (s->kind == KIND_SYSTEM) {
        int16_t cur = tb_CurResFile();
        tb_UseResFile((int16_t)rd16(LM_SysMap));
        gaddr h = tb_Get1Resource((int32_t)SND, s->id);
        tb_UseResFile(cur);
        if (!h || !rd32(h))
            return 0;
        int32_t n = tb_GetHandleSize(h);
        gaddr copy = tb_NewHandle(n, sys, false);
        if (copy && rd32(copy))
            gmemcpy(rd32(copy), rd32(h), (uint32_t)n);
        return copy;
    }
    if (s->kind != KIND_USER)
        return 0;
    size_t len;
    uint8_t *fork = read_additions(&len);
    gaddr copy = 0;
    rsrc_index idx;
    char err[128];
    if (fork && rsrc_parse(fork, len, &idx, err, sizeof err)) {
        for (size_t i = 0; i < idx.count && !copy; i++)
            if (idx.entries[i].type == SND && idx.entries[i].id == s->id) {
                copy = tb_NewHandle((int32_t)idx.entries[i].data_len, sys, false);
                if (copy && rd32(copy))
                    gput(rd32(copy), rsrc_data(fork, &idx, &idx.entries[i]), idx.entries[i].data_len);
            }
        rsrc_index_free(&idx);
    }
    bb_free(fork);
    return copy;
}

/* The sounds there are: the simple beep, the System file's, the user's. */
static void find_sounds(void)
{
    move_old_sounds();
    ss.count = 0;
    ss_sound *s = &ss.sounds[ss.count++];
    snprintf(s->name, sizeof s->name, "Simple Beep");
    s->kind = KIND_SIMPLE;
    int16_t cur = tb_CurResFile();
    tb_UseResFile((int16_t)rd16(LM_SysMap));
    int n = tb_Count1Resources((int32_t)SND);
    uint8_t saved = rd8(LM_ResLoad);
    wr8(LM_ResLoad, 0);
    gaddr id = da_long(), type = da_long(), name = da_pstr("");
    for (int i = 1; i <= n && ss.count < MAX_SOUNDS; i++) {
        gaddr h = tb_Get1IndResource((int32_t)SND, (int16_t)i);
        if (!h)
            continue;
        tb_GetResInfo(h, id, type, name);
        int nl = rd8(name);
        if (!nl || (int16_t)rd16(id) >= USER_BASE) /* the user's: listed from the additions below */
            continue;
        s = &ss.sounds[ss.count++];
        gget(s->name, name + 1, (uint32_t)nl);
        s->name[nl] = 0;
        s->kind = KIND_SYSTEM;
        s->id = (int16_t)rd16(id);
    }
    wr8(LM_ResLoad, saved);
    tb_UseResFile(cur);
    size_t len;
    char chosen[256];
    bb_free(read_prefs(&len, chosen, sizeof chosen));
    uint8_t *fork = read_additions(&len);
    rsrc_index idx;
    char err[128];
    if (fork && rsrc_parse(fork, len, &idx, err, sizeof err)) {
        for (size_t i = 0; i < idx.count && ss.count < MAX_SOUNDS; i++)
            if (idx.entries[i].type == SND) {
                s = &ss.sounds[ss.count++];
                snprintf(s->name, sizeof s->name, "%s", idx.entries[i].name[0] ? idx.entries[i].name : "Untitled");
                s->kind = KIND_USER;
                s->id = idx.entries[i].id;
            }
        rsrc_index_free(&idx);
    }
    bb_free(fork);
    /* sorted by name after the simple beep, as the list showed them */
    for (int a = 2; a < ss.count; a++)
        for (int b = a; b > 1 && strcasecmp(ss.sounds[b].name, ss.sounds[b - 1].name) < 0; b--) {
            ss_sound t = ss.sounds[b];
            ss.sounds[b] = ss.sounds[b - 1];
            ss.sounds[b - 1] = t;
        }
    ss.chosen = 0;
    for (int i = 1; i < ss.count; i++)
        if (!strcmp(ss.sounds[i].name, chosen))
            ss.chosen = i;
}

void simplesound_load_alert(void)
{
    size_t len;
    char chosen[256];
    uint8_t *fork = read_prefs(&len, chosen, sizeof chosen);
    bb_free(fork);
    if (!chosen[0])
        return;
    /* the System's by that name first, then the user's */
    ss_sound s = { .kind = KIND_SYSTEM };
    int16_t cur = tb_CurResFile();
    tb_UseResFile((int16_t)rd16(LM_SysMap));
    gaddr h = tb_Get1NamedResource((int32_t)SND, da_pstr(chosen));
    if (h) {
        gaddr id = da_long(), type = da_long(), name = da_pstr("");
        tb_GetResInfo(h, id, type, name);
        s.id = (int16_t)rd16(id);
    }
    tb_UseResFile(cur);
    if (!h) {
        fork = read_additions(&len);
        rsrc_index idx;
        char err[128];
        s.kind = -1;
        if (fork && rsrc_parse(fork, len, &idx, err, sizeof err)) {
            for (size_t i = 0; i < idx.count; i++)
                if (idx.entries[i].type == SND && !strcmp(idx.entries[i].name, chosen)) {
                    s.kind = KIND_USER;
                    s.id = idx.entries[i].id;
                }
            rsrc_index_free(&idx);
        }
        bb_free(fork);
    }
    gaddr snd = s.kind >= 0 ? sound_handle(&s, true) : 0;
    if (snd)
        sound_set_alert(snd);
    alert_system_id = snd && s.kind == KIND_SYSTEM ? s.id : 0;
}

/* Parameter RAM's alert sound ($7C, a word): the System's 'snd ' chosen,
 * read as the Sound control panel read it to show the choice. */
int16_t simplesound_alert_id(void)
{
    sound_alert_known();
    return alert_system_id;
}

/* ... and written as it wrote it: that sound becomes the alert sound, as
 * SimpleSound would have chosen it (kept in its preferences); an ID the
 * System hasn't is the simple beep. */
void simplesound_choose_id(int16_t id)
{
    ss_sound s = { .kind = KIND_SYSTEM, .id = id };
    int16_t cur = tb_CurResFile();
    tb_UseResFile((int16_t)rd16(LM_SysMap));
    gaddr h = id ? tb_Get1Resource((int32_t)SND, id) : 0;
    if (h) {
        gaddr rid = da_long(), type = da_long(), name = da_pstr("");
        tb_GetResInfo(h, rid, type, name);
        int n = rd8(name);
        for (int i = 0; i < n && i < 63; i++)
            s.name[i] = (char)rd8(name + 1 + (gaddr)i);
        s.name[n < 63 ? n : 63] = 0;
    }
    tb_UseResFile(cur);
    gaddr snd = h ? sound_handle(&s, true) : 0;
    sound_set_alert(snd);
    alert_system_id = snd ? id : 0;
    write_choice(snd ? s.name : "");
}

/* ---- The window ---- */

static void fill_list(void)
{
    gaddr list = ss.list;
    if (!list)
        return;
    int rows = (int16_t)rd16(rd32(list) + ListRec_dataBounds_off + 4);
    if (rows)
        tb_LDelRow(0, 0, list);
    tb_LAddRow((int16_t)ss.count, 0, list);
    for (int i = 0; i < ss.count; i++) {
        gaddr p = da_pstr(ss.sounds[i].name);
        tb_LSetCell(p + 1, (int16_t)strlen(ss.sounds[i].name), (uint32_t)i << 16, list);
    }
    tb_LSetSelect(1, (uint32_t)ss.chosen << 16, list);
    tb_LAutoScroll(list);
}

static void update_buttons(void)
{
    tb_HiliteControl(ss.add, (int16_t)(ss.active && sound_input_available() ? 0 : 255));
    tb_HiliteControl(ss.remove, (int16_t)(ss.active && ss.sounds[ss.chosen].kind == KIND_USER ? 0 : 255));
}

static void choose(int i, bool play)
{
    if (i < 0 || i >= ss.count)
        return;
    ss.chosen = i;
    const ss_sound *s = &ss.sounds[i];
    gaddr snd = sound_handle(s, true);
    sound_set_alert(snd);
    alert_system_id = snd && s->kind == KIND_SYSTEM ? s->id : 0;
    write_choice(s->kind == KIND_SIMPLE ? "" : s->name);
    if (play)
        tb_SysBeep(1);
    update_buttons();
}

/* ---- Naming a new sound ---- */

static int16_t ditl_item(gaddr p, qrect r, uint8_t type, const char *text)
{
    size_t n = strlen(text);
    wr32(p, 0);
    qrect_put(p + 4, r);
    wr8(p + 12, type);
    wr8(p + 13, (uint8_t)n);
    gput(p + 14, text, (uint32_t)n);
    return (int16_t)(14 + (((uint32_t)n + 1) & ~1u));
}

static bool ask_name(char *out, size_t size)
{
    gaddr ditl = tb_NewHandle(2 + 4 * (14 + 40), false, true);
    if (!ditl)
        return false;
    gaddr p = rd32(ditl) + 2;
    p += (gaddr)ditl_item(p, (qrect){ 74, 200, 94, 270 }, 4, "OK");
    p += (gaddr)ditl_item(p, (qrect){ 74, 116, 94, 186 }, 4, "Cancel");
    p += (gaddr)ditl_item(p, (qrect){ 12, 14, 30, 270 }, 8 | 0x80, "Please name this sound:");
    ditl_item(p, (qrect){ 40, 17, 56, 267 }, 16, "untitled sound");
    wr16(rd32(ditl), 3);
    int top = 80, left = (g_screen_width - 284) / 2;
    gaddr d = tb_NewDialog(0, da_rect((qrect){ (int16_t)top, (int16_t)left, (int16_t)(top + 106), (int16_t)(left + 284) }),
                           da_pstr(""), 1, 1 /* dBoxProc */, 0xFFFFFFFFu, 0, 0, ditl);
    if (!d)
        return false;
    tb_SetDialogDefaultItem(d, 1);
    tb_SetDialogCancelItem(d, 2);
    tb_SelectDialogItemText(d, 4, 0, 32767);
    gaddr hit = da_long();
    int16_t n;
    do {
        tb_ModalDialog(0, hit);
        n = (int16_t)rd16(hit);
    } while (n != 1 && n != 2 && !g_cpu->halted);
    if (n == 1) {
        gaddr t = da_block(16), h = t + 2, r = t + 8;
        tb_GetDialogItem(d, 4, t, h, r);
        gaddr s = da_pstr("");
        tb_GetDialogItemText(rd32(h), s);
        size_t len = rd8(s);
        if (len >= size)
            len = size - 1;
        gget(out, s + 1, (uint32_t)len);
        out[len] = 0;
    }
    tb_DisposeDialog(d);
    return n == 1 && out[0];
}

static void add_sound(void)
{
    if (!sound_input_available())
        return;
    gaddr hp = da_long();
    wr32(hp, 0);
    int16_t err = tb_SndRecord(0, make_pt(60, 60), (int32_t)fourcc("good"), hp);
    gaddr h = rd32(hp);
    if (err || !h) {
        if (h)
            tb_DisposeHandle(h);
        return;
    }
    char name[64];
    if (ask_name(name, sizeof name)) {
        int32_t n = tb_GetHandleSize(h);
        uint8_t *data = bb_malloc((size_t)n, BB_BYTES);
        if (data) {
            gget(data, rd32(h), (uint32_t)n);
            write_sounds(-32768, name, data, (uint32_t)n);
            write_choice(name);
            bb_free(data);
        }
    }
    tb_DisposeHandle(h);
    tb_SetPort(ss.window);
    find_sounds();
    fill_list();
    choose(ss.chosen, false);
}

static void remove_sound(void)
{
    const ss_sound *s = &ss.sounds[ss.chosen];
    if (s->kind != KIND_USER)
        return;
    write_sounds(s->id, NULL, NULL, 0);
    write_choice("");
    sound_set_alert(0);
    alert_system_id = 0;
    find_sounds();
    fill_list();
    update_buttons();
}

static void draw(void)
{
    qrect frame = { (int16_t)(list_view.top - 1), (int16_t)(list_view.left - 1), (int16_t)(list_view.bottom + 1),
                    (int16_t)(list_view.right + 16) };
    tb_FrameRect(da_rect(frame));
    tb_LUpdate(rd32(ss.window + GrafPort_visRgn_off), ss.list);
    tb_DrawControls(ss.window);
}

static void click(gaddr evt)
{
    uint32_t where = da_local_where(evt);
    int16_t mods = (int16_t)rd16(evt + EventRecord_modifiers_off);
    gaddr chp = da_long();
    int16_t part = tb_FindControl(where, ss.window, chp);
    gaddr ctl = rd32(chp);
    if (part && (ctl == ss.add || ctl == ss.remove)) {
        if (tb_TrackControl(ctl, where, 0)) {
            if (ctl == ss.add)
                add_sound();
            else
                remove_sound();
        }
        return;
    }
    int h = pt_h(where), v = pt_v(where);
    if (v >= list_view.top && v < list_view.bottom && h >= list_view.left && h < list_view.right + 16) {
        tb_LClick(where, mods, ss.list);
        gaddr cell = da_long();
        if (tb_LGetSelect(1, cell, ss.list)) {
            int row = (int16_t)rd16(cell);
            choose(row, true);
        } else {
            tb_LSetSelect(1, (uint32_t)ss.chosen << 16, ss.list);
        }
    }
}

static void ss_event(gaddr evt)
{
    switch ((int16_t)rd16(evt + EventRecord_what_off)) {
    case da_mouseDown: click(evt); break;
    case da_keyDown:
    case da_autoKey: {
        uint8_t ch = (uint8_t)rd32(evt + EventRecord_message_off);
        int to = ch == 0x1E ? ss.chosen - 1 : ch == 0x1F ? ss.chosen + 1 : -1;
        if (to >= 0 && to < ss.count) {
            tb_LSetSelect(0, (uint32_t)ss.chosen << 16, ss.list);
            tb_LSetSelect(1, (uint32_t)to << 16, ss.list);
            tb_LAutoScroll(ss.list);
            choose(to, true);
        }
        break;
    }
    case da_updateEvt:
        tb_BeginUpdate(ss.window);
        draw();
        tb_EndUpdate(ss.window);
        break;
    case da_activateEvt:
        ss.active = rd16(evt + EventRecord_modifiers_off) & da_activeFlag;
        tb_LActivate((int8_t)ss.active, ss.list);
        update_buttons();
        break;
    default: break;
    }
}

static void ss_edit(int cmd)
{
    if (cmd == da_accClear)
        remove_sound();
}

static bool ss_open(void)
{
    memset(&ss, 0, sizeof ss);
    qrect b = { 54, 15, 54 + WIN_H, 15 + WIN_W };
    ss.window = da_new_window(b, "Alert Sounds", 4 /* noGrowDocProc */, true, true);
    if (!ss.window)
        return false;
    tb_SetPort(ss.window);
    da_font(0, 0, 0);
    ss.list = tb_LNew(da_rect(list_view), da_rect((qrect){ 0, 0, 0, 1 }), 0, 0, ss.window, 1, 0, 0, 1);
    ss.add = tb_NewControl(ss.window, da_rect(add_rect), da_pstr("Add\xC9"), 1, 0, 0, 1, 0, 0);
    ss.remove = tb_NewControl(ss.window, da_rect(remove_rect), da_pstr("Remove"), 1, 0, 0, 1, 0, 0);
    find_sounds();
    fill_list();
    update_buttons();
    tb_ShowWindow(ss.window);
    tb_SelectWindow(ss.window);
    return true;
}

static void ss_close(void)
{
    if (ss.list)
        tb_LDispose(ss.list);
    da_dispose_window(ss.window);
    memset(&ss, 0, sizeof ss);
}

const da_class da_simplesound = {
    .name = "SimpleSound",
    .creator = 0x62625353u, /* 'bbSS' */
    .emask = (1 << da_mouseDown) | (1 << da_keyDown) | (1 << da_autoKey) | (1 << da_updateEvt) | (1 << da_activateEvt),
    .delay = -1,
    .icon = icon,
    .open = ss_open,
    .close = ss_close,
    .event = ss_event,
    .edit = ss_edit,
};
