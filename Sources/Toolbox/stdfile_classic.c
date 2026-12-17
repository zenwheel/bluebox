/*
 * Standard File's classic dialogs, as System 7's Package 3 drew and ran
 * them (Inside Macintosh: Files, chapter 3), for the programs that reach
 * into the dialog: a dialog hook, a modal-dialog filter, a dialog of
 * their own, or the stdfile setting asking for it (stdfile.c decides).
 *
 * The dialog is an ordinary one from its DLOG and DITL (the System's
 * -6042/-6043, -4000/-3999, or the program's copy with its own items
 * after them), run by ModalDialog with a filter of ours: the program's
 * filter sees each event first, then ours turns clicks and keys into the
 * package's items and pseudo-items (sfHookOpenFolder, sfHookGoToDesktop,
 * a typed character as sfHookCharOffset + it ...), each of which goes
 * through the program's hook before the package acts on what it returns.
 * The file list is a List Manager list of what the File Manager shows the
 * program in the folder (its volumes, the library, folders granted to it),
 * filtered by the types asked for and the program's file filter.
 *
 * With no one to show it to (headless runs), it is answered as the host's
 * panel would be: --file-answer's paths (or BLUEBOX_SCRIPT_ANSWERS') are
 * gone to and opened or saved through the dialog, the walk cancels or
 * saves as before, scripted keys and clicks work it as a person would,
 * and with none of these it is cancelled.
 */
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "forks.h"
#include "machine.h"
#include "qd_internal.h"
#include "tb_internal.h"
#include "trap.h"

/* System 7's items (Custom forms and their standard dialogs). */
enum {
    sfItemOpenButton = 1, sfItemCancelButton = 2, sfItemBalloonHelp = 3, sfItemVolumeUser = 4,
    sfItemEjectButton = 5, sfItemDesktopButton = 6, sfItemFileListUser = 7, sfItemPopUpMenuUser = 8,
    sfItemDividerLinePict = 9, sfItemFileNameTextEdit = 10, sfItemPromptStaticText = 11, sfItemNewFolderUser = 12,
};
/* The original dialogs' (SFGetFile, SFPutFile and their P- forms). */
enum { getOpen = 1, getCancel = 3, getEject = 5, getDrive = 6, getNmList = 7, getScroll = 8 };
enum { putSave = 1, putCancel = 2, putPrompt = 3, putEject = 5, putDrive = 6, putName = 7 };
/* Pseudo-items. */
enum {
    sfHookFirstCall = -1, sfHookLastCall = -2, sfHookCharOffset = 0x1000, sfHookNullEvent = 100,
    sfHookRebuildList = 101, sfHookFolderPopUp = 102, sfHookOpenFolder = 103, sfHookOpenAlias = 104,
    sfHookGoToDesktop = 105, sfHookGoToAliasTarget = 106, sfHookGoToParent = 107, sfHookGoToNextDrive = 108,
    sfHookGoToPrevDrive = 109, sfHookChangeSelection = 110, sfHookSetActiveOffset = 200,
};
enum { userItem = 0, ctrlItem = 4, statText = 8, editText = 16, itemDisable = 128 };
enum { nullEvent = 0, mouseDown = 1, keyDown = 3, autoKey = 5 };
enum { kIsInvisible = 0x4000, kIsAlias = 0x8000 };
enum { fsRtParID = 1, fsRtDirID = 2 };
#define REFCON_MAIN 0x73746466     /* 'stdf' */
#define REFCON_NEWFOLDER 0x6E666472 /* 'nfdr' */
#define REFCON_REPLACE 0x72706C63  /* 'rplc' */
#define REFCON_ERROR 0x65727220    /* 'err ' */
#define ROW 16 /* the list's rows */

enum { K_FILE, K_FOLDER, K_VOLUME };

typedef struct {
    uint8_t name[64]; /* Pascal, Mac Roman */
    int16_t vref;
    int32_t parid;    /* the folder it is in (fsRtParID for a volume) */
    int32_t dirid;    /* a folder's own ID (fsRtDirID for a volume) */
    uint32_t type;
    uint16_t flags;   /* Finder flags */
    uint8_t kind;
    bool dim;         /* shown, not chosen: Put's files */
    gaddr icon;       /* its IconRef, got when first drawn */
} sf_entry;

typedef struct sf_state {
    stdfile_call call;
    gaddr d;
    bool custom;      /* System 7's forms: yourDataPtr, the last call, the hook for the other dialogs too */
    /* The standard items' numbers in this form (0: not there). */
    int it_open, it_cancel, it_volume, it_eject, it_desktop, it_list, it_scroll, it_popup, it_divider, it_name,
        it_prompt, it_newfolder;
    gaddr list, ldef;
    qrect list_rect;  /* the list's item, frame and scroll bar */
    sf_entry *entries;
    int nentries;
    int16_t vref;
    int32_t dirid;
    bool desktop;
    char typed[32];   /* type-selection so far */
    int ntyped;
    uint32_t typed_at;
    int16_t actives[32]; /* activeList */
    int nactives, active;
    uint32_t types[64]; /* those offered: asked for, and what translators make into them */
    int ntypes;       /* -1: any */
    uint32_t asked[64];
    int nasked;
    gaddr scratch;    /* GetDialogItem's three results */
    gaddr itemp, evt;
    bool asked_auto;  /* a headless answer looked for */
    char forced[PATH_MAX]; /* the answer a script gave, whatever the list shows */
    bool done, good, replacing;
    char path[PATH_MAX];
} sf_state;

/* ---------------------------------------------------------------------- */
/* Calling the program */

/* A routine of the program's: a Pascal one through its 68k address or
 * routine descriptor, or a PowerPC bare transition vector.  args are
 * longs or words as sizes says (4 or 2; 1 for a Boolean); the result's
 * size is rbytes (0, 2 or 4, a Boolean in the word's high byte). */
static uint32_t call_proc(gaddr proc, const uint32_t *args, const int *sizes, int n, int rbytes)
{
    if (dialog_bare_tvector(proc))
        return ppc_call(proc, args, n);
    cpu68k *c = g_cpu;
    gaddr sp0 = c->a[7];
    if (rbytes == 2)
        cpu_push16(c, 0);
    else if (rbytes == 4)
        cpu_push32(c, 0);
    for (int i = 0; i < n; i++) {
        if (sizes[i] == 4)
            cpu_push32(c, args[i]);
        else if (sizes[i] == 1)
            cpu_push16(c, (uint16_t)(args[i] ? 0x0100 : 0));
        else
            cpu_push16(c, (uint16_t)args[i]);
    }
    guest_call(proc);
    return guest_result(sp0, rbytes);
}

/* The dialog hook: DlgHookYDProc(item, dialog, yourDataPtr) for System
 * 7's forms, DlgHookProc(item, dialog) for the original ones.  Without one
 * the item stands. */
static int hook(sf_state *s, gaddr d, int item)
{
    if (!s->call.hook)
        return item;
    uint32_t args[3] = { (uint32_t)(uint16_t)item, d, s->call.data };
    int sizes[3] = { 2, 4, 4 };
    gaddr saved = qd_port();
    tb_SetPort(d);
    int16_t r = (int16_t)call_proc(s->call.hook, args, sizes, s->custom ? 3 : 2, 2);
    tb_SetPort(saved);
    return r;
}

/* The program's modal-dialog filter: ModalFilterYDProc with yourDataPtr
 * (System 7's), ModalFilterProc for SFPGetFile and SFPPutFile. */
static bool program_filter(sf_state *s, gaddr d, gaddr evt, gaddr itemp)
{
    if (!s->call.filter_proc)
        return false;
    uint32_t args[4] = { d, evt, itemp, s->call.data };
    int sizes[4] = { 4, 4, 4, 4 };
    gaddr saved = qd_port();
    tb_SetPort(d);
    uint32_t r = call_proc(s->call.filter_proc, args, sizes, s->custom ? 4 : 3, 2);
    tb_SetPort(saved);
    return dialog_bare_tvector(s->call.filter_proc) ? (r & 0xFF) != 0 : (r & 0xFF00) != 0;
}

/* The file filter: true hides the file (or, in System 7's forms, the
 * folder).  The catalog information is PBGetCatInfo's. */
static bool file_filtered(sf_state *s, gaddr pb)
{
    if (!s->call.file_filter)
        return false;
    uint32_t args[2] = { pb, s->call.data };
    int sizes[2] = { 4, 4 };
    uint32_t r = call_proc(s->call.file_filter, args, sizes, s->custom ? 2 : 1, 2);
    return dialog_bare_tvector(s->call.file_filter) ? (r & 0xFF) != 0 : (r & 0xFF00) != 0;
}

/* activateProc(dialog, item, activating, yourDataPtr): one of the
 * program's items in activeList gains or loses the keyboard. */
static void activate_proc(sf_state *s, int item, bool on)
{
    if (!s->call.activate_proc)
        return;
    uint32_t args[4] = { s->d, (uint32_t)(uint16_t)item, on, s->call.data };
    int sizes[4] = { 4, 2, 1, 4 };
    gaddr saved = qd_port();
    tb_SetPort(s->d);
    call_proc(s->call.activate_proc, args, sizes, 4, 0);
    tb_SetPort(saved);
}

/* ---------------------------------------------------------------------- */
/* Items */

static int item_count(gaddr d) { return (int16_t)rd16(rd32(rd32(d + DialogRecord_items_off))) + 1; }

static int item_get(sf_state *s, gaddr d, int n, gaddr *h, qrect *r)
{
    gaddr type = s->scratch, hp = s->scratch + 2, rp = s->scratch + 6;
    if (n < 1 || n > item_count(d)) {
        if (h)
            *h = 0;
        return -1;
    }
    tb_GetDialogItem(d, (int16_t)n, type, hp, rp);
    if (h)
        *h = rd32(hp);
    if (r)
        *r = qrect_get(rp);
    return rd16(type);
}

static gaddr control(sf_state *s, int n)
{
    gaddr h;
    int t = n ? item_get(s, s->d, n, &h, NULL) : -1;
    return t >= 0 && (t & 0x7F) == (ctrlItem | 0) && h && rd32(h) ? h : 0;
}

static void enable_button(sf_state *s, int n, bool on)
{
    gaddr h = control(s, n);
    if (h && (rd8(rd32(h) + ControlRecord_contrlHilite_off) == 255) == on) {
        gaddr saved = qd_port();
        tb_SetPort(s->d);
        tb_HiliteControl(h, on ? 0 : 255);
        tb_SetPort(saved);
    }
}

