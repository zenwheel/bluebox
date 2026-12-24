/*
 * Menu Manager.
 *
 * MenuInfo: menuID, menuWidth, menuHeight, menuProc (MDEF handle),
 * enableFlags, then the title and items: each item is a Pascal string
 * followed by icon, key equivalent, mark and style bytes; a zero byte ends
 * the list.
 *
 * MenuList (low memory): lastMenu, lastRight, mbResID, then 6-byte entries
 * (menu handle, left edge); hierarchical entries follow (lastHMenu,
 * menuTitleSave, then handle + reserved pairs).
 */
#include <stdlib.h>
#include <string.h>

#include "carbon_hi.h"
#include "hw68k.h"
#include "qd_internal.h"
#include "icons_internal.h"
#include "som.h"
#include "tb_internal.h"
#include "thme.h"

enum { mDrawMsg = 0, mChooseMsg, mSizeMsg, mPopUpMsg };
enum { ITEM_HEIGHT = 16, MBAR_TITLE_GAP = 13, MBAR_FIRST = 10 };
enum { patCopy = 8, patXor = 10, patBic = 11 };

bool ev_still_down(void);
uint32_t ev_mouse_global(void);
void ev_wait_tick(void);

void display_menus_changed(void);
int32_t display_take_menu_choice(void);

static gaddr mlist(void) { return rd32(LM_MenuList); }
gaddr hm_help_menu(void); /* help.c */
static int mbar_height(void) { return (int16_t)rd16(LM_MBarHeight); }

/* Photoshop 6 has some 70 submenus and pop-ups (its Filter menu's among
 * the last); the ones past 64 were dropped. */
#define MAX_HIER 256
static gaddr hier[MAX_HIER]; /* InsertMenu(menu, -1)'s */
static int nhier;

/* Mac OS 8's item attributes (SetMenuItemCommandID and the rest, 'xmnu'),
 * and menus' fonts, by menu: kept beside the MenuInfo, which has no room
 * for them, and moved along when items come and go. */
typedef struct {
    uint32_t command, refcon, refcon2, encoding;
    gaddr icon;
    int16_t hier_id, font, glyph;
    uint8_t modifiers, icon_type;
    bool icon_disabled;
    hi_item hi; /* CarbonLib's (carbon_menu.c) */
} item_extra;

typedef struct {
    gaddr mh;
    int n;
    item_extra *items;
    int16_t font;
    uint16_t size;
    bool exclude_mark;
    hi_menu hi; /* CarbonLib's (carbon_menu.c) */
} menu_extra;

#define MAX_MENU_EXTRAS 128
static menu_extra mextras[MAX_MENU_EXTRAS];

static menu_extra *menu_extras(gaddr mh, bool create)
{
    for (int i = 0; i < MAX_MENU_EXTRAS; i++)
        if (mextras[i].mh == mh)
            return &mextras[i];
    if (!create)
        return NULL;
    for (int i = 0; i < MAX_MENU_EXTRAS; i++)
        if (!mextras[i].mh) {
            memset(&mextras[i], 0, sizeof mextras[i]);
            mextras[i].mh = mh;
            return &mextras[i];
        }
    return NULL;
}

static item_extra *item_extras(gaddr mh, int item, bool create)
{
    menu_extra *m = menu_extras(mh, create);
    if (!m || item < 1)
        return NULL;
    if (item > m->n) {
        if (!create)
            return NULL;
        m->items = bb_realloc(m->items, (size_t)item * sizeof *m->items, BB_TAG(item_extra));
        memset(m->items + m->n, 0, (size_t)(item - m->n) * sizeof *m->items);
        m->n = item;
    }
    return &m->items[item - 1];
}

/* An item came in at index (later ones move up), or went. */
static void extras_inserted(gaddr mh, int index)
{
    menu_extra *m = menu_extras(mh, false);
    if (!m || index > m->n)
        return;
    m->items = bb_realloc(m->items, (size_t)(m->n + 1) * sizeof *m->items, BB_TAG(item_extra));
    memmove(m->items + index, m->items + index - 1, (size_t)(m->n - index + 1) * sizeof *m->items);
    memset(&m->items[index - 1], 0, sizeof *m->items);
    m->n++;
}

static void extras_deleted(gaddr mh, int index)
{
    menu_extra *m = menu_extras(mh, false);
    if (!m || index > m->n)
        return;
    hi_item_free(&m->items[index - 1].hi);
    memmove(m->items + index - 1, m->items + index, (size_t)(m->n - index) * sizeof *m->items);
    m->n--;
}

static void extras_forget(gaddr mh)
{
    menu_extra *m = menu_extras(mh, false);
    if (m) {
        for (int i = 0; i < m->n; i++)
            hi_item_free(&m->items[i].hi);
        hi_menu_free(&m->hi);
        bb_free(m->items);
        memset(m, 0, sizeof *m);
    }
}

static void mbdf_reset(void);

void menu_reset(void)
{
    mbdf_reset();
    for (int i = 0; i < MAX_MENU_EXTRAS; i++) {
        for (int k = 0; k < mextras[i].n; k++)
            hi_item_free(&mextras[i].items[k].hi);
        hi_menu_free(&mextras[i].hi);
        bb_free(mextras[i].items);
    }
    memset(mextras, 0, sizeof mextras);
    nhier = 0;
}

/* CarbonLib's fields of a menu and of an item (NULL when there's no
 * such menu or item, or none yet and create is false). */
hi_menu *menu_hi_menu(gaddr mh, bool create)
{
    menu_extra *m = mh && rd32(mh) ? menu_extras(mh, create) : NULL;
    return m ? &m->hi : NULL;
}

hi_item *menu_hi_item(gaddr mh, int item, bool create)
{
    if (!mh || !rd32(mh) || item < 1 || item > tb_CountMItems(mh))
        return NULL;
    item_extra *e = item_extras(mh, item, create);
    return e ? &e->hi : NULL;
}

/* An item's Mac OS 8 modifiers (kMenuShiftModifier ...), for the host's menus. */
uint8_t menu_item_modifiers(gaddr mh, int item)
{
    item_extra *e = item_extras(mh, item, false);
    return e ? e->modifiers : 0;
}

/* ---------------------------------------------------------------------- */
/* Menu data */

static gaddr menu_ptr(gaddr mh) { return rd32(mh); }
static gaddr title_of(gaddr mh) { return menu_ptr(mh) + MenuInfo_menuData_off; }

/* Address of item n's string (1-based), or 0. */
static gaddr item_addr(gaddr mh, int n)
{
    gaddr p = title_of(mh);
    p += rd8(p) + 1u;
    for (int i = 1; rd8(p); i++) {
        if (i == n)
            return p;
        p += rd8(p) + 1u + 4u;
    }
    return 0;
}

int16_t tb_CountMItems(gaddr mh)
{
    gaddr p = title_of(mh);
    p += rd8(p) + 1u;
    int n = 0;
    while (rd8(p)) {
        n++;
        p += rd8(p) + 1u + 4u;
    }
    return (int16_t)n;
}

static bool item_enabled(gaddr mh, int item)
{
    uint32_t flags = (uint32_t)MenuInfo_enableFlags(menu_ptr(mh));
    if (!(flags & 1))
        return false;
    return item > 31 || (flags & (1u << item));
}

/* Insert raw bytes into the menu at offset `at` (from the master pointer). */
static bool menu_insert_bytes(gaddr mh, uint32_t at, const uint8_t *bytes, uint32_t n)
{
    int32_t size = tb_GetHandleSize(mh);
    if (size < 0 || at > (uint32_t)size)
        return false;
    /* A locked menu may not grow (a block after it): it stays as it is,
     * rather than the item spilling over the next block (Commotion's
     * Window menu, given a window's title, broke the heap). */
    tb_SetHandleSize(mh, size + (int32_t)n);
    if (tb_GetHandleSize(mh) < size + (int32_t)n)
        return false;
    gaddr p = rd32(mh);
    gmemcpy(p + at + n, p + at, (uint32_t)size - at);
    gput(p + at, bytes, n);
    return true;
}

static void menu_delete_bytes(gaddr mh, uint32_t at, uint32_t n)
{
    int32_t size = tb_GetHandleSize(mh);
    gaddr p = rd32(mh);
    gmemcpy(p + at, p + at + n, (uint32_t)size - at - n);
    tb_SetHandleSize(mh, size - (int32_t)n);
}

/* Offset of the end-of-items zero byte. */
static uint32_t items_end(gaddr mh)
{
    gaddr p = title_of(mh);
    p += rd8(p) + 1u;
    while (rd8(p))
        p += rd8(p) + 1u + 4u;
    return p - rd32(mh);
}

static int16_t system_font_width(const uint8_t *s, int n);
void menu_apply_xmnu(gaddr mh, int16_t id);

void mdef0_native(cpu68k *c, uint16_t tw);
static void call_mdef(gaddr mh, int16_t msg, qrect r, uint32_t hit, gaddr which);

/* The menu's definition, loaded: the Menu Manager reads a purged MDEF back
 * in before each call, and programs that call their MDEF themselves count
 * on it being there after a Menu Manager call (SoundEdit 16 locks its
 * MDEF, calls CalcMenuSize, then jumps through the handle). */
static gaddr menu_proc(gaddr mh)
{
    gaddr proc = MenuInfo_menuProc(menu_ptr(mh));
    if (proc && !rd32(proc))
        tb_LoadResource(proc);
    return proc;
}

/* Whether the menu is drawn by our MDEF 0 rather than one of its own. */
static bool standard_mdef(gaddr mh)
{
    gaddr proc = menu_proc(mh);
    if (!proc || !rd32(proc) || rd16(rd32(proc)) != CPU_NATIVE_OP)
        return false;
    return native_fn_at(rd16(rd32(proc) + 2)) == mdef0_native;
}

static void standard_size(gaddr mh);
static void with_wmgr_port(gaddr *saved);
static bool themed(void);

/* How the standard MDEF lays out items.  Classic menus have items and
 * dividers 16 high, text 15 in and command keys 24 from the right.  In a
 * theme (as the Appearance Manager's MDEF has them) an item is the font's
 * height plus what the theme's item layout puts round its content, a
 * divider is the theme's separator height ('msht': 6 in most, 1 in System
 * 7's), the text starts past the mark column (the check mark and 8), and
 * the command keys stand in a column 30 from the right. */
typedef struct {
    int item_h, sep_h, text_x, key_x, right_pad, base;
} item_layout;

static item_layout layout_of(gaddr mh)
{
    item_layout L = { ITEM_HEIGHT, ITEM_HEIGHT, 15, 24, 15, 12 };
    int ins[4];
    gaddr port = rd32(LM_WMgrPort);
    if (!themed() || !port || !thme_menu_item_insets(ins))
        return L;
    gaddr saved = qd_port();
    tb_SetPort(port);
    int16_t of = GrafPort_txFont(port), os = GrafPort_txSize(port), oface = GrafPort_txFace(port);
    menu_extra *mx = mh ? menu_extras(mh, false) : NULL;
    GrafPort_set_txFont(port, mx && (mx->font || mx->size) ? mx->font : 0);
    GrafPort_set_txSize(port, mx && mx->size ? (int16_t)mx->size : 12);
    GrafPort_set_txFace(port, 0);
    gaddr fi = tb_NewPtr(8, false, false);
    tb_GetFontInfo(fi);
    int asc = (int16_t)rd16(fi), desc = (int16_t)rd16(fi + 2), lead = (int16_t)rd16(fi + 6);
    tb_DisposePtr(fi);
    uint8_t check = 0x12;
    int mark_w = qd_text_width(port, &check, 1);
    GrafPort_set_txFont(port, of);
    GrafPort_set_txSize(port, os);
    GrafPort_set_txFace(port, oface);
    tb_SetPort(saved);
    int sep = 9;
    thme_metric("msht", &sep);
    L.item_h = asc + desc + lead + ins[0] + ins[2];
    L.sep_h = sep > 0 ? sep : 1;
    L.text_x = ins[1] + mark_w + 8;
    L.key_x = ins[3] + 30;
    L.right_pad = ins[3] + 10;
    L.base = ins[0] + asc;
    return L;
}

static bool is_divider(gaddr mh, int i)
{
    gaddr it = item_addr(mh, i);
    return it && rd8(it) > 0 && rd8(it + 1) == '-';
}

/* An item's icon: SetMenuItemIconHandle's (kMenuIconType 1 an 'ICON',
 * kMenuShrinkIconType 2 one shrunk to 16, kMenuSmallIconType 3 a 'SICN',
 * kMenuColorIconType 4 a 'cicn', kMenuIconSuiteType 5 a suite, small;
 * kMenuIconRefType 6 an IconRef, small), else the item's icon number as
 * System 7 read it (the resource 256 + number - 1: a 'cicn', else an
 * 'ICON', 'SICN' when the key is $1E and the 'ICON' shrunk when $1D).
 * Its type, handle and size (0: none). */
enum { mIconNone, mIconICON, mIconShrink, mIconSICN, mIconCicn, mIconSuite, mIconRef };

static int item_icon(gaddr mh, int i, gaddr *h)
{
    *h = 0;
    menu_extra *m = menu_extras(mh, false);
    if (m && i >= 1 && i <= m->n && m->items[i - 1].icon && m->items[i - 1].icon_type) {
        *h = m->items[i - 1].icon;
        return m->items[i - 1].icon_type;
    }
    gaddr it = item_addr(mh, i);
    if (!it)
        return mIconNone;
    int nl = rd8(it);
    uint8_t num = rd8(it + 1 + nl), key = rd8(it + 1 + nl + 1);
    if (!num || key == 0x1B || key == 0x1C)
        return mIconNone; /* a submenu's mark, a script code */
    int16_t id = (int16_t)(256 + num - 1);
    uint8_t load = rd8(LM_ResLoad);
    wr8(LM_ResLoad, 1);
    int type = mIconNone;
    if (key == 0x1E && (*h = tb_GetResource((int32_t)fourcc("SICN"), id)))
        type = mIconSICN;
    else if (key != 0x1D && (*h = tb_GetResource((int32_t)fourcc("cicn"), id)))
        type = mIconCicn;
    else if ((*h = tb_GetResource((int32_t)fourcc("ICON"), id)))
        type = key == 0x1D ? mIconShrink : mIconICON;
    wr8(LM_ResLoad, load);
    return type;
}

static int icon_size(int type) { return type == mIconICON || type == mIconCicn ? 32 : type ? 16 : 0; }

static int item_h(gaddr mh, int i, const item_layout *L)
{
    if (is_divider(mh, i))
        return L->sep_h;
    gaddr h;
    int sz = icon_size(item_icon(mh, i, &h));
    return sz && sz + 2 > L->item_h ? sz + 2 : L->item_h;
}

/* The icon drawn at left, top in the item (dimmed with it). */
static void draw_item_icon(gaddr mh, int i, int left, int top, int height, bool on)
{
    gaddr h;
    int type = item_icon(mh, i, &h), sz = icon_size(type);
    if (!sz || !h)
        return;
    int v = top + (height - sz) / 2;
    gaddr r = tb_NewPtr(8, false, false);
    qrect_put(r, (qrect){ (int16_t)v, (int16_t)left, (int16_t)(v + sz), (int16_t)(left + sz) });
    int16_t transform = on ? 0 : 1; /* kTransformDisabled */
    switch (type) {
    case mIconICON:
    case mIconShrink: tb_PlotIconHandle(r, 0, transform, h); break;
    case mIconSICN: tb_PlotSICNHandle(r, 0, transform, h); break;
    case mIconCicn: tb_PlotCIcon(r, h); break;
    case mIconSuite: tb_PlotIconSuite(r, 0, transform, h); break;
    case mIconRef: tb_PlotIconRef(r, 0, transform, 0, h); break;
    default: break;
    }
    tb_DisposePtr(r);
}

/* The room an item's icon takes before its text. */
static int icon_room(gaddr mh, int i)
{
    gaddr h;
    int sz = icon_size(item_icon(mh, i, &h));
    return sz ? sz + 4 : 0;
}

/* For the host's menus (display.c): an item's icon as 16 by 16 RGBA, from
 * its suite's small icons, an 'ICON' or 'SICN' (black on clear); false
 * when it has none that can be (a 'cicn', an IconRef). */
