/*
 * Dialog Manager: dialogs and their item lists.
 *
 * A dialog is a window (windowKind dialogKind) with an item list in the DITL
 * format.  Each item's handle field holds its control, its text handle
 * (static and edit text), its icon or picture, or a user item's procedure.
 * The active edit text item is edited by the dialog's TextEdit record,
 * whose hText is that item's own text handle, so the two never disagree.
 *
 * Alerts are in dialog.c (shown by the host).
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "machine.h"
#include "qd_internal.h"
#include "thme.h"
#include "tb_internal.h"
#include "trap.h"

/* A procedure a PowerPC program gave as a bare transition vector, where a
 * routine descriptor (NewUserItemUPP, NewModalFilterUPP) belongs: its
 * PowerPC code is called (Biorhythms 5.5, GraphicConverter's PowerPC beta
 * and MacBPM Manager 3.0 pass their user item and filter procedures so),
 * as aem.c does for Apple event handlers. */
static bool bare_tvector(gaddr p)
{
    return g_ppc_mode && !(p & 3) && !mm_is_descriptor(p) && !mm_is_native(p) && !mm_is_68k_proc(p) &&
           cfm_code_end(rd32(p)) != 0; /* its first word: code in a fragment */
}

enum {
    userItem = 0, ctrlItem = 4, btnCtrl = 0, chkCtrl = 1, radCtrl = 2, resCtrl = 3, statText = 8, editText = 16,
    iconItem = 32, picItem = 64, itemDisable = 128,
};
enum { dialogKind = 2, inContent = 3, srcCopy = 0, teJustLeft = 0 };
enum { nullEvent = 0, mouseDown = 1, keyDown = 3, autoKey = 5, updateEvt = 6, activateEvt = 8 };

#define ITEM_HEADER 14

/* Per-dialog settings from SetDialogDefaultItem and friends, and Mac OS
 * 8's: the 'dlgx' flags and the 'dftb' font styles of the items. */
#define MAX_EXTRAS 32
enum { kDialogFlagsUseThemeBackground = 1, kDialogFlagsUseControlHierarchy = 2, kDialogFlagsUseThemeControls = 8 };
typedef struct {
    gaddr dialog;
    int16_t cancel;
    bool ring; /* draw the default button's outline */
    uint32_t flags;
    uint8_t (*fonts)[24]; /* ControlFontStyleRec by item, flags 0 for none */
    int nfonts;
    /* SetDialogTimeout's button, seconds and start (ticks), and
     * SetModalDialogEventMask's events. */
    int16_t timeout_item;
    uint32_t timeout_secs, timeout_start;
    uint16_t event_mask;
    bool has_mask;
} dialog_extra;
static dialog_extra extras[MAX_EXTRAS];

/* Dialogs the host showed as its alerts, read or changed afterwards. */
static void native_touched(gaddr d);
static void native_touched_handle(gaddr h);
static void native_forget(gaddr d);

static int extra_index(gaddr d, bool create)
{
    for (int i = 0; i < MAX_EXTRAS; i++)
        if (extras[i].dialog == d)
            return i;
    if (!create)
        return -1;
    for (int i = 0; i < MAX_EXTRAS; i++)
        if (!extras[i].dialog) {
            extras[i] = (dialog_extra){ .dialog = d };
            return i;
        }
    return -1;
}

/* ---------------------------------------------------------------------- */
/* Item list access */

static gaddr items_handle(gaddr d) { return rd32(d + DialogRecord_items_off); }

static int item_count(gaddr d)
{
    gaddr h = items_handle(d);
    return h && rd32(h) ? (int16_t)rd16(rd32(h)) + 1 : 0;
}

/* Address of item n (1-based); valid until memory moves. */
static gaddr item_at(gaddr d, int n)
{
    gaddr p = rd32(items_handle(d)) + 2;
    for (int i = 1; i < n; i++)
        p += ITEM_HEADER + ((rd8(p + 13) + 1u) & ~1u);
    return p;
}

static int item_type(gaddr d, int n) { return rd8(item_at(d, n) + 12); }
static gaddr item_handle(gaddr d, int n) { return rd32(item_at(d, n)); }
static qrect item_rect(gaddr d, int n) { return qrect_get(item_at(d, n) + 4); }
static uint32_t dialog_flags(gaddr d)
{
    int x = extra_index(d, false);
    return x >= 0 ? extras[x].flags : 0;
}

/* Edit text in a theme-background dialog is white: TextEdit erases with
 * the port's background, so it is white while TextEdit works. */
typedef struct {
    bool on;
    uint16_t back[3];
} edit_bk;

static void edit_bk_begin(gaddr d, edit_bk *b)
{
    b->on = (dialog_flags(d) & kDialogFlagsUseThemeBackground) != 0;
    if (!b->on)
        return;
    gaddr c = mm_scratch_ptr(6, false);
    tb_GetBackColor(c);
    for (int i = 0; i < 3; i++)
        b->back[i] = rd16(c + (uint32_t)i * 2);
    wr16(c, 0xFFFF);
    wr16(c + 2, 0xFFFF);
    wr16(c + 4, 0xFFFF);
    tb_RGBBackColor(c);
    tb_DisposePtr(c);
}

static void edit_bk_end(const edit_bk *b)
{
    if (!b->on)
        return;
    gaddr c = mm_scratch_ptr(6, false);
    for (int i = 0; i < 3; i++)
        wr16(c + (uint32_t)i * 2, b->back[i]);
    tb_RGBBackColor(c);
    tb_DisposePtr(c);
}

/* An item's 'dftb' font style, if it has one. */
static const uint8_t *item_font(gaddr d, int n)
{
    int x = extra_index(d, false);
    if (x < 0 || n < 1 || n > extras[x].nfonts || !extras[x].fonts)
        return NULL;
    const uint8_t *f = extras[x].fonts[n - 1];
    return (f[0] | f[1]) ? f : NULL;
}

typedef struct {
    int16_t font, size;
    uint8_t face;
    bool on;
} item_font_saved;

/* The item's font in the port while it is drawn. */
static void item_font_begin(gaddr d, int n, item_font_saved *s)
{
    const uint8_t *f = item_font(d, n);
    s->on = f != NULL;
    if (!f)
        return;
    s->font = GrafPort_txFont(d);
    s->size = GrafPort_txSize(d);
    s->face = GrafPort_txFace(d);
    int flags = f[0] << 8 | f[1];
    int16_t font = (int16_t)(f[2] << 8 | f[3]), size = (int16_t)(f[4] << 8 | f[5]);
    if (flags & 1) {
        if (font == -1) {
            GrafPort_set_txFont(d, 0);
            GrafPort_set_txSize(d, 12);
        } else if (font == -2 || font == -3) {
            GrafPort_set_txFont(d, 3);
            GrafPort_set_txSize(d, 10);
            GrafPort_set_txFace(d, font == -3 ? 1 : 0);
        } else {
            GrafPort_set_txFont(d, font);
        }
    }
    if (flags & 2)
        GrafPort_set_txFace(d, f[7]);
    if (flags & 4)
        GrafPort_set_txSize(d, (int16_t)((flags & 0x100) ? GrafPort_txSize(d) + size : size));
}

static void item_font_end(gaddr d, const item_font_saved *s)
{
    if (!s->on)
        return;
    GrafPort_set_txFont(d, s->font);
    GrafPort_set_txSize(d, s->size);
    GrafPort_set_txFace(d, s->face);
}

/* A dialog: windowKind dialogKind, or a window whose dialog fields hold
 * an item list.  A program may give its dialogs a windowKind of its own,
 * or make one from a window it filled in itself (ResEdit's editors, kind
 * 135, from NewWindow), and still pass it to DialogSelect, GetDialogItem
 * and the rest, which took its word for it; only IsDialogEvent goes by
 * windowKind. */
static bool kind_dialog(gaddr w) { return w && WindowRecord_windowKind(w) == dialogKind; }

static bool is_dialog(gaddr w)
{
    if (kind_dialog(w))
        return true;
    gaddr items = w ? rd32(w + DialogRecord_items_off) : 0;
    gaddr p = items ? rd32(items) : 0;
    if (!p)
        return false;
    uint16_t err = rd16(LM_MemErr);
    bool handle = tb_RecoverHandle(p, false) == items;
    wr16(LM_MemErr, err);
    return handle;
}

static int item_for_handle(gaddr d, gaddr h)
{
    int n = item_count(d);
    for (int i = 1; i <= n; i++)
        if (item_handle(d, i) == h)
            return i;
    return 0;
}

/* A text item's length: none when its handle is nil, empty, or not a
 * handle at all (LetterRip Pro's installer keeps a drawing procedure in
 * a static text item it draws itself). */
static uint32_t text_size(gaddr h)
{
    int32_t n = h && rd32(h) ? tb_GetHandleSize(h) : 0;
    return n > 0 ? (uint32_t)n : 0;
}

static gaddr text_handle_from(gaddr data, uint32_t len)
{
    gaddr h = tb_NewHandle((int32_t)len, false, false);
    if (h && len)
        gmemcpy(rd32(h), data, len);
    return h;
}

/* ---------------------------------------------------------------------- */
/* Edit text */

static gaddr edit_te(gaddr d) { return rd32(d + DialogRecord_textH_off); }
static int edit_item(gaddr d) { return (int16_t)rd16(d + DialogRecord_editField_off) + 1; }

/* Make item n the active edit text item, selecting [start, end). */
static void focus_ring(gaddr d, int n, bool on);

static void activate_edit(gaddr d, int n, int start, int end)
{
    gaddr te = edit_te(d);
    if (!te)
        return;
    if (edit_item(d) <= 0 && TERec_hText(rd32(te))) { /* its own text, until now */
        tb_DisposeHandle(TERec_hText(rd32(te)));
        TERec_set_hText(rd32(te), 0);
    }
    gaddr saved = qd_port();
    tb_SetPort(d);
    edit_bk bk;
    edit_bk_begin(d, &bk);
    tb_TEDeactivate(te);
    int old = edit_item(d);
    if (old != n)
        focus_ring(d, old, false);
    qrect r = item_rect(d, n);
    gaddr t = rd32(te);
    qrect_put(t + TERec_destRect_off, r);
    qrect_put(t + TERec_viewRect_off, r);
    TERec_set_hText(t, item_handle(d, n));
    /* The item's font ('dftb'), or the dialog's. */
    item_font_saved fs;
    item_font_begin(d, n, &fs);
    gaddr fi = mm_scratch_ptr(8, false);
    tb_GetFontInfo(fi);
    t = rd32(te);
    TERec_set_txFont(t, GrafPort_txFont(d));
    TERec_set_txSize(t, GrafPort_txSize(d));
    TERec_set_txFace(t, (int8_t)GrafPort_txFace(d));
    int asc = (int16_t)rd16(fi), desc = (int16_t)rd16(fi + 2), lead = (int16_t)rd16(fi + 6);
    TERec_set_lineHeight(t, (int16_t)(asc + desc + lead));
    TERec_set_fontAscent(t, (int16_t)asc);
    tb_DisposePtr(fi);
    item_font_end(d, &fs);
    tb_TECalText(te);
    wr16(d + DialogRecord_editField_off, (uint16_t)(n - 1));
    tb_TESetSelect(start, end, te);
    if (WindowRecord_hilited(d))
        tb_TEActivate(te);
    edit_bk_end(&bk);
    if (WindowRecord_visible(d))
        focus_ring(d, n, true);
    tb_SetPort(saved);
}

/* ---------------------------------------------------------------------- */
/* Creating and disposing */

/* Make the items from `from` on: controls, text handles, icons, pictures;
 * the first edit text item (if none is active yet) gets the TERec. */
static gaddr make_item(gaddr d, int i)
{
    gaddr it = item_at(d, i);
    int type = rd8(it + 12) & 0x7F, len = rd8(it + 13);
    gaddr made = 0;
    if (type & ctrlItem) {
        int kind = type & 3;
        gaddr r = mm_scratch_ptr(8, false);
        gaddr title = mm_scratch_ptr(256, false);
        it = item_at(d, i);
        gmemcpy(r, it + 4, 8);
        if (kind == resCtrl) {
            /* Made where its item is before it is drawn, not drawn (and
             * erased) first where the 'CNTL' put it: Appearance Sample's
             * Mega Dialog left its password field's frame in the tabs. */
            ctl_defer_draw(true);
            made = tb_GetNewControl((int16_t)rd16(it + 14), d);
            ctl_defer_draw(false);
            if (made) {
                qrect q = qrect_get(r);
                qrect_put(rd32(made) + ControlRecord_contrlRect_off, q);
                if (ControlRecord_contrlVis(rd32(made)) && WindowRecord_visible(d))
                    tb_Draw1Control(made);
            }
        } else {
            wr8(title, (uint8_t)len);
            gmemcpy(title + 1, it + 14, (uint32_t)len);
            made = tb_NewControl(d, r, title, 1, 0, 0, 1, (int16_t)kind, 0);
        }
        tb_DisposePtr(r);
        tb_DisposePtr(title);
    } else if (type == statText || type == editText) {
        gaddr data = mm_scratch_ptr(len ? len : 1, false);
        gmemcpy(data, item_at(d, i) + 14, (uint32_t)len);
        made = text_handle_from(data, (uint32_t)len);
        tb_DisposePtr(data);
    } else if (type == iconItem) {
        made = tb_GetResource((int32_t)fourcc("ICON"), (int16_t)rd16(item_at(d, i) + 14));
    } else if (type == picItem) {
        made = tb_GetPicture((int16_t)rd16(item_at(d, i) + 14));
    }
    return made;
}

/* The dialog's TERec.  Every dialog has one, as the Dialog Manager made
 * it, with or without edit text items: programs set its font for their
 * static text or lock it (OfficePool stops with a trap when textH is
 * nil).  Without an edit text item it keeps a text of its own. */
static gaddr new_dialog_te(gaddr d, qrect rect)
{
    gaddr r = mm_scratch_ptr(8, false);
    qrect_put(r, rect);
    gaddr saved = qd_port();
    tb_SetPort(d);
    gaddr te = tb_TENew(r, r);
    tb_SetPort(saved);
    tb_DisposePtr(r);
    return te;
}

/* Edit text item n becomes the active one, unless one already is. */
static void make_edit(gaddr d, int n)
{
    gaddr te = rd32(d + DialogRecord_textH_off);
    if (te && edit_item(d) > 0)
        return;
    if (!te) {
        te = new_dialog_te(d, item_rect(d, n));
        wr32(d + DialogRecord_textH_off, te);
    }
    activate_edit(d, n, 0, 32767); /* the item's text in place of the TERec's own */
}

/* The TERec without an edit text item: its own empty text again. */
static void idle_edit(gaddr d)
{
    gaddr te = rd32(d + DialogRecord_textH_off);
    if (te && rd32(te))
        TERec_set_hText(rd32(te), tb_NewHandle(0, false, false)); /* the item owns its text */
    wr16(d + DialogRecord_editField_off, (uint16_t)-1);
}

static void make_items_from(gaddr d, int from)
{
    int n = item_count(d);
    int first_edit = 0;
    for (int i = from; i <= n; i++) {
        gaddr made = make_item(d, i);
        if ((item_type(d, i) & 0x7F) == editText && !first_edit)
            first_edit = i;
        wr32(item_at(d, i), made); /* user items keep their (nil) procedure */
    }
    if (from == 1) {
        wr16(d + DialogRecord_editField_off, (uint16_t)-1);
        wr32(d + DialogRecord_textH_off, 0);
    }
    if (first_edit)
        make_edit(d, first_edit);
    else if (!rd32(d + DialogRecord_textH_off))
        wr32(d + DialogRecord_textH_off, new_dialog_te(d, (qrect){ 0, 0, 0, 0 }));
}