static bool button_enabled(sf_state *s, int n)
{
    gaddr h = control(s, n);
    return h && rd8(rd32(h) + ControlRecord_contrlHilite_off) != 255;
}

static void set_button_title(sf_state *s, int n, const char *title)
{
    gaddr h = control(s, n);
    if (!h)
        return;
    gaddr t = mm_scratch_ptr(256, true);
    tb_GetControlTitle(h, t);
    size_t len = strlen(title);
    char now[256];
    gget(now, t + 1, rd8(t));
    if (rd8(t) != len || memcmp(now, title, len)) {
        wr8(t, (uint8_t)len);
        gput(t + 1, title, (uint32_t)len);
        gaddr saved = qd_port();
        tb_SetPort(s->d);
        tb_SetControlTitle(h, t);
        tb_SetPort(saved);
    }
    tb_DisposePtr(t);
}

static void item_text(sf_state *s, gaddr d, int n, gaddr out)
{
    gaddr h;
    wr8(out, 0);
    if (item_get(s, d, n, &h, NULL) >= 0 && h)
        tb_GetDialogItemText(h, out);
}

static void set_item_text(sf_state *s, gaddr d, int n, const uint8_t *pstr)
{
    gaddr h;
    if (item_get(s, d, n, &h, NULL) < 0 || !h)
        return;
    gaddr t = mm_scratch_ptr(256, false);
    gput(t, pstr, (uint32_t)pstr[0] + 1);
    gaddr saved = qd_port();
    tb_SetPort(d);
    tb_SetDialogItemText(h, t);
    tb_SetPort(saved);
    tb_DisposePtr(t);
}

static bool is_user_item(sf_state *s, int n)
{
    return n && item_get(s, s->d, n, NULL, NULL) >= 0 && (item_get(s, s->d, n, NULL, NULL) & 0x7F) == userItem;
}

static qrect rect_of(sf_state *s, int n)
{
    qrect r = { 0, 0, 0, 0 };
    if (n)
        item_get(s, s->d, n, NULL, &r);
    return r;
}

static bool in_rect(uint32_t pt, qrect r)
{
    return pt_v(pt) >= r.top && pt_v(pt) < r.bottom && pt_h(pt) >= r.left && pt_h(pt) < r.right;
}

/* ---------------------------------------------------------------------- */
/* Names */

/* Mac Roman to a key that sorts as the Finder lists names: case and the
 * common diacritics set aside. */
static uint8_t sort_key(uint8_t c)
{
    static const char accented[] = "AACENOUaaaaaaceeeeiiiinooooouuuu";
    if (c >= 'a' && c <= 'z')
        return (uint8_t)(c - 32);
    if (c >= 0x80 && c < 0x80 + sizeof accented - 1) {
        char a = accented[c - 0x80];
        return (uint8_t)(a >= 'a' ? a - 32 : a);
    }
    return c;
}

static int name_cmp(const uint8_t *a, const uint8_t *b, int bn)
{
    int an = a[0];
    for (int i = 0; i < an && i < bn; i++) {
        int x = sort_key(a[1 + i]), y = sort_key(b[i]);
        if (x != y)
            return x - y;
    }
    return an - bn;
}

static int entry_cmp(const void *x, const void *y)
{
    const sf_entry *a = x, *b = y;
    return name_cmp(a->name, b->name + 1, b->name[0]);
}

static void pstr_set(uint8_t *out, const char *mac, size_t max)
{
    size_t n = strlen(mac);
    if (n > max)
        n = max;
    out[0] = (uint8_t)n;
    memcpy(out + 1, mac, n);
}

/* ---------------------------------------------------------------------- */
/* The file system, through the File Manager */

static bool volume_info(int index, int16_t vref, uint8_t name[64], int16_t *vref_out)
{
    gaddr pb = mm_scratch_ptr(HVolumeParam_SIZEOF, true), np = mm_scratch_ptr(256, true);
    wr32(pb + HVolumeParam_ioNamePtr_off, np);
    wr16(pb + HVolumeParam_ioVRefNum_off, (uint16_t)vref);
    wr16(pb + HVolumeParam_ioVolIndex_off, (uint16_t)index);
    bool ok = tb_PBHGetVInfo(pb, false) == 0;
    if (ok) {
        uint8_t n = rd8(np) > 63 ? 63 : rd8(np);
        name[0] = n;
        gget(name + 1, np + 1, n);
        if (vref_out)
            *vref_out = (int16_t)rd16(pb + HVolumeParam_ioVRefNum_off);
    }
    tb_DisposePtr(np);
    tb_DisposePtr(pb);
    return ok;
}

/* The drive a volume is on (ioVDrvInfo): the order the old Drive button
 * goes round in. */
static int16_t volume_drive(int16_t vref)
{
    gaddr pb = mm_scratch_ptr(HVolumeParam_SIZEOF, true);
    wr16(pb + HVolumeParam_ioVRefNum_off, (uint16_t)vref);
    int16_t drive = tb_PBHGetVInfo(pb, false) == 0 ? (int16_t)rd16(pb + HVolumeParam_ioVDrvInfo_off) : 0;
    tb_DisposePtr(pb);
    return drive;
}

/* A folder's parent and name (PBGetCatInfo with ioFDirIndex -1). */
static bool folder_info(int16_t vref, int32_t dirid, int32_t *parent, uint8_t name[64])
{
    gaddr pb = mm_scratch_ptr(CInfoPBRec_SIZEOF, true), np = mm_scratch_ptr(256, true);
    wr32(pb + DirInfo_ioNamePtr_off, np);
    wr16(pb + DirInfo_ioVRefNum_off, (uint16_t)vref);
    wr16(pb + DirInfo_ioFDirIndex_off, (uint16_t)-1);
    wr32(pb + DirInfo_ioDrDirID_off, (uint32_t)dirid);
    bool ok = tb_PBGetCatInfo(pb, false) == 0;
    if (ok) {
        if (parent)
            *parent = (int32_t)rd32(pb + DirInfo_ioDrParID_off);
        if (name) {
            uint8_t n = rd8(np) > 63 ? 63 : rd8(np);
            name[0] = n;
            gget(name + 1, np + 1, n);
        }
    }
    tb_DisposePtr(np);
    tb_DisposePtr(pb);
    return ok;
}

static bool type_offered(sf_state *s, uint32_t type)
{
    if (s->ntypes < 0)
        return true;
    for (int i = 0; i < s->ntypes; i++)
        if (s->types[i] == type)
            return true;
    return false;
}

static void add_entry(sf_state *s, const sf_entry *e)
{
    if (s->nentries % 64 == 0)
        s->entries = bb_host_realloc(s->entries, (size_t)(s->nentries + 64) * sizeof *s->entries); /* host state, never saved */
    s->entries[s->nentries++] = *e;
}

/* An alias file's target: its type and whether it is a folder. */
static bool alias_target(int16_t vref, int32_t parid, const uint8_t *name, gaddr spec_out, bool *folder)
{
    gaddr spec = spec_out ? spec_out : mm_scratch_ptr(FSSpec_SIZEOF, true);
    gaddr isf = mm_scratch_ptr(2, true), was = mm_scratch_ptr(2, true), nm = mm_scratch_ptr(64, false);
    gput(nm, name, (uint32_t)name[0] + 1);
    bool ok = tb_FSMakeFSSpec(vref, parid, nm, spec) == 0 && tb_ResolveAliasFile(spec, 1, isf, was) == 0;
    if (folder)
        *folder = ok && rd8(isf);
    tb_DisposePtr(nm);
    tb_DisposePtr(was);
    tb_DisposePtr(isf);
    if (spec != spec_out)
        tb_DisposePtr(spec);
    return ok;
}

/* What the folder holds, as PBGetCatInfo counts through it: the files of
 * the types asked for that the filter leaves, its folders, nothing
 * invisible. */
static void read_folder(sf_state *s, int16_t vref, int32_t dirid)
{
    gaddr pb = mm_scratch_ptr(CInfoPBRec_SIZEOF, true), np = mm_scratch_ptr(256, true);
    gaddr spec = mm_scratch_ptr(FSSpec_SIZEOF, true), fi = mm_scratch_ptr(16, true);
    for (int i = 1; i < 32767; i++) {
        gmemset(pb, 0, CInfoPBRec_SIZEOF);
        wr8(np, 0);
        wr32(pb + HFileInfo_ioNamePtr_off, np);
        wr16(pb + HFileInfo_ioVRefNum_off, (uint16_t)vref);
        wr16(pb + HFileInfo_ioFDirIndex_off, (uint16_t)i);
        wr32(pb + HFileInfo_ioDirID_off, (uint32_t)dirid);
        if (tb_PBGetCatInfo(pb, false) != 0)
            break;
        sf_entry e;
        memset(&e, 0, sizeof e);
        uint8_t n = rd8(np) > 63 ? 63 : rd8(np);
        if (!n)
            continue;
        e.name[0] = n;
        gget(e.name + 1, np + 1, n);
        e.vref = vref;
        e.parid = dirid;
        bool folder = (rd8(pb + HFileInfo_ioFlAttrib_off) & 0x10) != 0;
        if (folder) {
            e.kind = K_FOLDER;
            e.dirid = (int32_t)rd32(pb + DirInfo_ioDrDirID_off);
            e.flags = rd16(pb + DirInfo_ioDrUsrWds_off + 8);
        } else {
            e.kind = K_FILE;
            e.type = rd32(pb + HFileInfo_ioFlFndrInfo_off + FInfo_fdType_off);
            e.flags = rd16(pb + HFileInfo_ioFlFndrInfo_off + FInfo_fdFlags_off);
        }
        if (e.flags & kIsInvisible)
            continue;
        if (!folder && (e.flags & kIsAlias)) {
            /* An alias shows as what it stands for: a folder, or a file of
             * a type asked for. */
            bool to_folder = false;
            if (alias_target(vref, dirid, e.name, spec, &to_folder) && !to_folder) {
                tb_FSpGetFInfo(spec, fi);
                e.type = rd32(fi + FInfo_fdType_off);
            }
            if (to_folder)
                e.kind = K_FOLDER;
        }
        if (e.kind == K_FILE && !s->call.save && !type_offered(s, e.type))
            continue;
        /* The filter: files (and in System 7's forms folders too), with
         * the catalog information PBGetCatInfo gave; a Put dialog's are
         * only shown, not filtered (its filter is none). */
        if (!s->call.save && (e.kind == K_FILE || s->custom) && file_filtered(s, pb))
            continue;
        e.dim = s->call.save && e.kind == K_FILE;
        add_entry(s, &e);
    }
    tb_DisposePtr(fi);
    tb_DisposePtr(spec);
    tb_DisposePtr(np);
    tb_DisposePtr(pb);
}

