/*
 * LaserWriter 8's Setup, as Mac OS 8.6 had it in the Chooser: each
 * LaserWriter is set up with a PostScript Printer Description, found by
 * asking the printer (Auto Setup: its PostScript reports its *Product,
 * matched against the PPDs in the Printer Descriptions folder, and the
 * installable options' *? queries say what is installed) or chosen by
 * hand (Select PPD…, or Generic); Configure sets the installable options,
 * Printer Info shows what the printer says about itself.  The Chooser's
 * button is Create while a printer has no setup and Setup… once it has,
 * and Background Printing is On or Off below it.
 *
 * The choices are kept, as LaserWriter 8 kept them, in "LaserWriter 8
 * Prefs" in the Preferences folder: a 'PPD ' resource for each printer,
 * named by its NBP name (MacRoman, "name:LaserWriter@zone"), holding the
 * PPD file's name in the Printer Descriptions folder as a Pascal string
 * (empty for Generic) and then its installed options as "key=option"
 * lines; and Background Printing in 'bgnd' 0 (one byte, 1 on).
 *
 * The PPD then gives the Page Setup and Print dialogs their paper sizes,
 * resolutions and options (lwprint.c), and each job its PostScript.
 *
 * The small dialog kit at the top builds the dialogs from items in code,
 * with pop-up menus (procID 1008 controls the kit tracks itself).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "chooser.h"
#include "filemgr_internal.h"
#include "lw.h"
#include "ppd.h"
#include "tb_internal.h"
#include "trap.h"

enum { mouseDown = 1, keyDown = 3, autoKey = 5, updateEvt = 6 };

/* ---------------------------------------------------------------------- */
/* The dialog kit */

enum { KIT_POPUPS = 16, POPUP_MENU_BASE = -7900 };

static struct {
    gaddr scratch;
    int next;
    int depth;
    gaddr filter_stub, user_stub;
} kit;

static struct {
    gaddr d, ctl, menu;
    int16_t id;
} pops[KIT_POPUPS];

/* The icon a dialog's user item shows: an icon suite, or our ICN#. */
static gaddr kit_icon_suite;
static int16_t kit_icon_id;
static int kit_default, kit_cancel;

gaddr kit_pstr(const char *mac)
{
    gaddr p = kit.scratch + (gaddr)(kit.next++ % 8) * 256;
    size_t n = strlen(mac);
    if (n > 255)
        n = 255;
    wr8(p, (uint8_t)n);
    gput(p + 1, mac, (uint32_t)n);
    return p;
}

void kit_set_icon(int16_t id) { kit_icon_id = id; }

gaddr kit_rect(qrect r)
{
    static int next;
    gaddr p = kit.scratch + 8 * 256 + (gaddr)(next++ % 8) * 8;
    qrect_put(p, r);
    return p;
}

static gaddr kit_long(int i) { return kit.scratch + 8 * 256 + 64 + (gaddr)i * 4; }

static int popup_of(gaddr d, gaddr ctl)
{
    for (int i = 0; i < KIT_POPUPS; i++)
        if (pops[i].d == d && pops[i].ctl == ctl)
            return i;
    return -1;
}

/* pascal Boolean filter(DialogPtr, EventRecord *, short *): our pop-ups
 * tracked (their hit is 1000 and their number), Return and Enter the
 * default button, Escape and Command-period Cancel. */
static void kit_filter(cpu68k *c, uint16_t tw)
{
    (void)tw;
    uint32_t ret = cpu_pop32(c);
    gaddr itemp = cpu_pop32(c), evt = cpu_pop32(c), d = cpu_pop32(c);
    bool took = false;
    int what = (int16_t)rd16(evt);
    if (what == mouseDown) {
        gaddr pt = kit_long(0);
        wr32(pt, rd32(evt + EventRecord_where_off));
        gaddr saved = qd_port();
        tb_SetPort(d);
        tb_GlobalToLocal(pt);
        gaddr chp = kit_long(1);
        wr32(chp, 0);
        if (tb_FindControl(rd32(pt), d, chp)) {
            int k = popup_of(d, rd32(chp));
            if (k >= 0) {
                tb_TrackControl(rd32(chp), rd32(pt), 0xFFFFFFFFu);
                wr16(itemp, (uint16_t)(1000 + k));
                took = true;
            }
        }
        tb_SetPort(saved);
    } else if (what == keyDown || what == autoKey) {
        uint8_t ch = (uint8_t)rd32(evt + EventRecord_message_off);
        bool cmd = rd16(evt + EventRecord_modifiers_off) & 0x0100;
        if ((ch == 13 || ch == 3) && kit_default) {
            wr16(itemp, (uint16_t)kit_default);
            took = true;
        } else if ((ch == 27 || (cmd && ch == '.')) && kit_cancel) {
            wr16(itemp, (uint16_t)kit_cancel);
            took = true;
        }
    }
    wr16(c->a[7], took ? 0x0100 : 0);
    cpu_push32(c, ret);
}

/* pascal void draw(WindowPtr, short item): the icon. */
static void kit_user_draw(cpu68k *c, uint16_t tw)
{
    (void)tw;
    uint32_t ret = cpu_pop32(c);
    int16_t item = (int16_t)cpu_pop16(c);
    gaddr d = cpu_pop32(c);
    gaddr t = kit_long(2), h = kit_long(3), r = kit_rect((qrect){ 0, 0, 0, 0 });
    tb_GetDialogItem(d, item, t, h, r);
    if (kit_icon_suite)
        tb_PlotIconSuite(r, 0, 0, kit_icon_suite);
    else if (kit_icon_id)
        tb_PlotIconID(r, 0, 0, kit_icon_id);
    cpu_push32(c, ret);
}