static void make_items(gaddr d) { make_items_from(d, 1); }

/* The size of an item list's items, after its count word. */
static uint32_t ditl_items_size(gaddr p)
{
    int n = (int16_t)rd16(p) + 1;
    gaddr at = p + 2;
    for (int i = 0; i < n; i++)
        at += ITEM_HEADER + ((rd8(at + 13) + 1u) & ~1u);
    return at - (p + 2);
}

/* AppendDITL(dialog, theDITL, method): the list's items added after the
 * dialog's, placed over the dialog (overlayDITL 0), to the right of it
 * (appendDITLRight 1, the window growing to hold them), below it
 * (appendDITLBottom 2), or relative to item -method's top left corner. */
void tb_AppendDITL(gaddr d, gaddr ditl, int16_t method)
{
    gaddr items = items_handle(d);
    if (!d || !items || !rd32(items) || !ditl || !rd32(ditl))
        return;
    int old = item_count(d), added = (int16_t)rd16(rd32(ditl)) + 1;
    qrect port = qrect_get(d + GrafPort_portRect_off);
    int dh = 0, dv = 0;
    if (method == 1)
        dh = port.right;
    else if (method == 2)
        dv = port.bottom;
    else if (method < 0 && -method <= old) {
        qrect r = item_rect(d, -method);
        dh = r.left;
        dv = r.top;
    }
    uint32_t have = (uint32_t)tb_GetHandleSize(items), more = ditl_items_size(rd32(ditl));
    tb_SetHandleSize(items, (int32_t)(have + more));
    if (rd16(LM_MemErr))
        return;
    gmemcpy(rd32(items) + have, rd32(ditl) + 2, more);
    wr16(rd32(items), (uint16_t)(old + added - 1));
    int right = port.right, bottom = port.bottom;
    for (int i = old + 1; i <= old + added; i++) {
        gaddr it = item_at(d, i);
        qrect r = qrect_get(it + 4);
        r.left += dh;
        r.right += dh;
        r.top += dv;
        r.bottom += dv;
        qrect_put(it + 4, r);
        if (r.right + 8 > right)
            right = r.right + 8;
        if (r.bottom + 8 > bottom)
            bottom = r.bottom + 8;
    }
    make_items_from(d, old + 1);
    if (method == 1 || method == 2)
        tb_SizeWindow(d, (int16_t)(right - port.left), (int16_t)(bottom - port.top), true);
    /* The new items are drawn at the next update (Appearance Sample's Mega
     * Dialog changes its tab's items so, and showed only the parts of its
     * static and edit text that old controls' erasing had invalidated). */
    if (WindowRecord_visible(d)) {
        gaddr saved = qd_port();
        tb_SetPort(d);
        gaddr rp = mm_scratch_ptr(8, false);
        for (int i = old + 1; i <= old + added; i++) {
            qrect r = item_rect(d, i);
            int out = (item_type(d, i) & 0x7F) == editText ? 4 : 0; /* with its frame */
            qrect_put(rp, (qrect){ (int16_t)(r.top - out), (int16_t)(r.left - out), (int16_t)(r.bottom + out),
                                   (int16_t)(r.right + out) });
            tb_InvalRect(rp);
        }
        tb_DisposePtr(rp);
        tb_SetPort(saved);
    }
}

/* ShortenDITL(dialog, numberItems): the last items go. */
void tb_ShortenDITL(gaddr d, int16_t count)
{
    int n = item_count(d);
    if (count <= 0 || !n)
        return;
    if (count > n)
        count = (int16_t)n;
    int keep = n - count;
    /* As the Dialog Manager did, the items going are erased and their
     * places invalidated: StuffIt Expander's Preferences change pages by
     * ShortenDITL and AppendDITL and draw only the new page's items, so the
     * old page's text stayed under them. */
    if (WindowRecord_visible(d)) {
        gaddr saved = qd_port();
        tb_SetPort(d);
        gaddr rp = mm_scratch_ptr(8, false);
        for (int i = keep + 1; i <= n; i++) {
            qrect r = item_rect(d, i);
            if (r.left >= 8192) /* hidden (HideDialogItem) */
                continue;
            int out = (item_type(d, i) & 0x7F) == editText ? 4 : 0; /* with its frame */
            qrect_put(rp, (qrect){ (int16_t)(r.top - out), (int16_t)(r.left - out), (int16_t)(r.bottom + out),
                                   (int16_t)(r.right + out) });
            tb_EraseRect(rp);
            tb_InvalRect(rp);
        }
        tb_DisposePtr(rp);
        tb_SetPort(saved);
    }
    for (int i = keep + 1; i <= n; i++) {
        int type = item_type(d, i) & 0x7F;
        gaddr h = item_handle(d, i);
        /* The TERec gets its own text again before the item's goes. */
        if (edit_item(d) == i)
            idle_edit(d);
        if ((type & ctrlItem) && h)
            tb_DisposeControl(h);
        else if ((type == statText || type == editText) && h)
            tb_DisposeHandle(h);
    }
    gaddr items = items_handle(d);
    gaddr end = keep ? item_at(d, keep) + ITEM_HEADER + ((rd8(item_at(d, keep) + 13) + 1u) & ~1u) : rd32(items) + 2;
    tb_SetHandleSize(items, (int32_t)(end - rd32(items)));
    wr16(rd32(items), (uint16_t)(keep - 1));
}

int16_t tb_CountDITL(gaddr d) { return (int16_t)item_count(d); }

/* A dialog, with Mac OS 8's flags ('dlgx', NewFeaturesDialog): the
 * theme's background, a root control the item controls go in, and the
 * standard controls in Platinum.  As the Dialog Manager did, NewDialog
 * makes a plain window (a GrafPort) and NewColorDialog a colour one;
 * GetNewDialog makes a colour one when the dialog has a 'dctb' (Microsoft
 * Word 5.0 centres its dialogs from portBits.bounds, which a CGrafPort
 * does not have).  Dialogs with Mac OS 8's features are colour windows. */
static gaddr new_dialog(gaddr dst, gaddr r, gaddr tit, int8_t vis, int16_t procid, gaddr behind, int8_t gaflag,
                        int32_t rc, gaddr items, uint32_t flags, bool color)
{
    gaddr d = dst ? dst : tb_NewPtr(DialogRecord_SIZEOF, false, true);
    if (!d)
        return 0;
    if (color || flags)
        tb_NewCWindow(d, r, tit, 0, procid, behind, gaflag, rc);
    else
        tb_NewWindow(d, r, tit, 0, procid, behind, gaflag, rc);
    WindowRecord_set_windowKind(d, dialogKind);
    wr32(d + DialogRecord_items_off, items);
    wr16(d + DialogRecord_aDefItem_off, 1);
    wr16(d + DialogRecord_editOpen_off, 0);
    gaddr saved = qd_port();
    tb_SetPort(d);
    tb_TextFont((int16_t)rd16(LM_DlgFont));
    tb_TextSize(12);
    tb_SetPort(saved);
    if (flags) {
        int x = extra_index(d, true);
        if (x >= 0)
            extras[x].flags = flags;
        if (flags & kDialogFlagsUseThemeBackground)
            tb_SetThemeWindowBackground(d, 1, false); /* kThemeBrushDialogBackgroundActive */
        if (flags & (kDialogFlagsUseThemeControls | kDialogFlagsUseThemeBackground))
            ctl_set_window_themed(d, true);
        if (flags & kDialogFlagsUseControlHierarchy)
            tb_CreateRootControl(d, 0);
    }
    make_items(d);
    if (vis)
        tb_ShowWindow(d);
    return d;
}

gaddr tb_NewDialog(gaddr dst, gaddr r, gaddr tit, int8_t vis, int16_t procid, gaddr behind, int8_t gaflag, int32_t rc,
                   gaddr items)
{
    return new_dialog(dst, r, tit, vis, procid, behind, gaflag, rc, items, 0, false);
}

gaddr tb_NewFeaturesDialog(gaddr dst, gaddr r, gaddr tit, int8_t vis, int16_t procid, gaddr behind, int8_t gaflag,
                           int32_t rc, gaddr items, uint32_t flags)
{
    return new_dialog(dst, r, tit, vis, procid, behind, gaflag, rc, items, flags, true);
}

/* 'dftb': version, count, then for each item 0 (none) or 1 and a
 * ControlFontStyleRec's fields with a font name after them.  Its entries
 * are for the items from base + 1 on: a dialog's own, or those
 * AppendDialogItemList adds from the item list with the 'dftb''s ID
 * (Appearance Sample's Mega Dialog's Grab Bag tab has its bevel buttons'
 * small fonts so). */
static void apply_dftb(gaddr d, int16_t id, int base)
{
    gaddr h = tb_GetResource((int32_t)fourcc("dftb"), id);
    if (!h || !rd32(h))
        return;
    uint32_t len = (uint32_t)tb_GetHandleSize(h);
    gaddr p = rd32(h);
    if (len < 4 || rd16(p) != 0)
        return;
    int n = (int16_t)rd16(p + 2);
    int x = extra_index(d, true);
    if (x < 0 || n <= 0)
        return;
    if (extras[x].nfonts < base + n) {
        extras[x].fonts = bb_realloc(extras[x].fonts, (size_t)(base + n) * 24, BB_BYTES);
        extras[x].nfonts = base + n;
    }
    memset(extras[x].fonts + base, 0, (size_t)n * 24); /* not the items' before them */
    uint32_t o = 4;
    for (int i = base; i < base + n && o + 2 <= len; i++) {
        int type = (int16_t)rd16(p + o);
        o += 2;
        if (type != 1)
            continue;
        if (o + 24 + 1 > len)
            break;
        uint8_t *f = extras[x].fonts[i];
        gget(f, p + o, 24);
        int flags = f[0] << 8 | f[1];
        uint32_t nl = rd8(p + o + 24);
        if ((flags & 0x200) && nl) { /* kDialogFontUseFontNameMask: the font by name */
            gaddr name = tb_NewPtr(256, false, true), num = tb_NewPtr(2, false, true);
            gmemcpy(name, p + o + 24, nl + 1);
            tb_GetFNum(name, num);
            f[2] = (uint8_t)(rd16(num) >> 8);
            f[3] = (uint8_t)rd16(num);
            flags |= 1;
            f[0] = (uint8_t)(flags >> 8);
            f[1] = (uint8_t)flags;
            tb_DisposePtr(num);
            tb_DisposePtr(name);
        }
        o += 24 + 1 + nl;
        if (i < item_count(d) && (item_type(d, i + 1) & ctrlItem) && item_handle(d, i + 1)) {
            gaddr rec = mm_scratch_ptr(24, false);
            gput(rec, f, 24);
            tb_SetControlFontStyle(item_handle(d, i + 1), rec);
            tb_DisposePtr(rec);
        }
        h = tb_GetResource((int32_t)fourcc("dftb"), id); /* (memory may have moved) */
        p = h && rd32(h) ? rd32(h) : 0;
        if (!p)
            break;
        x = extra_index(d, true);
    }
}

/* 'ictb' (the item list's ID, with a 'dctb'): for each item its data and
 * offset words; a text item's data says which fields of the 20-byte text
 * style at the offset apply (bit 0 font, 1 face, 2 size, 3 colour, 4 the
 * size added, 15 the font by the name at an offset).  Text items take the
 * font, face and size, kept as 'dftb' styles are; an item 'dftb' styled
 * keeps that. */
static void apply_ictb(gaddr d, int16_t id)
{
    gaddr h = tb_GetResource((int32_t)fourcc("ictb"), id);
    if (!h || !rd32(h))
        return;
    uint32_t len = (uint32_t)tb_GetHandleSize(h);
    int n = item_count(d);
    int x = extra_index(d, true);
    if (x < 0 || n <= 0)
        return;
    if (extras[x].nfonts < n) {
        extras[x].fonts = bb_realloc(extras[x].fonts, (size_t)n * 24, BB_BYTES);
        memset(extras[x].fonts + extras[x].nfonts, 0, (size_t)(n - extras[x].nfonts) * 24);
        extras[x].nfonts = n;
    }
    for (int i = 1; i <= n && (uint32_t)i * 4 <= len; i++) {
        int type = item_type(d, i) & 0x7F;
        gaddr p = rd32(h);
        int data = rd16(p + (uint32_t)(i - 1) * 4);
        uint32_t off = rd16(p + (uint32_t)(i - 1) * 4 + 2);
        uint8_t *f = extras[x].fonts[i - 1];
        if ((type != statText && type != editText) || !(data & 0x8017) || off + 20 > len || (f[0] | f[1]))
            continue;
        int flags = 0;
        int16_t font = (int16_t)rd16(p + off);
        if (data & 0x8000) { /* the font by name */
            uint32_t at = (uint16_t)font;
            if (at < len && at + 1 + rd8(p + at) <= len) {
                gaddr name = mm_scratch_ptr(256, true), num = mm_scratch_ptr(2, true);
                gmemcpy(name, rd32(h) + at, rd8(rd32(h) + at) + 1u);
                tb_GetFNum(name, num);
                font = (int16_t)rd16(num);
                flags |= 1;
                tb_DisposePtr(num);
                tb_DisposePtr(name);
                p = rd32(h);
            }
        } else if (data & 1) {
            flags |= 1;
        }
        if (data & 2)
            flags |= 2;
        if (data & 0x14)
            flags |= (data & 0x10) ? 0x104 : 4;
        int16_t size = (int16_t)rd16(p + off + 4);
        f[0] = (uint8_t)(flags >> 8);
        f[1] = (uint8_t)flags;
        f[2] = (uint8_t)(font >> 8);
        f[3] = (uint8_t)font;
        f[4] = (uint8_t)(size >> 8);
        f[5] = (uint8_t)size;
        f[6] = 0;
        f[7] = (uint8_t)rd16(p + off + 2);
    }
}

gaddr tb_NewColorDialog(gaddr dst, gaddr r, gaddr tit, int8_t vis, int16_t procid, gaddr behind, int8_t gaflag,
                        int32_t rc, gaddr items)
{
    return new_dialog(dst, r, tit, vis, procid, behind, gaflag, rc, items, 0, true);
}

/* System 7's automatic positions (the word after a DLOG's or a WIND's
 * title, an ALRT's last): 0x0A in the low byte, then the method (1 centred, 2 where
 * alerts go, 3 staggered) and where (1 the main screen, 3 the parent
 * window's screen, 5 over the parent window, the front one).  Centred
 * across; down, half the room above it centred, a fifth where alerts go
 * (Mac OS 9 puts SimpleText's save changes dialog and Appearance Sample's
 * Standard Alert dialog so).  The window's whole frame is placed, below
 * the menu bar. */