/* The desktop: the volumes, and what is on the startup disk's desktop. */
static void read_desktop(sf_state *s)
{
    for (int i = 1; i < 64; i++) {
        sf_entry e;
        memset(&e, 0, sizeof e);
        if (!volume_info(i, 0, e.name, &e.vref))
            break;
        e.kind = K_VOLUME;
        e.parid = fsRtParID;
        e.dirid = fsRtDirID;
        add_entry(s, &e);
    }
    gaddr v = mm_scratch_ptr(2, true), dir = mm_scratch_ptr(4, true);
    if (tb_FindFolder((int16_t)-32768, (int32_t)fourcc("desk"), 0, v, dir) == 0)
        read_folder(s, (int16_t)rd16(v), (int32_t)rd32(dir));
    tb_DisposePtr(dir);
    tb_DisposePtr(v);
}

/* ---------------------------------------------------------------------- */
/* The list */

static void forget_icons(sf_state *s)
{
    for (int i = 0; i < s->nentries; i++)
        if (s->entries[i].icon) {
            tb_ReleaseIconRef(s->entries[i].icon);
            s->entries[i].icon = 0;
        }
}

static int selected(sf_state *s)
{
    if (!s->list)
        return -1;
    gaddr cell = mm_scratch_ptr(4, true);
    int r = tb_LGetSelect(1, cell, s->list) ? pt_v(rd32(cell)) : -1;
    tb_DisposePtr(cell);
    return r >= 0 && r < s->nentries ? r : -1;
}

static void update_reply(sf_state *s);
static void error_message(sf_state *s, const char *msg);
static void update_buttons(sf_state *s);

static void select_row(sf_state *s, int row)
{
    if (!s->list)
        return;
    int was = selected(s);
    if (was != row) {
        if (was >= 0)
            tb_LSetSelect(0, make_pt((int16_t)was, 0), s->list);
        if (row >= 0 && row < s->nentries)
            tb_LSetSelect(1, make_pt((int16_t)row, 0), s->list);
    }
    if (row >= 0 && row < s->nentries)
        tb_LAutoScroll(s->list);
    update_reply(s);
    update_buttons(s);
}

static int find_name(sf_state *s, const uint8_t *name)
{
    for (int i = 0; i < s->nentries; i++)
        if (!name_cmp(s->entries[i].name, name + 1, name[0]) && s->entries[i].name[0] == name[0])
            return i;
    return -1;
}

static void draw_popup(sf_state *s);
static void draw_volume(sf_state *s);

/* The list again, of where the dialog is now.  The first file is chosen
 * in an Open dialog, nothing in a Save dialog. */
static void rebuild(sf_state *s, const uint8_t *select)
{
    forget_icons(s);
    s->nentries = 0;
    if (s->desktop)
        read_desktop(s);
    else
        read_folder(s, s->vref, s->dirid);
    qsort(s->entries, (size_t)s->nentries, sizeof *s->entries, entry_cmp);
    s->ntyped = 0;
    if (!s->list)
        return;
    gaddr saved = qd_port();
    tb_SetPort(s->d);
    tb_LSetDrawingMode(0, s->list);
    gaddr b = rd32(s->list) + ListRec_dataBounds_off;
    int rows = (int16_t)rd16(b + 4) - (int16_t)rd16(b);
    if (rows > 0)
        tb_LDelRow(0, 0, s->list);
    if (s->nentries)
        tb_LAddRow((int16_t)s->nentries, 0, s->list);
    for (int i = 0; i < s->nentries; i++) {
        gaddr n = mm_scratch_ptr(64, false);
        gput(n, s->entries[i].name + 1, s->entries[i].name[0]);
        tb_LSetCell(n, s->entries[i].name[0], make_pt((int16_t)i, 0), s->list);
        tb_DisposePtr(n);
    }
    tb_LSetDrawingMode(1, s->list);
    int row = select ? find_name(s, select) : -1;
    if (row < 0 && !s->call.save)
        for (int i = 0; i < s->nentries && row < 0; i++)
            if (!s->entries[i].dim)
                row = i;
    if (row >= 0)
        tb_LSetSelect(1, make_pt((int16_t)row, 0), s->list);
    if (row >= 0)
        tb_LAutoScroll(s->list);
    if (WindowRecord_visible(s->d)) {
        tb_LUpdate(0, s->list);
        draw_popup(s);
        draw_volume(s);
    }
    tb_SetPort(saved);
    update_reply(s);
    update_buttons(s);
}

/* The LDEF: each row a small icon and the name, dimmed if it can't be
 * chosen, inverted when selected. */
static void ldef_draw(sf_state *s, int row, bool sel, gaddr rect)
{
    tb_EraseRect(rect);
    if (row < 0 || row >= s->nentries)
        return;
    sf_entry *e = &s->entries[row];
    qrect r = qrect_get(rect);
    gaddr ir = mm_scratch_ptr(8, false);
    qrect_put(ir, (qrect){ r.top, (int16_t)(r.left + 4), (int16_t)(r.top + 16), (int16_t)(r.left + 20) });
    if (!e->icon) {
        gaddr spec = mm_scratch_ptr(FSSpec_SIZEOF, true), ref = mm_scratch_ptr(4, true);
        wr16(spec + FSSpec_vRefNum_off, (uint16_t)e->vref);
        wr32(spec + FSSpec_parID_off, (uint32_t)e->parid);
        gput(spec + FSSpec_name_off, e->name, (uint32_t)e->name[0] + 1);
        if (e->kind != K_VOLUME && tb_GetIconRefFromFile(spec, ref, 0) == 0)
            e->icon = rd32(ref);
        tb_DisposePtr(ref);
        tb_DisposePtr(spec);
    }
    int16_t transform = e->dim ? 1 : 0; /* ttDisabled */
    if (e->icon)
        tb_PlotIconRef(ir, 0, transform, 0, e->icon);
    else
        tb_PlotIconID(ir, 0, transform, (int16_t)(e->kind == K_VOLUME ? -3995 : e->kind == K_FOLDER ? -3999 : -4000));
    uint8_t name[64];
    memcpy(name, e->name, sizeof name);
    gaddr t = mm_scratch_ptr(64, false);
    gput(t, name, (uint32_t)name[0] + 1);
    tb_TruncString((int16_t)(r.right - r.left - 28), t, 0);
    tb_MoveTo((int16_t)(r.left + 24), (int16_t)(r.top + 12));
    if (e->flags & kIsAlias)
        tb_TextFace(2); /* italic, as the Finder shows aliases */
    tb_DrawString(t);
    tb_TextFace(0);
    if (e->dim) {
        /* Dimmed as System 7 dimmed text: grey on a colour screen, the
         * grey pattern cleared through it in black and white. */
        int16_t w = tb_StringWidth(t);
        gaddr tr = mm_scratch_ptr(8, false);
        qrect_put(tr, (qrect){ (int16_t)(r.top + 1), (int16_t)(r.left + 23), (int16_t)(r.bottom - 1),
                               (int16_t)(r.left + 25 + w) });
        gaddr pat = mm_scratch_ptr(8, false);
        gput(pat, "\xAA\x55\xAA\x55\xAA\x55\xAA\x55", 8);
        tb_PenPat(pat);
        tb_PenMode(11); /* patBic */
        tb_PaintRect(tr);
        tb_PenNormal();
        tb_DisposePtr(pat);
        tb_DisposePtr(tr);
    }
    tb_DisposePtr(t);
    tb_DisposePtr(ir);
    if (sel)
        tb_InvertRect(rect);
}

BB_HOST static sf_state *up; /* the dialog being shown (one nests inside another's hook: kept aside) */

static void ldef_native(cpu68k *c, uint16_t tw)
{
    uint32_t ret = cpu_pop32(c);
    gaddr list = cpu_pop32(c);
    cpu_pop16(c); /* dataLen */
    cpu_pop16(c); /* dataOffset */
    uint32_t cell = cpu_pop32(c);
    gaddr rect = cpu_pop32(c);
    bool sel = cpu_pop16(c) >> 8;
    int16_t msg = (int16_t)cpu_pop16(c);
    if (up && up->list == list) {
        if (msg == 1) /* lDrawMsg */
            ldef_draw(up, pt_v(cell), sel, rect);
        else if (msg == 2) /* lHiliteMsg */
            tb_InvertRect(rect);
    }
    cpu_push32(c, ret);
}

static gaddr ldef_handle(void)
{
    BB_HOST static gaddr stub;
    if (!stub || native_fn_at(native_index_for(stub)) != ldef_native)
        stub = native_register(ldef_native, "SFListDef", 0);
    int idx = native_index_for(stub);
    gaddr h = tb_NewHandle(8, false, true);
    if (!h || !rd32(h))
        return 0;
    uint8_t code[8] = { 0x71, 0xFF, (uint8_t)(idx >> 8), (uint8_t)idx, 0x4E, 0x75, 0x4E, 0x71 };
    gput(rd32(h), code, 8);
    return h;
}

/* ---------------------------------------------------------------------- */
/* Drawing the package's user items */

static void plot_small(qrect r, int16_t id)
{
    gaddr ir = mm_scratch_ptr(8, false);
    qrect_put(ir, r);
    tb_PlotIconID(ir, 0, 0, id);
    tb_DisposePtr(ir);
}

static void draw_name(const uint8_t *name, int x, int y, int width)
{
    gaddr t = mm_scratch_ptr(64, false);
    gput(t, name, (uint32_t)name[0] + 1);
    if (width > 0)
        tb_TruncString((int16_t)width, t, 0);
    tb_MoveTo((int16_t)x, (int16_t)y);
    tb_DrawString(t);
    tb_DisposePtr(t);
}

static void erase(qrect r)
{
    gaddr p = mm_scratch_ptr(8, false);
    qrect_put(p, r);
    tb_EraseRect(p);
    tb_DisposePtr(p);
}

/* The current folder's name, its parent's ... and the desktop: the
 * folder pop-up's menu, as System 7 showed it. */
typedef struct {
    uint8_t name[64];
    int16_t vref;
    int32_t dirid;
    int16_t icon;
} sf_place;