bool menu_item_icon_rgba(gaddr mh, int i, uint8_t rgba[16 * 16 * 4])
{
    gaddr h;
    int type = item_icon(mh, i, &h);
    if (!h || !rd32(h))
        return false;
    if (type == mIconSuite)
        return icon_suite_rgba16(h, rgba);
    if (type != mIconICON && type != mIconShrink && type != mIconSICN)
        return false;
    static BB_HOST icon_img img;
    int side = type == mIconSICN ? 16 : 32, row = side / 8;
    if ((int)tb_GetHandleSize(h) < row * side)
        return false;
    uint8_t bits[128], mask[128];
    gget(bits, rd32(h), (uint32_t)(row * side));
    memset(mask, 0xFF, sizeof mask);
    icon_render(&img, side, side, 1, bits, mask);
    for (int p = 0; p < side * side; p++)
        if (img.px[p * 4] > 128) /* white is clear, as the MDEF's patterns drew it */
            img.px[p * 4 + 3] = 0;
    icon_rgba16(&img, rgba);
    return true;
}

/* The hierarchical menus (display.c). */
int menu_hier_list(gaddr *out, int max)
{
    int n = 0;
    for (int i = 0; i < nhier && n < max; i++)
        if (hier[i] && rd32(hier[i]))
            out[n++] = hier[i];
    return n;
}

/* Item i's top, from the menu's top. */
static int item_top(gaddr mh, int i, const item_layout *L)
{
    int top = 0;
    for (int k = 1; k < i; k++)
        top += item_h(mh, k, L);
    return top;
}

/* The menu whose own MDEF is answering mSizeMsg.  An MDEF that changes
 * its items while it measures (Remember? sets an item's text) would
 * otherwise be asked again, and again, until the host's stack ran out;
 * the size it is working out is the one it ends with anyway. */
static gaddr menu_sizing;

/* The size comes from the menu's definition (mSizeMsg); ours measures the
 * items. */
void tb_CalcMenuSize(gaddr mh)
{
    if (!mh || !rd32(mh)) /* no menu (a failed GetMenuHandle) */
        return;
    gaddr proc = menu_proc(mh);
    if (proc && rd32(proc) && !standard_mdef(mh)) {
        display_menus_changed();
        if (mh == menu_sizing)
            return;
        /* It measures in the Window Manager's port, in the system font. */
        gaddr saved = qd_port();
        if (rd32(LM_WMgrPort))
            with_wmgr_port(&saved);
        gaddr which = mm_scratch_ptr(2, true);
        gaddr outer = menu_sizing;
        menu_sizing = mh;
        call_mdef(mh, mSizeMsg, (qrect){ 0, 0, 0, 0 }, 0, which);
        menu_sizing = outer;
        tb_DisposePtr(which);
        if (saved)
            tb_SetPort(saved);
        return;
    }
    standard_size(mh);
}

static void standard_size(gaddr mh)
{
    display_menus_changed();
    int items = tb_CountMItems(mh);
    item_layout L = layout_of(mh);
    int w = 0, h = 0;
    for (int i = 1; i <= items; i++) {
        gaddr it = item_addr(mh, i);
        uint8_t buf[256];
        int n = rd8(it);
        gget(buf, it + 1, (uint32_t)n);
        int iw = system_font_width(buf, n) + L.text_x + L.right_pad + icon_room(mh, i);
        if (rd8(it + 1 + n + 1) >= 0x1B)
            iw += 30; /* command key, or the submenu's arrow */
        if (iw > w)
            w = iw;
        h += item_h(mh, i, &L);
    }
    gaddr p = menu_ptr(mh);
    MenuInfo_set_menuWidth(p, (int16_t)(w < 40 ? 40 : w));
    MenuInfo_set_menuHeight(p, (int16_t)h);
}

/* A menu's items changed: its size measured again, by our MDEF's rule.  A
 * menu with a definition of its own is asked for its size (mSizeMsg) when
 * it is shown and when the program calls CalcMenuSize, not here: Tk's MDEF
 * is a stub that jumps through a routine Tk fills in only before showing
 * its menus, so calling it while Wish built them (InsertMenuItem,
 * SetMenuItemText) ran into the stack.  (From Mac OS 8.5 the Menu Manager
 * also left the size to be worked out when needed.) */
static void items_changed(gaddr mh)
{
    if (mh && rd32(mh))
        standard_size(mh);
}

/* About to be shown: a menu with its own definition sized by it. */
static void size_for_showing(gaddr mh)
{
    gaddr proc = mh && rd32(mh) ? menu_proc(mh) : 0;
    if (proc && rd32(proc) && !standard_mdef(mh))
        tb_CalcMenuSize(mh);
}

gaddr tb_NewMenu(int16_t mid, gaddr str)
{
    uint32_t tl = (uint32_t)rd8(str) + 1;
    gaddr h = tb_NewHandle((int32_t)(MenuInfo_menuData_off + tl + 1), false, true);
    gaddr p = rd32(h);
    MenuInfo_set_menuID(p, mid);
    MenuInfo_set_menuProc(p, tb_GetResource((int32_t)fourcc("MDEF"), 0));
    MenuInfo_set_enableFlags(p, -1);
    gmemcpy(p + MenuInfo_menuData_off, str, tl);
    wr8(p + MenuInfo_menuData_off + tl, 0);
    items_changed(h);
    return h;
}

/* A menu's or menu bar's resource, loaded even with SetResLoad(false):
 * Civ Crack Editor turns loading off to add its hacks' names with
 * AppendResMenu and gets its menu bar with GetNewMBar meanwhile. */
static gaddr menu_resource(uint32_t type, int16_t rid)
{
    gaddr h = tb_GetResource((int32_t)type, rid);
    if (h && !rd32(h))
        tb_LoadResource(h);
    return h;
}

gaddr tb_GetMenu(int16_t rid)
{
    gaddr h = menu_resource(fourcc("MENU"), rid);
    if (!h || !rd32(h))
        return 0;
    tb_HNoPurge(h);
    gaddr p = rd32(h);
    /* The resource holds the MDEF's ID (a word, then a reserved one) where
     * the handle will go. */
    int16_t mdef = (int16_t)(MenuInfo_menuProc(p) >> 16);
    /* (a definition CarbonLib's RegisterMenuDefinition registered first) */
    gaddr mh = carbonmenu_registered_def(mdef);
    if (!mh)
        mh = tb_GetResource((int32_t)fourcc("MDEF"), mdef);
    if (!mh)
        mh = tb_GetResource((int32_t)fourcc("MDEF"), 0);
    MenuInfo_set_menuProc(rd32(h), mh);
    menu_apply_xmnu(h, rid);
    tb_CalcMenuSize(h); /* its MDEF, loaded with it, is asked */
    return h;
}

void tb_DisposeMenu(gaddr mh)
{
    if (!mh || !rd32(mh)) /* no menu (a failed GetMenuHandle) */
        return;
    for (int i = 0; i < nhier; i++)
        if (hier[i] == mh)
            hier[i--] = hier[--nhier];
    extras_forget(mh);
    if (tb_HGetState(mh) & 0x20)
        tb_ReleaseResource(mh);
    else
        tb_DisposeHandle(mh);
}

/* AppendMenu metacharacters: ; or return separate items, ^ icon, ! mark,
 * < style, / key equivalent, ( disabled. */
static void append_items(gaddr mh, const uint8_t *s, int n, int after)
{
    if (!mh || !rd32(mh))
        return; /* a nil menu: nothing to add to (and not low memory to write over) */
    int pos = 0;
    while (pos <= n) {
        uint8_t name[256];
        int nl = 0;
        uint8_t icon = 0, key = 0, mark = 0, style = 0;
        bool disabled = false;
        while (pos < n && s[pos] != ';' && s[pos] != '\r') {
            uint8_t ch = s[pos++];
            if (ch == '^' && pos < n) {
                icon = (uint8_t)(s[pos++] - '0');
            } else if (ch == '!' && pos < n) {
                mark = s[pos++];
            } else if (ch == '<' && pos < n) {
                uint8_t st = s[pos++];
                style |= st == 'B' ? 1 : st == 'I' ? 2 : st == 'U' ? 4 : st == 'O' ? 8 : st == 'S' ? 16 : 0;
            } else if (ch == '/' && pos < n) {
                key = s[pos++];
            } else if (ch == '(') {
                disabled = true;
            } else if (nl < 255) {
                name[nl++] = ch;
            }
        }
        pos++;
        if (nl == 0 && pos > n)
            break;
        /* Insert after item `after` (or at the end). */
        int count = tb_CountMItems(mh);
        uint32_t at = after < 0 || after >= count ? items_end(mh) : (item_addr(mh, after + 1) - rd32(mh));
        uint8_t rec[260];
        rec[0] = (uint8_t)nl;
        memcpy(rec + 1, name, (size_t)nl);
        rec[1 + nl] = icon;
        rec[2 + nl] = key;
        rec[3 + nl] = mark;
        rec[4 + nl] = style;
        if (!menu_insert_bytes(mh, at, rec, (uint32_t)nl + 5))
            break;
        int index = (after < 0 || after >= count) ? count + 1 : after + 1;
        extras_inserted(mh, index);
        gaddr p = menu_ptr(mh);
        uint32_t flags = (uint32_t)MenuInfo_enableFlags(p);
        if (index <= 31) {
            /* Shift the flags of later items up by one. */
            uint32_t low = flags & ((1u << index) - 1);
            uint32_t high = (flags >> index) << (index + 1);
            flags = low | high | (disabled ? 0 : (1u << index));
        }
        MenuInfo_set_enableFlags(p, (int32_t)flags);
        if (after >= 0)
            after++;
    }
    items_changed(mh);
}

void tb_InsertMenuItem(gaddr mh, gaddr str, int16_t after)
{
    if (!mh || !rd32(mh)) /* no menu (a failed GetMenuHandle) */
        return;
    uint8_t buf[256];
    int n = rd8(str);
    gget(buf, str + 1, (uint32_t)n);
    append_items(mh, buf, n, after < 0 ? 0 : after);
}

void tb_DeleteMenuItem(gaddr mh, int16_t item)
{
    if (!mh || !rd32(mh)) /* no menu (a failed GetMenuHandle) */
        return;
    int count = tb_CountMItems(mh);
    if (item < 1 || item > count)
        return;
    gaddr it = item_addr(mh, item);
    menu_delete_bytes(mh, it - rd32(mh), (uint32_t)rd8(it) + 5);
    extras_deleted(mh, item);
    gaddr p = menu_ptr(mh);
    uint32_t flags = (uint32_t)MenuInfo_enableFlags(p);
    if (item <= 31) {
        /* Later items' flags move down; the top bit stays set. */
        uint32_t low = flags & ((1u << item) - 1);
        uint32_t high = (flags >> (item + 1)) << item;
        flags = low | high | 0x80000000u;
    }
    MenuInfo_set_enableFlags(p, (int32_t)flags);
    items_changed(mh);
}

void tb_AppendMenu(gaddr mh, gaddr str)
{
    if (!mh || !rd32(mh)) /* no menu (a failed GetMenuHandle) */
        return;
    uint8_t buf[256];
    int n = rd8(str);
    gget(buf, str + 1, (uint32_t)n);
    append_items(mh, buf, n, -1);
}

/* Names of resources of a type (unique, sorted), for AppendResMenu. */
static int cmp_pstr(const void *a, const void *b) { return strcasecmp((const char *)a, (const char *)b); }

static void res_menu(gaddr mh, int32_t restype, int after)
{
    char names[512][256];
    int count = 0;
    int32_t types[2] = { restype, 0 };
    if ((uint32_t)restype == fourcc("FONT"))
        types[1] = (int32_t)fourcc("FOND");
    uint8_t saved = rd8(LM_ResLoad);
    wr8(LM_ResLoad, 0);
    gaddr name = mm_scratch_ptr(256, true), id = mm_scratch_ptr(2, false), type = mm_scratch_ptr(4, false);
    for (int t = 0; t < 2 && types[t]; t++) {
        int n = tb_CountResources(types[t]);
        for (int i = 1; i <= n && count < 512; i++) {
            gaddr h = tb_GetIndResource(types[t], (int16_t)i);
            if (!h)
                continue;
            tb_GetResInfo(h, id, type, name);
            int nl = rd8(name);
            if (nl == 0)
                continue;
            if ((uint32_t)types[t] == fourcc("FONT") && ((int16_t)rd16(id) & 127))
                continue; /* only family entries (size 0) */
            if ((uint32_t)types[t] == fourcc("FOND")) /* the name applications know it by */
                tb_GetFontName((int16_t)rd16(id), name);
            char s[256];
            pstr_to_c(name, s, sizeof s);
            if (s[0] == '.' || s[0] == '%')
                continue;
            const char *shown = s[0] == 0 ? s + 1 : s; /* desk accessories start with a NUL */
            bool dup = false;
            for (int k = 0; k < count; k++)
                if (!strcmp(names[k], shown))
                    dup = true;
            if (!dup)
                strcpy(names[count++], shown);
        }
    }
    /* The families a System 7 Font menu listed that we draw with others. */
    static const int16_t classic[] = { 20, 21, 22, 23 };
    for (unsigned c = 0; (uint32_t)restype == fourcc("FONT") && c < sizeof classic / sizeof classic[0]; c++) {
        tb_GetFontName(classic[c], name);
        char s[256];
        pstr_to_c(name, s, sizeof s);
        bool dup = !s[0];
        for (int k = 0; k < count && !dup; k++)
            dup = !strcmp(names[k], s);
        if (!dup && count < 512)
            strcpy(names[count++], s);
    }
    /* The Apple menu (desk accessories) lists the Apple Menu Items folder
     * too, as in System 7. */
    if ((uint32_t)restype == fourcc("DRVR")) {
        static char items[64][256];
        int n = fm_apple_menu_items(items, 64);
        for (int k = 0; k < n && count < 512; k++) {
            bool dup = false;
            for (int j = 0; j < count && !dup; j++)
                dup = !strcmp(names[j], items[k]);
            if (!dup)
                strcpy(names[count++], items[k]);
        }
    }
    wr8(LM_ResLoad, saved);
    tb_DisposePtr(name);
    tb_DisposePtr(id);
    tb_DisposePtr(type);
    qsort(names, (size_t)count, sizeof names[0], cmp_pstr);
    for (int k = 0; k < count; k++) {
        uint8_t buf[256];
        int n = (int)strlen(names[k]);
        memcpy(buf, names[k], (size_t)n);
        /* Insert literally: no metacharacter parsing for resource names. */
        int c = tb_CountMItems(mh);
        int pos = after < 0 ? c : after + k;
        uint32_t at = pos >= c ? items_end(mh) : item_addr(mh, pos + 1) - rd32(mh);
        uint8_t rec[260];
        rec[0] = (uint8_t)n;
        memcpy(rec + 1, buf, (size_t)n);
        memset(rec + 1 + n, 0, 4);
        if (!menu_insert_bytes(mh, at, rec, (uint32_t)n + 5))
            break;
        gaddr p = menu_ptr(mh);
        int index = pos + 1;
        if (index <= 31)
            MenuInfo_set_enableFlags(p, MenuInfo_enableFlags(p) | (int32_t)(1u << index));
    }
    items_changed(mh);
    if ((uint32_t)restype == fourcc("DRVR"))
        amenu_decorate(mh); /* icons, folders as submenus */
}

void tb_AppendResMenu(gaddr mh, int32_t restype) { res_menu(mh, restype, -1); }
void tb_InsertResMenu(gaddr mh, int32_t restype, int16_t after) { res_menu(mh, restype, after); }

/* ---------------------------------------------------------------------- */
/* The menu bar list */

static int nmenus(void)
{
    gaddr l = mlist();
    return l ? (int16_t)rd16(rd32(l)) / 6 : 0;
}

static gaddr menu_at(int i) { return rd32(rd32(mlist()) + 6 + (uint32_t)i * 6); }

/* The list, made if the program never called InitMenus (Test Drive II,
 * PICTshow): the empty list each application had at launch, where these
 * used to write through a nil handle into low memory and the host. */
static gaddr mlist_made(void)
{
    gaddr l = mlist();
    if (!l) {
        l = tb_NewHandle(6 + 6, true, true);
        if (l)
            wr32(LM_MenuList, l);
    }
    return l;
}

/* ---------------------------------------------------------------------- */
/* Menu colour table (MenuCInfo): kept for applications to read and write;
 * the native menus draw in the host's colours.  Entries are 30 bytes and
 * the table ends with an entry whose ID is -99. */

#define MC_END -99

static void mc_init(void)
{
    gaddr h = rd32(LM_MenuCInfo);
    if (!h || !rd32(h)) {
        h = tb_NewHandle(MCEntry_SIZEOF, true, true);
        wr32(LM_MenuCInfo, h);
    }
    tb_SetHandleSize(h, MCEntry_SIZEOF);
    gmemset(rd32(h), 0, MCEntry_SIZEOF);
    MCEntry_set_mctID(rd32(h), MC_END);
}