bool wm_auto_position(gaddr d, uint16_t pos)
{
    int method = (pos >> 11) & 3, where = pos >> 13;
    if ((pos & 0xFF) != 0x0A || method == 0 || method == 3 || !d)
        return false;
    qrect area = { (int16_t)rd16(LM_MBarHeight), 0, (int16_t)g_screen_height, (int16_t)g_screen_width };
    if (where == 5) {
        for (gaddr w = rd32(LM_WindowList); w; w = WindowRecord_nextWindow(w))
            if (w != d && WindowRecord_visible(w)) {
                hrgn g;
                hrgn_init(&g);
                rgn_read(WindowRecord_strucRgn(w), &g);
                area = hrgn_bbox(&g);
                hrgn_free(&g);
                break;
            }
    }
    hrgn g;
    hrgn_init(&g);
    rgn_read(WindowRecord_strucRgn(d), &g);
    qrect s = hrgn_bbox(&g);
    hrgn_free(&g);
    if (s.right <= s.left || s.bottom <= s.top)
        return false;
    int w = s.right - s.left, h = s.bottom - s.top;
    int left = area.left + (area.right - area.left - w) / 2;
    int room = area.bottom - area.top - h;
    int top = area.top + (room > 0 ? (method == 1 ? room / 2 : room / 5) : 0);
    /* the content's place: the frame's offset from it kept */
    hrgn_init(&g);
    rgn_read(WindowRecord_contRgn(d), &g);
    qrect c = hrgn_bbox(&g);
    hrgn_free(&g);
    tb_MoveWindow(d, (int16_t)(left + (c.left - s.left)), (int16_t)(top + (c.top - s.top)), false);
    return true;
}

/* DLOG: bounds(8), procID(2), visible(1), pad, goAway(1), pad, refCon(4), itemsID(2), title. */
gaddr dialog_from_resource(int16_t id, gaddr dst, gaddr behind, int vis_override, int32_t refcon_override,
                           bool use_refcon)
{
    gaddr dlog = tb_GetResource((int32_t)fourcc("DLOG"), id);
    if (!dlog || !rd32(dlog))
        return 0;
    int16_t ditl_id = (int16_t)rd16(rd32(dlog) + 18);
    gaddr ditl = tb_GetResource((int32_t)fourcc("DITL"), ditl_id);
    if (!ditl || !rd32(ditl))
        return 0;
    uint32_t items = ditl;
    tb_HandToHand(&items);
    tb_HLock(dlog);
    gaddr p = rd32(dlog);
    int vis = vis_override >= 0 ? vis_override : rd8(p + 10);
    int32_t rc = use_refcon ? refcon_override : (int32_t)rd32(p + 14);
    /* 'dlgx' (version 0, flags) asks for Mac OS 8's features. */
    gaddr x = tb_GetResource((int32_t)fourcc("dlgx"), id);
    uint32_t flags = x && rd32(x) && tb_GetHandleSize(x) >= 6 && rd16(rd32(x)) == 0 ? rd32(rd32(x) + 2) : 0;
    gaddr dctb = tb_GetResource((int32_t)fourcc("dctb"), id);
    bool color = dctb && rd32(dctb);
    p = rd32(dlog);
    /* Shown after its fonts and colours are in. */
    gaddr d = new_dialog(dst, p, p + 20, 0, (int16_t)rd16(p + 8), behind, (int8_t)rd8(p + 12), rc, items, flags,
                         color);
    tb_HUnlock(dlog);
    if (d && color && rd32(dctb) && (int16_t)rd16(rd32(dctb) + 6) != -1) /* ctSize -1: the default colours */
        tb_SetWinColor(d, dctb);
    if (d)
        apply_dftb(d, id, 0);
    if (d && color)
        apply_ictb(d, ditl_id);
    uint32_t tl = (uint32_t)rd8(rd32(dlog) + 20), at = (21 + tl + 1) & ~1u;
    if (d && (uint32_t)tb_GetHandleSize(dlog) >= at + 2)
        wm_auto_position(d, rd16(rd32(dlog) + at));
    if (d && vis)
        tb_ShowWindow(d);
    return d;
}

gaddr tb_GetNewDialog(int16_t id, gaddr dst, gaddr behind) { return dialog_from_resource(id, dst, behind, -1, 0, false); }

void tb_CloseDialog(gaddr d)
{
    if (!d)
        return; /* no dialog (QIF Convert disposes of a nil one) */
    ap_forget_dialog(d);
    native_forget(d);
    gaddr te = edit_te(d);
    if (te) {
        if (edit_item(d) > 0)
            TERec_set_hText(rd32(te), mm_scratch_handle(0, false)); /* the item owns its text */
        tb_TEDispose(te);
        wr32(d + DialogRecord_textH_off, 0);
    }
    int n = item_count(d);
    for (int i = 1; i <= n; i++) {
        int type = item_type(d, i) & 0x7F;
        if (type == statText || type == editText)
            tb_DisposeHandle(item_handle(d, i));
    }
    tb_CloseWindow(d); /* disposes the controls */
    gaddr items = items_handle(d);
    if (items) {
        /* A raw NewDialog is often passed a DITL resource handle straight
         * from GetResource (Icon Collector's About box does), which the
         * Dialog Manager disposes on close.  Release it through the
         * Resource Manager when it is a resource, so its map entry is
         * cleared too; a plain DisposeHandle leaves the map pointing at the
         * freed handle, and the program's next GetResource of the same DITL
         * returns that dangling handle once the block is reused. */
        if (tb_HGetState(items) & 0x20) /* ST_RSRC: a resource handle */
            tb_ReleaseResource(items);
        else
            tb_DisposeHandle(items);
    }
    wr32(d + DialogRecord_items_off, 0);
    int x = extra_index(d, false);
    if (x >= 0) {
        bb_free(extras[x].fonts);
        extras[x] = (dialog_extra){ 0 };
    }
}

void tb_DisposeDialog(gaddr d)
{
    tb_CloseDialog(d);
    tb_DisposePtr(d);
}

/* ---------------------------------------------------------------------- */
/* Items */

void tb_GetDialogItem(gaddr d, int16_t n, gaddr itype, gaddr item, gaddr r)
{
    if (n < 1 || n > item_count(d))
        return;
    native_touched(d);
    gaddr it = item_at(d, n);
    if (itype) {
        wr16(itype, rd8(it + 12));
        idle_wrote(itype, 2);
    }
    if (item) {
        wr32(item, rd32(it));
        idle_wrote(item, 4);
    }
    if (r) {
        gmemcpy(r, it + 4, 8);
        idle_wrote(r, 8);
    }
}

void tb_SetDialogItem(gaddr d, int16_t n, int16_t itype, gaddr item, gaddr r)
{
    if (n < 1 || n > item_count(d))
        return;
    native_touched(d);
    gaddr it = item_at(d, n);
    wr32(it, item);
    gmemcpy(it + 4, r, 8);
    wr8(it + 12, (uint8_t)itype);
}

/* A text item's handle, given it or (with the Appearance Manager) the
 * control GetDialogItemAsControl gave for the item: MacMAME sets its
 * static text through the control, whose record was resized to the text. */
static gaddr text_handle(gaddr h)
{
    gaddr d;
    int n;
    if (ap_stand_in_item(h, &d, &n) && is_dialog(d) && n >= 1 && n <= item_count(d))
        return item_handle(d, n);
    return h;
}

void tb_GetDialogItemText(gaddr item, gaddr text)
{
    item = text_handle(item);
    native_touched_handle(item);
    uint32_t n = text_size(item);
    if (n > 255)
        n = 255;
    wr8(text, (uint8_t)n);
    if (n)
        gmemcpy(text + 1, rd32(item), n);
}

static void draw_item(gaddr d, int n);
static bool theme_alert_icon(gaddr h, gaddr rp);

void tb_SetDialogItemText(gaddr item, gaddr text)
{
    item = text_handle(item);
    if (!item)
        return;
    native_touched_handle(item);
    uint32_t n = rd8(text);
    tb_SetHandleSize(item, (int32_t)n);
    if (n)
        gmemcpy(rd32(item), text + 1, n);
    /* Redraw it if it belongs to the current port's dialog. */
    gaddr d = qd_port();
    if (!is_dialog(d))
        return;
    int i = item_for_handle(d, item);
    if (!i)
        return;
    if (i == edit_item(d) && edit_te(d)) {
        tb_TECalText(edit_te(d));
        tb_TESetSelect(32767, 32767, edit_te(d));
    }
    if (WindowRecord_visible(d)) {
        gaddr r = mm_scratch_ptr(8, false);
        qrect_put(r, item_rect(d, i));
        uint16_t bk[3];
        bool pane = ap_pane_background(d, item_rect(d, i), bk);
        tb_EraseRect(r);
        if (pane)
            ap_pane_background_end(bk);
        tb_DisposePtr(r);
        draw_item(d, i);
    }
}

void tb_SelectDialogItemText(gaddr d, int16_t n, int16_t start, int16_t stop)
{
    native_touched(d);
    if (n >= 1 && n <= item_count(d) && (item_type(d, n) & 0x7F) == editText)
        activate_edit(d, n, start, stop);
}

void tb_HideDialogItem(gaddr d, int16_t n)
{
    if (n < 1 || n > item_count(d))
        return;
    native_touched(d);
    qrect r = item_rect(d, n);
    if (r.left > 8192)
        return;
    gaddr h = item_handle(d, n);
    if (item_type(d, n) & ctrlItem)
        tb_HideControl(h);
    r.left += 16384;
    r.right += 16384;
    qrect_put(item_at(d, n) + 4, r);
}

void tb_ShowDialogItem(gaddr d, int16_t n)
{
    if (n < 1 || n > item_count(d))
        return;
    native_touched(d);
    qrect r = item_rect(d, n);
    if (r.left <= 8192)
        return;
    r.left -= 16384;
    r.right -= 16384;
    qrect_put(item_at(d, n) + 4, r);
    if (item_type(d, n) & ctrlItem)
        tb_ShowControl(item_handle(d, n));
    else
        draw_item(d, n);
}

int16_t tb_FindDialogItem(gaddr d, uint32_t pt)
{
    int n = item_count(d), h = pt_h(pt), v = pt_v(pt);
    for (int i = 1; i <= n; i++) {
        qrect r = item_rect(d, i);
        if (h >= r.left && h < r.right && v >= r.top && v < r.bottom)
            return (int16_t)(i - 1);
    }
    return -1;
}

/* ---------------------------------------------------------------------- */
/* Drawing */

/* Static text with ^0..^3 replaced by the ParamText strings. */
static void draw_text_item(gaddr h, qrect r, bool substitute)
{
    uint32_t n = text_size(h);
    uint8_t *src = bb_malloc(n ? n : 1, BB_BYTES), *out = bb_malloc(n + 4 * 256 + 1, BB_BYTES);
    gget(src, rd32(h), n);
    uint32_t k = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (substitute && src[i] == '^' && i + 1 < n && src[i + 1] >= '0' && src[i + 1] <= '3') {
            gaddr s = rd32(LM_DAStrings + (uint32_t)(src[i + 1] - '0') * 4);
            if (s && rd32(s)) {
                uint32_t sl = rd8(rd32(s));
                gget(out + k, rd32(s) + 1, sl);
                k += sl;
            }
            i++;
        } else {
            out[k++] = src[i];
        }
    }
    gaddr text = mm_scratch_ptr((int32_t)(k ? k : 1), false);
    gput(text, out, k);
    gaddr rp = mm_scratch_ptr(8, false);
    qrect_put(rp, r);
    tb_TETextBox(text, (int32_t)k, rp, teJustLeft);
    tb_DisposePtr(rp);
    tb_DisposePtr(text);
    bb_free(src);
    bb_free(out);
}

/* Platinum's edit text: white inside a well frame, the one being edited
 * with the focus ring (theme dialogs, in colour); a theme file's frame
 * and focus ring under a theme. */
static bool platinum_edit(gaddr d)
{
    return (dialog_flags(d) & (kDialogFlagsUseThemeBackground | kDialogFlagsUseThemeControls)) &&
           g_appearance != MACHINE_APPEARANCE_NATIVE && ap_in_color();
}

static void focus_ring(gaddr d, int n, bool on)
{
    if (n < 1 || n > item_count(d) || (item_type(d, n) & 0x7F) != editText || !platinum_edit(d))
        return;
    qrect r = item_rect(d, n);
    if (r.left > 8192)
        return;
    gaddr saved = qd_port();
    tb_SetPort(d);
    ap_focus_rect((qrect){ (int16_t)(r.top - 4), (int16_t)(r.left - 4), (int16_t)(r.bottom + 4), (int16_t)(r.right + 4) },
                  on && WindowRecord_hilited(d));
    tb_SetPort(saved);
}

static void draw_item(gaddr d, int n)
{
    int type = item_type(d, n) & 0x7F;
    qrect r = item_rect(d, n);
    if (r.left > 8192)
        return; /* hidden */
    gaddr h = item_handle(d, n);
    gaddr rp = mm_scratch_ptr(8, false);
    qrect_put(rp, r);
    uint16_t bk[3];
    bool pane = !(type & ctrlItem) && ap_pane_background(d, r, bk);
    item_font_saved fs;
    item_font_begin(d, n, &fs);
    if (type & ctrlItem) {
        if (h)
            tb_Draw1Control(h);
    } else if (type == statText) {
        /* Deactivated through its control (DeactivateControl on what
         * GetDialogItemAsControl gave, as Appearance Sample's Mega Dialog
         * does), in the theme's inactive text colour. */
        uint16_t c[3];
        bool dim = ap_in_color() && ap_item_inactive(d, n) && ap_text_rgb(2, c);
        /* On a theme's dialog background, in the theme's dialog text colour
         * (Hi-Tech's is white on its dark grey). */
        bool tinted = !dim && g_appearance == MACHINE_APPEARANCE_THEME && ap_in_color() &&
                      (dialog_flags(d) & kDialogFlagsUseThemeBackground) && thme_text_rgb(1, c);
        if (dim || tinted)
            qd_set_fg_override(c);
        draw_text_item(h, r, true);
        if (dim || tinted)
            qd_set_fg_override(NULL);
    } else if (type == editText) {
        qrect f = { (int16_t)(r.top - 3), (int16_t)(r.left - 3), (int16_t)(r.bottom + 3), (int16_t)(r.right + 3) };
        bool platinum = platinum_edit(d);
        if (platinum) {
            ap_fill_grey((qrect){ (int16_t)(r.top - 2), (int16_t)(r.left - 2), (int16_t)(r.bottom + 2), (int16_t)(r.right + 2) }, 0xFFFF);
            ap_well_frame((qrect){ (int16_t)(r.top - 2), (int16_t)(r.left - 2), (int16_t)(r.bottom + 2), (int16_t)(r.right + 2) },
                          WindowRecord_hilited(d) ? 1 : 0);
        } else if (!native_draw_edit_frame(f, n == edit_item(d))) {
            gaddr fp = mm_scratch_ptr(8, false);
            qrect_put(fp, f);
            tb_PenNormal();
            tb_FrameRect(fp);
            tb_DisposePtr(fp);
        }
        edit_bk bk;
        edit_bk_begin(d, &bk);
        if (n == edit_item(d) && edit_te(d))
            tb_TEUpdate(rp, edit_te(d));
        else
            draw_text_item(h, r, false);
        edit_bk_end(&bk);
        if (platinum && n == edit_item(d) && edit_te(d))
            focus_ring(d, n, true);
    } else if (type == userItem && ap_item_draw(d, n)) {
        /* its stand-in's drawing procedure (a user pane's) */
    } else if (type == iconItem) {
        if (h && !theme_alert_icon(h, rp))
            tb_PlotIcon(rp, h);
    } else if (type == picItem) {
        if (h)
            tb_DrawPicture(h, rp);
    } else if (type == userItem && h && bare_tvector(h)) {
        /* A PowerPC program's procedure given as a bare transition vector
         * (no NewUserItemUPP): its PowerPC code (Biorhythms 5.5,
         * GraphicConverter's PPC beta, MacBPM Manager 3.0), as aem.c
         * calls Apple event handlers given so. */
        uint32_t args[2] = { d, (uint32_t)n };
        ppc_call(h, args, 2);
    } else if (type == userItem && h) {
        gaddr sp0 = g_cpu->a[7];
        guest_push_backstop();
        cpu_push32(g_cpu, d);
        cpu_push16(g_cpu, (uint16_t)n);
        guest_call(h);
        guest_result(sp0, 0);
    }
    item_font_end(d, &fs);
    if (pane)
        ap_pane_background_end(bk);
    tb_DisposePtr(rp);
}