static gaddr make_ditl(const kit_item *items, int n)
{
    uint32_t size = 2;
    for (int i = 0; i < n; i++)
        size += 14 + (uint32_t)((strlen(items[i].text) + 1) & ~1u);
    gaddr h = tb_NewHandle((int32_t)size, false, true);
    if (!h)
        return 0;
    gaddr p = rd32(h);
    wr16(p, (uint16_t)(n - 1));
    p += 2;
    for (int i = 0; i < n; i++) {
        size_t len = strlen(items[i].text);
        wr32(p, 0);
        qrect_put(p + 4, (qrect){ items[i].top, items[i].left, items[i].bottom, items[i].right });
        wr8(p + 12, items[i].type);
        wr8(p + 13, (uint8_t)len);
        gput(p + 14, items[i].text, (uint32_t)len);
        p += 14 + (uint32_t)((len + 1) & ~1u);
    }
    return h;
}

gaddr kit_dialog(const kit_item *items, int n, int width, int height)
{
    if (!kit.depth++) {
        kit.scratch = tb_NewPtr(8 * 256 + 256, false, true);
        if (!kit.scratch) {
            kit.depth--;
            return 0;
        }
    }
    if (!kit.filter_stub)
        kit.filter_stub = native_register(kit_filter, "LaserWriter dialog filter", 0);
    if (!kit.user_stub)
        kit.user_stub = native_register(kit_user_draw, "LaserWriter dialog icon", 0);
    gaddr ditl = make_ditl(items, n);
    int top = (g_screen_height - height) / 3, left = (g_screen_width - width) / 2;
    if (top < 40)
        top = 40;
    qrect r = { (int16_t)top, (int16_t)left, (int16_t)(top + height), (int16_t)(left + width) };
    gaddr d = ditl ? tb_NewDialog(0, kit_rect(r), kit_pstr(""), 1, 1 /* dBoxProc */, 0xFFFFFFFFu, 0, 0, ditl) : 0;
    if (!d) {
        if (!--kit.depth) {
            tb_DisposePtr(kit.scratch);
            kit.scratch = 0;
        }
        return 0;
    }
    tb_SetPort(d);
    /* user items with nothing on them are the icon */
    for (int i = 0; i < n; i++)
        if ((items[i].type & 0x7F) == 0 && items[i].bottom - items[i].top == 32)
            tb_SetDialogItem(d, (int16_t)(i + 1), (int16_t)items[i].type, kit.user_stub,
                             kit_rect((qrect){ items[i].top, items[i].left, items[i].bottom, items[i].right }));
    return d;
}

int kit_popup(gaddr d, qrect r, const char *title, const char *const *choices, int n, int selected)
{
    int k = -1;
    for (int i = 0; i < KIT_POPUPS && k < 0; i++)
        if (!pops[i].d)
            k = i;
    if (k < 0)
        return -1;
    int16_t id = (int16_t)(POPUP_MENU_BASE - k);
    gaddr m = tb_NewMenu(id, kit_pstr(""));
    if (!m)
        return -1;
    for (int i = 0; i < n; i++) {
        tb_AppendMenu(m, kit_pstr("x"));
        tb_SetMenuItemText(m, (int16_t)(i + 1), kit_pstr(choices[i][0] ? choices[i] : " "));
    }
    tb_InsertMenu(m, -1);
    gaddr saved = qd_port();
    tb_SetPort(d);
    gaddr ctl = tb_NewControl(d, kit_rect(r), kit_pstr(title), 1, 0, id, (int16_t)(title[0] ? -1 : 0),
                              1008 + 1 /* popupFixedWidth */, 0);
    tb_SetPort(saved);
    if (!ctl) {
        tb_DeleteMenu(id);
        tb_DisposeMenu(m);
        return -1;
    }
    tb_SetControlValue(ctl, (int16_t)(selected >= 0 && selected < n ? selected + 1 : 1));
    pops[k].d = d;
    pops[k].ctl = ctl;
    pops[k].menu = m;
    pops[k].id = id;
    return k;
}

int kit_popup_value(int k) { return k >= 0 && k < KIT_POPUPS && pops[k].ctl ? tb_GetControlValue(pops[k].ctl) - 1 : -1; }

void kit_popup_set(int k, int v)
{
    if (k >= 0 && k < KIT_POPUPS && pops[k].ctl)
        tb_SetControlValue(pops[k].ctl, (int16_t)(v + 1));
}

void kit_popup_enable(int k, int item, bool on)
{
    if (k < 0 || k >= KIT_POPUPS || !pops[k].menu)
        return;
    if (on)
        tb_EnableItem(pops[k].menu, (int16_t)(item + 1));
    else
        tb_DisableItem(pops[k].menu, (int16_t)(item + 1));
}

void kit_popup_dim(int k, bool dim)
{
    if (k >= 0 && k < KIT_POPUPS && pops[k].ctl)
        tb_HiliteControl(pops[k].ctl, dim ? 255 : 0);
}

static gaddr item_handle(gaddr d, int item)
{
    gaddr t = kit_long(4), h = kit_long(5), r = kit_rect((qrect){ 0, 0, 0, 0 });
    tb_GetDialogItem(d, (int16_t)item, t, h, r);
    return rd32(h);
}

void kit_set_text(gaddr d, int item, const char *mac) { tb_SetDialogItemText(item_handle(d, item), kit_pstr(mac)); }

void kit_get_text(gaddr d, int item, char *out, size_t size)
{
    gaddr s = kit_pstr("");
    tb_GetDialogItemText(item_handle(d, item), s);
    int n = rd8(s);
    if ((size_t)n >= size)
        n = (int)size - 1;
    gget(out, s + 1, (uint32_t)n);
    out[n] = 0;
}