static int mc_count(void)
{
    gaddr h = rd32(LM_MenuCInfo);
    if (!h || !rd32(h))
        return 0;
    int n = 0;
    while (MCEntry_mctID(rd32(h) + (uint32_t)n * MCEntry_SIZEOF) != MC_END)
        n++;
    return n;
}

gaddr tb_GetMCEntry(int16_t mid, int16_t item)
{
    gaddr h = rd32(LM_MenuCInfo);
    int n = mc_count();
    for (int i = 0; i < n; i++) {
        gaddr e = rd32(h) + (uint32_t)i * MCEntry_SIZEOF;
        if (MCEntry_mctID(e) == mid && MCEntry_mctItem(e) == item)
            return e;
    }
    return 0;
}

void tb_SetMCEntries(int16_t n, gaddr entries)
{
    if (!rd32(LM_MenuCInfo))
        mc_init();
    for (int k = 0; k < n; k++) {
        gaddr src = entries + (uint32_t)k * MCEntry_SIZEOF;
        gaddr e = tb_GetMCEntry(MCEntry_mctID(src), MCEntry_mctItem(src));
        if (!e) {
            gaddr h = rd32(LM_MenuCInfo);
            int count = mc_count();
            tb_SetHandleSize(h, (count + 2) * MCEntry_SIZEOF);
            e = rd32(h) + (uint32_t)count * MCEntry_SIZEOF;
            gmemset(e + MCEntry_SIZEOF, 0, MCEntry_SIZEOF);
            MCEntry_set_mctID(e + MCEntry_SIZEOF, MC_END);
        }
        gmemcpy(e, src, MCEntry_SIZEOF);
    }
}

/* Item -98 (mctAllItems) removes every entry for the menu. */
void tb_DeleteMCEntries(int16_t mid, int16_t item)
{
    gaddr h = rd32(LM_MenuCInfo);
    int n = mc_count(), w = 0;
    for (int i = 0; i <= n; i++) { /* the end marker moves too */
        gaddr e = rd32(h) + (uint32_t)i * MCEntry_SIZEOF;
        bool drop = i < n && MCEntry_mctID(e) == mid && (item == -98 || MCEntry_mctItem(e) == item);
        if (!drop) {
            if (w != i)
                gmemcpy(rd32(h) + (uint32_t)w * MCEntry_SIZEOF, e, MCEntry_SIZEOF);
            w++;
        }
    }
    tb_SetHandleSize(h, w * MCEntry_SIZEOF);
}

gaddr tb_GetMCInfo(void)
{
    uint32_t h = rd32(LM_MenuCInfo);
    if (!h)
        return 0;
    tb_HandToHand(&h);
    return h;
}

void tb_SetMCInfo(gaddr table)
{
    if (!table || !rd32(table))
        return;
    uint32_t h = table;
    tb_HandToHand(&h);
    gaddr old = rd32(LM_MenuCInfo);
    wr32(LM_MenuCInfo, h);
    if (old)
        tb_DisposeHandle(old);
}

void tb_DisposeMCInfo(gaddr table)
{
    if (table && table != rd32(LM_MenuCInfo))
        tb_DisposeHandle(table);
}

void tb_InitMenus(void)
{
    gaddr l = mlist();
    if (!l) {
        l = tb_NewHandle(6 + 6, false, true);
        wr32(LM_MenuList, l);
    }
    tb_SetHandleSize(l, 12);
    gaddr p = rd32(l);
    gmemset(p, 0, 12);
    nhier = 0;
    wr8(LM_MenuFlash, 3);
    wr16(LM_TheMenu, 0);
    /* MBDFHndl: the menu bar's definition, as InitMenus loaded it. */
    wr32(LM_MBDFHndl, tb_GetResource((int32_t)fourcc("MBDF"), 0));
    mc_init();
    tb_DrawMenuBar();
}

void tb_InsertMenu(gaddr mh, int16_t before)
{
    if (!mh || !rd32(mh)) /* no menu (a failed GetMenuHandle) */
        return;
    display_menus_changed();
    gaddr l = mlist_made();
    if (!l)
        return;
    int n = nmenus();
    int16_t id = MenuInfo_menuID(menu_ptr(mh));
    for (int i = 0; i < n; i++)
        if (menu_at(i) == mh || MenuInfo_menuID(menu_ptr(menu_at(i))) == id)
            return; /* already there */
    if (before == -1) {
        /* Submenus and pop-up menus: in a list of their own, which
         * GetMenuHandle looks in too (pop-up controls find theirs there). */
        for (int i = 0; i < nhier; i++)
            if (hier[i] == mh || (rd32(hier[i]) && MenuInfo_menuID(menu_ptr(hier[i])) == id))
                return;
        if (nhier < MAX_HIER)
            hier[nhier++] = mh;
        return;
    }
    int pos = n;
    for (int i = 0; i < n; i++)
        if (MenuInfo_menuID(menu_ptr(menu_at(i))) == before) {
            pos = i;
            break;
        }
    int32_t size = tb_GetHandleSize(l);
    tb_SetHandleSize(l, size + 6);
    if (tb_GetHandleSize(l) != size + 6)
        return; /* no room: the list stays as it was */
    gaddr p = rd32(l);
    uint32_t at = 6 + (uint32_t)pos * 6;
    gmemcpy(p + at + 6, p + at, (uint32_t)size - at);
    wr32(p + at, mh);
    wr16(p + at + 4, 0);
    wr16(p, (uint16_t)((n + 1) * 6));
}

void tb_DeleteMenu(int16_t mid)
{
    display_menus_changed();
    for (int i = 0; i < nhier; i++)
        if (!rd32(hier[i]) || MenuInfo_menuID(menu_ptr(hier[i])) == mid)
            hier[i--] = hier[--nhier];
    int n = nmenus();
    for (int i = 0; i < n; i++) {
        if (MenuInfo_menuID(menu_ptr(menu_at(i))) == mid) {
            gaddr l = mlist();
            int32_t size = tb_GetHandleSize(l);
            gaddr p = rd32(l);
            uint32_t at = 6 + (uint32_t)i * 6;
            gmemcpy(p + at, p + at + 6, (uint32_t)size - at - 6);
            tb_SetHandleSize(l, size - 6);
            wr16(rd32(l), (uint16_t)((n - 1) * 6));
            return;
        }
    }
}

void tb_ClearMenuBar(void)
{
    display_menus_changed();
    nhier = 0;
    gaddr l = mlist_made();
    if (!l)
        return;
    tb_SetHandleSize(l, 12);
    gmemset(rd32(l), 0, 12);
}

gaddr tb_GetMenuHandle(int16_t mid)
{
    int n = nmenus();
    for (int i = 0; i < n; i++)
        if (MenuInfo_menuID(menu_ptr(menu_at(i))) == mid)
            return menu_at(i);
    for (int i = 0; i < nhier; i++)
        if (rd32(hier[i]) && MenuInfo_menuID(menu_ptr(hier[i])) == mid)
            return hier[i];
    /* The Help menu is in every program's menu bar on System 7, so its
     * ID finds it (Creative Minesweeper keeps an object for it). */
    if (mid == -16490) /* kHMHelpMenuID */
        return hm_help_menu();
    return 0;
}

gaddr tb_GetMenuBar(void)
{
    gaddr l = mlist_made();
    if (!l)
        return 0;
    int32_t size = tb_GetHandleSize(l);
    gaddr h = tb_NewHandle(size, false, false);
    if (!h)
        return 0;
    gmemcpy(rd32(h), rd32(l), (uint32_t)size);
    return h;
}

void tb_SetMenuBar(gaddr ml)
{
    display_menus_changed();
    gaddr l = mlist_made();
    if (!l || !ml || !rd32(ml))
        return;
    int32_t size = tb_GetHandleSize(ml);
    tb_SetHandleSize(l, size);
    gmemcpy(rd32(l), rd32(ml), (uint32_t)size);
}

gaddr tb_GetNewMBar(int16_t mbarid)
{
    gaddr h = menu_resource(fourcc("MBAR"), mbarid);
    if (!h || !rd32(h))
        return 0;
    gaddr saved = tb_GetMenuBar();
    tb_ClearMenuBar();
    int n = (int16_t)rd16(rd32(h));
    for (int i = 0; i < n; i++) {
        gaddr m = tb_GetMenu((int16_t)rd16(rd32(h) + 2 + (uint32_t)i * 2));
        if (m)
            tb_InsertMenu(m, 0);
    }
    gaddr result = tb_GetMenuBar();
    tb_SetMenuBar(saved);
    tb_DisposeHandle(saved);
    return result;
}

/* ---------------------------------------------------------------------- */
/* Drawing the menu bar */

static int16_t system_font_width(const uint8_t *s, int n)
{
    gaddr port = rd32(LM_WMgrPort);
    if (!port)
        return (int16_t)(7 * n);
    gaddr saved = qd_port();
    tb_SetPort(port);
    GrafPort_set_txFont(port, 0);
    GrafPort_set_txSize(port, 12);
    GrafPort_set_txFace(port, 0);
    int w = qd_text_width(port, s, n);
    tb_SetPort(saved);
    return (int16_t)w;
}

static bool apple_title(gaddr mh);
enum { BOX_W = 16, BOX_H = 15 }; /* the Apple menu's icon */

static int title_width(gaddr mh)
{
    if (apple_title(mh))
        return BOX_W; /* the icon */
    gaddr t = title_of(mh);
    uint8_t buf[256];
    int n = rd8(t);
    gget(buf, t + 1, (uint32_t)n);
    return system_font_width(buf, n);
}

/* Lay out titles left to right; menuLeft for each, lastRight at the end. */
static void layout_titles(void)
{
    int x = MBAR_FIRST;
    int n = nmenus();
    gaddr p = rd32(mlist());
    for (int i = 0; i < n; i++) {
        wr16(p + 6 + (uint32_t)i * 6 + 4, (uint16_t)x);
        x += title_width(menu_at(i)) + MBAR_TITLE_GAP;
        p = rd32(mlist());
    }
    wr16(p + 2, (uint16_t)x);
}

static qrect title_rect(int i);

/* The rectangle of a menu's title in the menu bar (global coordinates), for
 * the menus in the bar. */
bool menu_title_rect_of(int16_t menuID, int16_t out[4])
{
    layout_titles();
    for (int i = 0; i < nmenus(); i++) {
        gaddr mh = menu_at(i);
        if (mh && (int16_t)rd16(rd32(mh)) == menuID) {
            qrect r = title_rect(i);
            out[0] = r.top, out[1] = r.left, out[2] = r.bottom, out[3] = r.right;
            return true;
        }
    }
    return false;
}

/* The menu bar's rectangle: the screen's width and the bar's height. */
void menu_bar_rect(int16_t out[4])
{
    out[0] = 0, out[1] = 0, out[2] = (int16_t)mbar_height(), out[3] = (int16_t)g_screen_width;
}

static qrect title_rect(int i)
{
    gaddr p = rd32(mlist());
    int left = (int16_t)rd16(p + 6 + (uint32_t)i * 6 + 4);
    int right = left + title_width(menu_at(i)) + MBAR_TITLE_GAP;
    return (qrect){ 0, (int16_t)(left - 1), (int16_t)(mbar_height() - 1), (int16_t)(right - 1) };
}

/* Menus are drawn in the Window Manager's port: with Color QuickDraw the
 * colour one, as the Color Menu Manager has it, so an MDEF of a program's
 * own draws in colour (SDKSketch's colour chips) rather than in the eight
 * colours of the old port. */
static void with_wmgr_port(gaddr *saved)
{
    *saved = qd_port();
    gaddr wp = rd32(LM_WMgrPort);
    gaddr cp = rd32(LM_WMgrCPort);
    if (cp && hw_machine()->color_qd)
        wp = cp;
    tb_SetPort(wp);
    tb_SetRectRgn(GrafPort_clipRgn(wp), -32767, -32767, 32767, 32767);
    tb_PenNormal();
    tb_ForeColor(33); /* blackColor */
    tb_BackColor(30); /* whiteColor */
    GrafPort_set_txFont(wp, 0);
    GrafPort_set_txSize(wp, 12);
    GrafPort_set_txFace(wp, 0);
    GrafPort_set_txMode(wp, 1);
}

/* The titles' baseline: their font centred in the bar (14 in a bar of 20,
 * with Chicago 12). */
static int title_baseline(void)
{
    gaddr fi = mm_scratch_ptr(8, false);
    tb_GetFontInfo(fi);
    int asc = (int16_t)rd16(fi), desc = (int16_t)rd16(fi + 2);
    tb_DisposePtr(fi);
    return (mbar_height() - 1 - asc - desc + 1) / 2 + asc;
}

static void draw_text_at(int x, int y, gaddr pstr)
{
    tb_MoveTo((int16_t)x, (int16_t)y);
    tb_DrawString(pstr);
}

/* A Mac OS 8.5 theme file draws the menus. */
static bool themed(void) { return thme_on() && g_appearance == MACHINE_APPEARANCE_THEME; }

/* The kind of menu the standard MDEF is drawing (a theme has a background
 * for each): 0 pulled down, 1 popped up, 2 a submenu. */
static int menu_kind;

/* The screen a menu in box covers with its frame and shadow: the classic
 * pixel round it and two-pixel shadow, and whatever a theme's background
 * draws beyond them. */
static qrect menu_area(qrect box, int kind)
{
    qrect a = { (int16_t)(box.top - 1), (int16_t)(box.left - 1), (int16_t)(box.bottom + 2), (int16_t)(box.right + 2) };
    qrect e;
    if (themed() && thme_menu_extent(box, kind, &e)) {
        a.top = e.top < a.top ? e.top : a.top;
        a.left = e.left < a.left ? e.left : a.left;
        a.bottom = e.bottom > a.bottom ? e.bottom : a.bottom;
        a.right = e.right > a.right ? e.right : a.right;
    }
    return a;
}

/* The classic frame (and, pulled down, the shadow) round a menu, unless
 * a theme's menu background draws its own edges. */
static void menu_frame(qrect box, bool shadow)
{
    qrect e;
    if (themed() && thme_menu_extent(box, menu_kind, &e))
        return;
    gaddr fr = tb_NewPtr(8, false, false);
    qrect_put(fr, (qrect){ (int16_t)(box.top - 1), (int16_t)(box.left - 1), (int16_t)(box.bottom + 1), (int16_t)(box.right + 1) });
    tb_FrameRect(fr);
    if (shadow) {
        qrect_put(fr, (qrect){ (int16_t)(box.bottom + 1), box.left, (int16_t)(box.bottom + 2), (int16_t)(box.right + 2) });
        tb_PaintRect(fr);
        qrect_put(fr, (qrect){ box.top, (int16_t)(box.right + 1), (int16_t)(box.bottom + 2), (int16_t)(box.right + 2) });
        tb_PaintRect(fr);
    }
    tb_DisposePtr(fr);
}

/* Text in a theme text colour (kThemeTextColor). */
static void draw_text_colored(int x, int y, gaddr pstr, int color)
{
    uint16_t c[3] = { 0, 0, 0 };
    if (!ap_text_rgb(color, c))
        c[0] = c[1] = c[2] = 0;
    qd_set_fg_override(c);
    draw_text_at(x, y, pstr);
    qd_set_fg_override(NULL);
}

/* The Apple menu's title is an icon, not the font's apple: Blue Box's
 * own, a box in deep blue taped shut (the app's icon, AppIcon.swift),
 * drawn here a pixel at a time in its colours; in black and white its
 * sides and edges are black and its top white. */
static bool apple_title(gaddr mh)
{
    gaddr t = title_of(mh);
    return rd8(t) == 1 && rd8(t + 1) == 0x14;
}