/* The stop, note and caution icons ('ICON' 0-2) in a theme file's own
 * look, when it has them (its 'tic#' 'stop', 'note', 'caut'). */
static bool theme_alert_icon(gaddr h, gaddr rp)
{
    static const char *const kinds[] = { "stop", "note", "caut" };
    int16_t id;
    if (!thme_in_use())
        return false;
    for (int k = 0; k < 3; k++)
        if (h == tb_GetResource((int32_t)fourcc("ICON"), (int16_t)k) && thme_icon_id(fourcc(kinds[k]), &id))
            return tb_PlotIconID(rp, 0, 0, id) == noErr;
    return false;
}

/* For the items' stand-in controls (cdefs_appearance.c). */
void dialog_draw_item(gaddr d, int n)
{
    if (n < 1 || n > item_count(d))
        return;
    gaddr saved = qd_port();
    tb_SetPort(d);
    draw_item(d, n);
    tb_SetPort(saved);
}

void dialog_select_item_text(gaddr d, int n, int start, int end)
{
    if (n >= 1 && n <= item_count(d) && (item_type(d, n) & 0x7F) == editText)
        activate_edit(d, n, start, end);
}

gaddr dialog_item_te(gaddr d, int n) { return n == edit_item(d) ? edit_te(d) : 0; }

static void draw_default_ring(gaddr d)
{
    int x = extra_index(d, false);
    if (x < 0 || !extras[x].ring)
        return;
    int n = (int16_t)rd16(d + DialogRecord_aDefItem_off);
    if (n < 1 || n > item_count(d) || !(item_type(d, n) & ctrlItem))
        return;
    qrect r = item_rect(d, n);
    gaddr button = item_handle(d, n);
    if (button && rd32(button) && ctl_platinum(button)) { /* Platinum's ring */
        uint8_t hil = ControlRecord_contrlHilite(rd32(button));
        ap_default_ring(qrect_get(rd32(button) + ControlRecord_contrlRect_off), hil == 255 ? 0 : 1);
        return;
    }
    if (button && rd32(button) && theme_draw_ring(r, ControlRecord_contrlHilite(rd32(button)) != 255))
        return; /* a Kaleidoscope scheme's */
    gaddr rp = mm_scratch_ptr(8, false);
    qrect_put(rp, (qrect){ (int16_t)(r.top - 4), (int16_t)(r.left - 4), (int16_t)(r.bottom + 4), (int16_t)(r.right + 4) });
    tb_PenSize(3, 3);
    tb_FrameRoundRect(rp, 16, 16);
    tb_PenNormal();
    tb_DisposePtr(rp);
}

void tb_DrawDialog(gaddr d)
{
    gaddr saved = qd_port();
    tb_SetPort(d);
    /* In item order, controls among the rest, as the Dialog Manager draws
     * them: a later item over an earlier one (SimpleText's save dialog
     * puts its icons over wide, untitled radio buttons). */
    int n = item_count(d);
    for (int i = 1; i <= n; i++) {
        if (item_type(d, i) & ctrlItem) {
            gaddr c = item_handle(d, i);
            if (c && rd32(c))
                tb_Draw1Control(c);
        } else {
            draw_item(d, i);
        }
    }
    /* Controls the program added with NewControl, outside the item list,
     * are the dialog's too (DrawControls draws them all): Installer VISE's
     * Install Location pop-up.  With a root control, those in it that are
     * not items (an embedded control is drawn with its embedder). */
    gaddr root = ctl_window_root(d);
    for (gaddr c = WindowRecord_controlList(d); c && rd32(c); c = ControlRecord_nextControl(rd32(c))) {
        bool item = false;
        for (int i = 1; i <= n && !item; i++)
            item = (item_type(d, i) & ctrlItem) && item_handle(d, i) == c;
        if (item)
            continue;
        ctl_info *ci = ctl_find(c);
        if (c == root) {
            gaddr subs[256];
            int k = ctl_subcontrols(root, subs, 256);
            for (int j = 0; j < k; j++) {
                bool sub_item = false;
                for (int i = 1; i <= n && !sub_item; i++)
                    sub_item = (item_type(d, i) & ctrlItem) && item_handle(d, i) == subs[j];
                if (!sub_item)
                    tb_Draw1Control(subs[j]);
            }
        } else if (!ci || !ci->parent) {
            tb_Draw1Control(c);
        }
    }
    draw_default_ring(d);
    tb_SetPort(saved);
}

void tb_UpdateDialog(gaddr d, gaddr rgn) { tb_DrawDialog(d); }

void tb_PlotIcon(gaddr rect, gaddr icon)
{
    if (!icon || !rd32(icon))
        return;
    gaddr bm = mm_scratch_ptr(14, true);
    gaddr src = mm_scratch_ptr(8, false);
    tb_HLock(icon);
    wr32(bm, rd32(icon));
    wr16(bm + 4, 4);
    qrect_put(bm + 6, (qrect){ 0, 0, 32, 32 });
    qrect_put(src, (qrect){ 0, 0, 32, 32 });
    gaddr port = qd_port();
    tb_CopyBits(bm, port + GrafPort_portBits_off, src, rect, srcCopy, 0);
    tb_HUnlock(icon);
    tb_DisposePtr(src);
    tb_DisposePtr(bm);
}

/* ---------------------------------------------------------------------- */
/* Events */

static bool item_enabled(gaddr d, int n) { return n >= 1 && n <= item_count(d) && !(item_type(d, n) & itemDisable); }

int8_t tb_IsDialogEvent(gaddr evt)
{
    int what = (int16_t)rd16(evt);
    if (what == updateEvt || what == activateEvt)
        return kind_dialog(rd32(evt + EventRecord_message_off));
    gaddr front = tb_FrontWindow();
    if (!kind_dialog(front))
        return 0;
    if (what == mouseDown) {
        gaddr wp = mm_scratch_ptr(4, true);
        int16_t part = tb_FindWindow(rd32(evt + EventRecord_where_off), wp);
        bool mine = part == inContent && rd32(wp) == front;
        tb_DisposePtr(wp);
        return mine;
    }
    return what == keyDown || what == autoKey || what == nullEvent;
}

static bool host_alert_instead(gaddr d, gaddr itemp, bool modal, gaddr filter);

int8_t tb_DialogSelect(gaddr evt, gaddr dpp, gaddr itemp)
{
    int what = (int16_t)rd16(evt);
    gaddr d = (what == updateEvt || what == activateEvt) ? rd32(evt + EventRecord_message_off) : tb_FrontWindow();
    if (!is_dialog(d))
        return 0;
    /* A program's own loop for a movable modal alert (SimpleText's "Save
     * changes?"): the host's alert answers it. */
    if (d == tb_FrontWindow() && host_alert_instead(d, itemp, false, 0)) {
        idle_work();
        if (dpp)
            wr32(dpp, d);
        return 1;
    }
    /* An event to handle is work; any other (a null event) only blinks
     * the caret, TEIdle saying what it writes, and answers the dialog. */
    if (what == updateEvt || what == activateEvt || what == mouseDown || what == keyDown || what == autoKey)
        idle_work();
    if (dpp) {
        wr32(dpp, d);
        idle_wrote(dpp, 4);
    }
    gaddr saved = qd_port();
    tb_SetPort(d);
    int8_t result = 0;
    gaddr te = edit_item(d) > 0 ? edit_te(d) : 0; /* the TERec, while an edit text item has it */
    switch (what) {
    case updateEvt:
        tb_BeginUpdate(d);
        tb_DrawDialog(d);
        tb_EndUpdate(d);
        break;
    case activateEvt: {
        bool on = rd16(evt + EventRecord_modifiers_off) & 1;
        if (te) {
            edit_bk bk;
            edit_bk_begin(d, &bk);
            if (on)
                tb_TEActivate(te);
            else
                tb_TEDeactivate(te);
            edit_bk_end(&bk);
            focus_ring(d, edit_item(d), on);
        }
        /* Mac OS 8's dialogs dim their controls when inactive, and draw
         * them in their new state at once, not at the next update: a
         * dialog just shown has them all by its activate event, before
         * the update.  sixtyforce's Video Settings filter takes the update
         * with BeginUpdate and EndUpdate and draws nothing; the items are
         * there from the activate. */
        gaddr root = ctl_window_root(d);
        if (root) {
            if (on && tb_IsControlActive(root)) {
                if (ControlRecord_contrlVis(rd32(root)) && WindowRecord_visible(d))
                    tb_Draw1Control(root);
            } else if (on)
                tb_ActivateControl(root);
            else
                tb_DeactivateControl(root);
        }
        break;
    }
    case mouseDown: {
        gaddr pt = mm_scratch_ptr(4, false);
        wr32(pt, rd32(evt + EventRecord_where_off));
        tb_GlobalToLocal(pt);
        uint32_t p = rd32(pt);
        tb_DisposePtr(pt);
        gaddr chp = mm_scratch_ptr(4, true);
        int16_t part = tb_FindControl(p, d, chp);
        gaddr ch = rd32(chp);
        tb_DisposePtr(chp);
        int n = 0;
        if (part) {
            if (tb_TrackControl(ch, p, 0xFFFFFFFFu)) /* as the Dialog Manager did */
                n = item_for_handle(d, ch);
        } else {
            n = tb_FindDialogItem(d, p) + 1;
            if (n > 0 && (item_type(d, n) & 0x7F) == editText && te) {
                if (n != edit_item(d))
                    activate_edit(d, n, 0, 0);
                edit_bk bk;
                edit_bk_begin(d, &bk);
                tb_TEClick(p, (rd16(evt + EventRecord_modifiers_off) & 0x0200) != 0, te);
                edit_bk_end(&bk);
            } else if (n > 0 && (item_type(d, n) & 0x7F) == userItem &&
                       !ap_item_click(d, n, p, (int16_t)rd16(evt + EventRecord_modifiers_off))) {
                n = 0; /* a user pane's hit test said no */
            }
        }
        if (n > 0 && item_enabled(d, n)) {
            wr16(itemp, (uint16_t)n);
            result = 1;
        }
        break;
    }
    case keyDown:
    case autoKey: {
        if (!te || (rd16(evt + EventRecord_modifiers_off) & 0x0100))
            break;
        int c = (int)(rd32(evt + EventRecord_message_off) & 0xFF);
        if (c == '\t') { /* next edit text item */
            int n = item_count(d), cur = edit_item(d);
            for (int k = 1; k <= n; k++) {
                int i = (cur - 1 + k) % n + 1;
                if ((item_type(d, i) & 0x7F) == editText) {
                    activate_edit(d, i, 0, 32767);
                    break;
                }
            }
            break;
        }
            edit_bk bk;
            edit_bk_begin(d, &bk);
            tb_TEKey((int16_t)c, te);
            edit_bk_end(&bk);
            int n = edit_item(d);
        if (item_enabled(d, n)) {
            wr16(itemp, (uint16_t)n);
            result = 1;
        }
        break;
    }
    default:
        if (te) {
            edit_bk bk;
            edit_bk_begin(d, &bk);
            tb_TEIdle(te);
            edit_bk_end(&bk);
        }
        break;
    }
    tb_SetPort(saved);
    return result;
}

/* ---------------------------------------------------------------------- */
/* Modal dialogs */

static void flash_button(gaddr d, int n)
{
    if (!(item_type(d, n) & ctrlItem))
        return;
    gaddr ch = item_handle(d, n);
    uint32_t ticks;
    tb_HiliteControl(ch, 1);
    tb_Delay(8, &ticks);
    tb_HiliteControl(ch, 0);
}

/* Whether item n is a control dimmed for now (deactivated, or hilited
 * 255): a key does not press it, as a click would not (SimpleImage's
 * "Later", its Cancel item, dimmed while the nag counts down: Escape
 * undimmed it and answered the nag early, and the program ignored it). */
static bool item_dimmed(gaddr d, int n)
{
    if (!(item_type(d, n) & ctrlItem))
        return false;
    gaddr ch = item_handle(d, n);
    return ch && rd32(ch) && ctl_find(ch) && ControlRecord_contrlHilite(rd32(ch)) == 255;
}

/* The standard filter: Return and Enter press the default button; Escape
 * and Command-period the cancel button (when one is set). */
bool dialog_std_filter(gaddr d, gaddr evt, gaddr itemp)
{
    int what = (int16_t)rd16(evt);
    if (what != keyDown && what != autoKey)
        return false; /* nothing done: idle.c takes it for a query */
    idle_work();
    int c = (int)(rd32(evt + EventRecord_message_off) & 0xFF);
    bool cmd = (rd16(evt + EventRecord_modifiers_off) & 0x0100) != 0;
    int n = 0;
    if (c == '\r' || c == 3) {
        n = (int16_t)rd16(d + DialogRecord_aDefItem_off);
    } else if (c == 27 || (cmd && c == '.')) {
        int x = extra_index(d, false);
        n = x >= 0 ? extras[x].cancel : 0;
    }
    if (!item_enabled(d, n) || item_dimmed(d, n))
        return false;
    flash_button(d, n);
    wr16(itemp, (uint16_t)n);
    return true;
}

static void std_filter_native(cpu68k *c, uint16_t tw)
{
    uint32_t ret = cpu_pop32(c);
    gaddr itemp = cpu_pop32(c), evt = cpu_pop32(c), d = cpu_pop32(c);
    bool r = dialog_std_filter(d, evt, itemp);
    wr16(c->a[7], r ? 0x0100 : 0);
    cpu_push32(c, ret);
}

static gaddr std_filter_stub;

void dialogs_reset(void)
{
    std_filter_stub = 0;
    memset(extras, 0, sizeof extras);
}

int16_t tb_GetStdFilterProc(gaddr proc)
{
    if (!std_filter_stub)
        std_filter_stub = native_register(std_filter_native, "StdFilterProc", 0);
    wr32(proc, std_filter_stub);
    return noErr;
}

int16_t tb_SetDialogDefaultItem(gaddr d, int16_t n)
{
    wr16(d + DialogRecord_aDefItem_off, (uint16_t)n);
    int x = extra_index(d, true);
    if (x >= 0)
        extras[x].ring = true;
    return noErr;
}

int16_t tb_SetDialogCancelItem(gaddr d, int16_t n)
{
    int x = extra_index(d, true);
    if (x >= 0)
        extras[x].cancel = n;
    return noErr;
}

int16_t tb_SetDialogTracksCursor(gaddr d, int8_t tracks) { return noErr; }

/* A program's own dialog saying it needs another screen depth, checked the
 * first time ModalDialog runs it. */
static bool depth_request(gaddr d)
{
    static gaddr checked;
    if (d == checked)
        return false;
    checked = d;
    char msg[1024];
    size_t n = 0;
    msg[0] = 0;
    for (int i = 1; i <= item_count(d); i++) {
        if ((item_type(d, i) & 0x7F) != statText)
            continue;
        gaddr h = item_handle(d, i);
        if (!h || !rd32(h))
            continue;
        uint32_t len = (uint32_t)tb_GetHandleSize(h);
        uint8_t text[512];
        if (len > sizeof text)
            len = sizeof text;
        gget(text, rd32(h), len);
        if (n)
            n = append_text(msg, n, sizeof msg, (const uint8_t *)" ", 1);
        n = append_text(msg, n, sizeof msg, text, len);
    }
    return n && depth_alert(msg);
}