static int places(sf_state *s, sf_place *out, int max)
{
    int n = 0;
    if (!s->desktop) {
        int32_t dir = s->dirid;
        for (int guard = 0; guard < 64 && n < max - 1; guard++) {
            sf_place *p = &out[n];
            p->vref = s->vref;
            p->dirid = dir;
            if (dir == fsRtDirID) {
                if (!volume_info(0, s->vref, p->name, NULL))
                    break;
                p->icon = -3995;
                n++;
                break;
            }
            int32_t parent = 0;
            if (!folder_info(s->vref, dir, &parent, p->name))
                break;
            p->icon = -3999;
            n++;
            dir = parent;
        }
    }
    sf_place *p = &out[n++];
    pstr_set(p->name, "Desktop", 63);
    p->vref = 0;
    p->dirid = 0;
    p->icon = -3992;
    return n;
}

static void draw_popup(sf_state *s)
{
    if (!s->it_popup)
        return;
    qrect r = rect_of(s, s->it_popup);
    if (r.left >= 8192 || r.bottom - r.top < 12)
        return;
    sf_place here[2];
    places(s, here, 2);
    gaddr saved = qd_port();
    tb_SetPort(s->d);
    erase(r);
    /* A box with a shadow, the folder's icon and name, the triangle. */
    qrect box = { r.top, r.left, (int16_t)(r.bottom - 1), (int16_t)(r.right - 1) };
    gaddr p = mm_scratch_ptr(8, false);
    qrect_put(p, box);
    tb_FrameRect(p);
    tb_MoveTo((int16_t)(box.left + 2), box.bottom);
    tb_LineTo(box.right, box.bottom);
    tb_LineTo(box.right, (int16_t)(box.top + 2));
    int mid = (box.top + box.bottom) / 2;
    plot_small((qrect){ (int16_t)(mid - 8), (int16_t)(box.left + 4), (int16_t)(mid + 8), (int16_t)(box.left + 20) },
               here[0].icon);
    draw_name(here[0].name, box.left + 24, mid + 4, box.right - box.left - 50);
    /* the pop-up's triangle */
    for (int i = 0; i < 6; i++) {
        tb_MoveTo((int16_t)(box.right - 18 + i), (int16_t)(mid - 2 + i));
        tb_LineTo((int16_t)(box.right - 8 - i), (int16_t)(mid - 2 + i));
    }
    tb_DisposePtr(p);
    tb_SetPort(saved);
}

static void draw_volume(sf_state *s)
{
    if (!s->it_volume)
        return;
    qrect r = rect_of(s, s->it_volume);
    if (r.left >= 8192 || r.bottom - r.top < 12)
        return;
    gaddr saved = qd_port();
    tb_SetPort(s->d);
    erase(r);
    uint8_t name[64];
    int16_t icon = -3995;
    if (s->desktop) {
        pstr_set(name, "Desktop", 63);
        icon = -3992;
    } else if (!volume_info(0, s->vref, name, NULL)) {
        name[0] = 0;
    }
    int mid = (r.top + r.bottom) / 2;
    plot_small((qrect){ (int16_t)(mid - 8), (int16_t)(r.left + 2), (int16_t)(mid + 8), (int16_t)(r.left + 18) }, icon);
    draw_name(name, r.left + 22, mid + 4, r.right - r.left - 24);
    tb_SetPort(saved);
}

/* The user items' procedure: the list, the pop-up, the volume's name and
 * the dividing line, by item. */
static void item_native(cpu68k *c, uint16_t tw)
{
    uint32_t ret = cpu_pop32(c);
    int item = (int16_t)cpu_pop16(c);
    gaddr d = cpu_pop32(c);
    cpu_push32(c, ret);
    sf_state *s = up;
    if (!s || s->d != d)
        return;
    gaddr saved = qd_port();
    tb_SetPort(d);
    if (item == s->it_list && s->list) {
        gaddr p = mm_scratch_ptr(8, false);
        qrect_put(p, s->list_rect);
        tb_FrameRect(p);
        tb_DisposePtr(p);
        tb_LUpdate(0, s->list);
    } else if (item == s->it_popup) {
        draw_popup(s);
    } else if (item == s->it_volume) {
        draw_volume(s);
    } else if (item == s->it_divider) {
        qrect r = rect_of(s, item);
        gaddr p = mm_scratch_ptr(8, false);
        qrect_put(p, r);
        tb_PaintRect(p);
        tb_DisposePtr(p);
    }
    tb_SetPort(saved);
}

static gaddr item_stub(void)
{
    BB_HOST static gaddr stub;
    if (!stub || native_fn_at(native_index_for(stub)) != item_native)
        stub = native_register(item_native, "SFClassicItem", 0);
    return stub;
}

/* ---------------------------------------------------------------------- */
/* The reply as the dialog goes */

/* System 7's reply describes the selection while the dialog is up (the
 * hook may look, or change it for sfHookChangeSelection); the original
 * one names it. */
static void update_reply(sf_state *s)
{
    gaddr reply = s->call.reply;
    if (!reply)
        return;
    int row = selected(s);
    sf_entry *e = row >= 0 ? &s->entries[row] : NULL;
    if (s->custom) {
        gaddr spec = reply + StandardFileReply_sfFile_off;
        if (e) {
            wr16(spec + FSSpec_vRefNum_off, (uint16_t)e->vref);
            wr32(spec + FSSpec_parID_off, (uint32_t)e->parid);
            gput(spec + FSSpec_name_off, e->name, (uint32_t)e->name[0] + 1);
        } else if (!s->call.save) {
            wr16(spec + FSSpec_vRefNum_off, (uint16_t)s->vref);
            wr32(spec + FSSpec_parID_off, (uint32_t)s->dirid);
            wr8(spec + FSSpec_name_off, 0);
        }
        if (e || !s->call.save) {
            wr32(reply + StandardFileReply_sfType_off, e && e->kind == K_FILE ? e->type : 0);
            wr8(reply + StandardFileReply_sfIsFolder_off, e && e->kind == K_FOLDER);
            wr8(reply + StandardFileReply_sfIsVolume_off, e && e->kind == K_VOLUME);
            wr16(reply + StandardFileReply_sfFlags_off, e ? e->flags : 0);
        }
    } else if (e && !s->call.save) {
        wr8(reply + SFReply_fName_off, e->name[0]);
        gput(reply + SFReply_fName_off + 1, e->name + 1, e->name[0]);
        wr32(reply + SFReply_fType_off, e->kind == K_FILE ? e->type : 0);
    }
}

static int active_item(sf_state *s) { return s->nactives ? s->actives[s->active] : 0; }

static bool list_active(sf_state *s) { return s->list && active_item(s) == s->it_list; }

static int volume_count(void)
{
    uint8_t name[64];
    int n = 0;
    while (n < 64 && volume_info(n + 1, 0, name, NULL))
        n++;
    return n;
}

/* The volume Eject would put away: the selected one on the desktop, else
 * the one the dialog is in, if its disk leaves (a mounted disk image, CD or
 * floppy; the startup disk and a server's volumes stay).  0 for none. */
static int16_t eject_target(sf_state *s)
{
    int16_t vref = s->vref;
    if (s->desktop) {
        int row = selected(s);
        if (row < 0 || s->entries[row].kind != K_VOLUME)
            return 0;
        vref = s->entries[row].vref;
    }
    return fm_volume_ejectable(vref) ? vref : 0;
}

/* Open (Save) and the others, as the selection and the place allow. */
static void update_buttons(sf_state *s)
{
    int row = selected(s);
    sf_entry *e = row >= 0 ? &s->entries[row] : NULL;
    if (s->call.save) {
        bool folder = e && e->kind != K_FILE && list_active(s);
        set_button_title(s, s->it_open, folder ? "Open" : "Save");
        if (!folder && s->it_name) {
            gaddr t = mm_scratch_ptr(256, true);
            item_text(s, s->d, s->it_name, t);
            enable_button(s, s->it_open, rd8(t) != 0);
            tb_DisposePtr(t);
        } else {
            enable_button(s, s->it_open, true);
        }
    } else {
        enable_button(s, s->it_open, e != NULL);
    }
    enable_button(s, s->it_eject, eject_target(s) != 0);
    if (s->custom)
        enable_button(s, s->it_desktop, !s->desktop);
    else if (s->it_desktop) /* Drive has somewhere to go when there is a second volume */
        enable_button(s, s->it_desktop, volume_count() > 1);
}

/* Where the dialog is, as the classic package kept it in low memory for
 * the next call (and the program's hook, which reads it). */
static void note_place(sf_state *s)
{
    if (s->desktop)
        return;
    wr16(LM_SFSaveDisk, (uint16_t)(-s->vref));
    wr32(LM_CurDirStore, (uint32_t)s->dirid);
}

static void go_to(sf_state *s, int16_t vref, int32_t dirid, const uint8_t *select)
{
    s->desktop = false;
    s->vref = vref;
    s->dirid = dirid;
    note_place(s);
    rebuild(s, select);
}

static void go_desktop(sf_state *s, const uint8_t *select)
{
    s->desktop = true;
    rebuild(s, select);
}

static void go_parent(sf_state *s)
{
    if (s->desktop)
        return;
    uint8_t name[64];
    if (s->dirid == fsRtDirID) {
        if (!volume_info(0, s->vref, name, NULL))
            name[0] = 0;
        go_desktop(s, name);
        return;
    }
    int32_t parent = 0;
    if (folder_info(s->vref, s->dirid, &parent, name))
        go_to(s, s->vref, parent, name);
}

/* The next (or previous) volume: the old dialogs' Drive button, and
 * Command-arrows.  As System 7's Package 3 went, round the volumes in the
 * order of their drives (the floppy drive, the startup disk's, the rest)
 * to the root of the next, and from the last back to the first. */
static void go_drive(sf_state *s, int step)
{
    int16_t vrefs[64], drives[64];
    int n = 0;
    uint8_t name[64];
    for (int i = 1; i < 64 && n < 64; i++) {
        if (!volume_info(i, 0, name, &vrefs[n]))
            break;
        drives[n] = volume_drive(vrefs[n]);
        n++;
    }
    if (n < 2 && !s->desktop)
        return; /* nowhere else to go */
    for (int i = 1; i < n; i++) /* by drive number, stable */
        for (int k = i; k > 0 && drives[k - 1] > drives[k]; k--) {
            int16_t t = drives[k];
            drives[k] = drives[k - 1];
            drives[k - 1] = t;
            t = vrefs[k];
            vrefs[k] = vrefs[k - 1];
            vrefs[k - 1] = t;
        }
    if (!n)
        return;
    int at = 0;
    for (int i = 0; i < n; i++)
        if (vrefs[i] == s->vref)
            at = i;
    at = s->desktop ? 0 : (at + step + n) % n;
    go_to(s, vrefs[at], fsRtDirID, NULL);
}

/* Eject: the volume goes as the Finder's Eject would put it away, and the
 * dialog shows the startup disk, as the original Eject went on to. */