static void draw_apple_icon(qrect r)
{
    static const char *const shape[BOX_H] = {
        "......kkkk......", "....kkFFFFkk....", "..kkTTFFFFFFkk..", "kkNNNTTFFFFFFFkk", "kkkNNNTTTFFFFkkk",
        "kLLkkNNNTTTkkRRk", "kLLLLkkNNTkkRRRk", "kLLLLLLkkkkRRRRk", "kLLLLLLLkRTTRRRk", "kLLLLLLLkRTTRRRk",
        "kLLLLLLLkRRRRRRk", "kLLLLLLLkRRRRRRk", ".kkLLLLLkRRRRkk.", "...kkLLLkRRkk...", ".....kkkkkk.....",
    };
    static const char keys[] = "kLRFNT";
    static const uint16_t colors[6][3] = {
        { 0x0505, 0x1F1F, 0x6666 }, /* the edges */
        { 0x1212, 0x5454, 0xDBDB }, /* the left side */
        { 0x0808, 0x3636, 0xA3A3 }, /* the right side */
        { 0x4040, 0x8787, 0xFFFF }, /* the top's far flap */
        { 0x3030, 0x7575, 0xF5F5 }, /* the near flap */
        { 0xB3B3, 0xD9D9, 0xFFFF }, /* the tape */
    };
    int x0 = r.left + (r.right - r.left - BOX_W) / 2, y0 = r.top + (r.bottom - r.top - BOX_H) / 2;
    for (int y = 0; y < BOX_H; y++)
        for (int x = 0; x < BOX_W;) { /* a run of one colour at a time */
            const char *k = strchr(keys, shape[y][x]);
            int e = x + 1;
            while (e < BOX_W && shape[y][e] == shape[y][x])
                e++;
            if (k && *k)
                ap_fill((qrect){ (int16_t)(y0 + y), (int16_t)(x0 + x), (int16_t)(y0 + y + 1), (int16_t)(x0 + e) },
                        colors[k - keys]);
            x = e;
        }
}

/* The Apple menu's title outside a theme: the bar's white, or black when
 * it's selected, under the icon (inverting would turn its colours). */
static void plain_apple_title(qrect r, bool selected)
{
    static const uint16_t white[3] = { 0xFFFF, 0xFFFF, 0xFFFF }, black[3] = { 0, 0, 0 };
    ap_fill(r, selected ? black : white);
    draw_apple_icon(r);
}

/* A title in the bar in the theme: its background, selected or not, and
 * its text. */
static void themed_title(int i, bool selected)
{
    gaddr mh = menu_at(i);
    qrect r = title_rect(i);
    bool on = (MenuInfo_enableFlags(menu_ptr(mh)) & 1) != 0;
    thme_menu_title((qrect){ 0, 0, (int16_t)mbar_height(), (int16_t)g_screen_width }, r, selected, on);
    if (apple_title(mh))
        draw_apple_icon(r);
    else
        draw_text_colored(r.left + 7, title_baseline(), title_of(mh), !on ? 33 : selected ? 32 : 31);
}

/* A title in a Kaleidoscope 1.x scheme's colours (false: no such scheme):
 * its background, selected or not, and its text. */
static bool scheme_title(int i, bool selected)
{
    gaddr mh = menu_at(i);
    qrect r = title_rect(i);
    uint16_t c[3];
    if (themed() || !theme_menu_text(selected ? 1 : 0, (MenuInfo_enableFlags(menu_ptr(mh)) & 1) != 0, c) ||
        !theme_menu_title(r, selected))
        return false;
    if (apple_title(mh)) {
        draw_apple_icon(r);
        return true;
    }
    qd_set_fg_override(c);
    draw_text_at(r.left + 7, title_baseline(), title_of(mh));
    qd_set_fg_override(NULL);
    return true;
}

static bool scheme_menus(void)
{
    uint16_t c[3];
    return !themed() && theme_menu_text(0, true, c);
}

static void dim_rect(qrect r)
{
    hrgn g;
    hrgn_init(&g);
    hrgn_rect(&g, r);
    qd_fill_region(qd_port(), &g, qd_pat_gray, patBic);
    hrgn_free(&g);
}

/* MenusLib's SetMenuBarSkipDrawCount: that many DrawMenuBars passed over
 * (a program about to change its menus several times). */
static int skip_draws;
void menu_skip_draws(int n) { skip_draws = n > 0 ? n : 0; }

/* ---- The Application menu (PLAN.md M21 phase 2) ----
 * In a menu bar the Menu Manager draws (the host asks for it: a run on
 * the whole screen), System 7's Application menu at the bar's right: a
 * small application icon; Hide, Hide Others, Show All and the processes,
 * each run its own host process (process.c).  It is not in the menu list:
 * programs walking theirs never see it, and its choices are the Process
 * Manager's, never the program's. */
enum { APP_MENU_ID = -16489, APP_W = 28 };
BB_HOST static bool app_menu_on;

void machine_set_application_menu(bool on) { app_menu_on = on; }
bool menu_application_menu_shown(void) { return app_menu_on && mbar_height() > 0; }

static qrect app_title_rect(void)
{
    return (qrect){ 0, (int16_t)(g_screen_width - APP_W - 4), (int16_t)(mbar_height() - 1), (int16_t)(g_screen_width - 4) };
}

/* Where the bar's titles must stop (a clock goes left of the menu). */
int menu_bar_right(void) { return menu_application_menu_shown() ? app_title_rect().left : g_screen_width; }

/* Its title: a small application icon (a diamond, the generic one), or
 * inverted while the menu is down. */
static void draw_app_title(bool selected)
{
    if (!menu_application_menu_shown())
        return;
    qrect r = app_title_rect();
    gaddr saved;
    with_wmgr_port(&saved);
    int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
    tb_PenNormal();
    tb_MoveTo((int16_t)(cx - 7), (int16_t)cy);
    tb_LineTo((int16_t)cx, (int16_t)(cy - 7));
    tb_LineTo((int16_t)(cx + 7), (int16_t)cy);
    tb_LineTo((int16_t)cx, (int16_t)(cy + 7));
    tb_LineTo((int16_t)(cx - 7), (int16_t)cy);
    tb_MoveTo((int16_t)(cx - 3), (int16_t)cy);
    tb_LineTo((int16_t)(cx + 3), (int16_t)cy);
    if (selected) {
        hrgn t;
        hrgn_init(&t);
        hrgn_rect(&t, r);
        qd_fill_region(qd_port(), &t, qd_pat_black, patXor);
        hrgn_free(&t);
    }
    tb_SetPort(saved);
}

/* The menu, made when it is pulled down. */
static gaddr app_menu_make(void)
{
    uint8_t names[32][32];
    int front = 0;
    int n = process_app_menu(names, 32, &front);
    gaddr title = tb_NewPtr(2, false, true), item = tb_NewPtr(256, false, true);
    wr8(title, 1);
    wr8(title + 1, 0x14); /* the Apple menu's mark, never shown */
    gaddr mh = tb_NewMenu(APP_MENU_ID, title);
    pstr_from_c(item, "x;Hide Others;Show All;(-");
    tb_AppendMenu(mh, item);
    uint8_t hide[64] = "\005Hide ";
    uint8_t len = n ? names[0][0] : 0;
    memcpy(hide + 6, names[0] + 1, len);
    hide[0] = (uint8_t)(5 + len);
    gput(item, hide, (uint32_t)hide[0] + 1);
    tb_SetMenuItemText(mh, 1, item);
    for (int i = 0; i < n; i++) {
        pstr_from_c(item, "x");
        tb_AppendMenu(mh, item);
        gput(item, names[i], (uint32_t)names[i][0] + 1);
        tb_SetMenuItemText(mh, (int16_t)(5 + i), item);
        if (front == i + 1)
            tb_CheckItem(mh, (int16_t)(5 + i), 1);
    }
    tb_DisposePtr(title);
    tb_DisposePtr(item);
    return mh;
}

void tb_DrawMenuBar(void)
{
    display_menus_changed();
    if (!rd32(LM_WMgrPort) || !mlist())
        return;
    if (skip_draws) {
        skip_draws--;
        return;
    }
    gaddr saved;
    with_wmgr_port(&saved);
    layout_titles();
    int h = mbar_height();
    hrgn bar;
    hrgn_init(&bar);
    hrgn round;
    hrgn_init(&round);
    if (themed()) {
        hrgn_free(&bar);
        hrgn_free(&round);
        thme_menu_bar((qrect){ 0, 0, (int16_t)h, (int16_t)g_screen_width });
        int n = nmenus();
        int16_t hil = (int16_t)rd16(LM_TheMenu);
        for (int i = 0; i < n; i++)
            themed_title(i, hil && MenuInfo_menuID(menu_ptr(menu_at(i))) == hil);
        draw_app_title(false);
        os9tbx_draw_clock();
        tb_SetPort(saved);
        return;
    }
    if (theme_menu_bar((qrect){ 0, 0, (int16_t)h, (int16_t)g_screen_width })) { /* a Kaleidoscope scheme's */
        hrgn_free(&bar);
        hrgn_free(&round);
        int n = nmenus();
        int16_t hil = (int16_t)rd16(LM_TheMenu);
        for (int i = 0; i < n; i++)
            scheme_title(i, hil && MenuInfo_menuID(menu_ptr(menu_at(i))) == hil);
        draw_app_title(false);
        os9tbx_draw_clock();
        tb_SetPort(saved);
        return;
    }
    hrgn_rect(&bar, (qrect){ 0, 0, (int16_t)(h - 1), (int16_t)g_screen_width });
    qd_rrect_region(&round, (qrect){ 0, 0, (int16_t)g_screen_height, (int16_t)g_screen_width }, 16, 16);
    hrgn_op(&bar, &bar, &round, RGN_SECT);
    qd_fill_region(qd_port(), &bar, qd_pat_white, patCopy);
    hrgn_rect(&bar, (qrect){ (int16_t)(h - 1), 0, (int16_t)h, (int16_t)g_screen_width });
    qd_fill_region(qd_port(), &bar, qd_pat_black, patCopy);
    hrgn_free(&bar);
    hrgn_free(&round);
    int n = nmenus();
    for (int i = 0; i < n; i++) {
        gaddr mh = menu_at(i);
        qrect r = title_rect(i);
        if (apple_title(mh))
            plain_apple_title(r, false);
        else
            draw_text_at(r.left + 7, title_baseline(), title_of(mh));
        if (!(MenuInfo_enableFlags(menu_ptr(mh)) & 1))
            dim_rect(r);
    }
    draw_app_title(false);
    os9tbx_draw_clock();
    int16_t hil = (int16_t)rd16(LM_TheMenu);
    if (hil) {
        for (int i = 0; i < n; i++)
            if (MenuInfo_menuID(menu_ptr(menu_at(i))) == hil && apple_title(menu_at(i)))
                plain_apple_title(title_rect(i), true);
            else if (MenuInfo_menuID(menu_ptr(menu_at(i))) == hil) {
                hrgn t;
                hrgn_init(&t);
                hrgn_rect(&t, title_rect(i));
                qd_fill_region(qd_port(), &t, qd_pat_black, patXor);
                hrgn_free(&t);
            }
    }
    tb_SetPort(saved);
}

void tb_InvalMenuBar(void) { tb_DrawMenuBar(); }

static void invert_title(int16_t mid)
{
    int n = nmenus();
    for (int i = 0; i < n; i++) {
        if (MenuInfo_menuID(menu_ptr(menu_at(i))) != mid)
            continue;
        gaddr saved;
        with_wmgr_port(&saved);
        if (themed()) { /* drawn selected, or not, rather than inverted */
            themed_title(i, (int16_t)rd16(LM_TheMenu) != mid);
            tb_SetPort(saved);
            continue;
        }
        if (scheme_title(i, (int16_t)rd16(LM_TheMenu) != mid)) {
            tb_SetPort(saved);
            continue;
        }
        if (apple_title(menu_at(i))) {
            plain_apple_title(title_rect(i), (int16_t)rd16(LM_TheMenu) != mid);
            tb_SetPort(saved);
            continue;
        }
        hrgn t;
        hrgn_init(&t);
        hrgn_rect(&t, title_rect(i));
        qd_fill_region(qd_port(), &t, qd_pat_black, patXor);
        hrgn_free(&t);
        tb_SetPort(saved);
    }
}

void tb_HiliteMenu(int16_t mid)
{
    int16_t cur = (int16_t)rd16(LM_TheMenu);
    if (cur == mid)
        return;
    if (cur)
        invert_title(cur);
    if (mid)
        invert_title(mid);
    wr16(LM_TheMenu, (uint16_t)mid);
}

void tb_FlashMenuBar(int16_t mid)
{
    static int16_t flashed; /* a theme draws titles, not inverts them: which one is lit */
    if (mid && (themed() || scheme_menus())) {
        int n = nmenus();
        for (int i = 0; i < n; i++)
            if (MenuInfo_menuID(menu_ptr(menu_at(i))) == mid) {
                gaddr saved;
                with_wmgr_port(&saved);
                if (themed())
                    themed_title(i, flashed != mid);
                else
                    scheme_title(i, flashed != mid);
                tb_SetPort(saved);
            }
        flashed = flashed == mid ? 0 : mid;
        return;
    }
    if (mid)
        invert_title(mid);
}

void tb_SetMenuFlash(int16_t i) { wr16(LM_MenuFlash, (uint16_t)i); }

/* ---------------------------------------------------------------------- */
/* The standard MDEF */

/* The classic MDEF's submenu arrow: a black triangle pointing right, 5
 * wide and 9 high, centred on y, in the pen's colour. */
static void submenu_arrow(int x, int y)
{
    for (int i = 0; i < 5; i++) {
        tb_MoveTo((int16_t)(x + i), (int16_t)(y - 4 + i));
        tb_LineTo((int16_t)(x + i), (int16_t)(y + 4 - i));
    }
}

/* Where a menu goes on the screen: the bottom of its rectangle no lower
 * than the screen's (leaving its shadow on it), the rest of a taller menu
 * reached by scrolling. */
static int screen_bottom(void) { return g_screen_height - 2; }

/* The bottom of a menu shown from top down: its own, or for one taller
 * than the screen the most whole items that fit (so they line up with
 * the arrows as it scrolls). */
static int menu_bottom(gaddr mh, int top)
{
    int h = MenuInfo_menuHeight(menu_ptr(mh));
    if (top + h <= screen_bottom())
        return top + h;
    int ih = layout_of(mh).item_h;
    return top + (screen_bottom() - top) / ih * ih;
}

/* A pop-up menu with item at top, left (PopUpMenuSelect's, the MDEF's
 * mPopUpMsg): kept on the screen, below the menu bar, as the MDEF placed
 * it (a contextual menu at the screen's right edge, a pop-up near its
 * bottom); one taller than the screen fills it from the bar down, its
 * item still at top as far as scrolling allows.  *origin is its first
 * item's top (TopMenuItem). */
static qrect menu_popup_place(gaddr mh, int top, int left, int item, int *origin)
{
    gaddr mp = menu_ptr(mh);
    item_layout L = layout_of(mh);
    int t = top - (item > 0 && item <= tb_CountMItems(mh) ? item_top(mh, item, &L) : 0);
    int w = MenuInfo_menuWidth(mp), h = MenuInfo_menuHeight(mp), l = left;
    if (l + w + 2 > g_screen_width)
        l = g_screen_width - w - 2;
    if (l < 1)
        l = 1;
    int lo = mbar_height() + 1, hi = screen_bottom();
    if (h > hi - lo) {
        hi = menu_bottom(mh, lo);
        int o = t > lo ? lo : t;
        *origin = o + h < hi ? hi - h : o;
        return (qrect){ (int16_t)lo, (int16_t)l, (int16_t)hi, (int16_t)(l + w) };
    }
    if (t + h > hi)
        t = hi - h;
    if (t < lo)
        t = lo;
    *origin = t;
    return (qrect){ (int16_t)t, (int16_t)l, (int16_t)(t + h), (int16_t)(l + w) };
}

/* A menu taller than the screen scrolls, as System 7's did: the Menu
 * Manager gives the MDEF a rectangle that ends at the screen's bottom and
 * sets TopMenuItem to where the first item's top is (above the rectangle
 * once it has scrolled) and AtMenuBottom to where the last item's bottom
 * is.  Ours believes them when they describe this menu in this rectangle
 * (a program calling the MDEF itself may not have set them). */
static int items_origin(gaddr mh, qrect r)
{
    int top = (int16_t)rd16(LM_TopMenuItem), bottom = (int16_t)rd16(LM_AtMenuBottom);
    if (top <= r.top && bottom >= r.bottom && bottom - top == MenuInfo_menuHeight(menu_ptr(mh)))
        return top;
    return r.top;
}

static bool scrolled_up(gaddr mh, qrect r) { return items_origin(mh, r) < r.top; }

static bool more_below(gaddr mh, qrect r)
{
    return items_origin(mh, r) + MenuInfo_menuHeight(menu_ptr(mh)) > r.bottom;
}

/* The arrow in the first or last item's place while there is more of the
 * menu above or below: a small black triangle, pointing the way it goes. */