bool dialog_host_alert(machine_alert *a, int *result);
bool dialog_host_alerts(void);

/* ---------------------------------------------------------------------- */
/* Dialogs the host shows as its own alerts
 *
 * A dialog that only says something (static text, push buttons, an icon,
 * a picture) is shown as one of the host's alerts, as alerts are (the
 * native-dialogs setting: on unless set off), the dialog hidden meanwhile
 * and the button chosen being the item hit: the dialog a ModalDialog runs,
 * and a movable modal alert in the program's own DialogSelect loop
 * (SimpleText's "Save changes before closing?").  Nothing the host would
 * leave out may be there:
 * - in its items: push buttons (none dimmed or disabled), static text
 *   (with ParamText's strings) that says something, not side by side (a
 *   table: high scores, labels and values), icons, one picture at most
 *   (not enabled: one to click on), user items with nothing to draw or
 *   that only ring a button; no edit text, no other controls, no controls
 *   of the program's own;
 * - on the screen: nothing the program drew in it besides its items (a
 *   default button's ring aside);
 * - for ModalDialog, in its filter (or the standard one), tried out first
 *   with its drawing going to an offscreen copy and no beeps or delays: on
 *   the dialog's update, a null event, one ten minutes later, Return,
 *   Enter, Escape, Command-period and the buttons' first letters with and
 *   without Command.  One that draws, ends the dialog by itself, or answers
 *   a key with an item that is not a button keeps the dialog; the buttons
 *   it answers keys with get those keys (Return's the default button,
 *   Escape's and Command-period's the cancel button), and no others;
 * - no SetDialogTimeout.
 * Headless runs keep the dialog (the menu walker presses its buttons).
 * Such a dialog never shows itself: from ShowWindow on, the presenters and
 * the host's windows leave it out until ModalDialog decides (or the
 * program goes on to its events), and once the host shows it, what the
 * windows and the desktop showed under it is put back on the screen
 * (wm_hold.c), their update events still made for programs that redraw.
 * Once shown, a dialog the program reads or changes (GetDialogItem,
 * SetDialogItemText, HideDialogItem ...) is shown again as it is and stays
 * a dialog, as it would have been on the screen all along; so does one the
 * program comes straight back to, the host's answer not taken. */

BB_HOST static bool native_dialogs = true;
BB_HOST static bool probing; /* a filter being tried out */
/* The dialogs the host showed in their place (hidden meanwhile): whether
 * the program read or changed one afterwards or kept coming straight back
 * to it (kept: a dialog from then on), the alerts answered by then, and
 * how often it came straight back, with no other alert between. */
enum { NSHOWN = 8 };
static struct {
    gaddr dialog;
    bool kept;
    unsigned answered, straight;
} shown_native[NSHOWN];

void machine_set_native_dialogs(bool on) { native_dialogs = on; }
bool dialog_probing(void) { return probing; }

static int native_find(gaddr d)
{
    for (int i = 0; i < NSHOWN; i++)
        if (d && shown_native[i].dialog == d)
            return i;
    return -1;
}

static bool native_kept(gaddr d)
{
    int i = native_find(d);
    return i >= 0 && shown_native[i].kept;
}

/* For the tests. */
bool dialog_native_kept(gaddr d) { return native_kept(d); }

static void native_shown(gaddr d)
{
    int i = native_find(d);
    if (i < 0) {
        for (int k = 0; k < NSHOWN && i < 0; k++)
            if (!shown_native[k].dialog)
                i = k;
        if (i < 0) { /* the oldest goes */
            memmove(&shown_native[0], &shown_native[1], (NSHOWN - 1) * sizeof shown_native[0]);
            i = NSHOWN - 1;
        }
        shown_native[i].dialog = d;
        shown_native[i].kept = false;
        shown_native[i].straight = 0;
    }
    shown_native[i].answered = dialog_alerts_answered();
}

/* The program reads or changes a dialog the host showed: it is shown again,
 * a dialog from now on. */
static void native_touched(gaddr d)
{
    int i = probing ? -1 : native_find(d);
    if (i < 0 || shown_native[i].kept)
        return;
    shown_native[i].kept = true;
    if (!WindowRecord_visible(d))
        tb_ShowWindow(d);
}

/* SetDialogItemText and GetDialogItemText know the item by its handle. */
static void native_touched_handle(gaddr h)
{
    for (int i = 0; i < NSHOWN && h && !probing; i++)
        if (shown_native[i].dialog && !shown_native[i].kept && item_for_handle(shown_native[i].dialog, h))
            native_touched(shown_native[i].dialog);
}

static void native_forget(gaddr d)
{
    int i = native_find(d);
    if (i >= 0)
        shown_native[i].dialog = 0;
}

/* A dialog the host showed and hid, still in the window list, for a
 * ModalDialog that comes back to it with no other dialog in front. */
static gaddr native_hidden_dialog(void)
{
    for (int i = 0; i < NSHOWN; i++) {
        gaddr d = shown_native[i].dialog;
        if (!d || shown_native[i].kept)
            continue;
        bool listed = false;
        for (gaddr w = rd32(LM_WindowList); w && !listed; w = WindowRecord_nextWindow(w))
            listed = w == d;
        if (!listed || !is_dialog(d))
            shown_native[i].dialog = 0; /* gone (DisposeWindow) */
        else if (!WindowRecord_visible(d))
            return d;
    }
    return 0;
}

static bool button_item(gaddr d, int i)
{
    return i >= 1 && i <= item_count(d) && (item_type(d, i) & 0x7F) == (ctrlItem | btnCtrl);
}

/* The host alert's button for an item, or -1. */
static int alert_button(const machine_alert *a, int item)
{
    for (int i = 0; i < a->nbuttons; i++)
        if (a->buttons[i].item == item)
            return i;
    return -1;
}

/* The default button first (the host's first button is Return's). */
static void default_first(machine_alert *a)
{
    for (int i = 1; i < a->nbuttons; i++)
        if (a->buttons[i].is_default) {
            machine_alert_button t = a->buttons[i];
            memmove(&a->buttons[1], &a->buttons[0], (size_t)i * sizeof t);
            a->buttons[0] = t;
            return;
        }
}

/* The alert d would be: its text, buttons (the default first, then from
 * the right, as the host lays them out) and kind, and the items of the
 * icon of its own and the picture it has. */
static bool alert_items(gaddr d, machine_alert *a, int *icon, int *picture)
{
    memset(a, 0, sizeof *a);
    a->kind = MACHINE_ALERT_PLAIN;
    *icon = *picture = 0;
    int n = item_count(d);
    int16_t right[8];
    size_t tn = 0;
    for (int i = 1; i <= n; i++) {
        int type = item_type(d, i) & 0x7F;
        gaddr h = item_handle(d, i);
        qrect r = item_rect(d, i);
        if (r.left >= 8192) /* hidden */
            continue;
        if (type == (ctrlItem | btnCtrl)) {
            if (!h || !rd32(h) || !ControlRecord_contrlVis(rd32(h)))
                continue; /* hidden as a control */
            if ((item_type(d, i) & itemDisable) || item_dimmed(d, i))
                return false; /* the host's button could not be dimmed */
            if (a->nbuttons >= (int)(sizeof a->buttons / sizeof a->buttons[0]))
                return false;
            /* From the right: after those further right. */
            int at = a->nbuttons;
            while (at > 0 && right[at - 1] < r.right)
                at--;
            memmove(&a->buttons[at + 1], &a->buttons[at], (size_t)(a->nbuttons - at) * sizeof a->buttons[0]);
            memmove(&right[at + 1], &right[at], (size_t)(a->nbuttons - at) * sizeof right[0]);
            a->nbuttons++;
            right[at] = r.right;
            machine_alert_button *b = &a->buttons[at];
            memset(b, 0, sizeof *b);
            b->item = (int16_t)i;
            gaddr title = tb_NewPtr(256, false, true);
            tb_GetControlTitle(h, title);
            uint8_t text[256];
            gget(text, title + 1, rd8(title));
            append_text(b->title, 0, sizeof b->title, text, rd8(title));
            tb_DisposePtr(title);
        } else if (type == statText) {
            if (!h || !rd32(h))
                continue;
            uint32_t len = (uint32_t)tb_GetHandleSize(h);
            uint8_t text[1024];
            if (len > sizeof text)
                len = sizeof text;
            gget(text, rd32(h), len);
            if (!len)
                continue;
            if (tn)
                tn = append_text(a->message, tn, sizeof a->message, (const uint8_t *)"\r\r", 2);
            tn = append_text(a->message, tn, sizeof a->message, text, len);
        } else if (type == iconItem) {
            int id = (int16_t)rd16(item_at(d, i) + 14);
            if (!h)
                continue; /* none to draw */
            if (id >= 0 && id <= 2)
                a->kind = id == 0 ? MACHINE_ALERT_STOP : id == 1 ? MACHINE_ALERT_NOTE : MACHINE_ALERT_CAUTION;
            else if (*icon)
                return false; /* two of its own: the host's alert has one */
            else
                *icon = i;
        } else if (type == picItem) {
            if (!h || !rd32(h))
                continue;
            /* One, not to click on, and of a size to show. */
            if (*picture || !(item_type(d, i) & itemDisable) || r.right - r.left > 640 || r.bottom - r.top > 480)
                return false;
            *picture = i;
        } else if (type == userItem) {
            /* A ring around a button, or nothing to draw. */
            bool ring = false;
            for (int k = 1; k <= n && !ring; k++) {
                qrect b = item_rect(d, k);
                ring = button_item(d, k) && r.left <= b.left && r.top <= b.top && r.right >= b.right &&
                       r.bottom >= b.bottom;
            }
            if (h && !ring)
                return false;
        } else if (type == 1) {
            continue; /* a help item */
        } else {
            return false;
        }
    }
    bool says = false;
    for (const char *c = a->message; *c && !says; c++)
        says = (uint8_t)*c > ' ';
    if ((!says && !*picture) || a->nbuttons < 1)
        return false;
    /* Text items side by side are a table (labels and their values, high
     * scores and the names to come): the host's alert would run them
     * together. */
    for (int i = 1; i <= n; i++)
        for (int k = i + 1; k <= n; k++) {
            if ((item_type(d, i) & 0x7F) != statText || (item_type(d, k) & 0x7F) != statText)
                continue;
            qrect p = item_rect(d, i), q = item_rect(d, k);
            if (p.left < 8192 && q.left < 8192 && p.top < q.bottom && q.top < p.bottom &&
                (p.right <= q.left || q.right <= p.left))
                return false;
        }
    /* A control the program added with NewControl, outside the items
     * (ZTerm's Serial Port pop-up, made over a user item), would be left
     * out of the host's alert: then it is a dialog after all.  With a
     * root control, so would one embedded in it. */
    gaddr root = ctl_window_root(d);
    for (gaddr c = WindowRecord_controlList(d); c && rd32(c); c = ControlRecord_nextControl(rd32(c))) {
        gaddr subs[256];
        int k = 0;
        if (c == root)
            k = ctl_subcontrols(root, subs, 256);
        else
            subs[k++] = c;
        for (int j = 0; j < k; j++) {
            bool button = false;
            for (int i = 1; i <= n && !button; i++)
                button = button_item(d, i) && item_handle(d, i) == subs[j];
            if (!button)
                return false;
        }
    }
    int16_t def = (int16_t)rd16(d + DialogRecord_aDefItem_off);
    a->default_item = def;
    for (int i = 0; i < a->nbuttons; i++)
        a->buttons[i].is_default = a->buttons[i].item == def;
    default_first(a);
    return true;
}

/* Whether the host would show d as one of its alerts, by its items (tests). */
bool dialog_alert_like(gaddr d)
{
    machine_alert a;
    int icon, picture;
    return alert_items(d, &a, &icon, &picture);
}

/* An offscreen world the size of a dialog's port, which the port draws
 * into for a while (as Standard File draws a dialog's user items for the
 * host): 32-bit, or the screen's depth and colours to compare with the
 * screen; 1-bit for an old GrafPort. */
typedef struct {
    gaddr gw, r, base;
    uint32_t row;
    int depth, w, h;
    qrect pr;
    bool color;
    uint8_t saved_bits[14];
    gaddr saved_vis, saved_clip, vis, clip;
} offscreen;

static bool off_make(offscreen *o, qrect pr, int depth, gaddr ctab, bool color)
{
    memset(o, 0, sizeof *o);
    o->pr = pr;
    o->w = o->pr.right - o->pr.left;
    o->h = o->pr.bottom - o->pr.top;
    o->color = color;
    if (o->w <= 0 || o->h <= 0 || o->w > 2048 || o->h > 2048)
        return false;
    o->r = tb_NewPtr(8, false, true);
    qrect_put(o->r, o->pr);
    gaddr gwp = mm_scratch_ptr(4, true);
    if (tb_NewGWorld(gwp, (int16_t)depth, o->r, ctab, 0, 0) || !rd32(gwp)) {
        tb_DisposePtr(gwp);
        tb_DisposePtr(o->r);
        return false;
    }
    o->gw = rd32(gwp);
    tb_DisposePtr(gwp);
    gaddr pmh = tb_GetGWorldPixMap(o->gw);
    tb_LockPixels(pmh);
    gaddr pm = rd32(pmh);
    o->base = qd_pixmap_base(pm, true);
    o->row = rd16(pm + PixMap_rowBytes_off) & 0x3FFF;
    o->depth = rd16(pm + PixMap_pixelSize_off);
    o->vis = tb_NewRgn();
    o->clip = tb_NewRgn();
    tb_RectRgn(o->vis, o->r);
    tb_RectRgn(o->clip, o->r);
    return true;
}

static bool off_new(gaddr d, bool rgb, offscreen *o)
{
    bool color = (rd16(d + 6) & 0xC000) == 0xC000;
    int depth = !color ? 1 : rgb ? 32 : qd_screen_depth();
    gaddr ctab = 0;
    if (color && depth <= 8) { /* the screen's own colours */
        gaddr gd = rd32(LM_MainDevice), pm = gd && rd32(gd) ? rd32(rd32(gd) + GDevice_gdPMap_off) : 0;
        ctab = pm && rd32(pm) ? PixMap_pmTable(rd32(pm)) : 0;
    }
    return off_make(o, qrect_get(d + GrafPort_portRect_off), depth, ctab, color);
}

static void off_dispose(offscreen *o)
{
    if (!o->gw)
        return;
    tb_DisposeGWorld(o->gw);
    tb_DisposeRgn(o->vis);
    tb_DisposeRgn(o->clip);
    tb_DisposePtr(o->r);
    o->gw = 0;
}

/* The dialog's port draws into the world (on), or where it did again. */
static void off_swap(gaddr d, offscreen *o, bool on)
{
    if (on) {
        gget(o->saved_bits, d + 2, sizeof o->saved_bits);
        o->saved_vis = rd32(d + 24);
        o->saved_clip = rd32(d + 28);
        if (o->color) {
            wr32(d + 2, tb_GetGWorldPixMap(o->gw));
        } else {
            wr32(d + 2, o->base);
            wr16(d + 6, (uint16_t)o->row);
            qrect_put(d + 8, o->pr);
        }
        wr32(d + 24, o->vis);
        wr32(d + 28, o->clip);
    } else {
        gput(d + 2, o->saved_bits, sizeof o->saved_bits);
        wr32(d + 24, o->saved_vis);
        wr32(d + 28, o->saved_clip);
    }
}