static void do_eject(sf_state *s)
{
    int16_t vref = eject_target(s);
    if (!vref)
        return;
    if (fm_eject_volume(vref) != 0) {
        error_message(s, "The disk could not be ejected.");
        return;
    }
    uint8_t name[64];
    int16_t boot = 0;
    if (s->desktop) {
        rebuild(s, NULL);
    } else if (volume_info(1, 0, name, &boot)) {
        go_to(s, boot, fsRtDirID, NULL);
    }
    update_reply(s);
    update_buttons(s);
}

/* Into the selected folder or volume (an alias's target folder too). */
static bool open_selected(sf_state *s)
{
    int row = selected(s);
    if (row < 0)
        return false;
    sf_entry *e = &s->entries[row];
    if (e->kind == K_VOLUME) {
        go_to(s, e->vref, fsRtDirID, NULL);
        return true;
    }
    if (e->kind != K_FOLDER)
        return false;
    if (e->flags & kIsAlias) {
        gaddr spec = mm_scratch_ptr(FSSpec_SIZEOF, true);
        bool folder = false;
        if (alias_target(e->vref, e->parid, e->name, spec, &folder) && folder) {
            gaddr pb = mm_scratch_ptr(CInfoPBRec_SIZEOF, true);
            wr32(pb + DirInfo_ioNamePtr_off, spec + FSSpec_name_off);
            wr16(pb + DirInfo_ioVRefNum_off, rd16(spec + FSSpec_vRefNum_off));
            wr32(pb + DirInfo_ioDrDirID_off, rd32(spec + FSSpec_parID_off));
            if (tb_PBGetCatInfo(pb, false) == 0)
                go_to(s, (int16_t)rd16(spec + FSSpec_vRefNum_off), (int32_t)rd32(pb + DirInfo_ioDrDirID_off), NULL);
            tb_DisposePtr(pb);
        }
        tb_DisposePtr(spec);
        return true;
    }
    go_to(s, e->vref, e->dirid, NULL);
    return true;
}

/* An alias's target, shown where it is. */
static void go_alias_target(sf_state *s)
{
    int row = selected(s);
    if (row < 0 || !(s->entries[row].flags & kIsAlias))
        return;
    sf_entry e = s->entries[row];
    gaddr spec = mm_scratch_ptr(FSSpec_SIZEOF, true);
    if (alias_target(e.vref, e.parid, e.name, spec, NULL)) {
        uint8_t name[64];
        gget(name, spec + FSSpec_name_off, 64);
        go_to(s, (int16_t)rd16(spec + FSSpec_vRefNum_off), (int32_t)rd32(spec + FSSpec_parID_off), name);
    }
    tb_DisposePtr(spec);
}

/* sfHookChangeSelection: the hook put a file or folder in the reply for
 * the dialog to show selected, in its folder. */
static void change_selection(sf_state *s)
{
    if (!s->custom || !s->call.reply)
        return;
    gaddr spec = s->call.reply + StandardFileReply_sfFile_off;
    uint8_t name[64];
    gget(name, spec + FSSpec_name_off, 64);
    if (name[0] > 63)
        name[0] = 63;
    int16_t vref = (int16_t)rd16(spec + FSSpec_vRefNum_off);
    int32_t parid = (int32_t)rd32(spec + FSSpec_parID_off);
    if (parid == fsRtParID) {
        go_desktop(s, name);
        return;
    }
    /* A working directory or a volume reference: its volume. */
    gaddr pb = mm_scratch_ptr(HVolumeParam_SIZEOF, true);
    wr16(pb + HVolumeParam_ioVRefNum_off, (uint16_t)vref);
    if (tb_PBHGetVInfo(pb, false) == 0)
        vref = (int16_t)rd16(pb + HVolumeParam_ioVRefNum_off);
    tb_DisposePtr(pb);
    go_to(s, vref, parid, name[0] ? name : NULL);
}

/* ---------------------------------------------------------------------- */
/* Keys */

static void set_active(sf_state *s, int index)
{
    if (!s->nactives || index == s->active)
        return;
    int from = active_item(s), to = s->actives[index];
    gaddr saved = qd_port();
    tb_SetPort(s->d);
    if (from == s->it_list && s->list)
        tb_LActivate(0, s->list);
    else if (from == s->it_name || (from && from != s->it_list))
        activate_proc(s, from, false);
    s->active = index;
    if (to == s->it_list && s->list) {
        tb_LActivate(1, s->list);
    } else if (to == s->it_name) {
        tb_SelectDialogItemText(s->d, (int16_t)to, 0, 32767);
    } else {
        gaddr h;
        int t = item_get(s, s->d, to, &h, NULL);
        if (t >= 0 && (t & 0x7F) == editText)
            tb_SelectDialogItemText(s->d, (int16_t)to, 0, 32767);
        activate_proc(s, to, true);
    }
    tb_SetPort(saved);
    update_buttons(s);
}

static void activate_item(sf_state *s, int item)
{
    for (int i = 0; i < s->nactives; i++)
        if (s->actives[i] == item)
            set_active(s, i);
}

/* A key for the list: arrows move the selection, characters typed
 * quickly together choose the first name they begin (or follow). */
static void list_key(sf_state *s, int c)
{
    if (!s->nentries)
        return;
    int row = selected(s);
    if (c == 0x1E || c == 0x1F) { /* up, down */
        int to = row < 0 ? 0 : row + (c == 0x1E ? -1 : 1);
        if (s->call.save)
            while (to >= 0 && to < s->nentries && s->entries[to].dim)
                to += c == 0x1E ? -1 : 1;
        if (to >= 0 && to < s->nentries)
            select_row(s, to);
        s->ntyped = 0;
        return;
    }
    if (c < ' ')
        return;
    uint32_t now = rd32(LM_Ticks), thresh = (uint32_t)(int16_t)rd16(LM_KeyThresh) * 2;
    if (thresh < 30)
        thresh = 30;
    if (now - s->typed_at > thresh)
        s->ntyped = 0;
    s->typed_at = now;
    if (s->ntyped < (int)sizeof s->typed - 1)
        s->typed[s->ntyped++] = (char)c;
    int best = -1;
    for (int i = 0; i < s->nentries && best < 0; i++) {
        if (s->entries[i].dim)
            continue;
        uint8_t prefix[33];
        prefix[0] = (uint8_t)s->ntyped;
        memcpy(prefix + 1, s->typed, (size_t)s->ntyped);
        /* the first name not before what was typed */
        sf_entry *e = &s->entries[i];
        int n = e->name[0] < s->ntyped ? e->name[0] : s->ntyped;
        uint8_t head[33];
        head[0] = (uint8_t)n;
        memcpy(head + 1, e->name + 1, (size_t)n);
        if (name_cmp(head, prefix + 1, prefix[0]) >= 0)
            best = i;
    }
    if (best < 0)
        for (int i = s->nentries - 1; i >= 0 && best < 0; i--)
            if (!s->entries[i].dim)
                best = i;
    if (best >= 0)
        select_row(s, best);
}

/* ---------------------------------------------------------------------- */
/* Answers with no one to ask */

static bool input_waiting(void)
{
    if (events_script_pending())
        return true;
    gaddr evt = mm_scratch_ptr(EventRecord_SIZEOF, true);
    bool any = tb_OSEventAvail((int16_t)(0x0002 | 0x0004 | 0x0008 | 0x0010 | 0x0020), evt);
    tb_DisposePtr(evt);
    return any;
}

/* No person to show the dialog to: a headless run without a host's panel. */
static bool nobody_there(void) { return !stdfile_host_panel(); }

/* The item of a button titled `title`, enabled and shown, or 0. */
static int button_titled(sf_state *s, const char *title)
{
    char t[256];
    int x, y;
    for (int i = 1; i <= item_count(s->d); i++)
        if (dialog_button(s->d, i, t, sizeof t, &x, &y) == 2 && !strcmp(t, title))
            return i;
    return 0;
}

/* Go to a host path's folder and choose it there, for Open or Save. */
static int answer_with_path(sf_state *s, const char *path)
{
    gaddr spec = mm_scratch_ptr(FSSpec_SIZEOF, true);
    fm_spec_for_path(path, spec);
    uint8_t name[64];
    gget(name, spec + FSSpec_name_off, 64);
    if (name[0] > 63)
        name[0] = 63;
    int16_t vref = (int16_t)rd16(spec + FSSpec_vRefNum_off);
    int32_t parid = (int32_t)rd32(spec + FSSpec_parID_off);
    tb_DisposePtr(spec);
    snprintf(s->forced, sizeof s->forced, "%s", path);
    if (vref)
        go_to(s, vref, parid, name);
    if (s->call.save) {
        set_item_text(s, s->d, s->it_name, name);
        update_buttons(s);
    }
    return s->it_open;
}

/* BLUEBOX_SCRIPT_ANSWERS's next answer: a button's title presses it, a
 * host path is gone to, anything else is a name chosen in the list (or
 * typed as the Save dialog's name) with Open or Save pressed. */
static int answer_with_script(sf_state *s, const char *answer)
{
    int b = button_titled(s, answer);
    if (b)
        return b;
    if (answer[0] == '/')
        return answer_with_path(s, answer);
    uint8_t mac[256];
    size_t n = utf8_to_macroman(answer, mac + 1, 63);
    mac[0] = (uint8_t)n;
    if (s->call.save) {
        set_item_text(s, s->d, s->it_name, mac);
        update_buttons(s);
    } else {
        int row = find_name(s, mac);
        if (row < 0)
            return s->it_cancel; /* not there: as a person would, given up */
        select_row(s, row);
    }
    return s->it_open;
}

/* The answer to give at once when nobody is there to work the dialog, as
 * an item pressed (0: none, the dialog runs for scripted input). */
static int auto_answer(sf_state *s)
{
    if (!nobody_there())
        return 0;
    if (!s->asked_auto) {
        s->asked_auto = true;
        char answer[256];
        if (as_script_answer(answer, sizeof answer))
            return answer_with_script(s, answer);
        machine_file_request rq;
        memset(&rq, 0, sizeof rq);
        rq.save = s->call.save;
        utf8_from_pstr(s->call.prompt, rq.prompt, sizeof rq.prompt);
        utf8_from_pstr(s->call.default_name, rq.default_name, sizeof rq.default_name);
        for (char *c = rq.default_name; *c; c++)
            if (*c == '/')
                *c = ':';
        rq.ntypes = s->ntypes > 16 ? 16 : s->ntypes < 0 ? 0 : s->ntypes;
        for (int i = 0; i < rq.ntypes; i++)
            rq.types[i] = s->types[i];
        char path[PATH_MAX];
        if (stdfile_answers() && stdfile_request(&rq, path, sizeof path))
            return answer_with_path(s, path);
        if (walker_walking()) {
            if (s->call.save && stdfile_walk_save(s->call.default_name, path, sizeof path))
                return answer_with_path(s, path);
            return s->it_cancel;
        }
    }
    /* Scripted keys and clicks to come work it; without, it is cancelled. */
    return input_waiting() ? 0 : s->it_cancel;
}