static void scroll_arrow(qrect r, const item_layout *L, bool up, bool th, bool k)
{
    qrect slot = up ? (qrect){ r.top, r.left, (int16_t)(r.top + L->item_h), r.right }
                    : (qrect){ (int16_t)(r.bottom - L->item_h), r.left, r.bottom, r.right };
    bool drawn = th ? thme_menu_background(slot, menu_kind) : k && theme_menu_background(slot);
    if (!drawn) {
        gaddr sr = tb_NewPtr(8, false, false);
        qrect_put(sr, slot);
        tb_EraseRect(sr);
        tb_DisposePtr(sr);
    }
    int cx = (r.left + r.right) / 2, y0 = slot.top + (L->item_h - 5) / 2;
    for (int i = 0; i < 5; i++) {
        int y = up ? y0 + 4 - i : y0 + i;
        tb_MoveTo((int16_t)(cx - 4 + i), (int16_t)y);
        tb_LineTo((int16_t)(cx + 4 - i), (int16_t)y);
    }
}

static void mdef_draw(gaddr mh, qrect r, int hilite_item)
{
    gaddr port = qd_port();
    /* SetMenuFont's font, while the menu is drawn. */
    menu_extra *mx = menu_extras(mh, false);
    int16_t old_font = GrafPort_txFont(port), old_size = GrafPort_txSize(port);
    if (mx && (mx->font || mx->size)) {
        GrafPort_set_txFont(port, mx->font);
        if (mx->size)
            GrafPort_set_txSize(port, (int16_t)mx->size);
    }
    gaddr rr = tb_NewPtr(8, false, false);
    qrect_put(rr, r);
    bool th = themed();
    bool k = !th && theme_menu_background(r); /* a Kaleidoscope scheme's colours */
    if (!k && (!th || !thme_menu_background(r, menu_kind)))
        tb_EraseRect(rr);
    int n = tb_CountMItems(mh);
    item_layout L = layout_of(mh);
    /* Drawn inside the rectangle: a scrolled menu's items above and below
     * it are not on the screen. */
    gaddr clip = tb_NewRgn();
    tb_GetClip(clip);
    tb_ClipRect(rr);
    int top = items_origin(mh, r);
    for (int i = 1; i <= n; i++, top += item_h(mh, i - 1, &L)) {
        if (top >= r.bottom)
            break;
        if (top + item_h(mh, i, &L) <= r.top)
            continue;
        gaddr it = item_addr(mh, i);
        int nl = rd8(it);
        qrect ir = { (int16_t)top, r.left, (int16_t)(top + item_h(mh, i, &L)), r.right };
        if (th) {
            if (nl > 0 && rd8(it + 1) == '-') {
                thme_menu_separator(ir);
                continue;
            }
            uint8_t mark = rd8(it + 1 + nl + 2), key = rd8(it + 1 + nl + 1), style = rd8(it + 1 + nl + 3);
            bool sel = i == hilite_item, on = item_enabled(mh, i);
            thme_menu_item(ir, sel, on, key == 0x1B);
            int color = !on ? 36 : sel ? 35 : 34;
            int ih = ir.bottom - ir.top, room = icon_room(mh, i), dv = (ih - L.item_h) / 2;
            draw_item_icon(mh, i, r.left + L.text_x, top, ih, on);
            GrafPort_set_txFace(port, style);
            draw_text_colored(r.left + L.text_x + room, top + dv + L.base, it, color);
            GrafPort_set_txFace(port, 0);
            uint16_t c[3] = { 0, 0, 0 };
            ap_text_rgb(color, c);
            qd_set_fg_override(c);
            if (mark && key != 0x1B) {
                tb_MoveTo((int16_t)(r.left + L.text_x - 8 - qd_text_width(port, &mark, 1)), (int16_t)(top + dv + L.base));
                tb_DrawChar(mark);
            }
            if (key >= 0x20) {
                tb_MoveTo((int16_t)(r.right - L.key_x), (int16_t)(top + dv + L.base));
                tb_DrawChar(0x11); /* command symbol */
                tb_DrawChar(key);
            }
            qd_set_fg_override(NULL);
            continue;
        }
        if (nl > 0 && rd8(it + 1) == '-' && k && theme_menu_divider(ir))
            continue;
        if (nl > 0 && rd8(it + 1) == '-') { /* divider */
            hrgn line;
            hrgn_init(&line);
            hrgn_rect(&line, (qrect){ (int16_t)(top + 8), r.left, (int16_t)(top + 9), r.right });
            qd_fill_region(port, &line, qd_pat_gray, patCopy);
            hrgn_free(&line);
            continue;
        }
        uint8_t mark = rd8(it + 1 + nl + 2), key = rd8(it + 1 + nl + 1), style = rd8(it + 1 + nl + 3);
        uint16_t kc[3];
        bool kt = k && theme_menu_text(i == hilite_item ? 3 : 2, item_enabled(mh, i), kc);
        if (kt) {
            if (i == hilite_item) /* the rest are on the menu's background */
                theme_menu_item(ir, true);
            qd_set_fg_override(kc);
        }
        int ih = ir.bottom - ir.top, dv = (ih - L.item_h) / 2;
        draw_item_icon(mh, i, r.left + 15, top, ih, true); /* dimmed below with the rest */
        GrafPort_set_txFace(port, style);
        draw_text_at(r.left + 15 + icon_room(mh, i), top + dv + 12, it);
        GrafPort_set_txFace(port, 0);
        /* A submenu's item has the key $1B and the submenu's ID for a
         * mark, and the arrow at its right. */
        if (mark && key != 0x1B) {
            tb_MoveTo((int16_t)(r.left + 2), (int16_t)(top + dv + 12));
            tb_DrawChar(mark);
        }
        if (key == 0x1B)
            submenu_arrow(r.right - 14, top + ih / 2);
        else if (key >= 0x20) {
            tb_MoveTo((int16_t)(r.right - 24), (int16_t)(top + dv + 12));
            tb_DrawChar(0x11); /* command symbol */
            tb_DrawChar(key);
        }
        if (kt) {
            qd_set_fg_override(NULL);
            continue;
        }
        if (!item_enabled(mh, i))
            dim_rect(ir);
        if (i == hilite_item) {
            hrgn h;
            hrgn_init(&h);
            hrgn_rect(&h, ir);
            qd_fill_region(port, &h, qd_pat_black, patXor);
            hrgn_free(&h);
        }
    }
    if (scrolled_up(mh, r))
        scroll_arrow(r, &L, true, th, k);
    if (more_below(mh, r))
        scroll_arrow(r, &L, false, th, k);
    tb_SetClip(clip);
    tb_DisposeRgn(clip);
    tb_DisposePtr(rr);
    GrafPort_set_txFont(port, old_font);
    GrafPort_set_txSize(port, old_size);
}

/* The mouse in a scrolling menu's arrow (or below the menu, at the
 * screen's bottom, or above a pop-up menu, under the menu bar): the menu
 * scrolls an item's height that way and nothing is chosen.  Tracking
 * asks once a tick, so it scrolls an item a tick. */
static bool menu_scroll(gaddr mh, qrect r, int h, int v, const item_layout *L)
{
    if (h < r.left || h >= r.right || v < mbar_height())
        return false;
    int origin = items_origin(mh, r), height = MenuInfo_menuHeight(menu_ptr(mh)), to = origin;
    if (origin < r.top && v < r.top + L->item_h)
        to = origin + L->item_h > r.top ? r.top : origin + L->item_h;
    else if (origin + height > r.bottom && v >= r.bottom - L->item_h)
        to = origin - L->item_h < r.bottom - height ? r.bottom - height : origin - L->item_h;
    if (to == origin)
        return false;
    wr16(LM_TopMenuItem, (uint16_t)to);
    wr16(LM_AtMenuBottom, (uint16_t)(to + height));
    mdef_draw(mh, r, 0);
    return true;
}

/* MDEF 0: PROCEDURE (message, theMenu, VAR menuRect, hitPt, VAR whichItem). */
void mdef0_native(cpu68k *c, uint16_t tw)
{
    uint32_t ret = cpu_pop32(c);
    gaddr which = cpu_pop32(c);
    uint32_t hit = cpu_pop32(c);
    gaddr rect = cpu_pop32(c);
    gaddr mh = cpu_pop32(c);
    int16_t msg = (int16_t)cpu_pop16(c);
    menu_standard_mdef(msg, mh, rect, hit, which);
    cpu_push32(c, ret);
}

/* The standard MDEF's body (MenusLib exports it as StandardMDEF). */
void menu_standard_mdef(int16_t msg, gaddr mh, gaddr rect, uint32_t hit, gaddr which)
{
    qrect r = qrect_get(rect);
    switch (msg) {
    case mDrawMsg:
        mdef_draw(mh, r, 0);
        break;
    case mChooseMsg: {
        int item = 0;
        int16_t h = pt_h(hit), v = pt_v(hit);
        item_layout L = layout_of(mh);
        if (menu_scroll(mh, r, h, v, &L)) {
            wr16(which, 0);
            break;
        }
        bool arrows = (scrolled_up(mh, r) && v < r.top + L.item_h) || (more_below(mh, r) && v >= r.bottom - L.item_h);
        if (h >= r.left && h < r.right && v >= r.top && v < r.bottom && !arrows) {
            int n = tb_CountMItems(mh), top = items_origin(mh, r);
            for (int i = 1; i <= n && !item; top += item_h(mh, i, &L), i++)
                if (v < top + item_h(mh, i, &L))
                    item = i;
        }
        if (item) {
            gaddr it = item_addr(mh, item);
            if (!it || !item_enabled(mh, item) || (rd8(it) && rd8(it + 1) == '-'))
                item = 0;
        }
        int old = (int16_t)rd16(which);
        if (item != old)
            mdef_draw(mh, r, item);
        wr16(which, (uint16_t)item);
        break;
    }
    case mSizeMsg: /* not CalcMenuSize: a program's MDEF may pass its own messages on to ours */
        if (mh && rd32(mh))
            standard_size(mh);
        break;
    case mPopUpMsg: {
        /* The rectangle of a pop-up menu with item *which at hitPt's top
         * and left, and its first item's top in TopMenuItem. */
        int origin;
        qrect box = menu_popup_place(mh, pt_v(hit), pt_h(hit), (int16_t)rd16(which), &origin);
        qrect_put(rect, box);
        wr16(LM_TopMenuItem, (uint16_t)origin);
        wr16(LM_AtMenuBottom, (uint16_t)(origin + MenuInfo_menuHeight(menu_ptr(mh))));
        break;
    }
    default:
        break;
    }
}

static void call_mdef(gaddr mh, int16_t msg, qrect r, uint32_t hit, gaddr which)
{
    gaddr proc = menu_proc(mh);
    if (!proc || !rd32(proc))
        return;
    gaddr rect = mm_scratch_ptr(8, false);
    qrect_put(rect, r);
    cpu68k *c = g_cpu;
    uint32_t sp = c->a[7];
    cpu_push16(c, (uint16_t)msg);
    cpu_push32(c, mh);
    cpu_push32(c, rect);
    cpu_push32(c, hit);
    cpu_push32(c, which);
    /* Locked while it runs, then as the program had it. */
    int8_t state = tb_HGetState(proc);
    tb_HLock(proc);
    guest_call_defproc(rd32(proc));
    tb_HSetState(proc, state);
    guest_result(sp, 0); /* whatever it took off */
    tb_DisposePtr(rect);
}

/* An item's rectangle in its menu (AppearanceLib's GetMenuItemBounds),
 * the menu's top left at 0,0, as the standard MDEF lays it out. */
bool menu_item_bounds(gaddr mh, int item, qrect *out)
{
    if (!mh || !rd32(mh) || item < 1 || item > tb_CountMItems(mh))
        return false;
    item_layout L = layout_of(mh);
    int top = item_top(mh, item, &L);
    *out = (qrect){ (int16_t)top, 0, (int16_t)(top + item_h(mh, item, &L)), MenuInfo_menuWidth(menu_ptr(mh)) };
    return true;
}

/* The menu bar's right end, where a clock goes. */
int menu_bar_titles_end(void)
{
    if (!mlist())
        return 0;
    layout_titles();
    return (int16_t)rd16(rd32(mlist()) + 2);
}

/* MenusLib's CallMenuDef(menu, message, &menuRect, hitPt, &whichItem):
 * the menu's definition, whichever it is. */
void menu_call_def(gaddr mh, int16_t msg, gaddr rect, uint32_t hit, gaddr which)
{
    gaddr proc = menu_proc(mh);
    if (!proc || !rd32(proc))
        return;
    cpu68k *c = g_cpu;
    gaddr sp0 = c->a[7];
    cpu_push16(c, (uint16_t)msg);
    cpu_push32(c, mh);
    cpu_push32(c, rect);
    cpu_push32(c, hit);
    cpu_push32(c, which);
    int8_t state = tb_HGetState(proc);
    tb_HLock(proc);
    guest_call_defproc(rd32(proc));
    guest_result(sp0, 0);
    tb_HSetState(proc, state);
}

/* ---------------------------------------------------------------------- */
/* The menu bar's definition: the standard MBDF's messages (MenusLib's
 * StandardMBDF and CallMenuBar), on the bar drawn here.  A menu is named
 * by its offset in the menu list, 6 bytes to an entry after the header. */

enum { kMenuBarDraw, kMenuBarHit, kMenuBarCalc, kMenuBarInit, kMenuBarDispose, kMenuBarHilite, kMenuBarHeight,
       kMenuBarSave, kMenuBarRestore, kMenuBarRect, kMenuBarSaveAlt, kMenuBarResetAlt, kMenuBarMenuRgn };

static struct {
    int16_t offset;
    qrect r;
    uint32_t *bits;
} mbdf_saved[8];
static int nmbdf_saved;
static gaddr mbdf_rect;

static uint32_t *save_bits(qrect r);
static void restore_bits(qrect r, uint32_t *buf);

static void mbdf_reset(void)
{
    for (int i = 0; i < nmbdf_saved; i++)
        bb_free(mbdf_saved[i].bits);
    nmbdf_saved = 0;
    mbdf_rect = 0;
    skip_draws = 0;
}

static int menu_of_offset(int offset)
{
    int i = (offset - 6) / 6;
    return offset >= 6 && (offset - 6) % 6 == 0 && i < nmenus() ? i : -1;
}

/* MBDF 0, the System's menu bar definition, for programs that get it and
 * call it themselves: FUNCTION (selector, message, param1: INTEGER;
 * param2: LONGINT): LONGINT.  SuperPaint 3 asks it for the bar's height
 * (it found no MBDF and jumped through a nil handle). */
void mbdf0_native(cpu68k *c, uint16_t tw)
{
    uint32_t ret = cpu_pop32(c);
    int32_t param2 = (int32_t)cpu_pop32(c);
    int16_t param1 = (int16_t)cpu_pop16(c);
    int16_t msg = (int16_t)cpu_pop16(c);
    cpu_pop16(c); /* the selector (variant) */
    wr32(c->a[7], (uint32_t)menu_standard_mbdf(msg, param1, param2));
    cpu_push32(c, ret);
}

int32_t menu_standard_mbdf(int16_t msg, int16_t param1, int32_t param2)
{
    if (!mlist())
        return 0;
    switch (msg) {
    case kMenuBarDraw:
        tb_DrawMenuBar();
        return 0;
    case kMenuBarHit: {
        int16_t h = pt_h((uint32_t)param2), v = pt_v((uint32_t)param2);
        if (v < 0 || v >= mbar_height() || h < 0 || h >= g_screen_width)
            return -1;
        layout_titles();
        for (int i = 0; i < nmenus(); i++) {
            qrect t = title_rect(i);
            if (h >= t.left && h < t.right)
                return 6 + i * 6;
        }
        return 0;
    }
    case kMenuBarCalc:
        layout_titles();
        return 0;
    case kMenuBarHilite: {
        int i = menu_of_offset((int16_t)(param2 & 0xFFFF));
        if (i < 0)
            tb_HiliteMenu(0);
        else
            tb_HiliteMenu(param2 >> 16 ? MenuInfo_menuID(menu_ptr(menu_at(i))) : 0);
        return 0;
    }
    case kMenuBarHeight:
        return mbar_height();
    case kMenuBarSave: {
        /* The screen under a menu about to be drawn in param2's rectangle,
         * its shadow and frame. */
        if (nmbdf_saved == 8 || !param2)
            return 0;
        qrect r = menu_area(qrect_get((gaddr)param2), 0);
        if (qrect_empty(r))
            return 0;
        mbdf_saved[nmbdf_saved].offset = param1;
        mbdf_saved[nmbdf_saved].r = r;
        mbdf_saved[nmbdf_saved++].bits = save_bits(r);
        return 0;
    }
    case kMenuBarRestore:
        /* The last saved, put back. */
        if (nmbdf_saved) {
            nmbdf_saved--;
            restore_bits(mbdf_saved[nmbdf_saved].r, mbdf_saved[nmbdf_saved].bits);
        }
        return 0;
    case kMenuBarRect: {
        /* The rectangle a menu (param2's offset, or param1's) is drawn in,
         * below its title. */
        int i = menu_of_offset(param1 ? param1 : (int16_t)param2);
        if (i < 0)
            return 0;
        if (!mbdf_rect)
            mbdf_rect = tb_NewPtr(8, true, true);
        layout_titles();
        gaddr mp = menu_ptr(menu_at(i));
        qrect t = title_rect(i);
        qrect_put(mbdf_rect, (qrect){ (int16_t)mbar_height(), t.left, (int16_t)menu_bottom(menu_at(i), mbar_height()),
                                      (int16_t)(t.left + MenuInfo_menuWidth(mp)) });
        return (int32_t)mbdf_rect;
    }
    case kMenuBarMenuRgn: {
        /* The bar's region, in param2's region. */
        if (!param2)
            return 0;
        hrgn g;
        hrgn_init(&g);
        hrgn_rect(&g, (qrect){ 0, 0, (int16_t)mbar_height(), (int16_t)g_screen_width });
        rgn_write((gaddr)param2, &g);
        hrgn_free(&g);
        return param2;
    }
    default:
        return 0;
    }
}