/* The dialog's background, and its items over it. */
static void off_paint(gaddr d, offscreen *o, bool items)
{
    gaddr saved = qd_port();
    off_swap(d, o, true);
    tb_SetPort(d);
    tb_EraseRect(o->r);
    if (items)
        tb_DrawDialog(d);
    tb_SetPort(saved);
    off_swap(d, o, false);
}

/* What the screen shows of the dialog now, over its background. */
static void off_from_screen(gaddr d, offscreen *o)
{
    off_paint(d, o, false);
    gaddr saved = qd_port();
    tb_SetPort(o->gw);
    tb_CopyBits(d + 2, o->gw + 2, d + GrafPort_portRect_off, o->r, srcCopy, 0);
    tb_SetPort(saved);
}

static uint32_t off_pixel(const offscreen *o, int x, int y)
{
    gaddr p = o->base + (uint32_t)y * o->row;
    if (o->depth == 32)
        return rd32(p + (uint32_t)x * 4) & 0xFFFFFF;
    if (o->depth == 16)
        return rd16(p + (uint32_t)x * 2) & 0x7FFF;
    int per = 8 / o->depth;
    return (uint32_t)(rd8(p + (uint32_t)(x / per)) >> (8 - o->depth * (x % per + 1))) & ((1u << o->depth) - 1);
}

/* The world's pixels, one a word (bb_host_free them). */
static uint32_t *off_grab(const offscreen *o)
{
    uint32_t *px = bb_host_malloc((size_t)o->w * (size_t)o->h * sizeof *px);
    for (int y = 0; y < o->h; y++)
        for (int x = 0; x < o->w; x++)
            px[y * o->w + x] = off_pixel(o, x, y);
    return px;
}

/* An item's part of a 32-bit world as RGBA, white clear (bb_host_free it). */
static uint8_t *off_cutout(const offscreen *o, qrect q, int *w, int *h)
{
    int x0 = q.left - o->pr.left, y0 = q.top - o->pr.top;
    *w = q.right - q.left;
    *h = q.bottom - q.top;
    if (o->depth != 32 || *w <= 0 || *h <= 0 || x0 < 0 || y0 < 0 || x0 + *w > o->w || y0 + *h > o->h)
        return NULL;
    uint8_t *c = bb_host_malloc((size_t)*w * (size_t)*h * 4);
    for (int y = 0; y < *h; y++)
        for (int x = 0; x < *w; x++) {
            uint32_t px = off_pixel(o, x0 + x, y0 + y);
            uint8_t *p = c + ((size_t)y * (size_t)*w + (size_t)x) * 4;
            p[0] = (uint8_t)(px >> 16);
            p[1] = (uint8_t)(px >> 8);
            p[2] = (uint8_t)px;
            p[3] = px == 0xFFFFFF ? 0 : 255;
        }
    return c;
}

/* Whether pixels now differ from the items' drawing (and from the bare
 * background, when given: not drawn yet) outside the bands around the
 * buttons, where a default button's ring goes. */
static bool drew_more(gaddr d, const offscreen *o, const uint32_t *items, const uint32_t *bg, const uint32_t *now)
{
    qrect bands[16];
    int nb = 0, n = item_count(d), count = 0;
    for (int i = 1; i <= n && nb < 16; i++)
        if (button_item(d, i)) {
            qrect r = item_rect(d, i);
            bands[nb++] = (qrect){ (int16_t)(r.top - 5), (int16_t)(r.left - 5), (int16_t)(r.bottom + 5),
                                   (int16_t)(r.right + 5) };
        }
    for (int y = 0; y < o->h; y++)
        for (int x = 0; x < o->w; x++) {
            int i = y * o->w + x;
            if (now[i] == items[i] || (bg && now[i] == bg[i]))
                continue;
            int h = x + o->pr.left, v = y + o->pr.top;
            bool band = false;
            for (int k = 0; k < nb && !band; k++)
                band = h >= bands[k].left && h < bands[k].right && v >= bands[k].top && v < bands[k].bottom;
            if (!band && ++count > 8) /* a stray pixel or two aside */
                return true;
        }
    return false;
}

/* Call ModalDialog's filter (none: the standard one) with an event: whether
 * it answered, the item in *itemp. */
static bool call_filter(gaddr d, gaddr filter, gaddr evt, gaddr itemp)
{
    if (!filter)
        return dialog_std_filter(d, evt, itemp);
    if (bare_tvector(filter)) {
        uint32_t args[3] = { d, evt, itemp };
        return (ppc_call(filter, args, 3) & 0xFF) != 0;
    }
    cpu68k *c = g_cpu;
    gaddr sp0 = c->a[7];
    cpu_push16(c, 0);
    cpu_push32(c, d);
    cpu_push32(c, evt);
    cpu_push32(c, itemp);
    guest_call(filter);
    return (guest_result(sp0, 2) & 0xFF00) != 0;
}

/* The Apple keyboard's key code for a letter or digit (a filter may look
 * at either). */
static uint8_t key_code(char c)
{
    static const char keys[] = "asdfhgzxcv bqweryt123465=97-80]ou[ip lj k    nm";
    const char *p = c && c != ' ' ? strchr(keys, c) : NULL;
    return p ? (uint8_t)(p - keys) : 0;
}

enum { btnState = 0x0080, cmdKey = 0x0100 };

typedef struct {
    int what;
    char ch;
    uint16_t mods;
    int role; /* -1: ten minutes on; keys: 1 Return's, 2 Escape's, 3 a button's letter */
} filter_try;

/* Try the filter out (above).  Whether the dialog may be the host's alert;
 * the keys the filter answers with buttons become theirs.  The world o has
 * the items drawn, and the port draws into it meanwhile. */
static bool filter_allows(gaddr d, gaddr filter, machine_alert *a, offscreen *o, const uint32_t *items,
                          const char **why)
{
    gaddr evt = mm_scratch_ptr(EventRecord_SIZEOF, true), itemp = mm_scratch_ptr(2, true);
    gaddr upd = WindowRecord_updateRgn(d), saved_upd = tb_NewRgn();
    tb_CopyRgn(upd, saved_upd);
    uint32_t ticks = rd32(LM_Ticks);
    gaddr saved_port = qd_port();
    filter_try tries[7 + 2 * 8];
    int nt = 0;
    tries[nt++] = (filter_try){ updateEvt, 0, btnState, 0 };
    tries[nt++] = (filter_try){ nullEvent, 0, btnState, 0 };
    tries[nt++] = (filter_try){ nullEvent, 0, btnState, -1 };
    tries[nt++] = (filter_try){ keyDown, '\r', btnState, 1 };
    tries[nt++] = (filter_try){ keyDown, 3, btnState, 1 };
    tries[nt++] = (filter_try){ keyDown, 27, btnState, 2 };
    tries[nt++] = (filter_try){ keyDown, '.', btnState | cmdKey, 2 };
    for (int i = 0; i < a->nbuttons; i++) {
        char c = 0;
        for (const char *t = a->buttons[i].title; *t && !c; t++)
            if (isalnum((unsigned char)*t))
                c = (char)tolower((unsigned char)*t);
        bool again = !c;
        for (int k = 7; k < nt && !again; k++)
            again = tries[k].ch == c;
        if (again)
            continue;
        tries[nt++] = (filter_try){ keyDown, c, btnState, 3 };
        tries[nt++] = (filter_try){ keyDown, c, btnState | cmdKey, 3 };
    }
    static const uint8_t codes[] = { [3] = 0x4C, ['\r'] = 0x24, [27] = 0x35, ['.'] = 0x2F };
    int def = 0, cancel = 0;
    bool ok = true;
    probing = true;
    off_swap(d, o, true);
    for (int k = 0; k < nt && ok; k++) {
        const filter_try *t = &tries[k];
        uint32_t message = 0;
        if (t->what == updateEvt) {
            /* All of it to update, in the world's coordinates. */
            message = d;
            tb_RectRgn(upd, o->r);
            tb_OffsetRgn(upd, (int16_t)-o->pr.left, (int16_t)-o->pr.top);
        } else if (t->what == keyDown) {
            uint8_t code = t->role == 3 ? key_code(t->ch) : codes[(uint8_t)t->ch];
            message = (uint32_t)code << 8 | (uint8_t)t->ch;
        }
        if (t->role < 0)
            wr32(LM_Ticks, ticks + 36000);
        wr16(evt, (uint16_t)t->what);
        wr32(evt + EventRecord_message_off, message);
        wr32(evt + EventRecord_when_off, rd32(LM_Ticks));
        wr32(evt + EventRecord_where_off, rd32(LM_MouseLocation));
        wr16(evt + EventRecord_modifiers_off, t->mods);
        wr16(itemp, 0);
        tb_SetPort(d);
        bool hit = call_filter(d, filter, evt, itemp);
        int item = (int16_t)rd16(itemp);
        wr32(LM_Ticks, ticks);
        if (t->what == updateEvt)
            tb_CopyRgn(saved_upd, upd);
        uint32_t *now = off_grab(o);
        bool drew = drew_more(d, o, items, NULL, now);
        bb_host_free(now);
        int b = hit ? alert_button(a, item) : -1;
        if (drew) {
            *why = t->what == keyDown ? "its filter draws on a key" : "its filter draws";
            ok = false;
        } else if (hit && t->what != keyDown) {
            *why = "its filter ends the dialog by itself";
            ok = false;
        } else if (hit && b < 0) {
            *why = "its filter answers a key with an item that is not a button";
            ok = false;
        } else if (hit && t->role == 1) {
            def = def ? def : item;
        } else if (hit && t->role == 2) {
            cancel = cancel ? cancel : item;
        } else if (hit && !a->buttons[b].key) {
            a->buttons[b].key = t->ch;
            a->buttons[b].key_command = (t->mods & cmdKey) != 0;
        }
    }
    off_swap(d, o, false);
    tb_SetPort(saved_port);
    probing = false;
    tb_DisposeRgn(saved_upd);
    tb_DisposePtr(itemp);
    tb_DisposePtr(evt);
    if (!ok)
        return false;
    /* Only the keys the dialog takes: Return the default button's, or none. */
    a->default_item = (int16_t)def;
    for (int i = 0; i < a->nbuttons; i++) {
        a->buttons[i].is_default = a->buttons[i].item == def;
        a->buttons[i].is_cancel = cancel && a->buttons[i].item == cancel;
    }
    default_first(a);
    return true;
}

/* An icon or picture item drawn by itself into a 32-bit world, as RGBA
 * with white clear (bb_host_free it). */
static uint8_t *item_image(gaddr d, int n, int *w, int *h)
{
    offscreen o;
    qrect r = item_rect(d, n);
    if (!off_make(&o, r, 32, 0, true))
        return NULL;
    gaddr port = mm_scratch_ptr(4, true), dev = mm_scratch_ptr(4, true);
    tb_GetGWorld(port, dev);
    tb_SetGWorld(o.gw, 0);
    tb_EraseRect(o.r);
    gaddr item = item_handle(d, n);
    if ((item_type(d, n) & 0x7F) == picItem)
        tb_DrawPicture(item, o.r);
    else if (!theme_alert_icon(item, o.r))
        tb_PlotIcon(o.r, item);
    tb_SetGWorld(rd32(port), rd32(dev));
    tb_DisposePtr(port);
    tb_DisposePtr(dev);
    uint8_t *c = off_cutout(&o, r, w, h);
    off_dispose(&o);
    return c;
}

/* The images the alert shows: the icon of its own and the picture, each
 * drawn by itself in colour (a dialog's port is mostly an old GrafPort). */
static void alert_images(gaddr d, machine_alert *a, int icon, int picture)
{
    if (icon)
        a->icon = item_image(d, icon, &a->icon_width, &a->icon_height);
    if (picture)
        a->picture = item_image(d, picture, &a->picture_width, &a->picture_height);
}

static void free_images(machine_alert *a)
{
    bb_host_free((void *)a->icon);
    bb_host_free((void *)a->picture);
    a->icon = a->picture = NULL;
}

/* Whether the screen shows more in d than its items: what the program drew
 * in it itself. */
static bool drawn_on(gaddr d)
{
    offscreen o, s;
    if (!WindowRecord_visible(d) || !off_new(d, false, &o))
        return false;
    probing = true;
    off_paint(d, &o, false);
    uint32_t *bg = off_grab(&o);
    off_paint(d, &o, true);
    uint32_t *items = off_grab(&o);
    probing = false;
    bool more = false;
    if (off_new(d, false, &s)) {
        off_from_screen(d, &s);
        uint32_t *now = off_grab(&s);
        more = drew_more(d, &o, items, bg, now);
        bb_host_free(now);
        off_dispose(&s);
    }
    bb_host_free(bg);
    bb_host_free(items);
    off_dispose(&o);
    return more;
}

/* Whether d, which ModalDialog is to run with this filter, may be shown
 * as the host's alert a (its images to free_images); why not, if it reads
 * as one but may not. */
static bool native_alert(gaddr d, gaddr filter, machine_alert *a, const char **why)
{
    int icon, picture;
    *why = NULL;
    if (!alert_items(d, a, &icon, &picture))
        return false;
    int x = extra_index(d, false);
    if (x >= 0 && extras[x].timeout_secs) {
        *why = "it times out";
        return false;
    }
    if (drawn_on(d)) {
        *why = "the program drew in it";
        return false;
    }
    offscreen o;
    if (!off_new(d, false, &o)) {
        *why = "no offscreen world for it";
        return false;
    }
    probing = true;
    off_paint(d, &o, true);
    uint32_t *items = off_grab(&o);
    probing = false;
    bool ok = filter_allows(d, filter, a, &o, items, why);
    bb_host_free(items);
    off_dispose(&o);
    if (!ok)
        return false;
    a->from_dialog = true;
    alert_images(d, a, icon, picture);
    return true;
}

/* For the tests: whether ModalDialog would show d as the host's alert,
 * and which (without its images). */
bool dialog_native_alert(gaddr d, gaddr filter, machine_alert *a)
{
    const char *why;
    if (!native_alert(d, filter, a, &why))
        return false;
    free_images(a);
    return true;
}

/* Said with --log unimpl, and always when a headless run answers them
 * (BLUEBOX_NATIVE_DIALOGS=headless). */
static bool native_logged(void) { return (g_log_mask & LOG_UNIMPL) || !dialog_host_alerts(); }

static void log_native(const machine_alert *a, int chosen, bool modal)
{
    if (!native_logged())
        return;
    char buttons[512];
    size_t n = 0;
    buttons[0] = 0;
    for (int i = 0; i < a->nbuttons && n < sizeof buttons; i++) {
        const machine_alert_button *b = &a->buttons[i];
        char key[16] = "";
        if (b->key)
            snprintf(key, sizeof key, " key %s%c", b->key_command ? "cmd-" : "", b->key);
        n += (size_t)snprintf(buttons + n, sizeof buttons - n, " [%d %s%s%s%s]", b->item, b->title,
                              b->is_default ? " default" : "", b->is_cancel ? " cancel" : "", key);
    }
    log_printf("dialog shown natively (%s):%s%s%s \"%s\" -> %d\n", modal ? "ModalDialog" : "DialogSelect", buttons,
               a->icon ? " icon" : "", a->picture ? " picture" : "", a->message, chosen);
}

/* For a dialog box that is an alert in all but name: the host shows it,
 * the dialog out of sight meanwhile, and the button chosen is the item
 * hit.  modal: for ModalDialog, with its filter (a dialog the host showed
 * before may be hidden still); else for a program's own DialogSelect loop,
 * a movable modal one only (a plain box there is the main event loop's,
 * as good as modeless: Disk Charmer's About box). */