/* ---------------------------------------------------------------------- */
/* The smaller dialogs: a new folder's name, Replace?, an error */

typedef struct {
    sf_state *s;
    int def, cancel;
} small_ctx;

static bool small_filter(gaddr d, gaddr evt, gaddr itemp, void *ctx)
{
    small_ctx *k = ctx;
    if (k->s->custom && program_filter(k->s, d, evt, itemp))
        return true;
    return dialog_std_filter(d, evt, itemp);
}

/* Run one: the item it ended with (its default or cancel button), with
 * the edit text's (if any) in text. */
static int run_small(sf_state *s, int16_t id, uint32_t refcon, const uint8_t *message, int def, int cancel,
                     uint8_t *text)
{
    gaddr d = dialog_from_resource(id, 0, 0xFFFFFFFFu, 0, (int32_t)refcon, true);
    if (!d)
        return cancel;
    wm_auto_position(d, 0x300A);
    if (message)
        set_item_text(s, d, id == -6047 ? 2 : 3, message);
    tb_SetDialogDefaultItem(d, (int16_t)def);
    tb_SetDialogCancelItem(d, (int16_t)cancel);
    if (text)
        tb_SelectDialogItemText(d, 4, 0, 32767);
    int item = s->custom ? hook(s, d, sfHookFirstCall) : 0;
    tb_ShowWindow(d);
    tb_SelectWindow(d);
    small_ctx k = { s, def, cancel };
    while (item != def && item != cancel && !g_cpu->halted) {
        if (nobody_there() && !input_waiting()) {
            item = cancel;
        } else {
            wr16(s->itemp, 0);
            dialog_modal_cfilter(d, small_filter, &k, s->itemp);
            if (drain_wanted()) {
                item = cancel;
                break;
            }
            item = (int16_t)rd16(s->itemp);
            if (!item)
                continue;
        }
        if (s->custom)
            item = hook(s, d, item);
    }
    if (s->custom)
        hook(s, d, sfHookLastCall);
    if (text) {
        gaddr t = mm_scratch_ptr(256, true);
        item_text(s, d, 4, t);
        uint8_t n = rd8(t) > 31 ? 31 : rd8(t);
        text[0] = n;
        gget(text + 1, t + 1, n);
        tb_DisposePtr(t);
    }
    tb_DisposeDialog(d);
    tb_SelectWindow(s->d);
    return item;
}

static void error_message(sf_state *s, const char *msg)
{
    uint8_t m[256];
    pstr_set(m, msg, 255);
    run_small(s, -6047, REFCON_ERROR, m, 1, 1, NULL);
}

static void new_folder(sf_state *s)
{
    if (s->desktop)
        return;
    uint8_t name[64];
    if (run_small(s, -6045, REFCON_NEWFOLDER, NULL, 1, 2, name) != 1 || !name[0])
        return;
    gaddr spec = mm_scratch_ptr(FSSpec_SIZEOF, true), id = mm_scratch_ptr(4, true);
    wr16(spec + FSSpec_vRefNum_off, (uint16_t)s->vref);
    wr32(spec + FSSpec_parID_off, (uint32_t)s->dirid);
    gput(spec + FSSpec_name_off, name, (uint32_t)name[0] + 1);
    int16_t err = memchr(name + 1, ':', name[0]) ? -37 /* bdNamErr */ : tb_FSpDirCreate(spec, 0, id);
    if (err == 0)
        go_to(s, s->vref, (int32_t)rd32(id), NULL);
    else
        error_message(s, err == -48 ? "That name is already taken; please use a different name."
                                    : "The folder could not be created.");
    tb_DisposePtr(id);
    tb_DisposePtr(spec);
}

/* ---------------------------------------------------------------------- */
/* Opening and saving */

static bool finish_open(sf_state *s)
{
    int row = selected(s);
    if (s->forced[0]) {
        sf_entry *e = row >= 0 ? &s->entries[row] : NULL;
        char here[PATH_MAX];
        /* the answer given, unless the list shows a folder chosen instead */
        if (!e || e->kind == K_FILE || !fm_host_path(e->vref, e->parid, 0, true, here, sizeof here)) {
            snprintf(s->path, sizeof s->path, "%s", s->forced);
            s->forced[0] = 0;
            s->good = s->done = true;
            return true;
        }
    }
    if (row < 0)
        return false;
    sf_entry *e = &s->entries[row];
    if (e->kind != K_FILE)
        return open_selected(s);
    gaddr name = mm_scratch_ptr(64, false), spec = mm_scratch_ptr(FSSpec_SIZEOF, true);
    gput(name, e->name, (uint32_t)e->name[0] + 1);
    int16_t vref = e->vref;
    int32_t parid = e->parid;
    if (e->flags & kIsAlias) { /* the alias's file */
        if (alias_target(e->vref, e->parid, e->name, spec, NULL)) {
            vref = (int16_t)rd16(spec + FSSpec_vRefNum_off);
            parid = (int32_t)rd32(spec + FSSpec_parID_off);
            gmemcpy(name, spec + FSSpec_name_off, 64);
        }
    }
    bool ok = fm_host_path(vref, parid, name, true, s->path, sizeof s->path);
    tb_DisposePtr(spec);
    tb_DisposePtr(name);
    if (!ok)
        return false;
    s->good = s->done = true;
    return true;
}

static bool finish_save(sf_state *s)
{
    int row = selected(s);
    if (row >= 0 && list_active(s) && s->entries[row].kind != K_FILE)
        return open_selected(s);
    if (s->forced[0]) {
        snprintf(s->path, sizeof s->path, "%s", s->forced);
        s->forced[0] = 0;
        struct stat st;
        s->replacing = stat(s->path, &st) == 0;
        s->good = s->done = true;
        return true;
    }
    if (s->desktop) {
        error_message(s, "Please choose a disk or folder to save in first.");
        return false;
    }
    gaddr t = mm_scratch_ptr(256, true);
    item_text(s, s->d, s->it_name, t);
    uint8_t name[64];
    uint8_t n = rd8(t) > 31 ? 31 : rd8(t); /* an HFS name's longest */
    name[0] = n;
    gget(name + 1, t + 1, n);
    tb_DisposePtr(t);
    if (!n)
        return false;
    if (memchr(name + 1, ':', n)) {
        error_message(s, "File names cannot contain colons (:).");
        return false;
    }
    gaddr nm = mm_scratch_ptr(64, false);
    gput(nm, name, (uint32_t)n + 1);
    bool ok = fm_host_path(s->vref, s->dirid, nm, true, s->path, sizeof s->path);
    tb_DisposePtr(nm);
    if (!ok)
        return false;
    struct stat st;
    if (stat(s->path, &st) == 0) {
        if (S_ISDIR(st.st_mode)) {
            error_message(s, "That name is already taken by a folder; please use a different name.");
            return false;
        }
        uint8_t msg[256];
        char shown[64];
        snprintf(shown, sizeof shown, "%.*s", n, (const char *)name + 1);
        char text[128];
        snprintf(text, sizeof text, "Replace existing \xD2%s\xD3?", shown);
        pstr_set(msg, text, 255);
        if (!nobody_there() || input_waiting())
            if (run_small(s, -6046, REFCON_REPLACE, msg, 2, 1, NULL) != 2)
                return false;
        s->replacing = true;
    }
    s->good = s->done = true;
    return true;
}

/* What the package does with an item, once the hook has had it; true
 * when the dialog is over. */
static bool act(sf_state *s, int item)
{
    if (item == s->it_cancel && item) {
        s->done = true;
        s->good = false;
        return true;
    }
    if (item == s->it_open && item) {
        if (!button_enabled(s, s->it_open) && !s->forced[0])
            return false;
        return (s->call.save ? finish_save(s) : finish_open(s)) && s->done;
    }
    if (item >= sfHookCharOffset && item < sfHookCharOffset + 256) {
        list_key(s, item - sfHookCharOffset);
        return false;
    }
    if (item >= sfHookSetActiveOffset && item < sfHookSetActiveOffset + 100) {
        activate_item(s, item - sfHookSetActiveOffset);
        return false;
    }
    if (item && item == s->it_desktop) {
        if (s->custom)
            go_desktop(s, NULL);
        else
            go_drive(s, 1); /* the original dialogs' Drive */
        return false;
    }
    if (item && item == s->it_eject) {
        do_eject(s);
        return false;
    }
    if (item && item == s->it_newfolder) {
        new_folder(s);
        return false;
    }
    if (item && item == s->it_name) {
        if (list_active(s))
            activate_item(s, s->it_name);
        update_buttons(s);
        return false;
    }
    switch (item) {
    case sfHookRebuildList: {
        int row = selected(s);
        uint8_t name[64];
        if (row >= 0)
            memcpy(name, s->entries[row].name, sizeof name);
        rebuild(s, row >= 0 ? name : NULL);
        break;
    }
    case sfHookFolderPopUp: {
        if (!s->it_popup)
            break;
        sf_place p[64];
        int n = places(s, p, 64);
        gaddr title = mm_scratch_ptr(64, true);
        gaddr m = tb_NewMenu(-4000, title);
        gput(title, "\x01x", 2); /* each item made, then named (a name's '(' or ';' is no metacharacter) */
        for (int i = 0; i < n; i++)
            tb_AppendMenu(m, title);
        int count = tb_CountMItems(m);
        for (int i = 0; i < n && i < count; i++) {
            gaddr t = mm_scratch_ptr(64, false);
            gput(t, p[i].name, (uint32_t)p[i].name[0] + 1);
            tb_SetMenuItemText(m, (int16_t)(i + 1), t);
            tb_DisposePtr(t);
        }
        tb_InsertMenu(m, -1);
        qrect r = rect_of(s, s->it_popup);
        gaddr pt = mm_scratch_ptr(4, false);
        wr32(pt, make_pt((int16_t)(r.top + 1), (int16_t)(r.left + 1)));
        gaddr saved = qd_port();
        tb_SetPort(s->d);
        tb_LocalToGlobal(pt);
        tb_SetPort(saved);
        int32_t chosen = tb_PopUpMenuSelect(m, pt_v(rd32(pt)), pt_h(rd32(pt)), 1);
        tb_DisposePtr(pt);
        tb_DeleteMenu(-4000);
        tb_DisposeMenu(m);
        tb_DisposePtr(title);
        int k = (int16_t)(chosen & 0xFFFF);
        if (k >= 2 && k <= n) {
            uint8_t from[64];
            memcpy(from, p[k - 2].name, sizeof from);
            if (p[k - 1].vref == 0 && p[k - 1].dirid == 0)
                go_desktop(s, from);
            else
                go_to(s, p[k - 1].vref, p[k - 1].dirid, from);
        }
        draw_popup(s);
        break;
    }
    case sfHookOpenFolder:
    case sfHookOpenAlias:
        open_selected(s);
        break;
    case sfHookGoToDesktop:
        go_desktop(s, NULL);
        break;
    case sfHookGoToAliasTarget:
        go_alias_target(s);
        break;
    case sfHookGoToParent:
        go_parent(s);
        break;
    case sfHookGoToNextDrive:
        go_drive(s, 1);
        break;
    case sfHookGoToPrevDrive:
        go_drive(s, -1);
        break;
    case sfHookChangeSelection:
        change_selection(s);
        break;
    default:
        if (item == s->it_list)
            update_buttons(s);
        break;
    }
    return false;
}