/* ---------------------------------------------------------------------- */
/* Choosing */

static int32_t last_choice;

/* Save and restore the screen under a pulled-down menu: only what is on
 * the screen, not the memory round it (a menu's area past an edge). */
static bool on_screen(int x, int y) { return x >= 0 && y >= 0 && x < g_screen_width && y < g_screen_height; }

static uint32_t *save_bits(qrect r)
{
    int w = r.right - r.left, h = r.bottom - r.top;
    uint32_t *buf = bb_malloc((size_t)w * (size_t)h * sizeof *buf, BB_BYTES);
    pixdst d = qd_port_pixels(rd32(LM_WMgrPort));
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            if (on_screen(r.left + x, r.top + y))
                buf[(size_t)y * (size_t)w + (size_t)x] = get_px(&d, r.left + x, r.top + y);
    return buf;
}

static void restore_bits(qrect r, uint32_t *buf)
{
    int w = r.right - r.left, h = r.bottom - r.top;
    pixdst d = qd_port_pixels(rd32(LM_WMgrPort));
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            if (on_screen(r.left + x, r.top + y))
                put_px(&d, r.left + x, r.top + y, buf[(size_t)y * (size_t)w + (size_t)x]);
    bb_free(buf);
}

/* A choice made in the host's menu bar: valid only if still there and
 * enabled now that the app has had its chance to adjust its menus.  (An
 * item deleted then leaves its enable bit behind: Internet Bolo Buddy's
 * Spy menu drops a closed window's item at the click, and taking the
 * choice anyway had it select the window it had disposed of.) */
static int32_t host_choice(void)
{
    int32_t c = display_take_menu_choice();
    if (!c)
        return -1;
    int16_t id = (int16_t)(c >> 16), item = (int16_t)(c & 0xFFFF);
    gaddr mh = tb_GetMenuHandle(id);
    if (!mh || item < 1 || item > tb_CountMItems(mh) || !item_enabled(mh, item))
        return 0;
    tb_HiliteMenu(id);
    return c;
}

bool display_menu_tracking_wait(void);

/* The menus open while MenuSelect or PopUpMenuSelect tracks the mouse:
 * the one pulled down or popped up, then the submenus opened from its
 * items, each beside its item. */
enum { MAX_LEVELS = 6 };
typedef struct {
    gaddr mh, which;
    qrect box, area;
    uint32_t *under;
    int16_t top_item, at_bottom; /* its TopMenuItem and AtMenuBottom: how far it has scrolled */
} menu_level;

/* An item's submenu ID: the mark, or the whole ID SetMenuItemHierarchicalID
 * kept when it wouldn't fit (and the mark still holds its low byte). */
static int16_t hier_id_of(gaddr mh, int item)
{
    gaddr it = item_addr(mh, item);
    int nl = rd8(it);
    if (rd8(it + 1 + nl + 1) != 0x1B)
        return 0;
    uint8_t mark = rd8(it + 1 + nl + 2);
    item_extra *e = item_extras(mh, item, false);
    return e && e->hier_id && (uint8_t)e->hier_id == mark ? e->hier_id : mark;
}

/* The submenu an item opens: its key equivalent $1B, its mark the
 * submenu's ID, the submenu in the menu list (InsertMenu(menu, -1)). */
static gaddr item_submenu(gaddr mh, int item)
{
    if (!mh || !rd32(mh) || item < 1 || item > tb_CountMItems(mh))
        return 0;
    int16_t id = hier_id_of(mh, item);
    if (!id || !item_enabled(mh, item))
        return 0;
    gaddr sub = tb_GetMenuHandle(id);
    return sub && sub != mh && rd32(sub) ? sub : 0;
}

static bool in_box(qrect b, uint32_t m)
{
    int16_t h = pt_h(m), v = pt_v(m);
    return h >= b.left && h < b.right && v >= b.top && v < b.bottom;
}

/* A level's menu shown in box, its first item's top at origin (above the
 * box when the menu is taller than the screen and scrolls). */
static void level_place(menu_level *L, gaddr mh, qrect box, int origin)
{
    *L = (menu_level){ .mh = mh, .box = box, .top_item = (int16_t)origin,
                       .at_bottom = (int16_t)(origin + MenuInfo_menuHeight(menu_ptr(mh))) };
}

/* A message to a level's MDEF, with TopMenuItem and AtMenuBottom as that
 * menu has them (each open menu scrolls on its own). */
static void level_mdef(menu_level *L, int16_t msg, uint32_t hit)
{
    wr16(LM_TopMenuItem, (uint16_t)L->top_item);
    wr16(LM_AtMenuBottom, (uint16_t)L->at_bottom);
    call_mdef(L->mh, msg, L->box, hit, L->which);
    L->top_item = (int16_t)rd16(LM_TopMenuItem);
    L->at_bottom = (int16_t)rd16(LM_AtMenuBottom);
}

/* A level's menu drawn in its box, the screen under it kept. */
static void level_show(menu_level *L, int kind)
{
    menu_kind = kind;
    L->area = menu_area(L->box, kind);
    L->under = save_bits(L->area);
    menu_frame(L->box, kind != 1);
    L->which = tb_NewPtr(2, false, true);
    level_mdef(L, mDrawMsg, 0);
    menu_kind = 0;
}

static void level_close(menu_level *L)
{
    if (L->under)
        restore_bits(L->area, L->under);
    L->under = NULL;
    if (L->which)
        tb_DisposePtr(L->which);
    L->which = 0;
}

/* Submenu sub of level p's item: beside the item at the menu's right,
 * its top with the item's, kept on the screen (to the menu's left when
 * there is no room at its right, as the Menu Manager did). */
static void open_submenu(menu_level *lv, int p, int item, gaddr sub)
{
    size_for_showing(sub);
    gaddr sp = menu_ptr(sub);
    int w = MenuInfo_menuWidth(sp), h = MenuInfo_menuHeight(sp);
    item_layout L = layout_of(lv[p].mh);
    int top = lv[p].top_item + item_top(lv[p].mh, item, &L), left = lv[p].box.right + 1;
    if (left + w + 2 > g_screen_width)
        left = lv[p].box.left - w - 2;
    if (left < 1)
        left = 1;
    if (top + h > screen_bottom())
        top = screen_bottom() - h;
    if (top < mbar_height() + 1)
        top = mbar_height() + 1;
    int bottom = menu_bottom(sub, top);
    level_place(&lv[p + 1], sub, (qrect){ (int16_t)top, (int16_t)left, (int16_t)bottom, (int16_t)(left + w) }, top);
    level_show(&lv[p + 1], 2);
}

/* One look at the mouse while levels 0..*depth-1 are open: the innermost
 * menu under it chooses, the submenu of the item it hilites opens and the
 * ones it no longer leads to close; outside all of them the innermost
 * menu's item is unhilited and the rest stay as they were. */
static void levels_track(menu_level *lv, int *depth, uint32_t m)
{
    int in = *depth - 1;
    while (in >= 0 && !in_box(lv[in].box, m))
        in--;
    bool outside = in < 0;
    if (outside)
        in = *depth - 1;
    level_mdef(&lv[in], mChooseMsg, m);
    if (outside)
        return;
    int item = (int16_t)rd16(lv[in].which);
    gaddr sub = item_submenu(lv[in].mh, item);
    bool keep = sub && *depth > in + 1 && lv[in + 1].mh == sub;
    while (*depth > in + (keep ? 2 : 1))
        level_close(&lv[--*depth]);
    if (sub && !keep && *depth < MAX_LEVELS) {
        open_submenu(lv, in, item, sub);
        ++*depth;
    }
}

/* What was chosen when the button came up: the innermost open menu's
 * hilited item, unless it only opens a submenu. */
static int32_t levels_choice(menu_level *lv, int depth)
{
    if (!depth)
        return 0;
    menu_level *L = &lv[depth - 1];
    int item = (int16_t)rd16(L->which);
    if (!item || item_submenu(L->mh, item))
        return 0;
    return ((int32_t)MenuInfo_menuID(menu_ptr(L->mh)) << 16) | item;
}

static void levels_close(menu_level *lv, int *depth, int from)
{
    while (*depth > from)
        level_close(&lv[--*depth]);
}

/* A choice from a desk accessory's menu goes to it through SystemMenu,
 * and the program is told nothing was chosen, as the Menu Manager did.
 * So do the program's Edit commands and Close while a desk accessory's
 * window is in front (da_front_edit), as System 7's DA Handler gave them:
 * programs of its time never pass them on with SystemEdit. */
static int32_t da_menu_choice(int32_t r)
{
    if (r && !amenu_choice(r))
        return 0; /* an Apple menu folder's item, opened */
    int16_t id = (int16_t)(r >> 16);
    if (r && da_front_edit(r))
        return 0;
    if (!r || id >= 0 || !da_menu_owner(id))
        return r;
    drv68k_system_menu(r);
    return 0;
}

static void levels_transient(menu_level *lv, int depth);

int32_t tb_MenuSelect(uint32_t p)
{
    da_edit_menu_update(); /* a desk accessory in front has an Edit menu */
    bool hosted = display_menu_tracking_wait(); /* a host menu is open: wait for it */
    int32_t chosen = host_choice();
    if (hosted && chosen < 0)
        chosen = 0; /* closed without a choice */
    if (chosen >= 0) {
        last_choice = chosen;
        return da_menu_choice(chosen);
    }
    gaddr saved;
    with_wmgr_port(&saved);
    layout_titles();
    int n = nmenus();
    int open = -1;
    gaddr app_mh = 0; /* the Application menu, while it is pulled down */
    menu_level lv[MAX_LEVELS];
    int depth = 0;
    int32_t result = 0;
    bool transient_up = false; /* a rootless host shows the menu over its windows */
    do {
        uint32_t m = ev_mouse_global();
        int16_t h = pt_h(m), v = pt_v(m);
        int title = -1;
        if (v >= 0 && v < mbar_height())
            for (int i = 0; i < n; i++) {
                qrect t = title_rect(i);
                if (h >= t.left && h < t.right)
                    title = i;
            }
        if (v >= 0 && v < mbar_height() && menu_application_menu_shown() && h >= app_title_rect().left &&
            h < app_title_rect().right)
            title = n; /* the Application menu */
        if (title >= 0 && title != open) {
            if (open >= 0) {
                levels_close(lv, &depth, 0); /* nothing was saved under a disabled menu's title */
                if (open == n)
                    draw_app_title(false);
                else
                    tb_HiliteMenu(0);
            }
            if (app_mh) {
                tb_DisposeMenu(app_mh);
                app_mh = 0;
            }
            open = title;
            gaddr mh = open == n ? (app_mh = app_menu_make()) : menu_at(open);
            size_for_showing(mh);
            if (open == n)
                draw_app_title(true);
            else
                tb_HiliteMenu(MenuInfo_menuID(menu_ptr(mh)));
            if (MenuInfo_enableFlags(menu_ptr(mh)) & 1) {
                gaddr mp = menu_ptr(mh);
                qrect t = open == n ? app_title_rect() : title_rect(open);
                /* Down to the screen's bottom at most: a taller menu scrolls. */
                qrect box = { (int16_t)mbar_height(), t.left, (int16_t)menu_bottom(mh, mbar_height()),
                              (int16_t)(t.left + MenuInfo_menuWidth(mp)) };
                if (open == n) { /* right-aligned with its title, on the screen */
                    box.right = t.right;
                    box.left = (int16_t)(t.right - MenuInfo_menuWidth(mp));
                }
                /* A theme's frame wider than the classic pixel starts under
                 * the title's left edge, as the classic one does, the menu
                 * inside it (Hi-Tech's and Gizmo's, four pixels in). */
                qrect e;
                if (themed() && thme_menu_extent(box, 0, &e) && e.left < box.left - 1) {
                    int dx = box.left - 1 - e.left;
                    box.left = (int16_t)(box.left + dx);
                    box.right = (int16_t)(box.right + dx);
                }
                /* MBarHook sees the menu's rectangle before it is drawn; a
                 * result other than zero abandons the choice. */
                if (rd32(LM_MBarHook)) {
                    cpu68k *c = g_cpu;
                    uint32_t sp = c->a[7];
                    gaddr r = tb_NewPtr(8, false, false);
                    qrect_put(r, box);
                    cpu_push32(c, r);
                    uint32_t d0 = hook_call(rd32(LM_MBarHook), 0, 0, sp);
                    tb_DisposePtr(r);
                    if (d0) {
                        tb_HiliteMenu(0);
                        open = -1;
                        break;
                    }
                }
                level_place(&lv[0], mh, box, box.top);
                level_show(&lv[0], 0);
                depth = 1;
                appearance_sound(fourcc("mnuo"));
            }
        }
        if (depth)
            levels_track(lv, &depth, m);
        /* A rootless host draws its windows apart from the screen the menu
         * is on, so it is told the open menu's area to show over them, as a
         * pop-up menu's is; without it a window in front drew over the menu
         * (its title bar showing through the menu's top item). */
        if (depth) {
            levels_transient(lv, depth);
            transient_up = true;
        } else if (transient_up) {
            display_set_transient(false, 0, 0, 0, 0);
            transient_up = false;
        }
        if (rd32(LM_MenuHook)) /* called on every pass while the menu is tracked */
            hook_call(rd32(LM_MenuHook), 0, 0, g_cpu->a[7]);
        if (!ev_still_down())
            break;
        ev_wait_tick();
    } while (1);
    if (transient_up)
        display_set_transient(false, 0, 0, 0, 0);
    if (open >= 0) {
        result = levels_choice(lv, depth);
        levels_close(lv, &depth, 0);
        if (result) {
            appearance_sound(fourcc("mnus"));
        } else {
            tb_HiliteMenu(0);
            appearance_sound(fourcc("mnuc"));
        }
    }
    if (open == n)
        draw_app_title(false);
    if (app_mh) {
        tb_DisposeMenu(app_mh);
        app_mh = 0;
    }
    tb_SetPort(saved);
    /* The Application menu's choice is the Process Manager's. */
    if ((int16_t)(result >> 16) == APP_MENU_ID) {
        process_app_menu_choose(result & 0xFFFF);
        result = 0;
    }
    last_choice = result;
    return da_menu_choice(result);
}

/* The menu bar's menu a menu is in, or opens from through submenus: its
 * title is what a key equivalent hilites. */
static int16_t menu_bar_parent(gaddr mh)
{
    for (int depth = 0; depth < MAX_LEVELS; depth++) {
        for (int i = 0; i < nmenus(); i++)
            if (menu_at(i) == mh)
                return MenuInfo_menuID(menu_ptr(mh));
        gaddr parent = 0;
        int16_t id = MenuInfo_menuID(menu_ptr(mh));
        gaddr cand[MAX_HIER + 64];
        int n = 0;
        int cap = (int)(sizeof cand / sizeof cand[0]);
        for (int i = 0; i < nmenus() && n < cap; i++)
            cand[n++] = menu_at(i);
        for (int i = 0; i < nhier && n < cap; i++)
            cand[n++] = hier[i];
        for (int i = 0; i < n && !parent; i++) {
            if (!rd32(cand[i]) || cand[i] == mh)
                continue;
            int items = tb_CountMItems(cand[i]);
            for (int it = 1; it <= items && !parent; it++) {
                gaddr p = item_addr(cand[i], it);
                int nl = rd8(p);
                if (rd8(p + 1 + nl + 1) == 0x1B && rd8(p + 1 + nl + 2) == (uint8_t)id)
                    parent = cand[i];
            }
        }
        if (!parent)
            return id;
        mh = parent;
    }
    return MenuInfo_menuID(menu_ptr(mh));
}