int kit_value(gaddr d, int item)
{
    gaddr c = item_handle(d, item);
    return c ? tb_GetControlValue(c) : 0;
}

void kit_set_value(gaddr d, int item, int v)
{
    gaddr c = item_handle(d, item);
    if (c)
        tb_SetControlValue(c, (int16_t)v);
}

void kit_enable(gaddr d, int item, bool on)
{
    gaddr c = item_handle(d, item);
    if (c)
        tb_HiliteControl(c, (int16_t)(on ? 0 : 255));
}

/* The default button's outline. */
static void outline(gaddr d, int item)
{
    gaddr t = kit_long(6), h = kit_long(7), rp = kit_rect((qrect){ 0, 0, 0, 0 });
    tb_GetDialogItem(d, (int16_t)item, t, h, rp);
    qrect r = qrect_get(rp);
    r.top -= 4, r.left -= 4, r.bottom += 4, r.right += 4;
    tb_PenSize(3, 3);
    tb_FrameRoundRect(kit_rect(r), 16, 16);
    tb_PenNormal();
}

int kit_run(gaddr d, int default_item, int cancel_item)
{
    kit_default = default_item;
    kit_cancel = cancel_item;
    wr16(d + DialogRecord_aDefItem_off, (uint16_t)default_item);
    tb_SetPort(d);
    tb_DrawDialog(d);
    if (default_item)
        outline(d, default_item);
    gaddr itemp = kit_long(8);
    wr16(itemp, 0);
    tb_ModalDialog(kit.filter_stub, itemp);
    if (g_cpu->halted)
        return cancel_item ? cancel_item : default_item;
    return (int16_t)rd16(itemp);
}

void kit_close(gaddr d, gaddr port)
{
    for (int i = 0; i < KIT_POPUPS; i++)
        if (pops[i].d == d) {
            tb_DeleteMenu(pops[i].id);
            tb_DisposeMenu(pops[i].menu);
            memset(&pops[i], 0, sizeof pops[i]);
        }
    tb_DisposeDialog(d);
    if (port)
        tb_SetPort(port);
    if (kit.depth && !--kit.depth) {
        tb_DisposePtr(kit.scratch);
        kit.scratch = 0;
    }
}

void kit_message(const char *mac)
{
    static const kit_item items[] = {
        { 92, 260, 112, 320, KIT_BUTTON, "OK" },
        { 10, 60, 82, 320, KIT_STATIC, "" },
        { 10, 14, 42, 46, 32 | 128 /* iconItem */, "\x00" "" },
    };
    gaddr port = qd_port();
    gaddr d = kit_dialog(items, 2, 336, 124);
    if (!d)
        return;
    kit_set_text(d, 2, mac);
    while (kit_run(d, 1, 1) != 1 && !g_cpu->halted) {
    }
    kit_close(d, port);
}

void kit_reset(void)
{
    memset(&kit, 0, sizeof kit);
    memset(pops, 0, sizeof pops);
    kit_icon_suite = 0;
    kit_icon_id = 0;
}

/* ---------------------------------------------------------------------- */
/* LaserWriter 8 Prefs */

static const uint32_t TYPE_PPD = 0x50504420; /* 'PPD ' */
static const uint32_t TYPE_BGND = 0x62676E64; /* 'bgnd' */

static int bg_state = -1; /* Background Printing: -1 not read yet */

static const char LW_PREFS[] = "LaserWriter 8 Prefs";

static bool prefs_path(const char *file, char *out, size_t size)
{
    char dir[PATH_MAX];
    if (fm_find_folder(fourcc("pref"), true, dir, sizeof dir) != noErr)
        return false;
    snprintf(out, size, "%s/%s", dir, file);
    return true;
}

/* The prefs file open (made when write is asked and it is missing); its
 * refnum, or -1.  The current resource file is left as it was. */
static int16_t open_prefs(const char *file, bool write)
{
    char path[PATH_MAX];
    if (!prefs_path(file, path, sizeof path))
        return -1;
    struct stat st;
    if (stat(path, &st) != 0) {
        if (!write)
            return -1;
        rm_create_path(path, fourcc("pref"), fourcc(strcmp(file, LW_PREFS) ? "BBox" : "vgrd"));
    }
    int16_t cur = tb_CurResFile();
    int16_t rn = rm_open_path(path, write ? 3 /* fsRdWrPerm */ : 1);
    tb_UseResFile(cur);
    return rn;
}

static void close_prefs(int16_t rn, bool changed)
{
    if (rn < 0)
        return;
    int16_t cur = tb_CurResFile();
    if (changed)
        tb_UpdateResFile(rn);
    tb_CloseResFile(rn);
    if (cur != rn)
        tb_UseResFile(cur);
}

/* Write a resource of a prefs file: by name, or by ID when name is NULL. */
static void prefs_put(const char *file, uint32_t type, int16_t id, const char *name, const void *data, size_t len);
static uint8_t *prefs_get(const char *file, uint32_t type, int16_t id, const char *name, size_t *len);

/* The program's ResError left as it was: these are the system's own
 * doings (the background step, the alarm), between the program's calls. */
void kit_prefs_put(const char *file, uint32_t type, int16_t id, const char *name, const void *data, size_t len)
{
    uint16_t err = rd16(LM_ResErr);
    prefs_put(file, type, id, name, data, len);
    wr16(LM_ResErr, err);
}