static bool host_alert_instead(gaddr d, gaddr itemp, bool modal, gaddr filter)
{
    if (!native_dialogs || !dialog_native_host()) /* headless: the dialog as it is */
        return false;
    int variant = tb_GetWVariant(d);
    if (modal ? !(variant == 1 || variant == 2 || variant == 3 || variant == 5) : variant != 5)
        return false;
    bool hidden = !WindowRecord_visible(d);
    if ((hidden && !modal) || native_kept(d))
        return false;
    /* Back to it with no other alert since, again and again: the program
     * doesn't take the answer the host's alert gives (Disk Charmer's About
     * box, whose OK it ignores), and the alert would only come back. */
    int shown = native_find(d);
    if (shown >= 0) {
        if (shown_native[shown].answered != dialog_alerts_answered())
            shown_native[shown].straight = 0;
        else if (++shown_native[shown].straight >= 2) {
            shown_native[shown].kept = true;
            if (native_logged())
                log_printf("dialog kept as it is: the program comes straight back to it\n");
            return false;
        }
    }
    machine_alert a;
    if (modal) {
        const char *why;
        if (!native_alert(d, filter, &a, &why)) {
            if (why && native_logged())
                log_printf("dialog kept as it is: %s\n", why);
            return false;
        }
    } else {
        int icon, picture;
        if (!alert_items(d, &a, &icon, &picture) || drawn_on(d))
            return false;
        alert_images(d, &a, icon, picture);
    }
    if (!hidden) {
        /* Gone without a trace: what was under it put back, as the screen
         * showed it before the dialog came (the program's updates for it
         * are its own still), and the host shown that before it asks. */
        hrgn under;
        hrgn_init(&under);
        rgn_read(WindowRecord_strucRgn(d), &under);
        tb_HideWindow(d);
        wmhold_put_back(&under);
        hrgn_free(&under);
    }
    wmhold_dialog_end();
    display_windows_changed();
    display_trap_done();
    machine_screen_publish();
    int chosen = dialog_native_answer(&a);
    log_native(&a, chosen, modal);
    free_images(&a);
    if (chosen <= 0 && drain_abandon()) { /* the host closed it for a drain: made again after resuming */
        tb_ShowWindow(d);
        return true;
    }
    wr16(itemp, (uint16_t)(chosen > 0 ? chosen : a.default_item));
    native_shown(d);
    return true;
}

/* A dialog being shown (ShowWindow): one ModalDialog may show as the
 * host's alert is held off the screen meanwhile (wm_hold.c), so the
 * program's dialog never shows if it does. */
void dialog_will_show(gaddr d)
{
    if (!native_dialogs || !dialog_native_host() || probing || native_kept(d) || native_find(d) >= 0)
        return;
    int variant = tb_GetWVariant(d);
    if (variant == 1 || variant == 2 || variant == 3 || variant == 5)
        wmhold_dialog_begin(d);
}

/* The dialog a ModalDialog call is waiting in, for the menu walker. */
static gaddr in_modal;

bool dialog_modal(gaddr d) { return d && d == in_modal; }

/* A filter of the Toolbox's own, in C (Standard File's dialogs): it sees
 * each event before the Dialog Manager, as a program's filter would. */
BB_HOST static dialog_cfilter modal_cfilter;
BB_HOST static void *modal_cfilter_ctx;

void dialog_modal_cfilter(gaddr d, dialog_cfilter fn, void *ctx, gaddr itemp)
{
    dialog_cfilter outer = modal_cfilter;
    void *outer_ctx = modal_cfilter_ctx;
    modal_cfilter = fn;
    modal_cfilter_ctx = ctx;
    if (d && d != tb_FrontWindow())
        tb_SelectWindow(d);
    tb_ModalDialog(0, itemp);
    modal_cfilter = outer;
    modal_cfilter_ctx = outer_ctx;
}

bool dialog_bare_tvector(gaddr p) { return bare_tvector(p); }

void tb_ModalDialog(gaddr filter, gaddr itemp)
{
    /* A program's own ModalDialog inside one of ours (from a dialog hook)
     * has no part in our filter. */
    dialog_cfilter cfilter = modal_cfilter;
    void *cfilter_ctx = modal_cfilter_ctx;
    modal_cfilter = NULL;
    modal_cfilter_ctx = NULL;
    gaddr d = tb_FrontWindow();
    if (!is_dialog(d) && native_hidden_dialog())
        d = native_hidden_dialog(); /* again, the host showed it last time */
    if (!is_dialog(d)) {
        /* No dialog to take events (SnoodEdit's About box, whose DLOG it
         * doesn't have): time passes as it waits, so a program calling
         * again till an item is hit waits rather than spins. */
        gaddr evt = tb_NewPtr(EventRecord_SIZEOF, false, true);
        tb_WaitNextEvent(0, evt, 6, 0);
        tb_DisposePtr(evt);
        wr16(itemp, 0);
        return;
    }
    if (depth_request(d)) {
        wr16(itemp, 1);
        return;
    }
    if (!cfilter && host_alert_instead(d, itemp, true, filter))
        return;
    wmhold_dialog_end(); /* a dialog after all: shown */
    if (!WindowRecord_visible(d)) /* the host showed it last time: a dialog now */
        tb_ShowWindow(d);
    gaddr evt = mm_scratch_ptr(EventRecord_SIZEOF, true);
    gaddr dp = mm_scratch_ptr(4, true);
    gaddr outer = in_modal;
    in_modal = d;
    int x = extra_index(d, false);
    while (!g_cpu->halted) {
        /* Every event but high-level ones, which wait for the application,
         * or those SetModalDialogEventMask asked for. */
        uint16_t mask = x >= 0 && extras[x].has_mask ? extras[x].event_mask : (uint16_t)(0xFFFF & ~0x0400);
        bool got = tb_WaitNextEvent((int16_t)mask, evt, 6, 0) != 0;
        if (!got && drain_abandon()) /* draining: ModalDialog made again after resuming */
            break;
        if (x >= 0 && extras[x].timeout_secs) {
            int what = (int16_t)rd16(evt);
            if (got && (what == mouseDown || what == keyDown || what == autoKey)) /* the user is there: start again */
                extras[x].timeout_start = rd32(LM_Ticks);
            else if (rd32(LM_Ticks) - extras[x].timeout_start >= extras[x].timeout_secs * 60) {
                extras[x].timeout_secs = 0;
                flash_button(d, extras[x].timeout_item);
                wr16(itemp, (uint16_t)extras[x].timeout_item);
                break;
            }
        }
        if (cfilter ? cfilter(d, evt, itemp, cfilter_ctx) : call_filter(d, filter, evt, itemp))
            break;
        if (got && (int16_t)rd16(evt) == updateEvt && !is_dialog(rd32(evt + EventRecord_message_off))) {
            /* Nobody else will handle it during the dialog; don't spin on it. */
            tb_BeginUpdate(rd32(evt + EventRecord_message_off));
            tb_EndUpdate(rd32(evt + EventRecord_message_off));
            continue;
        }
        if (tb_IsDialogEvent(evt) && tb_DialogSelect(evt, dp, itemp) && rd32(dp) == d)
            break;
    }
    in_modal = outer;
    tb_DisposePtr(dp);
    tb_DisposePtr(evt);
}

/* ---------------------------------------------------------------------- */
/* Mac OS 8's additions */

enum { errItemNotControl = -30596 };

/* The item's control: a control item's own, or for the others a stand-in
 * whose data is the item's (static and edit text, icons, pictures, user
 * items as user panes). */
int16_t tb_GetDialogItemAsControl(gaddr d, int16_t n, gaddr out)
{
    if (out) {
        wr32(out, 0);
        idle_wrote(out, 4);
    }
    if (!is_dialog(d) || n < 1 || n > item_count(d))
        return errItemNotControl;
    native_touched(d);
    int type = item_type(d, n) & 0x7F;
    gaddr ch = (type & ctrlItem) ? item_handle(d, n) : 0;
    if (!ch && type != 1) /* help items have none */
        ch = ap_item_control(d, n, type);
    if (!ch)
        return errItemNotControl;
    if (out)
        wr32(out, ch);
    return noErr;
}

/* Move an item to (h, v) (window coordinates), its control or text with it. */
int16_t tb_MoveDialogItem(gaddr d, int16_t n, int16_t h, int16_t v)
{
    if (!is_dialog(d) || n < 1 || n > item_count(d))
        return paramErr;
    qrect r = item_rect(d, n);
    bool hidden = r.left > 8192;
    if (hidden) {
        r.left -= 16384;
        r.right -= 16384;
    }
    qrect nr = { v, h, (int16_t)(v + r.bottom - r.top), (int16_t)(h + r.right - r.left) };
    if (hidden) {
        nr.left += 16384;
        nr.right += 16384;
    }
    qrect_put(item_at(d, n) + 4, nr);
    if ((item_type(d, n) & ctrlItem) && item_handle(d, n))
        tb_MoveControl(item_handle(d, n), h, v); /* (a hidden item's control is hidden, where it was) */
    if (n == edit_item(d) && edit_te(d)) {
        gaddr t = rd32(edit_te(d));
        qrect_put(t + TERec_destRect_off, nr);
        qrect_put(t + TERec_viewRect_off, nr);
        tb_TECalText(edit_te(d));
    }
    return noErr;
}

int16_t tb_SizeDialogItem(gaddr d, int16_t n, int16_t width, int16_t height)
{
    if (!is_dialog(d) || n < 1 || n > item_count(d))
        return paramErr;
    qrect r = item_rect(d, n);
    r.right = (int16_t)(r.left + width);
    r.bottom = (int16_t)(r.top + height);
    qrect_put(item_at(d, n) + 4, r);
    if ((item_type(d, n) & ctrlItem) && item_handle(d, n))
        tb_SizeControl(item_handle(d, n), width, height);
    if (n == edit_item(d) && edit_te(d)) {
        gaddr t = rd32(edit_te(d));
        qrect_put(t + TERec_destRect_off, r);
        qrect_put(t + TERec_viewRect_off, r);
        tb_TECalText(edit_te(d));
    }
    return noErr;
}

/* AutoSizeDialog: static text items grow to hold their text (wrapped in
 * their width), the items below move down, and the window grows. */
int16_t tb_AutoSizeDialog(gaddr d)
{
    if (!is_dialog(d))
        return paramErr;
    gaddr saved = qd_port();
    tb_SetPort(d);
    int n = item_count(d), grown = 0;
    gaddr fi = tb_NewPtr(8, false, false);
    for (int i = 1; i <= n; i++) {
        if ((item_type(d, i) & 0x7F) != statText)
            continue;
        qrect r = item_rect(d, i);
        if (r.left > 8192)
            continue;
        gaddr h = item_handle(d, i);
        uint32_t len = text_size(h);
        if (!len)
            continue;
        uint8_t *text = bb_malloc(len, BB_BYTES);
        gget(text, rd32(h), len);
        item_font_saved fs;
        item_font_begin(d, i, &fs);
        tb_GetFontInfo(fi);
        int line = (int16_t)rd16(fi) + (int16_t)rd16(fi + 2) + (int16_t)rd16(fi + 6);
        /* Lines as TextBox breaks them: at returns, and at the last space that fits. */
        int lines = 1, width = r.right - r.left;
        uint32_t start = 0, space = 0;
        for (uint32_t k = 0; k < len; k++) {
            if (text[k] == '\r') {
                lines++;
                start = k + 1;
                space = 0;
                continue;
            }
            if (text[k] == ' ')
                space = k;
            if (qd_text_width(d, text + start, (int)(k + 1 - start)) > width) {
                lines++;
                start = space > start ? space + 1 : k;
                space = 0;
            }
        }
        item_font_end(d, &fs);
        bb_free(text);
        int need = lines * line - (r.bottom - r.top);
        if (need <= 0)
            continue;
        qrect_put(item_at(d, i) + 4, (qrect){ r.top, r.left, (int16_t)(r.bottom + need), r.right });
        for (int k = 1; k <= n; k++) {
            qrect o = item_rect(d, k);
            if (k == i || o.top < r.bottom)
                continue;
            tb_MoveDialogItem(d, (int16_t)k, o.left > 8192 ? (int16_t)(o.left - 16384) : o.left, (int16_t)(o.top + need));
        }
        grown += need;
    }
    tb_DisposePtr(fi);
    if (grown) {
        qrect port = qrect_get(d + GrafPort_portRect_off);
        tb_SizeWindow(d, (int16_t)(port.right - port.left), (int16_t)(port.bottom - port.top + grown), true);
    }
    tb_SetPort(saved);
    return noErr;
}

int16_t tb_AppendDialogItemList(gaddr d, int16_t id, int16_t method)
{
    gaddr ditl = tb_GetResource((int32_t)fourcc("DITL"), id);
    if (!ditl || !rd32(ditl))
        return resNotFound;
    int before = item_count(d);
    tb_AppendDITL(d, ditl, method);
    apply_dftb(d, id, before);
    return noErr;
}

/* ---------------------------------------------------------------------- */
/* CarbonLib's: the accessors, items inserted and removed, timeouts and
 * the events ModalDialog takes */

enum { dialogNoTimeoutErr = -5640, errItemNotFound = -30597 };

gaddr tb_GetDialogWindow(gaddr d) { return d; }
gaddr tb_GetDialogPort(gaddr d) { return d; }
gaddr tb_GetDialogFromWindow(gaddr w) { return w; }
gaddr tb_GetDialogTextEditHandle(gaddr d) { return d ? edit_te(d) : 0; }
int16_t tb_GetDialogKeyboardFocusItem(gaddr d) { return d ? (int16_t)edit_item(d) : 0; }
int16_t tb_GetDialogDefaultItem(gaddr d) { return d ? (int16_t)rd16(d + DialogRecord_aDefItem_off) : 0; }

int16_t tb_GetDialogCancelItem(gaddr d)
{
    int x = extra_index(d, false);
    return x >= 0 ? extras[x].cancel : 0;
}

void tb_SetPortDialogPort(gaddr d) { tb_SetPort(d); }

/* InsertDialogItem(dialog, afterItem, type, handle, box): a new item after
 * afterItem (0 for the first), with the handle given, or what its kind
 * makes (a control with no title, empty text). */
int32_t tb_InsertDialogItem(gaddr d, int16_t after, int16_t type, gaddr h, gaddr box)
{
    if (!is_dialog(d) || !box)
        return paramErr;
    int n = item_count(d);
    if (after < 0 || after > n)
        after = (int16_t)n;
    gaddr items = items_handle(d);
    uint32_t have = (uint32_t)tb_GetHandleSize(items);
    uint32_t at = after ? item_at(d, after) + ITEM_HEADER + ((rd8(item_at(d, after) + 13) + 1u) & ~1u) - rd32(items)
                        : 2;
    tb_SetHandleSize(items, (int32_t)(have + ITEM_HEADER));
    if (rd16(LM_MemErr))
        return memFullErr;
    gaddr p = rd32(items);
    gmemcpy(p + at + ITEM_HEADER, p + at, have - at);
    wr32(p + at, h);
    gmemcpy(p + at + 4, box, 8);
    wr8(p + at + 12, (uint8_t)type);
    wr8(p + at + 13, 0);
    wr16(p, (uint16_t)n); /* count - 1 */
    int item = after + 1;
    int edit = edit_item(d);
    if (edit >= item)
        wr16(d + DialogRecord_editField_off, (uint16_t)edit); /* one further on */
    ap_items_shifted(d, item, 1);
    int kind = type & 0x7F;
    if (!h && kind != userItem) {
        gaddr made = make_item(d, item);
        wr32(item_at(d, item), made);
    }
    if ((kind & ctrlItem) && h && ctl_window_root(d)) /* a control of the program's own goes in the root */
        tb_AutoEmbedControl(h, d);
    if (kind == editText)
        make_edit(d, item);
    if (WindowRecord_visible(d)) {
        qrect r = qrect_get(box);
        gaddr saved = qd_port();
        tb_SetPort(d);
        gaddr rr = tb_NewPtr(8, false, false);
        qrect_put(rr, r);
        tb_InvalRect(rr);
        tb_DisposePtr(rr);
        tb_SetPort(saved);
    }
    return noErr;
}