/* ---------------------------------------------------------------------- */
/* The main dialog's filter */

static bool flash(sf_state *s, int item, gaddr itemp)
{
    if (!button_enabled(s, item))
        return false;
    gaddr h = control(s, item);
    uint32_t ticks;
    tb_HiliteControl(h, 1);
    tb_Delay(8, &ticks);
    tb_HiliteControl(h, 0);
    wr16(itemp, (uint16_t)item);
    return true;
}

static bool sf_filter(gaddr d, gaddr evt, gaddr itemp, void *ctx)
{
    sf_state *s = ctx;
    if (program_filter(s, d, evt, itemp))
        return true;
    int what = (int16_t)rd16(evt);
    uint16_t mods = rd16(evt + EventRecord_modifiers_off);
    switch (what) {
    case nullEvent: {
        /* The caret blinks, the hook has its null event, and a dialog
         * nobody can work goes. */
        gaddr dp = mm_scratch_ptr(4, true);
        tb_DialogSelect(evt, dp, itemp);
        tb_DisposePtr(dp);
        int a = auto_answer(s);
        wr16(itemp, (uint16_t)(a ? a : sfHookNullEvent));
        return true;
    }
    case mouseDown: {
        gaddr wp = mm_scratch_ptr(4, true);
        int16_t part = tb_FindWindow(rd32(evt + EventRecord_where_off), wp);
        bool mine = part == 3 && rd32(wp) == d;
        tb_DisposePtr(wp);
        if (!mine)
            return false;
        gaddr pt = mm_scratch_ptr(4, false);
        wr32(pt, rd32(evt + EventRecord_where_off));
        gaddr saved = qd_port();
        tb_SetPort(d);
        tb_GlobalToLocal(pt);
        uint32_t p = rd32(pt);
        tb_DisposePtr(pt);
        bool handled = false;
        if (s->it_popup && in_rect(p, rect_of(s, s->it_popup))) {
            wr16(itemp, sfHookFolderPopUp);
            handled = true;
        } else if (s->list && (in_rect(p, s->list_rect) ||
                               (s->it_scroll && in_rect(p, rect_of(s, s->it_scroll))))) {
            activate_item(s, s->it_list);
            bool dbl = tb_LClick(p, (int16_t)mods, s->list);
            int row = selected(s);
            /* Put's files can't be chosen: a click shows them only. */
            if (row >= 0 && s->entries[row].dim) {
                tb_LSetSelect(0, make_pt((int16_t)row, 0), s->list);
                row = -1;
            }
            update_reply(s);
            update_buttons(s);
            s->ntyped = 0;
            if (dbl && row >= 0)
                wr16(itemp, (uint16_t)(s->entries[row].kind == K_FILE ? s->it_open
                                       : (s->entries[row].flags & kIsAlias) ? sfHookOpenAlias
                                                                            : sfHookOpenFolder));
            else
                wr16(itemp, (uint16_t)s->it_list);
            handled = true;
        } else if (s->it_name && in_rect(p, rect_of(s, s->it_name)) && list_active(s)) {
            activate_item(s, s->it_name);
        }
        tb_SetPort(saved);
        return handled;
    }
    case keyDown:
    case autoKey: {
        int c = (int)(rd32(evt + EventRecord_message_off) & 0xFF);
        bool cmd = (mods & 0x0100) != 0, shift = (mods & 0x0200) != 0;
        if (c == '\r' || c == 3) { /* Open (Save), not a return in the name */
            if (!flash(s, s->it_open, itemp))
                wr16(itemp, 0);
            return true;
        }
        if (c == 27 || (cmd && c == '.'))
            return flash(s, s->it_cancel, itemp);
        if (c == '\t' && s->nactives > 1) {
            set_active(s, (s->active + (shift ? s->nactives - 1 : 1)) % s->nactives);
            wr16(itemp, 0);
            return true;
        }
        if (cmd) {
            int item = 0;
            if (c == 0x1E) /* Command-up; with Shift, the desktop */
                item = shift ? sfHookGoToDesktop : sfHookGoToParent;
            else if (c == 0x1F) /* Command-down: into the selection */
                item = s->call.save && !list_active(s) ? 0 : sfHookOpenFolder;
            else if (c == 0x1C)
                item = sfHookGoToPrevDrive;
            else if (c == 0x1D)
                item = sfHookGoToNextDrive;
            else if (c == 'd' || c == 'D')
                item = s->custom ? sfHookGoToDesktop : 0;
            else if (c == 'o' || c == 'O')
                return flash(s, s->it_open, itemp);
            else if ((c == 'e' || c == 'E') && s->it_eject)
                return flash(s, s->it_eject, itemp);
            else if ((c == 'n' || c == 'N') && s->it_newfolder)
                return flash(s, s->it_newfolder, itemp);
            if (item) {
                if (item == sfHookOpenFolder) {
                    int row = selected(s);
                    if (row >= 0 && s->entries[row].kind == K_FILE)
                        item = s->it_open;
                }
                wr16(itemp, (uint16_t)item);
                return true;
            }
            return false; /* the edit text's Command keys (cut, copy, paste) */
        }
        /* The list's keys, when it has the keyboard, through the hook. */
        if (list_active(s) && (c >= ' ' || c == 0x1E || c == 0x1F)) {
            wr16(itemp, (uint16_t)(sfHookCharOffset + c));
            return true;
        }
        return false;
    }
    default:
        return false;
    }
}

/* ---------------------------------------------------------------------- */
/* Setting up */

/* The standard items' numbers in each form. */
static void number_items(sf_state *s)
{
    if (s->custom || !s->call.old) {
        s->it_open = sfItemOpenButton;
        s->it_cancel = sfItemCancelButton;
        s->it_volume = sfItemVolumeUser;
        s->it_eject = sfItemEjectButton;
        s->it_desktop = sfItemDesktopButton;
        s->it_list = sfItemFileListUser;
        s->it_popup = sfItemPopUpMenuUser;
        s->it_divider = sfItemDividerLinePict;
        if (s->call.save) {
            s->it_name = sfItemFileNameTextEdit;
            s->it_prompt = sfItemPromptStaticText;
            s->it_newfolder = sfItemNewFolderUser;
        }
    } else if (!s->call.save) {
        s->it_open = getOpen;
        s->it_cancel = getCancel;
        s->it_volume = 4;
        s->it_eject = getEject;
        s->it_desktop = getDrive;
        s->it_list = getNmList;
        s->it_scroll = getScroll;
        s->it_divider = 9;
        s->it_popup = 10;
    } else {
        s->it_open = putSave;
        s->it_cancel = putCancel;
        s->it_prompt = putPrompt;
        s->it_volume = 4;
        s->it_eject = putEject;
        s->it_desktop = putDrive;
        s->it_name = putName;
        /* 8 to 10: the list, the pop-up and the line, told apart by their
         * shapes (System 6's own copy has only the line at 8). */
        for (int i = 8; i <= 10; i++) {
            if (!is_user_item(s, i))
                continue;
            qrect r = rect_of(s, i);
            int h = r.bottom - r.top, w = r.right - r.left;
            if (h <= 3 || w <= 3)
                s->it_divider = i;
            else if (h >= 40)
                s->it_list = i;
            else
                s->it_popup = i;
        }
    }
    int n = item_count(s->d);
    int *all[] = { &s->it_open, &s->it_cancel, &s->it_volume, &s->it_eject, &s->it_desktop, &s->it_list,
                   &s->it_scroll, &s->it_popup, &s->it_divider, &s->it_name, &s->it_prompt, &s->it_newfolder };
    for (size_t i = 0; i < sizeof all / sizeof all[0]; i++)
        if (*all[i] > n)
            *all[i] = 0;
    /* Those the program's own copy made something else (or hid) are not ours. */
    int users[] = { s->it_volume, s->it_list, s->it_popup, s->it_divider };
    int *uptr[] = { &s->it_volume, &s->it_list, &s->it_popup, &s->it_divider };
    for (int i = 0; i < 4; i++)
        if (users[i] && !is_user_item(s, users[i]))
            *uptr[i] = 0;
    if (s->it_list && rect_of(s, s->it_list).left >= 8192)
        s->it_list = 0;
}