uint8_t *kit_prefs_get(const char *file, uint32_t type, int16_t id, const char *name, size_t *len)
{
    uint16_t err = rd16(LM_ResErr);
    uint8_t *out = prefs_get(file, type, id, name, len);
    wr16(LM_ResErr, err);
    return out;
}

static void prefs_put(const char *file, uint32_t type, int16_t id, const char *name, const void *data, size_t len)
{
    int16_t rn = open_prefs(file, true);
    if (rn < 0)
        return;
    int16_t cur = tb_CurResFile();
    tb_UseResFile(rn);
    gaddr pname = tb_NewPtr(256, false, true);
    if (!pname) {
        tb_UseResFile(cur);
        close_prefs(rn, false);
        return;
    }
    if (name) {
        size_t n = strlen(name) > 255 ? 255 : strlen(name);
        wr8(pname, (uint8_t)n);
        gput(pname + 1, name, (uint32_t)n);
    }
    gaddr h = name ? tb_Get1NamedResource((int32_t)type, pname) : tb_Get1Resource((int32_t)type, id);
    if (h) {
        tb_SetHandleSize(h, (int32_t)len);
        if (rd32(h)) {
            gput(rd32(h), data, (uint32_t)len);
            tb_ChangedResource(h);
        }
    } else {
        h = tb_NewHandle((int32_t)len, false, true);
        if (h && rd32(h)) {
            gput(rd32(h), data, (uint32_t)len);
            tb_AddResource(h, (int32_t)type, name ? tb_Unique1ID((int32_t)type) : id, pname);
        }
    }
    tb_DisposePtr(pname);
    tb_UseResFile(cur);
    close_prefs(rn, true);
}

/* A resource's bytes from a prefs file (malloc'd), or NULL. */
static uint8_t *prefs_get(const char *file, uint32_t type, int16_t id, const char *name, size_t *len)
{
    int16_t rn = open_prefs(file, false);
    if (rn < 0)
        return NULL;
    int16_t cur = tb_CurResFile();
    tb_UseResFile(rn);
    uint8_t *out = NULL;
    gaddr pname = 0;
    if (name) {
        pname = tb_NewPtr(256, false, true);
        size_t n = strlen(name) > 255 ? 255 : strlen(name);
        wr8(pname, (uint8_t)n);
        gput(pname + 1, name, (uint32_t)n);
    }
    gaddr h = name ? tb_Get1NamedResource((int32_t)type, pname) : tb_Get1Resource((int32_t)type, id);
    if (h && rd32(h)) {
        *len = (size_t)tb_GetHandleSize(h);
        out = bb_malloc(*len + 1, BB_BYTES);
        if (out) {
            gget(out, rd32(h), (uint32_t)*len);
            out[*len] = 0;
        }
    }
    if (pname)
        tb_DisposePtr(pname);
    tb_UseResFile(cur);
    close_prefs(rn, false);
    return out;
}

static void put_resource(uint32_t type, int16_t id, const char *name, const void *data, size_t len)
{
    kit_prefs_put(LW_PREFS, type, id, name, data, len);
}

static uint8_t *get_resource(uint32_t type, int16_t id, const char *name, size_t *len)
{
    return kit_prefs_get(LW_PREFS, type, id, name, len);
}

bool lw_background(void)
{
    if (bg_state < 0) {
        size_t n = 0;
        uint8_t *b = get_resource(TYPE_BGND, 0, NULL, &n);
        bg_state = b && n >= 1 ? b[0] != 0 : 0;
        bb_free(b);
    }
    return bg_state == 1;
}

void lw_set_background(bool on)
{
    bg_state = on;
    uint8_t b = on ? 1 : 0;
    put_resource(TYPE_BGND, 0, NULL, &b, 1);
    LOGF(LOG_TRAPS, "  Chooser: Background Printing %s\n", on ? "on" : "off");
}

static ppd_file *cache;
static char cache_key[PATH_MAX + 2048];

static void forget_cache(void) { cache_key[0] = 0; }

bool lw_get_config(const char *nbp, lw_config *c)
{
    memset(c, 0, sizeof *c);
    size_t n = 0;
    uint8_t *b = get_resource(TYPE_PPD, 0, nbp, &n);
    if (!b)
        return false;
    if (n >= 1 && (size_t)b[0] + 1 <= n) {
        memcpy(c->ppd, b + 1, b[0]);
        c->ppd[b[0]] = 0;
        size_t rest = n - 1 - b[0];
        if (rest >= sizeof c->installed)
            rest = sizeof c->installed - 1;
        memcpy(c->installed, b + 1 + b[0], rest);
        c->installed[rest] = 0;
    }
    bb_free(b);
    c->set_up = true;
    return true;
}

void lw_put_config(const char *nbp, const lw_config *c)
{
    size_t pl = strlen(c->ppd) > 255 ? 255 : strlen(c->ppd), il = strlen(c->installed);
    uint8_t *b = bb_malloc(1 + pl + il, BB_BYTES);
    if (!b)
        return;
    b[0] = (uint8_t)pl;
    memcpy(b + 1, c->ppd, pl);
    memcpy(b + 1 + pl, c->installed, il);
    put_resource(TYPE_PPD, 0, nbp, b, 1 + pl + il);
    bb_free(b);
    forget_cache();
}

bool lw_ppd_folder(char *out, size_t size)
{
    return fm_find_folder(fourcc("ppdf"), true, out, size) == noErr;
}

/* A config's PPD loaded (the generic one when it names none, or when its
 * file is gone). */