/* The menus a key equivalent is looked for in: the menu bar's, from the
 * right, then the submenus their items open (and theirs), as the Menu
 * Manager searched the hierarchical part of the menu list too (Photoshop's
 * Filter > Blur, Image > Adjust > Levels with Command-L). */
static int key_menus(gaddr *out, int max)
{
    int n = 0;
    for (int i = nmenus() - 1; i >= 0 && n < max; i--)
        out[n++] = menu_at(i);
    for (int k = 0; k < n && n < max; k++) {
        if (!rd32(out[k]))
            continue;
        int items = tb_CountMItems(out[k]);
        for (int it = 1; it <= items && n < max; it++) {
            gaddr sub = item_submenu(out[k], it);
            bool seen = !sub;
            for (int j = 0; j < n && !seen; j++)
                seen = out[j] == sub;
            if (!seen)
                out[n++] = sub;
        }
    }
    return n;
}

int32_t tb_MenuKey(int16_t thec)
{
    da_edit_menu_update();
    uint8_t ch = (uint8_t)thec;
    if (ch >= 'a' && ch <= 'z')
        ch = (uint8_t)(ch - 32);
    gaddr menus[MAX_HIER + 64];
    int n = key_menus(menus, (int)(sizeof menus / sizeof menus[0]));
    for (int i = 0; i < n; i++) {
        gaddr mh = menus[i];
        if (!(MenuInfo_enableFlags(menu_ptr(mh)) & 1))
            continue;
        int items = tb_CountMItems(mh);
        for (int k = 1; k <= items; k++) {
            gaddr it = item_addr(mh, k);
            uint8_t key = rd8(it + 1 + rd8(it) + 1);
            if (key >= 'a' && key <= 'z')
                key = (uint8_t)(key - 32);
            if (key && key == ch && key != 0x1B && item_enabled(mh, k)) {
                int16_t id = MenuInfo_menuID(menu_ptr(mh));
                tb_HiliteMenu(menu_bar_parent(mh));
                last_choice = ((int32_t)id << 16) | k;
                return da_menu_choice(last_choice);
            }
        }
    }
    return 0;
}

int32_t tb_MenuChoice(void) { return last_choice; }

uint32_t ev_press_count(void);
uint32_t ev_key_count(void);
uint32_t ev_press_where(uint32_t *when);

/* The host shows what a pop-up menu draws over the windows (rootless,
 * display_set_transient): the area round all of its open levels. */
static void levels_transient(menu_level *lv, int depth)
{
    qrect u = lv[0].area;
    for (int i = 1; i < depth; i++) {
        qrect a = lv[i].area;
        u = (qrect){ a.top < u.top ? a.top : u.top, a.left < u.left ? a.left : u.left,
                     a.bottom > u.bottom ? a.bottom : u.bottom, a.right > u.right ? a.right : u.right };
    }
    display_set_transient(true, u.top, u.left, u.bottom, u.right);
}

enum { kMouseDownMask = 1 << 1, kMouseUpMask = 1 << 2 };

static void popup_track(menu_level *lv, int *depth)
{
    levels_track(lv, depth, ev_mouse_global());
    levels_transient(lv, *depth);
}

int32_t tb_PopUpMenuSelect(gaddr mh, int16_t top, int16_t left, int16_t item)
{
    size_for_showing(mh);
    gaddr saved;
    with_wmgr_port(&saved);
    menu_level lv[MAX_LEVELS];
    int origin;
    qrect box = menu_popup_place(mh, top, left, item, &origin);
    level_place(&lv[0], mh, box, origin);
    int depth = 1;
    level_show(&lv[0], 1);
    levels_transient(lv, depth);
    /* At least once: a quick click chooses the item under the mouse.
     * Whether it moved is told from where the press that opened the menu
     * was, not where the mouse is when it opens: a busy machine can open
     * it after a quick drag has moved and let go (the menu, taking that
     * for a click held still, waited for another that never came). */
    uint32_t start = rd32(LM_Ticks), pressed_when;
    uint32_t opened_at = ev_press_where(&pressed_when);
    if (ev_press_count() == 0 || start - pressed_when >= 30)
        opened_at = ev_mouse_global(); /* not opened by a press of the mouse */
    do {
        popup_track(lv, &depth);
        if (!ev_still_down())
            break;
        ev_wait_tick();
    } while (true);
    /* With a person at the mouse, a click that let go at once, where it
     * pressed, leaves the menu open, as Mac OS 8's did: the next click
     * chooses (or, outside the menu, cancels).  A quick drag let go of
     * over an item chooses it. */
    uint32_t at = ev_mouse_global();
    bool still = abs(pt_h(at) - pt_h(opened_at)) <= 3 && abs(pt_v(at) - pt_v(opened_at)) <= 3;
    bool cancelled = false;
    if (events_host_attached() && rd32(LM_Ticks) - start < 30 && still) {
        /* The release of the click that opened it is the menu's: left in
         * the queue, it would end the next click's tracking at its press. */
        tb_FlushEvents(kMouseUpMask, 0);
        /* Presses are counted, as a quick click can fall between two looks
         * at the button; a key cancels. */
        uint32_t p0 = ev_press_count(), k0 = ev_key_count();
        while (ev_press_count() == p0) {
            if (ev_key_count() != k0) {
                cancelled = true;
                break;
            }
            popup_track(lv, &depth);
            ev_wait_tick();
        }
        if (!cancelled) {
            /* The click that chooses is the menu's too: its press is taken
             * from the queue (the program never sees it, so it reaches
             * nothing under the menu) and it is tracked until let go of,
             * the choice where it is let go of. */
            tb_FlushEvents(kMouseDownMask, 0);
            while (ev_still_down()) {
                popup_track(lv, &depth);
                ev_wait_tick();
            }
            popup_track(lv, &depth);
        }
    }
    int32_t chosen = cancelled ? 0 : levels_choice(lv, depth);
    levels_close(lv, &depth, 0);
    display_set_transient(false, 0, 0, 0, 0);
    /* The release that ended the tracking was the menu's (a right-click's
     * too): no mouse-up from it reaches the program. */
    tb_FlushEvents(kMouseUpMask, 0);
    tb_SetPort(saved);
    return chosen;
}

/* InitProcMenu: the menu bar's definition is MBDF mbid, kept in the menu
 * list's mbResID; the list is made (as InitMenus does) only when there is
 * none, and the menus in it stay.  Excel 3.0 calls it between building
 * its menu bar and setting it, and found its menus gone. */
void tb_InitProcMenu(int16_t mbid)
{
    if (!mlist() || !rd32(mlist()))
        tb_InitMenus();
    gaddr l = mlist();
    if (l && rd32(l))
        wr16(rd32(l) + 4, (uint16_t)mbid);
}

/* ---------------------------------------------------------------------- */
/* Items */

/* An item's enable flag set: the host's menus told only when it changes
 * (a program adjusting its menus at every turn of its event loop, as
 * Diablo's does, had the host's menu bar rebuilt each time), and to
 * idle.c the flags are its answer, the same each time. */
static void set_enabled(gaddr mh, int16_t item, bool on)
{
    if (!mh || !rd32(mh)) /* no menu (a failed GetMenuHandle) */
        return;
    gaddr p = menu_ptr(mh);
    LOGF(LOG_TRAPS, "  %s(%08X -> %08X, %d)\n", on ? "EnableItem" : "DisableItem", mh, p, item);
    if (item > 31) /* beyond the flags: enabled */
        return;
    uint32_t was = (uint32_t)MenuInfo_enableFlags(p), bit = 1u << item;
    uint32_t now = on ? was | bit : was & ~bit;
    if (now != was) {
        MenuInfo_set_enableFlags(p, (int32_t)now);
        display_menus_changed();
    }
    idle_wrote(p + MenuInfo_enableFlags_off, 4);
}

void tb_EnableItem(gaddr mh, int16_t item) { set_enabled(mh, item, true); }
void tb_DisableItem(gaddr mh, int16_t item) { set_enabled(mh, item, false); }

static gaddr item_field(gaddr mh, int item, int field)
{
    gaddr it = item_addr(mh, item);
    return it ? it + 1 + rd8(it) + (uint32_t)field : 0;
}

void tb_CheckItem(gaddr mh, int16_t item, int8_t cflag) { tb_SetItemMark(mh, item, cflag ? 0x12 : 0); }

void tb_SetItemMark(gaddr mh, int16_t item, int16_t mark)
{
    if (!mh || !rd32(mh)) /* no menu (a failed GetMenuHandle) */
        return;
    gaddr f = item_field(mh, item, 2);
    if (!f) {
        display_menus_changed();
        return;
    }
    if (rd8(f) != (uint8_t)mark) { /* as set_enabled */
        wr8(f, (uint8_t)mark);
        display_menus_changed();
    }
    idle_wrote(f, 1);
}

void tb_GetItemMark(gaddr mh, int16_t item, gaddr markp)
{
    if (!mh || !rd32(mh)) /* no menu (a failed GetMenuHandle) */
        return;
    gaddr f = item_field(mh, item, 2);
    wr16(markp, f ? rd8(f) : 0);
}

void tb_SetItemIcon(gaddr mh, int16_t item, uint8_t icon)
{
    if (!mh || !rd32(mh)) /* no menu (a failed GetMenuHandle) */
        return;
    gaddr f = item_field(mh, item, 0);
    if (f)
        wr8(f, icon);
}

void tb_GetItemIcon(gaddr mh, int16_t item, gaddr iconp)
{
    if (!mh || !rd32(mh)) /* no menu (a failed GetMenuHandle) */
        return;
    gaddr f = item_field(mh, item, 0);
    wr16(iconp, f ? rd8(f) : 0);
}

void tb_SetItemStyle(gaddr mh, int16_t item, int16_t style)
{
    if (!mh || !rd32(mh)) /* no menu (a failed GetMenuHandle) */
        return;
    gaddr f = item_field(mh, item, 3);
    if (!f) {
        display_menus_changed();
        return;
    }
    if (rd8(f) != (uint8_t)style) { /* as set_enabled */
        wr8(f, (uint8_t)style);
        display_menus_changed();
    }
    idle_wrote(f, 1);
}

void tb_GetItemStyle(gaddr mh, int16_t item, gaddr stylep)
{
    if (!mh || !rd32(mh)) /* no menu (a failed GetMenuHandle) */
        return;
    /* A word with the style in the low byte, as the ROM wrote it (MPW's
     * glue for C callers keeps only that byte). */
    gaddr f = item_field(mh, item, 3);
    wr16(stylep, f ? rd8(f) : 0);
}

void tb_SetItemCmd(gaddr mh, int16_t item, int16_t cmd)
{
    if (!mh || !rd32(mh)) /* no menu (a failed GetMenuHandle) */
        return;
    gaddr f = item_field(mh, item, 1);
    if (!f) {
        display_menus_changed();
        return;
    }
    if (rd8(f) != (uint8_t)cmd) { /* as set_enabled */
        wr8(f, (uint8_t)cmd);
        display_menus_changed();
    }
    idle_wrote(f, 1);
}

void tb_GetItemCmd(gaddr mh, int16_t item, gaddr cmdp)
{
    if (!mh || !rd32(mh)) /* no menu (a failed GetMenuHandle) */
        return;
    gaddr f = item_field(mh, item, 1);
    wr16(cmdp, f ? rd8(f) : 0);
}

void tb_GetMenuItemText(gaddr mh, int16_t item, gaddr str)
{
    if (!mh || !rd32(mh)) /* no menu (a failed GetMenuHandle) */
        return;
    gaddr it = item_addr(mh, item);
    if (it)
        gmemcpy(str, it, (uint32_t)rd8(it) + 1);
    else
        wr8(str, 0);
}

void tb_SetMenuItemText(gaddr mh, int16_t item, gaddr str)
{
    if (!mh || !rd32(mh)) /* no menu (a failed GetMenuHandle) */
        return;
    display_menus_changed();
    gaddr it = item_addr(mh, item);
    if (!it)
        return;
    uint32_t at = it - rd32(mh);
    uint32_t oldlen = rd8(it), newlen = rd8(str);
    uint8_t buf[256];
    gget(buf, str, newlen + 1);
    if (newlen > oldlen && !menu_insert_bytes(mh, at + 1, buf + 1, newlen - oldlen))
        return; /* a locked menu that can't grow keeps the old text */
    if (newlen < oldlen)
        menu_delete_bytes(mh, at + 1, oldlen - newlen);
    gput(rd32(mh) + at, buf, newlen + 1);
    items_changed(mh);
}

/* ---------------------------------------------------------------------- */
/* The Contextual Menu Manager (Mac OS 8): the program's menu as a pop-up
 * where it asks, Control-click the gesture, with the help item the program
 * asks for at its top and the plug-ins' commands (Contextual Menu Items'
 * SOM objects, cmplugins.c) at its end. */

enum { kCMNothingSelected = 0, kCMMenuItemSelected = 1, kCMShowHelpSelected = 3 };
enum { kCMHelpItemNoHelp = 0, kCMHelpItemAppleGuide = 1, kCMHelpItemOtherHelp = 2, kCMHelpItemRemoveHelp = 3 };
enum { mouseDownEvt = 1, controlKeyMask = 0x1000, userCanceled = -128 };

static bool cm_client;

int16_t tb_InitContextualMenus(void)
{
    cm_client = true;
    return noErr;
}

int8_t tb_IsShowContextualMenuClick(gaddr ev)
{
    return ev && rd16(ev + EventRecord_what_off) == mouseDownEvt &&
           (rd16(ev + EventRecord_modifiers_off) & controlKeyMask) != 0;
}

/* ContextualMenuSelect(menu, where (global), reserved, helpType, helpItem,
 * selection, &selectionType, &menuID, &item): userCanceledErr when nothing
 * is chosen. */
int32_t tb_ContextualMenuSelect(gaddr inMenu, uint32_t inGlobalLocation, int8_t inReserved, uint32_t inHelpType,
                                gaddr inHelpItemString, gaddr inSelection, gaddr outUserSelectionType, gaddr outMenuID,
                                gaddr outMenuItem)
{
    if (!inMenu || !rd32(inMenu))
        return paramErr;
    /* The help item and a line under it, put in for the pop-up and taken
     * out after: Help (Apple Guide's, or the program's own named by the
     * string), chosen as kCMShowHelpSelected. */
    int added = 0;
    if (inHelpType == kCMHelpItemAppleGuide || inHelpType == kCMHelpItemOtherHelp) {
        gaddr text = tb_NewPtr(256, false, true);
        if (text) {
            if (inHelpType == kCMHelpItemOtherHelp && inHelpItemString && rd8(inHelpItemString))
                gmemcpy(text, inHelpItemString, (uint32_t)rd8(inHelpItemString) + 1);
            else
                gput(text, "\004Help", 5);
            gaddr line = tb_NewPtr(4, false, true);
            if (line) {
                gput(line, "\002(-", 3);
                tb_InsertMenuItem(inMenu, line, 0);
                tb_DisposePtr(line);
                added++;
            }
            tb_InsertMenuItem(inMenu, text, 0);
            tb_SetMenuItemText(inMenu, 1, text); /* InsertMenuItem reads metacharacters in it */
            tb_DisposePtr(text);
            added++;
        }
    }
    cm_plugins_add(inMenu, inSelection);
    tb_CalcMenuSize(inMenu);
    /* Where Mac OS 8's Contextual Menu Extension put it: its first item's
     * top-left corner a pixel below and right of the click, or its right
     * edge a pixel left of the click when it would pass the screen's right
     * edge (for a right-to-left system script it tried the left first;
     * Blue Box has none).  The mouse is then over no item: a click held
     * still and let go of chooses nothing (it had chosen the first item,
     * the menu's corner under the mouse). */
    int16_t h = pt_h(inGlobalLocation), v = pt_v(inGlobalLocation);
    int16_t width = MenuInfo_menuWidth(menu_ptr(inMenu));
    int16_t left = (int16_t)(h + 1);
    if (left + width > g_screen_width)
        left = (int16_t)(h - width - 1);
    int32_t r = tb_PopUpMenuSelect(inMenu, (int16_t)(v + 1), left, 1);
    /* A plug-in's item is the plug-in's to carry out; the program is told
     * nothing was chosen. */
    if (cm_plugins_done(inMenu, (uint32_t)r, inSelection))
        r = 0;
    for (int i = 0; i < added; i++)
        tb_DeleteMenuItem(inMenu, 1);
    if (added)
        tb_CalcMenuSize(inMenu);
    int16_t item = (int16_t)(r & 0xFFFF);
    uint32_t type = kCMNothingSelected;
    if (item && added && (uint16_t)(r >> 16) == MenuInfo_menuID(menu_ptr(inMenu))) {
        if (item == 1)
            type = kCMShowHelpSelected;
        item = item > added ? (int16_t)(item - added) : 0;
    }
    if (item && type == kCMNothingSelected)
        type = kCMMenuItemSelected;
    if (outUserSelectionType)
        wr32(outUserSelectionType, type);
    if (outMenuID)
        wr16(outMenuID, item ? (uint16_t)(r >> 16) : 0);
    if (outMenuItem)
        wr16(outMenuItem, (uint16_t)item);
    return type != kCMNothingSelected ? noErr : userCanceled;
}