/* RemoveDialogItems(dialog, itemNo, amountToRemove, disposeItemData): the
 * items go; their controls and text with them when disposeItemData says. */
int32_t tb_RemoveDialogItems(gaddr d, int16_t first, int16_t count, int8_t dispose)
{
    int n = item_count(d);
    if (!is_dialog(d) || first < 1 || first > n || count < 1)
        return paramErr;
    if (first + count - 1 > n)
        count = (int16_t)(n - first + 1);
    int last = first + count - 1;
    int edit = edit_item(d);
    gaddr saved = qd_port();
    tb_SetPort(d);
    for (int i = first; i <= last; i++) {
        int type = item_type(d, i) & 0x7F;
        gaddr h = item_handle(d, i);
        gaddr rr = tb_NewPtr(8, false, false);
        qrect_put(rr, item_rect(d, i));
        tb_InvalRect(rr);
        tb_DisposePtr(rr);
        if (i == edit) /* the TERec gives the item's text back */
            idle_edit(d);
        if ((type & ctrlItem) && h) {
            if (dispose)
                tb_DisposeControl(h);
            else
                tb_HideControl(h);
        } else if ((type == statText || type == editText) && h && dispose) {
            tb_DisposeHandle(h);
        }
    }
    tb_SetPort(saved);
    gaddr items = items_handle(d);
    gaddr from = item_at(d, first);
    gaddr to = item_at(d, last) + ITEM_HEADER + ((rd8(item_at(d, last) + 13) + 1u) & ~1u);
    uint32_t size = (uint32_t)tb_GetHandleSize(items), tail = rd32(items) + size - to;
    gmemcpy(from, to, tail);
    tb_SetHandleSize(items, (int32_t)(size - (to - from)));
    wr16(rd32(items), (uint16_t)(n - count - 1));
    if (edit > last)
        wr16(d + DialogRecord_editField_off, (uint16_t)(edit - count - 1));
    ap_items_shifted(d, last + 1, -count);
    if (edit_item(d) <= 0) /* the next edit text item takes the TERec */
        for (int i = 1; i <= n - count; i++)
            if ((item_type(d, i) & 0x7F) == editText) {
                make_edit(d, i);
                break;
            }
    return noErr;
}

int32_t tb_SetDialogTimeout(gaddr d, int16_t item, uint32_t seconds)
{
    int x = extra_index(d, true);
    if (x < 0)
        return memFullErr;
    extras[x].timeout_item = item;
    extras[x].timeout_secs = seconds;
    extras[x].timeout_start = rd32(LM_Ticks);
    return noErr;
}

int32_t tb_GetDialogTimeout(gaddr d, gaddr item, gaddr seconds, gaddr remaining)
{
    int x = extra_index(d, false);
    if (x < 0 || !extras[x].timeout_secs)
        return dialogNoTimeoutErr;
    uint32_t elapsed = (rd32(LM_Ticks) - extras[x].timeout_start) / 60;
    if (item)
        wr16(item, (uint16_t)extras[x].timeout_item);
    if (seconds)
        wr32(seconds, extras[x].timeout_secs);
    if (remaining)
        wr32(remaining, elapsed < extras[x].timeout_secs ? extras[x].timeout_secs - elapsed : 0);
    return noErr;
}

int32_t tb_SetModalDialogEventMask(gaddr d, uint16_t mask)
{
    int x = extra_index(d, true);
    if (x < 0)
        return memFullErr;
    extras[x].event_mask = mask;
    extras[x].has_mask = true;
    return noErr;
}

int32_t tb_GetModalDialogEventMask(gaddr d, gaddr mask)
{
    int x = extra_index(d, false);
    if (mask)
        wr16(mask, x >= 0 && extras[x].has_mask ? extras[x].event_mask : (uint16_t)(0xFFFF & ~0x0400));
    return noErr;
}

/* The front window if it is a dialog (the menu walker dismisses it), or 0.
 * By windowKind, as IsDialogEvent goes: Tex-Edit Plus keeps a handle where
 * a dialog's item list would be in its document windows, and the walker
 * typed keys into the text for ever. */
gaddr dialog_in_front(void)
{
    gaddr w = tb_FrontWindow();
    return kind_dialog(w) ? w : 0;
}

/* What tells the walker one dialog from another: its size and its items'
 * kinds and places, the same when a program puts the dialog up anew (a
 * registration notice asking again after a wrong code).  The places of
 * its user items, icons and pictures are left out: a program animates
 * them by moving them about (SoftBackup II's main guide, its files flying
 * from the Mac to the disk), which made it a new dialog at every step. */
uint32_t dialog_signature(gaddr d)
{
    qrect pr = qrect_get(d + GrafPort_portRect_off);
    uint32_t h = 2166136261u;
    int16_t v[5];
    int n = item_count(d);
    for (int i = 0; i <= n; i++) {
        qrect r = i ? item_rect(d, i) : pr;
        int type = i ? item_type(d, i) & 0x7F : 0;
        v[0] = (int16_t)(i ? type : n);
        if (i && (type == userItem || (type & (iconItem | picItem))))
            r = (qrect){ 0, 0, 0, 0 };
        v[1] = r.top, v[2] = r.left, v[3] = r.bottom, v[4] = r.right;
        for (int k = 0; k < 5; k++)
            h = (h ^ (uint16_t)v[k]) * 16777619u;
    }
    return h;
}

/* Whether item n is a push button a click would press now (2: shown and
 * active), one that may become so (1: dimmed, as a nag's "Not
 * Yet" while it counts down), or neither (0); -1 past the last item.  For
 * a button, its title and its centre on the screen. */
int dialog_button(gaddr d, int n, char *title, size_t size, int *x, int *y)
{
    if (n > item_count(d))
        return -1;
    int type = item_type(d, n);
    gaddr h = item_handle(d, n);
    qrect r = item_rect(d, n);
    /* A button item, or a control item ('CNTL') that is a push button,
     * the program's own CDEF's too: FileT&C's About box. */
    bool button = (type & 0x7F) == (ctrlItem | btnCtrl) ||
                  ((type & 0x7F) == (ctrlItem | resCtrl) && h && rd32(h) && ctl_push_button(h, true));
    if (!button || !h || !rd32(h) || r.left >= 8192 || !ControlRecord_contrlVis(rd32(h)))
        return 0;
    gaddr t = mm_scratch_ptr(256, true);
    tb_GetControlTitle(h, t);
    uint8_t text[256];
    gget(text, t + 1, rd8(t));
    title[0] = 0;
    append_text(title, 0, size, text, rd8(t));
    tb_DisposePtr(t);
    pixdst px = qd_port_pixels(d);
    *x = (r.left + r.right) / 2 - px.bounds.left;
    *y = (r.top + r.bottom) / 2 - px.bounds.top;
    /* A disabled item that is drawn active is pressed by a click all the
     * same: the program's filter takes it (GraphicConverter's start
     * notice, whose OK and Order Form are disabled items). */
    return ControlRecord_contrlHilite(rd32(h)) == 255 ? 1 : 2;
}

/* For the menu walker: the first edit text item shown with nothing typed
 * in it (a name a program asks for at its start), or 0; *active says
 * whether typing goes into it now (else Tab moves on to it). */
int dialog_empty_field(gaddr d, bool *active)
{
    int n = item_count(d);
    for (int i = 1; i <= n; i++) {
        if ((item_type(d, i) & 0x7F) != editText || item_rect(d, i).left >= 8192)
            continue;
        /* (Spaces only are empty too, SoftPC's Company field, and keys
         * typed in that are no text: an Escape.) */
        gaddr h = item_handle(d, i);
        int32_t len = h && rd32(h) ? tb_GetHandleSize(h) : 0;
        bool blank = true;
        for (int32_t k = 0; k < len && blank; k++)
            blank = rd8(rd32(h) + (gaddr)k) <= ' ';
        if (!blank)
            continue;
        *active = edit_te(d) && edit_item(d) == i;
        return i;
    }
    return 0;
}

/* For the menu walker: the length of edit text item n's text. */
int dialog_field_length(gaddr d, int n)
{
    gaddr h = n >= 1 && n <= item_count(d) ? item_handle(d, n) : 0;
    return h && rd32(h) ? (int)tb_GetHandleSize(h) : 0;
}

/* For the menu walker: how many edit text items dialog d shows. */
int dialog_fields(gaddr d)
{
    int n = 0;
    for (int i = 1; i <= item_count(d); i++)
        n += (item_type(d, i) & 0x7F) == editText && item_rect(d, i).left < 8192;
    return n;
}

/* For the menu walker: the item number of the kth edit text item dialog d
 * shows (k from 1), or 0. */
int dialog_field_item(gaddr d, int k)
{
    for (int i = 1; i <= item_count(d); i++)
        if ((item_type(d, i) & 0x7F) == editText && item_rect(d, i).left < 8192 && --k == 0)
            return i;
    return 0;
}

/* For the screen walk, as dialog_button: whether item n is something a
 * click may act on besides a push button (a control, a picture, an icon, a
 * user item: buttons of the program's own drawing), 2 when shown and
 * enabled, else 0; -1 past the last item.  Its title (a control's) and its
 * rectangle on the screen. */
int dialog_target(gaddr d, int n, char *title, size_t size, qrect *on_screen)
{
    if (n > item_count(d))
        return -1;
    int type = item_type(d, n);
    gaddr h = item_handle(d, n);
    qrect r = item_rect(d, n);
    int kind = type & 0x7F;
    title[0] = 0;
    if ((type & itemDisable) || r.left >= 8192 || r.bottom - r.top < 4 || r.right - r.left < 4)
        return 0;
    if (kind & ctrlItem) {
        if (!h || !rd32(h) || !ControlRecord_contrlVis(rd32(h)) || ControlRecord_contrlHilite(rd32(h)) == 255)
            return 0;
        gaddr t = rd32(h) + ControlRecord_contrlTitle_off;
        uint8_t text[256];
        gget(text, t + 1, rd8(t));
        append_text(title, 0, size, text, rd8(t));
    } else if (kind != userItem && kind != picItem && kind != iconItem) {
        return 0;
    }
    pixdst px = qd_port_pixels(d);
    *on_screen = (qrect){ (int16_t)(r.top - px.bounds.top), (int16_t)(r.left - px.bounds.left),
                          (int16_t)(r.bottom - px.bounds.top), (int16_t)(r.right - px.bounds.left) };
    return 2;
}

/* For the menu walker: the dialog's static text, the items' joined by a
 * space (a nag's "Please register", a prompt's "Insert the disk"), into
 * out; its length. */
size_t dialog_text(gaddr d, char *out, size_t cap)
{
    size_t n = 0;
    out[0] = 0;
    for (int i = 1; i <= item_count(d); i++) {
        if ((item_type(d, i) & 0x7F) != statText || item_rect(d, i).left >= 8192)
            continue;
        gaddr h = item_handle(d, i);
        if (!h || !rd32(h))
            continue;
        uint32_t len = (uint32_t)tb_GetHandleSize(h);
        uint8_t text[512];
        if (len > sizeof text)
            len = sizeof text;
        gget(text, rd32(h), len);
        if (n)
            n = append_text(out, n, cap, (const uint8_t *)" ", 1);
        n = append_text(out, n, cap, text, len);
    }
    for (size_t i = 0; i < n; i++)
        if ((uint8_t)out[i] < ' ')
            out[i] = ' ';
    return n;
}

/* For the menu walker's log of a dialog it could not get past: each item,
 * its kind, place on the screen and text; a field's text only as its
 * length with hide_fields (the user's serial may be in one). */
void dialog_describe(gaddr d, bool hide_fields)
{
    static const char *const kinds[8] = { "button", "check box", "radio", "control", "text", "field", "icon", "picture" };
    pixdst px = qd_port_pixels(d);
    int n = item_count(d);
    printf("walk: the dialog (%d items%s):\n", n, dialog_modal(d) ? ", modal" : "");
    for (int i = 1; i <= n && i <= 40; i++) {
        int type = item_type(d, i), kind = type & 0x7F;
        qrect r = item_rect(d, i);
        const char *k = kind == userItem ? "user item"
                        : kind & ctrlItem ? kinds[kind & 3]
                        : kind == statText ? kinds[4]
                        : kind == editText ? kinds[5]
                        : kind == iconItem ? kinds[6]
                        : kind == picItem ? kinds[7]
                                          : "?";
        char text[96];
        text[0] = 0;
        gaddr h = item_handle(d, i);
        if ((kind & ctrlItem) && h && rd32(h)) {
            gaddr t = rd32(h) + ControlRecord_contrlTitle_off;
            uint8_t s[256];
            gget(s, t + 1, rd8(t));
            append_text(text, 0, sizeof text, s, rd8(t));
        } else if (kind == editText && hide_fields && h && rd32(h)) {
            snprintf(text, sizeof text, "(%d characters)", (int)tb_GetHandleSize(h));
        } else if ((kind == statText || kind == editText) && h && rd32(h)) {
            uint32_t len = (uint32_t)tb_GetHandleSize(h);
            uint8_t s[256];
            if (len > sizeof s)
                len = sizeof s;
            gget(s, rd32(h), len);
            append_text(text, 0, sizeof text, s, len);
        }
        for (char *c = text; *c; c++)
            if ((uint8_t)*c < ' ' || (uint8_t)*c >= 0x7F)
                *c = (uint8_t)*c < ' ' ? ' ' : '?';
        printf("walk:   %d %s%s at %d,%d %dx%d \"%s\"\n", i, k, type & itemDisable ? " (disabled)" : "",
               r.left - px.bounds.left, r.top - px.bounds.top, r.right - r.left, r.bottom - r.top, text);
    }
    fflush(stdout);
}

/* For the menu walker: the label of edit text item n, the static text
 * nearest it on its left (overlapping its row) or else just above it
 * ("Name:", "Serial Number:"), into out; its length (0: none). */
size_t dialog_field_label(gaddr d, int n, char *out, size_t cap)
{
    out[0] = 0;
    if (n < 1 || n > item_count(d))
        return 0;
    qrect f = item_rect(d, n);
    int best = 0;
    long best_d = 0;
    for (int i = 1; i <= item_count(d); i++) {
        if ((item_type(d, i) & 0x7F) != statText)
            continue;
        qrect r = item_rect(d, i);
        long dist;
        if (r.right <= f.left + 4 && r.bottom > f.top && r.top < f.bottom)
            dist = f.left - r.right; /* on its left */
        else if (r.bottom <= f.top + 4 && r.left < f.right && r.right > f.left)
            dist = 1000L + (f.top - r.bottom); /* above: only with none on the left */
        else
            continue;
        if (dist > 1200 || (best && dist >= best_d))
            continue;
        best = i;
        best_d = dist;
    }
    gaddr h = best ? item_handle(d, best) : 0;
    if (!h || !rd32(h))
        return 0;
    uint32_t len = (uint32_t)tb_GetHandleSize(h);
    uint8_t text[256];
    if (len > sizeof text)
        len = sizeof text;
    gget(text, rd32(h), len);
    return append_text(out, 0, cap, text, len);
}