static bool load_config_ppd(const lw_config *c, ppd_file *p, bool *missing)
{
    if (missing)
        *missing = false;
    if (c->ppd[0]) {
        char dir[PATH_MAX], path[PATH_MAX * 2];
        if (lw_ppd_folder(dir, sizeof dir)) {
            snprintf(path, sizeof path, "%s/%s", dir, c->ppd);
            if (ppd_load(path, p))
                return true;
        }
        if (missing)
            *missing = true;
    }
    ppd_generic(p);
    return true;
}

const ppd_file *lw_printer_ppd(const char *nbp, lw_config *c)
{
    lw_config local;
    if (!c)
        c = &local;
    lw_get_config(nbp, c);
    char key[sizeof cache_key];
    snprintf(key, sizeof key, "%s\n%s", nbp, c->ppd);
    if (cache && !strcmp(key, cache_key))
        return cache;
    if (!cache)
        cache = bb_malloc(sizeof *cache, BB_BYTES);
    if (!cache)
        return NULL;
    load_config_ppd(c, cache, NULL);
    snprintf(cache_key, sizeof cache_key, "%s", key);
    return cache;
}

const ppd_file *lw_current_ppd(lw_config *c)
{
    char nbp[200];
    if (!chooser_laserwriter(nbp, sizeof nbp))
        return NULL;
    return lw_printer_ppd(nbp, c);
}

/* The name the Setup dialog shows for a config's PPD. */
static void ppd_shown_name(const lw_config *c, const ppd_file *p, char *out, size_t size)
{
    if (!c->ppd[0] || p->generic) {
        snprintf(out, size, "Generic");
        return;
    }
    uint8_t m[256];
    size_t n = utf8_to_macroman(c->ppd, m, sizeof m - 1);
    m[n] = 0;
    for (size_t i = 0; i < n; i++)
        if (m[i] == ':')
            m[i] = '/';
    snprintf(out, size, "%s", (const char *)m);
}

/* ---------------------------------------------------------------------- */
/* Asking the printer */

/* The query: what the printer is (its product, version and revision,
 * free memory, PostScript level, fonts), and each installable option's
 * *? query from the PPD, as LaserWriter 8's Auto Setup and Printer Info
 * asked. Each answer is a "name=value" line. */
static char *query_job(const ppd_file *p)
{
    size_t cap = 4096, len = 0;
    char *q = bb_malloc(cap, BB_BYTES);
    if (!q)
        return NULL;
#define PUT(s)                                                         \
    do {                                                               \
        size_t n_ = strlen(s);                                         \
        if (len + n_ + 1 > cap) {                                      \
            cap = (len + n_ + 1) * 2;                                  \
            char *g_ = bb_realloc(q, cap, BB_BYTES);                   \
            if (!g_) {                                                 \
                bb_free(q);                                            \
                return NULL;                                           \
            }                                                          \
            q = g_;                                                    \
        }                                                              \
        memcpy(q + len, s, n_);                                        \
        len += n_;                                                     \
        q[len] = 0;                                                    \
    } while (0)
    PUT("%!PS-Adobe-3.0 Query\n%%Title: (Printer Info)\n%%?BeginQuery: BlueBoxPrinterInfo\n"
        "(product=) print statusdict /product known {statusdict /product get} {(Unknown)} ifelse = flush\n"
        "(version=) print version = flush\n"
        "(revision=) print statusdict /revision known {statusdict /revision get} {0} ifelse = flush\n"
        "(freevm=) print vmstatus exch sub = pop flush\n"
        "(level=) print /languagelevel where {pop languagelevel} {1} ifelse = flush\n"
        "(fonts=) print FontDirectory length = flush\n"
        "%%?EndQuery: Unknown\n");
    for (int i = 0; p && i < p->nui; i++) {
        const ppd_ui *u = &p->ui[i];
        if (!u->installable || !u->query)
            continue;
        char key[PPD_NAME + 2];
        snprintf(key, sizeof key, "?%s", u->key);
        char *code = ppd_value(p, key, "");
        if (!code)
            continue;
        char head[160];
        snprintf(head, sizeof head, "%%%%?BeginFeatureQuery: *%s\n(%s=) print flush\n{\n", u->key, u->key);
        PUT(head);
        PUT(code);
        PUT("\n} stopped {(Unknown) = flush} if\n%%?EndFeatureQuery: Unknown\n");
        bb_free(code);
    }
    PUT("%%EOF\n");
#undef PUT
    return q;
}

/* The printer's answer to the query, line by line. */
static void answer_of(const char *reply, const char *name, char *out, size_t size)
{
    out[0] = 0;
    size_t nl = strlen(name);
    for (const char *s = reply; s && *s;) {
        while (*s == '\n' || *s == '\r')
            s++;
        const char *e = s;
        while (*e && *e != '\n' && *e != '\r')
            e++;
        if ((size_t)(e - s) > nl && !memcmp(s, name, nl) && s[nl] == '=') {
            size_t n = (size_t)(e - s) - nl - 1;
            if (n >= size)
                n = size - 1;
            memcpy(out, s + nl + 1, n);
            out[n] = 0;
            while (n && out[n - 1] == ' ')
                out[--n] = 0;
            return;
        }
        s = e;
    }
}