static void make_list(sf_state *s)
{
    if (!s->it_list)
        return;
    qrect r = rect_of(s, s->it_list);
    qrect view;
    if (s->it_scroll) { /* the original Open dialog: the bar is an item of its own */
        view = (qrect){ (int16_t)(r.top + 1), (int16_t)(r.left + 1), (int16_t)(r.bottom - 1), (int16_t)(r.right - 1) };
        qrect sb = rect_of(s, s->it_scroll);
        s->list_rect = (qrect){ r.top, r.left, r.bottom, sb.left < 8192 ? sb.right : r.right };
    } else {
        view = (qrect){ (int16_t)(r.top + 1), (int16_t)(r.left + 1), (int16_t)(r.bottom - 1), (int16_t)(r.right - 16) };
        s->list_rect = r;
    }
    int rows = (view.bottom - view.top) / ROW;
    if (rows < 1)
        return;
    view.bottom = (int16_t)(view.top + rows * ROW);
    s->list_rect.bottom = (int16_t)(view.bottom + 1); /* the frame round whole rows */
    s->ldef = ldef_handle();
    if (!s->ldef)
        return;
    gaddr rv = mm_scratch_ptr(8, false), bounds = mm_scratch_ptr(8, true);
    qrect_put(rv, view);
    qrect_put(bounds, (qrect){ 0, 0, 0, 1 });
    /* Made with LDEF 0, then given ours (a handle of its own, not a resource). */
    gaddr saved = qd_port();
    tb_SetPort(s->d);
    s->list = tb_LNew(rv, bounds, make_pt(ROW, (int16_t)(view.right - view.left)), 0, s->d, 1, 0, 0, 1);
    if (s->list) {
        wr32(rd32(s->list) + ListRec_listDefProc_off, s->ldef);
        wr8(rd32(s->list) + ListRec_selFlags_off, 0x80); /* lOnlyOne */
    }
    tb_SetPort(saved);
    tb_DisposePtr(bounds);
    tb_DisposePtr(rv);
    if (s->list && s->it_scroll) {
        /* the bar where the item is */
        gaddr bar = rd32(rd32(s->list) + ListRec_vScroll_off);
        qrect sb = rect_of(s, s->it_scroll);
        if (bar && sb.left < 8192) {
            tb_MoveControl(bar, sb.left, (int16_t)(view.top - 1));
            tb_SizeControl(bar, (int16_t)(sb.right - sb.left), (int16_t)(view.bottom - view.top + 2));
        }
    }
}

/* Where the dialog starts: where the last one was left (SFSaveDisk and
 * CurDirStore, which programs set to choose it), else the default
 * folder. */
static void starting_place(sf_state *s)
{
    int16_t vref = (int16_t)-(int16_t)rd16(LM_SFSaveDisk);
    int32_t dir = (int32_t)rd32(LM_CurDirStore);
    uint8_t name[64];
    if (vref < 0 && dir && volume_info(0, vref, name, NULL) &&
        (dir == fsRtDirID || folder_info(vref, dir, NULL, NULL))) {
        s->vref = vref;
        s->dirid = dir;
        return;
    }
    /* The default directory (the program's folder at its launch). */
    s->vref = 0;
    s->dirid = fsRtDirID;
    gaddr wd = mm_scratch_ptr(WDPBRec_SIZEOF, true);
    if (tb_PBHGetVol(wd, false) == 0) {
        int16_t v = (int16_t)rd16(wd + WDPBRec_ioVRefNum_off);
        int32_t d = (int32_t)rd32(wd + WDPBRec_ioWDDirID_off);
        gaddr vp = mm_scratch_ptr(HVolumeParam_SIZEOF, true);
        wr16(vp + HVolumeParam_ioVRefNum_off, (uint16_t)v);
        if (tb_PBHGetVInfo(vp, false) == 0) {
            s->vref = (int16_t)rd16(vp + HVolumeParam_ioVRefNum_off);
            s->dirid = d ? d : fsRtDirID;
        }
        tb_DisposePtr(vp);
    }
    tb_DisposePtr(wd);
    if (!s->vref)
        s->desktop = true;
}

static void place_dialog(sf_state *s)
{
    uint32_t where = s->call.where;
    int16_t v = pt_v(where), h = pt_h(where);
    if ((v == -1 && h == -1) || (v == 0 && h == 0)) {
        wm_auto_position(s->d, 0x300A); /* centred, a fifth down: the alert position */
        return;
    }
    /* The top-left as asked, on the screen. */
    qrect pr = qrect_get(s->d + GrafPort_portRect_off);
    int w = pr.right - pr.left, ht = pr.bottom - pr.top;
    int mb = (int16_t)rd16(LM_MBarHeight);
    if (h + w > (int)g_screen_width)
        h = (int16_t)((int)g_screen_width - w);
    if (v + ht > (int)g_screen_height)
        v = (int16_t)((int)g_screen_height - ht);
    if (h < 0)
        h = 0;
    if (v < mb + 20)
        v = (int16_t)(mb + 20);
    tb_MoveWindow(s->d, h, v, false);
}

static void set_up_items(sf_state *s)
{
    gaddr stub = item_stub();
    int users[] = { s->it_volume, s->it_list, s->it_popup, s->it_divider, s->it_scroll };
    for (int i = 0; i < 5; i++) {
        if (!users[i])
            continue;
        qrect r;
        int t = item_get(s, s->d, users[i], NULL, &r);
        if (t < 0 || (t & 0x7F) != userItem)
            continue;
        gaddr rp = mm_scratch_ptr(8, false);
        qrect_put(rp, r);
        /* the scroll bar's item draws nothing: the list's bar is there */
        tb_SetDialogItem(s->d, (int16_t)users[i], (int16_t)t, users[i] == s->it_scroll ? 0 : stub, rp);
        tb_DisposePtr(rp);
    }
    if (s->call.save) {
        if (s->it_prompt && s->call.prompt) {
            uint8_t prompt[256];
            gget(prompt, s->call.prompt, 1 + (uint32_t)rd8(s->call.prompt));
            set_item_text(s, s->d, s->it_prompt, prompt);
        }
        if (s->it_name) {
            uint8_t name[64] = { 0 };
            if (s->call.default_name) {
                uint8_t n = rd8(s->call.default_name) > 63 ? 63 : rd8(s->call.default_name);
                name[0] = n;
                gget(name + 1, s->call.default_name + 1, n);
            }
            set_item_text(s, s->d, s->it_name, name);
            tb_SelectDialogItemText(s->d, (int16_t)s->it_name, 0, 32767);
        }
    }
    if (s->it_open)
        tb_SetDialogDefaultItem(s->d, (int16_t)s->it_open);
    if (s->it_cancel)
        tb_SetDialogCancelItem(s->d, (int16_t)s->it_cancel);
    /* activeList: the program's, or the file list (and the name). */
    s->nactives = 0;
    if (s->custom && s->call.active_list) {
        int n = (int16_t)rd16(s->call.active_list);
        for (int i = 0; i < n && i < 32; i++) {
            int item = (int16_t)rd16(s->call.active_list + 2 + (uint32_t)i * 2);
            if (item >= 1 && item <= item_count(s->d))
                s->actives[s->nactives++] = (int16_t)item;
        }
    }
    if (!s->nactives) {
        if (s->it_name)
            s->actives[s->nactives++] = (int16_t)s->it_name;
        if (s->it_list)
            s->actives[s->nactives++] = (int16_t)s->it_list;
    }
    s->active = 0;
    if (s->list)
        tb_LActivate(active_item(s) == s->it_list, s->list);
}

/* ---------------------------------------------------------------------- */

static void tear_down(sf_state *s)
{
    forget_icons(s);
    if (s->list)
        tb_LDispose(s->list);
    if (s->ldef)
        tb_DisposeHandle(s->ldef);
    tb_DisposeDialog(s->d);
    bb_host_free(s->entries);
    tb_DisposePtr(s->scratch);
    tb_DisposePtr(s->itemp);
    tb_DisposePtr(s->evt);
}

int stdfile_classic(const stdfile_call *call, char *path, size_t pathsize, bool *replacing, bool *abandoned)
{
    *abandoned = false;
    *replacing = false;
    int16_t id = call->dlgid ? call->dlgid : call->old ? (call->save ? -3999 : -4000) : (call->save ? -6043 : -6042);
    gaddr d = dialog_from_resource(id, 0, 0xFFFFFFFFu, 0, (int32_t)REFCON_MAIN, true);
    if (!d)
        return -1;
    sf_state st, *s = &st;
    memset(s, 0, sizeof *s);
    s->call = *call;
    s->d = d;
    s->custom = !call->old;
    s->scratch = tb_NewPtr(16, false, true);
    s->itemp = tb_NewPtr(2, false, true);
    s->evt = tb_NewPtr(EventRecord_SIZEOF, false, true);
    /* The types: any (numTypes -1, or none given), else those asked for
     * and what translators make into them. */
    s->ntypes = -1;
    if (!call->save && call->types && call->ntypes > 0) {
        s->nasked = call->ntypes > 64 ? 64 : call->ntypes;
        for (int i = 0; i < s->nasked; i++)
            s->asked[i] = rd32(call->types + (uint32_t)i * 4);
        s->ntypes = xlat_extend_types(s->asked, s->nasked, s->types, 64);
    }
    sf_state *outer = up;
    up = s;
    gaddr saved_port = qd_port();
    tb_SetPort(d);
    number_items(s);
    set_up_items(s);
    place_dialog(s);
    make_list(s);
    starting_place(s);
    if (s->desktop)
        go_desktop(s, NULL);
    else
        go_to(s, s->vref, s->dirid, NULL);
    LOGF(LOG_TRAPS | LOG_UNIMPL, "Standard File: the classic %s dialog (%d), hook %s, filter %s\n",
         call->save ? "save" : "open", id, call->hook ? "yes" : "no", call->filter_proc ? "yes" : "no");
    /* The first call, before the dialog shows; what it answers is done. */
    int item = hook(s, d, sfHookFirstCall);
    bool over = item != sfHookFirstCall && act(s, item);
    if (!over) {
        tb_ShowWindow(d);
        tb_SelectWindow(d);
    }
    while (!over && !g_cpu->halted) {
        /* Nobody there: a script's answer at once (the walk's too, before
         * any of its clicks meant for the menus come to the dialog). */
        item = 0;
        if (nobody_there() && (!s->asked_auto || !input_waiting()))
            item = auto_answer(s);
        if (!item) {
            wr16(s->itemp, 0);
            dialog_modal_cfilter(d, sf_filter, s, s->itemp);
            if (drain_abandon()) { /* made again after resuming */
                *abandoned = true;
                break;
            }
            item = (int16_t)rd16(s->itemp);
            if (!item)
                continue;
        }
        item = hook(s, d, item);
        over = act(s, item);
    }
    if (!*abandoned && s->custom)
        hook(s, d, sfHookLastCall);
    note_place(s);
    tb_SetPort(saved_port);
    up = outer;
    bool good = s->good && !*abandoned;
    if (good) {
        snprintf(path, pathsize, "%s", s->path);
        *replacing = s->replacing;
        /* A document translators make into a type asked for: translated. */
        char converted[PATH_MAX];
        if (!call->save && s->nasked && xlat_open_chosen(path, s->asked, s->nasked, converted, sizeof converted))
            snprintf(path, pathsize, "%s", converted);
    }
    LOGF(LOG_TRAPS | LOG_UNIMPL, "Standard File: the classic dialog %s%s\n", good ? "chose " : "was cancelled",
         good ? path : "");
    tear_down(s);
    wm_modal_closed();
    return good ? 1 : 0;
}