/* ProcessIsContextualMenuClient(psn): this program's answer (each runs on
 * its own), false for another's. */
int8_t tb_ProcessIsContextualMenuClient(gaddr inPSN)
{
    if (!inPSN)
        return false;
    if (!rd32(inPSN) && rd32(inPSN + 4) == 2 /* kCurrentProcess */)
        return cm_client;
    gaddr me = tb_NewPtr(8, false, true);
    bool mine = me && !tb_GetCurrentProcess(me) && rd32(me) == rd32(inPSN) && rd32(me + 4) == rd32(inPSN + 4);
    if (me)
        tb_DisposePtr(me);
    return mine && cm_client;
}

/* Mac OS 8: command IDs, modifiers, glyphs, icons and fonts of items */

enum { menuItemNotFoundErr = -5622, menuNotFoundErr = -5620 };
enum { kMenuShiftModifier = 1, kMenuOptionModifier = 2, kMenuControlModifier = 4, kMenuNoCommandModifier = 8 };

static bool item_ok(gaddr mh, int16_t item) { return mh && rd32(mh) && item >= 1 && item <= tb_CountMItems(mh); }

/* Set a field of an item's: the menus' snapshot for the host changes with it. */
static int16_t set_item(gaddr mh, int16_t item, item_extra **e)
{
    if (!item_ok(mh, item))
        return menuItemNotFoundErr;
    *e = item_extras(mh, item, true);
    if (!*e)
        return memFullErr;
    display_menus_changed();
    return noErr;
}

int16_t tb_SetMenuItemCommandID(gaddr mh, int16_t item, uint32_t v)
{
    item_extra *e;
    int16_t err = set_item(mh, item, &e);
    if (!err)
        e->command = v;
    return err;
}

int16_t tb_SetMenuItemModifiers(gaddr mh, int16_t item, uint8_t v)
{
    item_extra *e;
    int16_t err = set_item(mh, item, &e);
    if (!err)
        e->modifiers = v;
    return err;
}

int16_t tb_SetMenuItemTextEncoding(gaddr mh, int16_t item, uint32_t v)
{
    item_extra *e;
    int16_t err = set_item(mh, item, &e);
    if (!err)
        e->encoding = v;
    return err;
}

int16_t tb_SetMenuItemFontID(gaddr mh, int16_t item, int16_t v)
{
    item_extra *e;
    int16_t err = set_item(mh, item, &e);
    if (!err)
        e->font = v;
    return err;
}

int16_t tb_SetMenuItemRefCon(gaddr mh, int16_t item, uint32_t v)
{
    item_extra *e;
    int16_t err = set_item(mh, item, &e);
    if (!err)
        e->refcon = v;
    return err;
}

int16_t tb_SetMenuItemRefCon2(gaddr mh, int16_t item, uint32_t v)
{
    item_extra *e;
    int16_t err = set_item(mh, item, &e);
    if (!err)
        e->refcon2 = v;
    return err;
}

int16_t tb_SetMenuItemKeyGlyph(gaddr mh, int16_t item, int16_t v)
{
    item_extra *e;
    int16_t err = set_item(mh, item, &e);
    if (!err)
        e->glyph = v;
    return err;
}

static int16_t get_item(gaddr mh, int16_t item, item_extra *out)
{
    if (!item_ok(mh, item))
        return menuItemNotFoundErr;
    item_extra *e = item_extras(mh, item, false);
    if (e)
        *out = *e;
    else
        memset(out, 0, sizeof *out);
    return noErr;
}

int16_t tb_GetMenuItemCommandID(gaddr mh, int16_t item, gaddr out)
{
    item_extra e;
    int16_t err = get_item(mh, item, &e);
    if (!err && out)
        wr32(out, e.command);
    return err;
}

int16_t tb_GetMenuItemModifiers(gaddr mh, int16_t item, gaddr out)
{
    item_extra e;
    int16_t err = get_item(mh, item, &e);
    if (!err && out)
        wr8(out, e.modifiers);
    return err;
}

int16_t tb_GetMenuItemTextEncoding(gaddr mh, int16_t item, gaddr out)
{
    item_extra e;
    int16_t err = get_item(mh, item, &e);
    if (!err && out)
        wr32(out, e.encoding);
    return err;
}

int16_t tb_GetMenuItemFontID(gaddr mh, int16_t item, gaddr out)
{
    item_extra e;
    int16_t err = get_item(mh, item, &e);
    if (!err && out)
        wr16(out, (uint16_t)e.font);
    return err;
}

int16_t tb_GetMenuItemRefCon(gaddr mh, int16_t item, gaddr out)
{
    item_extra e;
    int16_t err = get_item(mh, item, &e);
    if (!err && out)
        wr32(out, e.refcon);
    return err;
}

int16_t tb_GetMenuItemRefCon2(gaddr mh, int16_t item, gaddr out)
{
    item_extra e;
    int16_t err = get_item(mh, item, &e);
    if (!err && out)
        wr32(out, e.refcon2);
    return err;
}

int16_t tb_GetMenuItemKeyGlyph(gaddr mh, int16_t item, gaddr out)
{
    item_extra e;
    int16_t err = get_item(mh, item, &e);
    if (!err && out)
        wr16(out, (uint16_t)e.glyph);
    return err;
}

/* A submenu: the key equivalent $1B and the menu's ID as the mark, as
 * System 7 had them. */
int16_t tb_SetMenuItemHierarchicalID(gaddr mh, int16_t item, int16_t id)
{
    if (!item_ok(mh, item))
        return menuItemNotFoundErr;
    tb_SetItemCmd(mh, item, id ? 0x1B : 0);
    tb_SetItemMark(mh, item, id);
    /* Mac OS 8.5's IDs go past the mark's byte: the whole one kept beside. */
    item_extra *e = item_extras(mh, item, id > 255 || id < 0);
    if (e)
        e->hier_id = id;
    return noErr;
}

int16_t tb_GetMenuItemHierarchicalID(gaddr mh, int16_t item, gaddr out)
{
    if (!item_ok(mh, item))
        return menuItemNotFoundErr;
    wr16(out, (uint16_t)hier_id_of(mh, item));
    return noErr;
}

/* Icons: an icon handle of a kind (kMenuIconType 1, kMenuShrinkIconType 2,
 * kMenuSmallIconType 3, kMenuColorIconType 4, kMenuIconSuiteType 5),
 * shown in the item as its icon number is in System 7's. */
int16_t tb_SetMenuItemIconHandle(gaddr mh, int16_t item, uint8_t type, gaddr icon)
{
    if (!item_ok(mh, item))
        return menuItemNotFoundErr;
    item_extra *e = item_extras(mh, item, true);
    if (!e)
        return memFullErr;
    e->icon_type = type;
    e->icon = icon;
    items_changed(mh); /* its height and width */
    return noErr;
}

int16_t tb_GetMenuItemIconHandle(gaddr mh, int16_t item, gaddr type, gaddr icon)
{
    item_extra e;
    int16_t err = get_item(mh, item, &e);
    if (err)
        return err;
    if (type)
        wr8(type, e.icon_type);
    if (icon)
        wr32(icon, e.icon);
    return noErr;
}

/* The item and its menu enabled (item 0: the menu itself). */
int8_t tb_IsMenuItemEnabled(gaddr mh, uint16_t item)
{
    return mh && rd32(mh) && item_enabled(mh, item);
}

int8_t tb_IsMenuItemIconEnabled(gaddr mh, uint16_t item)
{
    item_extra e;
    return get_item(mh, (int16_t)item, &e) == noErr && !e.icon_disabled;
}

void tb_EnableMenuItemIcon(gaddr mh, uint16_t item)
{
    item_extra *e = item_ok(mh, (int16_t)item) ? item_extras(mh, item, true) : NULL;
    if (e)
        e->icon_disabled = false;
}

void tb_DisableMenuItemIcon(gaddr mh, uint16_t item)
{
    item_extra *e = item_ok(mh, (int16_t)item) ? item_extras(mh, item, true) : NULL;
    if (e)
        e->icon_disabled = true;
}

int32_t tb_GetMenuFont(gaddr mh, gaddr font, gaddr size)
{
    if (!mh || !rd32(mh))
        return menuNotFoundErr;
    menu_extra *m = menu_extras(mh, false);
    if (font)
        wr16(font, m ? (uint16_t)m->font : 0);
    if (size)
        wr16(size, m ? m->size : 0);
    return noErr;
}

int32_t tb_SetMenuFont(gaddr mh, int16_t font, uint16_t size)
{
    if (!mh || !rd32(mh))
        return menuNotFoundErr;
    menu_extra *m = menu_extras(mh, true);
    if (!m)
        return memFullErr;
    m->font = font;
    m->size = size;
    items_changed(mh);
    return noErr;
}

int8_t tb_GetMenuExcludesMarkColumn(gaddr mh)
{
    menu_extra *m = mh ? menu_extras(mh, false) : NULL;
    return m && m->exclude_mark;
}

int32_t tb_SetMenuExcludesMarkColumn(gaddr mh, int8_t exclude)
{
    if (!mh || !rd32(mh))
        return menuNotFoundErr;
    menu_extra *m = menu_extras(mh, true);
    if (m)
        m->exclude_mark = exclude != 0;
    return noErr;
}

/* The unshifted character of a key on a US keyboard, by its ADB key code:
 * what an item's key equivalent is matched with when Option changes the
 * character (Option-S is ß). */
static uint8_t key_base_char(int code)
{
    static const char keys[49] = "asdfhgzxcv\0bqweryt123465=97-80]ou[ip\0lj'k;\\,/nm.";
    return code >= 0 && code < 48 ? (uint8_t)keys[code] : 0;
}

static uint8_t upper(uint8_t c) { return c >= 'a' && c <= 'z' ? (uint8_t)(c - 32) : c; }

/* MenuEvent: a key-down event's menu item, with the modifiers its item
 * asks for (Shift, Option, Control, and no Command at all); failing an
 * exact match, MenuKey's choice among items that ask for none (which
 * takes Command-Shift-S for Command-S). */
uint32_t tb_MenuEvent(gaddr evt)
{
    int what = (int16_t)rd16(evt);
    if (what != 3 && what != 5) /* keyDown, autoKey */
        return 0;
    uint32_t msg = rd32(evt + EventRecord_message_off);
    uint16_t mods = rd16(evt + EventRecord_modifiers_off);
    uint8_t ch = upper((uint8_t)msg), base = upper(key_base_char((int)(msg >> 8 & 0xFF)));
    bool cmd = mods & 0x0100;
    uint8_t have = (uint8_t)((mods & 0x0200 ? kMenuShiftModifier : 0) | (mods & 0x0800 ? kMenuOptionModifier : 0) |
                             (mods & 0x1000 ? kMenuControlModifier : 0) | (cmd ? 0 : kMenuNoCommandModifier));
    gaddr menus[MAX_HIER + 64];
    int n = key_menus(menus, (int)(sizeof menus / sizeof menus[0]));
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < n; i++) {
            gaddr mh = menus[i];
            if (!(MenuInfo_enableFlags(menu_ptr(mh)) & 1))
                continue;
            int items = tb_CountMItems(mh);
            for (int k = 1; k <= items; k++) {
                gaddr it = item_addr(mh, k);
                uint8_t key = upper(rd8(it + 1 + rd8(it) + 1));
                if (!key || (key >= 0x1B && key <= 0x1F) || (key != ch && key != base))
                    continue;
                item_extra *e = item_extras(mh, k, false);
                uint8_t want = e ? e->modifiers : 0;
                bool match = pass == 0 ? want == have : (!want && cmd && key == ch);
                if (!match || !item_enabled(mh, k))
                    continue;
                int16_t id = MenuInfo_menuID(menu_ptr(mh));
                tb_HiliteMenu(menu_bar_parent(mh));
                last_choice = ((int32_t)id << 16) | k;
                return (uint32_t)last_choice;
            }
        }
    return 0;
}

/* 'xmnu', by the menu's ID: for each item, nothing (0), or 1 and its
 * command ID, modifiers, a byte and a long unused, text encoding, refCon,
 * refCon2, submenu ID, font ID and key glyph. */
void menu_apply_xmnu(gaddr mh, int16_t id)
{
    gaddr h = tb_GetResource((int32_t)fourcc("xmnu"), id);
    if (!h || !rd32(h))
        return;
    uint32_t len = (uint32_t)tb_GetHandleSize(h);
    gaddr p = rd32(h);
    if (len < 4 || rd16(p) != 0)
        return;
    int n = (int16_t)rd16(p + 2), items = tb_CountMItems(mh);
    uint32_t o = 4;
    for (int i = 1; i <= n && o + 2 <= len; i++) {
        int type = (int16_t)rd16(p + o);
        o += 2;
        if (type != 1)
            continue;
        if (o + 28 > len)
            break;
        if (i <= items) {
            item_extra *e = item_extras(mh, i, true);
            if (e) {
                e->command = rd32(p + o);
                e->modifiers = rd8(p + o + 4);
                e->encoding = rd32(p + o + 10);
                e->refcon = rd32(p + o + 14);
                e->refcon2 = rd32(p + o + 18);
                e->font = (int16_t)rd16(p + o + 24);
                e->glyph = (int16_t)rd16(p + o + 26);
            }
            int16_t sub = (int16_t)rd16(p + o + 22);
            if (sub > 0)
                tb_SetMenuItemHierarchicalID(mh, (int16_t)i, sub);
            p = rd32(h);
        }
        o += 28;
    }
}

/* ---------------------------------------------------------------------- */
/* The menu bar as the menu walker (walker.c) sees it */

int menu_bar_count(void) { return mlist() && rd32(mlist()) ? nmenus() : 0; }

int16_t menu_bar_id(int i) { return MenuInfo_menuID(menu_ptr(menu_at(i))); }

/* Item n of the menu bar's menu i (1-based items): its text, whether it
 * can be chosen (enabled, in an enabled menu, not a separator) and whether
 * it opens a submenu.  False past the last item. */
bool menu_bar_item(int i, int n, char *text, size_t size, bool *enabled, bool *submenu)
{
    gaddr mh = menu_at(i);
    gaddr it = item_addr(mh, n);
    if (!it)
        return false;
    int len = rd8(it);
    int k = 0;
    /* A NUL in the text (CS ChemDraw Net starts its Windows menu's items
     * with one) is left out, not taken for its end. */
    for (int j = 0; j < len && k + 1 < (int)size; j++)
        if (rd8(it + 1 + (gaddr)j))
            text[k++] = (char)rd8(it + 1 + (gaddr)j);
    text[k] = 0;
    *submenu = rd8(it + 1 + (gaddr)len + 1) == 0x1B;
    *enabled = item_enabled(mh, n) && !(len && rd8(it + 1) == '-');
    return true;
}

/* The key equivalent of item n of menu bar menu i, or 0 (the menu walker's
 * Quit, which Command-Q is in any language: Disk Copy's "Beenden"). */
int menu_bar_item_key(int i, int n)
{
    gaddr it = item_addr(menu_at(i), n);
    if (!it)
        return 0;
    int key = rd8(it + 1 + (gaddr)rd8(it) + 1);
    return key < 0x20 ? 0 : key; /* 0x1B a submenu, 0x1C-0x1F script and icon marks */
}

/* A menu's title replaced (CarbonLib's SetMenuTitle). */
bool menu_set_title(gaddr mh, gaddr title)
{
    if (!mh || !rd32(mh) || !title)
        return false;
    uint8_t buf[256];
    uint32_t n = rd8(title) + 1u;
    gget(buf, title, n);
    uint32_t old = rd8(title_of(mh)) + 1u;
    if (!menu_insert_bytes(mh, MenuInfo_menuData_off, buf, n))
        return false;
    menu_delete_bytes(mh, MenuInfo_menuData_off + n, old);
    display_menus_changed();
    return true;
}