bool lw_query(const char *nbp, const ppd_file *p, lw_info *info, char *err, size_t errlen)
{
    memset(info, 0, sizeof *info);
    char *q = query_job(p);
    if (!q) {
        snprintf(err, errlen, "no memory");
        return false;
    }
    char *reply = bb_malloc(8192, BB_BYTES);
    bool ok = reply && pap_send_reply(nbp, q, strlen(q), reply, 8192, err, errlen);
    bb_free(q);
    if (ok) {
        answer_of(reply, "product", info->product, sizeof info->product);
        answer_of(reply, "version", info->version, sizeof info->version);
        char t[64];
        answer_of(reply, "revision", t, sizeof t);
        info->revision = atoi(t);
        answer_of(reply, "freevm", t, sizeof t);
        info->freevm = atol(t);
        answer_of(reply, "level", t, sizeof t);
        info->level = atoi(t);
        answer_of(reply, "fonts", t, sizeof t);
        info->nfonts = atoi(t);
        /* "(LaserWriter II NT)" or without its parentheses */
        size_t n = strlen(info->product);
        if (n >= 2 && info->product[0] == '(' && info->product[n - 1] == ')') {
            memmove(info->product, info->product + 1, n - 2);
            info->product[n - 2] = 0;
        }
        info->installed[0] = 0;
        for (int i = 0; p && i < p->nui; i++) {
            const ppd_ui *u = &p->ui[i];
            if (!u->installable)
                continue;
            char a[PPD_NAME];
            answer_of(reply, u->key, a, sizeof a);
            if (!a[0] || ppd_find_choice(u, a) < 0)
                continue; /* "Unknown": its default stands */
            size_t k = strlen(info->installed);
            snprintf(info->installed + k, sizeof info->installed - k, "%s=%s\n", u->key, a);
        }
        LOGF(LOG_TRAPS, "  LaserWriter Setup: %s is \"%s\" version %s revision %d\n", nbp, info->product,
             info->version, info->revision);
        if (!info->product[0]) {
            snprintf(err, errlen, "the printer didn't say what it is");
            ok = false;
        }
    }
    bb_free(reply);
    return ok;
}

/* Installed options: the PPD's defaults, with those given over them. */
static void installed_defaults(const ppd_file *p, const char *given, char *out, size_t size)
{
    out[0] = 0;
    for (int i = 0; i < p->nui; i++) {
        const ppd_ui *u = &p->ui[i];
        if (!u->installable)
            continue;
        char have[PPD_NAME] = "";
        size_t kl = strlen(u->key);
        for (const char *s = given; s && *s;) {
            const char *e = strchr(s, '\n');
            size_t n = e ? (size_t)(e - s) : strlen(s);
            if (n > kl && !memcmp(s, u->key, kl) && s[kl] == '=') {
                size_t vn = n - kl - 1 < sizeof have - 1 ? n - kl - 1 : sizeof have - 1;
                memcpy(have, s + kl + 1, vn);
                have[vn] = 0;
            }
            s = e ? e + 1 : s + n;
        }
        const char *v = have[0] && ppd_find_choice(u, have) >= 0 ? have : u->def[0] ? u->def : u->choices[0].name;
        size_t k = strlen(out);
        snprintf(out + k, size - k, "%s=%s\n", u->key, v);
    }
}

bool lw_auto_setup(const char *nbp, lw_config *c, char *err, size_t errlen)
{
    lw_info info;
    if (!lw_query(nbp, NULL, &info, err, errlen))
        return false;
    char dir[PATH_MAX], path[PATH_MAX * 2] = "";
    if (!lw_ppd_folder(dir, sizeof dir) || !ppd_match(dir, info.product, info.version, path, sizeof path)) {
        snprintf(err, errlen, "no PPD in the Printer Descriptions folder is for \xD2%s\xD3", info.product);
        return false;
    }
    ppd_file *p = bb_malloc(sizeof *p, BB_BYTES);
    if (!p || !ppd_load(path, p)) {
        bb_free(p);
        snprintf(err, errlen, "the PPD for \xD2%s\xD3 can't be read", info.product);
        return false;
    }
    /* What is installed, asked with the PPD's own queries. */
    lw_info more;
    char e2[200] = "";
    const char *installed = "";
    if (lw_query(nbp, p, &more, e2, sizeof e2))
        installed = more.installed;
    memset(c, 0, sizeof *c);
    const char *slash = strrchr(path, '/');
    snprintf(c->ppd, sizeof c->ppd, "%s", slash ? slash + 1 : path);
    installed_defaults(p, installed, c->installed, sizeof c->installed);
    c->set_up = true;
    LOGF(LOG_TRAPS, "  LaserWriter Setup: %s set up with \"%s\"\n", nbp, c->ppd);
    bb_free(p);
    return true;
}

/* ---------------------------------------------------------------------- */
/* The Setup dialog and its own */

/* The PPD's icon: its file's custom icon (-16455), or the first in its
 * resource fork; our LaserWriter icon if it has none. */
static int16_t open_icon(const ppd_file *p)
{
    kit_icon_suite = 0;
    kit_icon_id = (int16_t)(-15872 + 1); /* the Chooser's LaserWriter ICN# */
    if (!p || p->generic || !p->path[0])
        return -1;
    int16_t cur = tb_CurResFile();
    int16_t rn = rm_open_path(p->path, 1);
    if (rn < 0) {
        tb_UseResFile(cur);
        return -1;
    }
    tb_UseResFile(rn);
    int16_t id = -16455;
    if (!tb_Get1Resource((int32_t)fourcc("ICN#"), id)) {
        gaddr h = tb_Get1IndResource((int32_t)fourcc("ICN#"), 1);
        id = 0;
        if (h) {
            gaddr idp = kit_long(9), tp = kit_long(10), name = kit_pstr("");
            tb_GetResInfo(h, idp, tp, name);
            id = (int16_t)rd16(idp);
        }
    }
    if (id) {
        gaddr sp = kit_long(11);
        wr32(sp, 0);
        if (tb_GetIconSuite(sp, id, 0xFFFFFFFFu /* svAllAvailableData */) == noErr && !icon_suite_empty(rd32(sp)))
            kit_icon_suite = rd32(sp);
        else if (rd32(sp))
            tb_DisposeIconSuite(rd32(sp), false);
    }
    tb_UseResFile(cur);
    return rn;
}

static void close_icon(int16_t rn)
{
    if (kit_icon_suite)
        tb_DisposeIconSuite(kit_icon_suite, 1);
    kit_icon_suite = 0;
    if (rn >= 0)
        tb_CloseResFile(rn);
}

static void printer_info(const char *nbp, const char *shown)
{
    char head[300];
    snprintf(head, sizeof head, "\xD2%s\xD3", shown);
    kit_item items[] = {
        { 188, 362, 208, 440, KIT_BUTTON, "OK" },
        { 13, 13, 45, 45, KIT_USER, "" },
        { 188, 233, 208, 349, KIT_BUTTON, "Update Info" },
        { 31, 58, 47, 336, KIT_STATIC, head },
        { 13, 58, 29, 389, KIT_STATIC, "Current Printer Description File (PPD) Selected:" },
        { 58, 13, 74, 168, KIT_STATIC, "Printer Information:" },
        { 79, 26, 175, 437, KIT_STATIC, "" },
    };
    gaddr port = qd_port();
    gaddr d = kit_dialog(items, 7, 454, 222);
    if (!d)
        return;
    for (bool ask = true;;) {
        if (ask) {
            lw_info info;
            char err[200] = "", text[600];
            if (lw_query(nbp, NULL, &info, err, sizeof err))
                snprintf(text, sizeof text,
                         "Name: %.60s\rProduct: %s\rPostScript Version: %s (revision %d)\rPostScript Level: %d\r"
                         "Free Memory: %ld K\rFonts in the printer: %d",
                         nbp, info.product, info.version, info.revision, info.level ? info.level : 1,
                         info.freevm / 1024, info.nfonts);
            else
                snprintf(text, sizeof text, "The printer can't be asked: %s.", err);
            kit_set_text(d, 7, text);
            ask = false;
        }
        int hit = kit_run(d, 1, 1);
        if (hit == 1 || g_cpu->halted)
            break;
        if (hit == 3)
            ask = true;
    }
    kit_close(d, port);
}

/* Configure: the installable options, a pop-up each. */
static void configure(const ppd_file *p, lw_config *c, const char *shown)
{
    char head[300];
    snprintf(head, sizeof head, "\xD2%s\xD3", shown);
    int ninst = 0;
    for (int i = 0; i < p->nui; i++)
        ninst += p->ui[i].installable;
    int rows = ninst ? ninst : 1;
    int h = 92 + rows * 26 + 40;
    kit_item items[] = {
        { (int16_t)(h - 32), 377, (int16_t)(h - 12), 455, KIT_BUTTON, "OK" },
        { (int16_t)(h - 32), 286, (int16_t)(h - 12), 364, KIT_BUTTON, "Cancel" },
        { 13, 13, 45, 45, KIT_USER, "" },
        { 31, 58, 47, 336, KIT_STATIC, head },
        { 13, 58, 29, 389, KIT_STATIC, "Current Printer Description File (PPD) Selected:" },
        { 56, 21, 72, 300, KIT_STATIC, ninst ? "Installable Options" : "No Installable Options" },
    };
    gaddr port = qd_port();
    gaddr d = kit_dialog(items, 6, 470, h);
    if (!d)
        return;
    char current[1024];
    installed_defaults(p, c->installed, current, sizeof current);
    int pop[PPD_MAX_UI];
    int row = 0;
    for (int i = 0; i < p->nui; i++) {
        pop[i] = -1;
        const ppd_ui *u = &p->ui[i];
        if (!u->installable)
            continue;
        const char *names[PPD_MAX_CHOICES];
        for (int j = 0; j < u->nchoices; j++)
            names[j] = u->choices[j].text;
        char want[PPD_NAME] = "";
        const char *at = strstr(current, u->key);
        if (at && at[strlen(u->key)] == '=') {
            const char *v = at + strlen(u->key) + 1, *e = strchr(v, '\n');
            snprintf(want, sizeof want, "%.*s", (int)(e ? e - v : (long)strlen(v)), v);
        }
        qrect r = { (int16_t)(80 + row * 26), 26, (int16_t)(99 + row * 26), 420 };
        pop[i] = kit_popup(d, r, u->text, names, u->nchoices, ppd_find_choice(u, want));
        row++;
    }
    int hit;
    do
        hit = kit_run(d, 1, 2);
    while (hit != 1 && hit != 2 && !g_cpu->halted);
    if (hit == 1) {
        c->installed[0] = 0;
        for (int i = 0; i < p->nui; i++) {
            if (pop[i] < 0)
                continue;
            int v = kit_popup_value(pop[i]);
            const ppd_ui *u = &p->ui[i];
            if (v >= 0 && v < u->nchoices) {
                size_t k = strlen(c->installed);
                snprintf(c->installed + k, sizeof c->installed - k, "%s=%s\n", u->key, u->choices[v].name);
            }
        }
    }
    kit_close(d, port);
}

/* Select PPD…: a PPD in the Printer Descriptions folder (or anywhere). */
static bool select_ppd(char *name, size_t size)
{
    machine_file_request rq;
    memset(&rq, 0, sizeof rq);
    snprintf(rq.prompt, sizeof rq.prompt, "Select a PostScript Printer Description (PPD) File:");
    rq.types[0] = fourcc("PPD ");
    rq.types[1] = fourcc("TEXT");
    rq.ntypes = 2;
    lw_ppd_folder(rq.directory, sizeof rq.directory);
    char path[PATH_MAX];
    if (!stdfile_request(&rq, path, sizeof path))
        return false;
    if (!ppd_is_ppd(path)) {
        kit_message("This file is not a PostScript Printer Description (PPD) file.");
        return false;
    }
    /* One elsewhere is used where it is: by its path from the folder. */
    char dir[PATH_MAX];
    size_t dl = lw_ppd_folder(dir, sizeof dir) ? strlen(dir) : 0;
    if (dl && !strncmp(path, dir, dl) && path[dl] == '/')
        snprintf(name, size, "%s", path + dl + 1);
    else {
        /* copied into the folder, as the PPD LaserWriter 8 found there */
        const char *slash = strrchr(path, '/');
        char to[PATH_MAX * 2];
        snprintf(to, sizeof to, "%s/%s", dir, slash ? slash + 1 : path);
        FILE *in = fopen(path, "rb"), *out = dl ? fopen(to, "wb") : NULL;
        if (in && out) {
            char b[8192];
            size_t n;
            while ((n = fread(b, 1, sizeof b, in)) > 0)
                fwrite(b, 1, n, out);
        }
        if (in)
            fclose(in);
        if (out)
            fclose(out);
        snprintf(name, size, "%s", slash ? slash + 1 : path);
    }
    return true;
}

bool lw_setup_dialog(const char *nbp)
{
    lw_config c;
    lw_get_config(nbp, &c);
    ppd_file *p = bb_malloc(sizeof *p, BB_BYTES);
    if (!p)
        return false;
    bool missing = false;
    load_config_ppd(&c, p, &missing);
    if (missing) {
        char t[400];
        snprintf(t, sizeof t, "The PPD file \xD2%s\xD3 could not be used. The PPD file \xD2Generic\xD3 will be used instead.",
                 c.ppd);
        kit_message(t);
        c.ppd[0] = 0;
    }
    kit_item items[] = {
        { 133, 364, 150, 437, KIT_BUTTON, "OK" },
        { 102, 363, 122, 438, KIT_BUTTON, "Cancel" },
        { 12, 12, 44, 44, KIT_USER, "" },
        { 31, 61, 46, 441, KIT_STATIC, "" },
        { 12, 62, 28, 442, KIT_STATIC, "Current Printer Description File (PPD) Selected:" },
        { 62, 62, 82, 170, KIT_BUTTON, "Auto Setup" },
        { 62, 192, 82, 300, KIT_BUTTON, "Select PPD\xC9" },
        { 102, 192, 122, 300, KIT_BUTTON, "Configure" },
        { 102, 62, 122, 170, KIT_BUTTON, "Printer Info" },
        { 62, 363, 82, 438, KIT_BUTTON, "Generic" },
    };
    gaddr port = qd_port();
    gaddr d = kit_dialog(items, 10, 454, 164);
    if (!d) {
        bb_free(p);
        return false;
    }
    int16_t icon_rn = open_icon(p);
    char shown[256];
    bool ok = false;
    for (;;) {
        ppd_shown_name(&c, p, shown, sizeof shown);
        char t[300];
        snprintf(t, sizeof t, "\xD2%s\xD3", shown);
        kit_set_text(d, 4, t);
        int ninst = 0;
        for (int i = 0; i < p->nui; i++)
            ninst += p->ui[i].installable;
        kit_enable(d, 8, ninst > 0);
        int hit = kit_run(d, 1, 2);
        if (g_cpu->halted || hit == 2)
            break;
        if (hit == 1) {
            ok = true;
            break;
        }
        bool changed = false;
        if (hit == 6) {
            char err[300] = "";
            lw_config got;
            if (lw_auto_setup(nbp, &got, err, sizeof err)) {
                c = got;
                changed = true;
            } else {
                char msg[500];
                snprintf(msg, sizeof msg, "Auto Setup could not set up the printer: %s. Select a PPD, or use Generic.",
                         err);
                kit_message(msg);
            }
        } else if (hit == 7) {
            char name[256];
            if (select_ppd(name, sizeof name)) {
                snprintf(c.ppd, sizeof c.ppd, "%s", name);
                c.installed[0] = 0;
                changed = true;
            }
        } else if (hit == 10) {
            c.ppd[0] = 0;
            c.installed[0] = 0;
            changed = true;
        } else if (hit == 8) {
            configure(p, &c, shown);
        } else if (hit == 9) {
            printer_info(nbp, shown);
        }
        if (changed) {
            close_icon(icon_rn);
            load_config_ppd(&c, p, NULL);
            if (!c.installed[0])
                installed_defaults(p, "", c.installed, sizeof c.installed);
            icon_rn = open_icon(p);
            tb_InvalRect(kit_rect(qrect_get(d + GrafPort_portRect_off)));
            tb_SetPort(d);
            tb_EraseRect(kit_rect((qrect){ 12, 12, 44, 44 }));
        }
    }
    close_icon(icon_rn);
    kit_close(d, port);
    if (ok) {
        if (!c.installed[0])
            installed_defaults(p, "", c.installed, sizeof c.installed);
        c.set_up = true;
        lw_put_config(nbp, &c);
    }
    bb_free(p);
    return ok;
}

/* Create: Auto Setup at once, the Setup dialog if it can't. */
bool lw_create(const char *nbp)
{
    lw_config c;
    char err[300] = "";
    if (lw_auto_setup(nbp, &c, err, sizeof err)) {
        lw_put_config(nbp, &c);
        return true;
    }
    LOGF(LOG_TRAPS, "  LaserWriter Setup: Auto Setup of %s: %s\n", nbp, err);
    return lw_setup_dialog(nbp);
}

void lw_reset(void)
{
    kit_reset();
    bg_state = -1;
    forget_cache();
}
