/*
 * Printing Manager.
 *
 * The printer is the host's.  Page Setup is the host's page layout panel;
 * the job dialog returns at once, and the printing port records each page's
 * drawing (qd_record.c).  At PrCloseDoc the host renders the pages and
 * shows its print panel, where copies and page ranges are chosen.
 *
 * Resolution is 72 dpi in both directions, so the app's layout is in points.
 *
 * TPrint (120 bytes): iPrVersion 0, prInfo 2 (iDev, iVRes, iHRes, rPage),
 * rPaper 16, prStl 24 (wDev, iPageV, iPageH, bPort, feed), prInfoPT 32,
 * prXInfo 46, prJob 62 (iFstPage, iLstPage, iCopies, bJDocLoop, fFromUsr,
 * pIdleProc, pFileName, iFileVol, bFileVers, bJobX), printX 82.
 */
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "chooser.h"
#include "filemgr_internal.h"
#include "lw.h"
#include "machine.h"
#include "qd_internal.h"
#include "tb_internal.h"

enum { iPrAbort = 128, iMemFullErr = -108 };
enum { TPrint_SIZE = 120, TPrPort_SIZE = 178 };
int qd_rec_pages(const machine_print_page **out);

/* The Printing Manager's result: PrintErr in low memory, which programs
 * also read and set directly. */
static void set_print_error(int16_t e) { wr16(LM_PrintErr, (uint16_t)e); }
#define print_error ((int16_t)rd16(LM_PrintErr))
BB_HOST static machine_print_fn print_fn;
BB_HOST static machine_page_setup_fn page_setup_fn;
BB_HOST static void *print_ctx;
static machine_page_setup defaults = { 612, 792, 18, 18, 594, 774, false }; /* US Letter, 1/4" margins */

/* The document being printed. */
static gaddr job_port, job_print, job_bits;
static bool job_owns_port;
/* The ImageWriter's pages: each page's bitmap as QuickDraw drew it. */
static iw_page *iw_pages;
static int iw_count, iw_cap;
static void iw_keep(gaddr port);
static void raster_page_begun(gaddr port);

void machine_set_print_handlers(machine_print_fn print, machine_page_setup_fn page_setup, void *ctx)
{
    print_fn = print;
    page_setup_fn = page_setup;
    print_ctx = ctx;
}

void machine_set_page_defaults(const machine_page_setup *ps) { defaults = *ps; }

int16_t tb_PrError(void) { return print_error; }
void tb_PrSetError(int16_t iErr) { set_print_error(iErr); }
/* Each call is the chosen driver's own when it runs (print_own.c): OWN
 * calls one of its 'PDEF' routines with the call's selector, result size
 * and arguments (each 2 or 4 bytes). */
#define OWN(sel, result, ...)                                                                      \
    print_own_call(sel, result, (const uint32_t[]){ __VA_ARGS__ },                                  \
                   (const uint8_t[]){ 4, 4, 4, 4, 4 }, (int)(sizeof((uint32_t[]){ __VA_ARGS__ }) / 4))

void tb_PrOpen(void)
{
    if (print_own()) {
        print_own_open();
        return;
    }
    print_own_leave();
    set_print_error(noErr);
}
static void ll_finish(void);
void tb_PrClose(void)
{
    if (print_own()) {
        print_own_close();
        return;
    }
    ll_finish();
}
void tb_PrDrvrOpen(void)
{
    if (print_own()) {
        print_own_drvr_open();
        return;
    }
    print_own_leave();
    set_print_error(noErr);
}
void tb_PrDrvrClose(void)
{
    if (print_own()) {
        print_own_drvr_close();
        return;
    }
    ll_finish();
}
/* The printer driver's entry, as programs that look at it find it: the
 * .Print driver's (unit 2). */
gaddr tb_PrDrvrDCE(void)
{
    if (print_own())
        return print_own_dce(); /* a handle, as the System's gave */
    gaddr table = rd32(LM_UTableBase);
    gaddr h = table ? rd32(table + 2 * 4) : 0;
    return h ? rd32(h) : 0;
}
int16_t tb_PrDrvrVers(void)
{
    if (print_own())
        return print_own_vers();
    return 7; /* the LaserWriter driver's of System 7 */
}

/* The record's resolution: 72 dpi, or what PrGeneral's setRslOp chose
 * (or, below 72, a LaserWriter Page Setup's scale above 100%). */
static int res_of(gaddr p, int off)
{
    int r = (int16_t)rd16(p + off);
    int low = rd32(p + 82) == 0x62624C57 /* 'bbLW' */ ? 18 : 72;
    return r >= low && r <= 600 ? r : 72;
}

/* Fill a print record from a page setup (in points), at the record's
 * resolution. */
void print_put_setup(gaddr p, const machine_page_setup *ps, int vres, int hres)
{
    double sv = vres / 72.0, sh = hres / 72.0;
    int w = (int)((ps->right - ps->left) * sh + 0.5), h = (int)((ps->bottom - ps->top) * sv + 0.5);
    int left = (int)(ps->left * sh + 0.5), top = (int)(ps->top * sv + 0.5);
    qrect page = { 0, 0, (int16_t)h, (int16_t)w };
    qrect paper = { (int16_t)-top, (int16_t)-left, (int16_t)(ps->paper_height * sv - top + 0.5),
                    (int16_t)(ps->paper_width * sh - left + 0.5) };
    wr16(p + 2, 3);                    /* iDev */
    wr16(p + 4, (uint16_t)vres);       /* iVRes */
    wr16(p + 6, (uint16_t)hres);       /* iHRes */
    qrect_put(p + 8, page);
    qrect_put(p + 16, paper);
    wr16(p + 24, 0x0300);              /* wDev: LaserWriter-class */
    wr16(p + 26, (uint16_t)(ps->paper_height * 10 / 7.2)); /* iPageV, 1/120 inch */
    wr16(p + 28, (uint16_t)(ps->paper_width * 10 / 7.2));
    wr8(p + 30, 0);                    /* bPort */
    wr8(p + 31, 0);                    /* feed: cut sheet */
    gmemcpy(p + 32, p + 2, 14);        /* prInfoPT */
}

void print_get_setup(gaddr p, machine_page_setup *ps)
{
    qrect page = qrect_get(p + 8), paper = qrect_get(p + 16);
    double sv = 72.0 / res_of(p, 4), sh = 72.0 / res_of(p, 6);
    ps->paper_width = (paper.right - paper.left) * sh;
    ps->paper_height = (paper.bottom - paper.top) * sv;
    ps->left = -paper.left * sh;
    ps->top = -paper.top * sv;
    ps->right = ps->left + (page.right - page.left) * sh;
    ps->bottom = ps->top + (page.bottom - page.top) * sv;
    ps->landscape = ps->paper_width > ps->paper_height;
}

void tb_PrintDefault(gaddr h)
{
    if (print_own()) {
        OWN(0x20040480, 0, h);
        return;
    }
    gaddr p = rd32(h);
    gmemset(p, 0, TPrint_SIZE);
    wr16(p, 3);                        /* iPrVersion */
    /* A LaserWriter's: its PPD's default paper. */
    const ppd_file *ppd = lw_current_ppd(NULL);
    machine_page_setup ps = defaults;
    if (ppd)
        lw_default_paper(ppd, &ps);
    print_put_setup(p, &ps, 72, 72);
    if (raster_model() >= 0) /* an ImageWriter's or a StyleWriter's own */
        raster_default(p);
    wr16(p + 62, 1);                   /* iFstPage */
    wr16(p + 64, 9999);                /* iLstPage */
    wr16(p + 66, 1);                   /* iCopies */
    wr8(p + 68, 0);                    /* bJDocLoop: draft, no spooling */
    set_print_error(noErr);
}

int8_t tb_PrValidate(gaddr h)
{
    if (print_own())
        return (int8_t)(OWN(0x52040498, 2, h) >> 8);
    if (!h || !rd32(h) || rd16(rd32(h)) != 3) {
        tb_PrintDefault(h);
        return 1;
    }
    return 0;
}

int8_t tb_PrStlDialog(gaddr h)
{
    if (print_own())
        return (int8_t)(OWN(0x2A040484, 2, h) >> 8);
    tb_PrValidate(h);
    if (raster_model() >= 0) { /* the ImageWriter's, the LQ's or the StyleWriter's */
        bool ok = raster_style_dialog(h);
        set_print_error(noErr);
        return ok ? 1 : 0;
    }
    if (lw_current_ppd(NULL)) { /* a LaserWriter: its own dialog, with its PPD's paper */
        bool ok = lw_style_dialog(h);
        set_print_error(noErr);
        return ok ? 1 : 0;
    }
    machine_page_setup ps;
    print_get_setup(rd32(h), &ps);
    if (!page_setup_fn) {
        set_print_error(noErr);
        return 1; /* no host panel: keep the defaults */
    }
    bool ok = page_setup_fn(&ps, print_ctx);
    wm_modal_closed();
    if (!ok) {
        set_print_error(noErr);
        return 0;
    }
    print_put_setup(rd32(h), &ps, res_of(rd32(h), 4), res_of(rd32(h), 6));
    return 1;
}

/* The host's print panel comes after the pages are drawn, so the job dialog
 * just says yes: all pages, one copy, drawn directly. */
int8_t tb_PrJobDialog(gaddr h)
{
    if (print_own())
        return (int8_t)(OWN(0x32040488, 2, h) >> 8);
    tb_PrValidate(h);
    if (raster_model() >= 0) {
        bool ok = raster_job_dialog(h);
        set_print_error(noErr);
        return ok ? 1 : 0;
    }
    if (lw_current_ppd(NULL)) { /* a LaserWriter: copies, pages and its PPD's options */
        bool ok = lw_job_dialog(h);
        set_print_error(noErr);
        return ok ? 1 : 0;
    }
    gaddr p = rd32(h);
    wr16(p + 62, 1);
    wr16(p + 64, 9999);
    wr16(p + 66, 1);
    wr8(p + 68, 0);
    set_print_error(noErr);
    return 1;
}

/* ---------------------------------------------------------------------- */
/* The classic dialogs, for programs that add to them
 *
 * PrJobInit and PrStlInit build a TPrDlg (a DialogRecord, then pFltrProc
 * 170, pItemProc 174, hPrintUsr 178, fDoIt 182, fDone 183, lUser1-3 184),
 * which the program extends (AppendDITL, its own item procedure calling
 * ours) before PrDlgMain runs it.  The job dialog's Print and Save as PDF
 * lead to the host's print panel or a save panel once the pages are drawn;
 * the style dialog's Page Setup button opens the host's page layout panel.
 */
enum { TPrDlg_SIZE = 196, pFltrProc_off = 170, pItemProc_off = 174, hPrintUsr_off = 178, fDoIt_off = 182,
       fDone_off = 183 };
enum { ctrlItemButton = 4, statTextItem = 8 };

typedef struct {
    int16_t top, left, bottom, right;
    uint8_t type;
    const char *text; /* MacRoman */
} ditem;

static gaddr job_item_stub, style_item_stub;
static bool save_pdf; /* the job dialog's Save as PDF */

/* A DITL handle holding the items. */
static gaddr make_ditl(const ditem *items, int n)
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

static gaddr new_print_dialog(gaddr h, int height, int width, const ditem *items, int n, gaddr item_stub)
{
    tb_PrValidate(h);
    gaddr ditl = make_ditl(items, n);
    gaddr d = tb_NewPtr(TPrDlg_SIZE, false, true), r = tb_NewPtr(10, false, true);
    if (!ditl || !d || !r)
        return 0;
    int top = (g_screen_height - height) / 3, left = (g_screen_width - width) / 2;
    qrect_put(r, (qrect){ (int16_t)top, (int16_t)left, (int16_t)(top + height), (int16_t)(left + width) });
    wr8(r + 8, 0); /* no title */
    tb_NewDialog(d, r, r + 8, 0, 1 /* dBoxProc */, 0xFFFFFFFFu, 0, 0, ditl);
    tb_DisposePtr(r);
    /* The Printing Manager's filter is the standard one; programs that
     * replace it keep this one to call (FileMaker Pro Runtime's calls it
     * for every event, without looking whether it is there). */
    gaddr fp = tb_NewPtr(4, false, true);
    if (fp) {
        tb_GetStdFilterProc(fp);
        wr32(d + pFltrProc_off, rd32(fp));
        tb_DisposePtr(fp);
    }
    wr32(d + pItemProc_off, item_stub);
    wr32(d + hPrintUsr_off, h);
    wr8(d + fDoIt_off, 0);
    wr8(d + fDone_off, 0);
    return d;
}

/* pascal void PItemProc(DialogPtr theDialog, short item) */
static void job_item(cpu68k *c, uint16_t tw)
{
    uint32_t ret = cpu_pop32(c);
    int16_t item = (int16_t)cpu_pop16(c);
    gaddr d = cpu_pop32(c);
    if (item >= 1 && item <= 3) {
        wr8(d + fDoIt_off, item != 2 ? 1 : 0);
        wr8(d + fDone_off, 1);
        save_pdf = item == 3;
    }
    cpu_push32(c, ret);
}

static void describe_paper(gaddr d)
{
    machine_page_setup ps;
    print_get_setup(rd32(rd32(d + hPrintUsr_off)), &ps);
    char text[96];
    snprintf(text, sizeof text, "Paper: %.4g x %.4g in, %s", ps.paper_width / 72, ps.paper_height / 72,
             ps.landscape ? "landscape" : "portrait");
    gaddr s = mm_scratch_ptr(256, true), type = mm_scratch_ptr(2, true), item = mm_scratch_ptr(4, true),
          r = tb_NewPtr(8, false, true);
    wr8(s, (uint8_t)strlen(text));
    gput(s + 1, text, (uint32_t)strlen(text));
    tb_GetDialogItem(d, 4, type, item, r);
    if (rd32(item))
        tb_SetDialogItemText(rd32(item), s);
    tb_DisposePtr(s);
    tb_DisposePtr(type);
    tb_DisposePtr(item);
    tb_DisposePtr(r);
}

static void style_item(cpu68k *c, uint16_t tw)
{
    uint32_t ret = cpu_pop32(c);
    int16_t item = (int16_t)cpu_pop16(c);
    gaddr d = cpu_pop32(c);
    if (item == 1 || item == 2) {
        wr8(d + fDoIt_off, item == 1 ? 1 : 0);
        wr8(d + fDone_off, 1);
    } else if (item == 3 && page_setup_fn) {
        gaddr h = rd32(d + hPrintUsr_off);
        machine_page_setup ps;
        print_get_setup(rd32(h), &ps);
        if (page_setup_fn(&ps, print_ctx)) {
            print_put_setup(rd32(h), &ps, res_of(rd32(h), 4), res_of(rd32(h), 6));
            describe_paper(d);
        }
    }
    cpu_push32(c, ret);
}

static void ll_reset(void);
void print_reset(void)
{
    job_item_stub = style_item_stub = 0;
    ll_reset();
    raster_reset();
    iw_pages = NULL; /* (a block of the run before) */
    iw_count = iw_cap = 0;
    lw_reset();
    lwprint_reset();
    spool_reset();
    t1_reset();
    print_own_reset();
}

gaddr tb_PrJobInit(gaddr h)
{
    if (print_own())
        return OWN(0x44040410, 4, h);
    static char where[300];
    chooser_job_text(where, sizeof where);
    ditem items[] = {
        { 88, 290, 108, 370, ctrlItemButton, "Print\xC9" },
        { 88, 200, 108, 280, ctrlItemButton, "Cancel" },
        { 88, 16, 108, 136, ctrlItemButton, "Save as PDF\xC9" },
        { 12, 16, 76, 370, statTextItem, where },
    };
    if (strncmp(g_chooser.printer, "panel", 5) && strncmp(g_chooser.printer, "driver:", 7))
        items[0].text = "Print"; /* no panel follows */
    if (!job_item_stub)
        job_item_stub = native_register(job_item, "PrJobItemProc", 0);
    save_pdf = false;
    set_print_error(noErr);
    return new_print_dialog(h, 120, 386, items, 4, job_item_stub);
}

gaddr tb_PrStlInit(gaddr h)
{
    if (print_own())
        return OWN(0x3C04040C, 4, h);
    static const ditem items[] = {
        { 88, 290, 108, 370, ctrlItemButton, "OK" },
        { 88, 200, 108, 280, ctrlItemButton, "Cancel" },
        { 88, 16, 108, 136, ctrlItemButton, "Page Setup\xC9" },
        { 12, 16, 76, 370, statTextItem, "" },
    };
    if (!style_item_stub)
        style_item_stub = native_register(style_item, "PrStlItemProc", 0);
    set_print_error(noErr);
    gaddr d = new_print_dialog(h, 120, 386, items, 4, style_item_stub);
    if (d)
        describe_paper(d);
    return d;
}

/* Run a TPrDlg the init function (the program's, or PrJobInit) built. */
int8_t tb_PrDlgMain(gaddr h, gaddr initfptr)
{
    if (print_own())
        return (int8_t)(OWN(0x4A040894, 2, h, initfptr) >> 8);
    if (!h)
        return 0;
    tb_PrValidate(h);
    gaddr d;
    if (initfptr) { /* pascal TPPrDlg init(THPrint) */
        gaddr sp0 = g_cpu->a[7];
        cpu_push32(g_cpu, 0);
        cpu_push32(g_cpu, h);
        guest_call(initfptr);
        d = guest_result(sp0, 4);
    } else
        d = tb_PrJobInit(h);
    if (!d)
        return 0;
    gaddr saved = qd_port();
    tb_ShowWindow(d);
    tb_SelectWindow(d);
    tb_SetPort(d);
    gaddr itemp = tb_NewPtr(2, false, true);
    wr8(d + fDone_off, 0);
    while (!rd8(d + fDone_off) && !g_cpu->halted) {
        tb_ModalDialog(rd32(d + pFltrProc_off), itemp);
        gaddr sp0 = g_cpu->a[7];
        cpu_push32(g_cpu, d);
        cpu_push16(g_cpu, rd16(itemp));
        guest_call(rd32(d + pItemProc_off));
        guest_result(sp0, 0);
    }
    tb_DisposePtr(itemp);
    bool doit = rd8(d + fDoIt_off) != 0;
    tb_CloseDialog(d);
    tb_DisposePtr(d);
    tb_SetPort(saved);
    if (doit && rd32(h)) { /* all pages, one copy: the host's panel chooses */
        gaddr p = rd32(h);
        wr16(p + 62, 1);
        wr16(p + 64, 9999);
        wr16(p + 66, 1);
    }
    set_print_error(noErr);
    return doit ? 1 : 0;
}
/* PrGeneral: the resolutions a LaserWriter offers (the pages are drawn at
 * the chosen one and scaled back to points in the PDF), draft bits (no
 * difference here) and the orientation.  The blocks start iOpCode 0,
 * iError 2, lReserved 4. */
enum { getRslDataOp = 4, setRslOp = 5, draftBitsOp = 6, noDraftBitsOp = 7, getRotnOp = 8 };
enum { noSuchRsl = 1, opNotImpl = 2 };
static const int16_t resolutions[] = { 72, 144, 300, 600 };

void tb_PrGeneral(gaddr pData)
{
    if (print_own()) {
        OWN(0x70070480, 0, pData);
        return;
    }
    int16_t op = (int16_t)rd16(pData);
    int16_t err = noErr;
    gaddr h = rd32(pData + 8);
    switch (op) {
    case getRslDataOp: { /* iRgType 8, xRslRg 10, yRslRg 14, iRslRecCnt 18, rgRslRec 20 */
        /* A LaserWriter's are its PPD's (and 72, the screen's); 72 to 600
         * otherwise. */
        int16_t res[16];
        int n = lw_resolutions(res + 1, 14);
        if (n > 0) {
            res[0] = 72;
            n++;
        } else {
            n = (int)(sizeof resolutions / sizeof *resolutions);
            memcpy(res, resolutions, sizeof resolutions);
        }
        int16_t lo = res[0], hi = res[0];
        for (int i = 1; i < n; i++) {
            lo = res[i] < lo ? res[i] : lo;
            hi = res[i] > hi ? res[i] : hi;
        }
        wr16(pData + 8, 1);
        wr16(pData + 10, (uint16_t)lo);
        wr16(pData + 12, (uint16_t)hi);
        wr16(pData + 14, (uint16_t)lo);
        wr16(pData + 16, (uint16_t)hi);
        wr16(pData + 18, (uint16_t)n);
        for (int i = 0; i < n; i++) {
            wr16(pData + 20 + 4 * (uint32_t)i, (uint16_t)res[i]);
            wr16(pData + 22 + 4 * (uint32_t)i, (uint16_t)res[i]);
        }
        break;
    }
    case setRslOp: { /* hPrint 8, iXRsl 12, iYRsl 14 */
        int16_t x = (int16_t)rd16(pData + 12), y = (int16_t)rd16(pData + 14);
        if (x < 72 || x > 600 || y < 72 || y > 600 || !h || !rd32(h)) {
            err = noSuchRsl;
            break;
        }
        tb_PrValidate(h);
        machine_page_setup ps;
        print_get_setup(rd32(h), &ps);
        print_put_setup(rd32(h), &ps, y, x);
        break;
    }
    case draftBitsOp:
    case noDraftBitsOp:
        if (h && rd32(h))
            tb_PrValidate(h);
        break;
    case getRotnOp: { /* hPrint 8, fLandscape 12 */
        machine_page_setup ps = defaults;
        if (h && rd32(h)) {
            tb_PrValidate(h);
            print_get_setup(rd32(h), &ps);
        }
        wr8(pData + 12, ps.landscape ? 0xFF : 0);
        wr8(pData + 13, 0);
        break;
    }
    default:
        err = opNotImpl;
    }
    wr16(pData + 2, (uint16_t)err);
    set_print_error(noErr);
}

gaddr tb_PrOpenDoc(gaddr h, gaddr port, gaddr pIOBuf)
{
    if (print_own())
        return OWN(0x04000C00, 4, h, port, pIOBuf);
    tb_PrValidate(h);
    qrect page = qrect_get(rd32(h) + 8);
    job_owns_port = !port;
    if (!port)
        port = tb_NewPtr(TPrPort_SIZE, false, true);
    if (!port) {
        set_print_error(iMemFullErr);
        return 0;
    }
    /* A real bitmap for the page, so anything drawing pixels has somewhere
     * to draw; the recording is what gets printed. */
    int w = page.right - page.left, hgt = page.bottom - page.top;
    uint32_t row = (uint32_t)((w + 15) / 16 * 2);
    job_bits = row <= 0x3FFE ? tb_NewPtr((int32_t)(row * (uint32_t)hgt), false, true) : 0;
    qrect bounds = page;
    if (!job_bits) {
        /* A page too big for the heap (a print record asking for a high
         * resolution: PostCard's documents' 19584 by 25344) draws into a
         * strip at its top left, the rest clipped: it is the recording
         * that is printed. */
        row = 2;
        bounds.right = (int16_t)(page.left + 16);
        bounds.bottom = (int16_t)(page.top + 1);
        job_bits = tb_NewPtr((int32_t)row, false, true);
    }
    tb_OpenPort(port);
    wr32(port + GrafPort_portBits_off, job_bits);
    wr16(port + GrafPort_portBits_off + 4, (uint16_t)row);
    qrect_put(port + GrafPort_portBits_off + 6, bounds);
    qrect_put(port + GrafPort_portRect_off, page);
    tb_RectRgn(GrafPort_visRgn(port), port + GrafPort_portRect_off);
    job_port = port;
    job_print = h;
    qd_rec_begin(port);
    set_print_error(noErr);
    return port;
}

void tb_PrOpenPage(gaddr port, gaddr pPageFrame)
{
    if (print_own()) {
        OWN(0x10000808, 0, port, pPageFrame);
        return;
    }
    if (port != job_port)
        return;
    /* The page is drawn in the printing port: PrOpenPage makes it current,
     * as the drivers do (El Verbo Simple draws its form after opening a
     * port of its own and closing it again). */
    tb_SetPort(port);
    /* A fresh page in the bitmap PrOpenDoc gave the port, and no more:
     * a program may point the port at a bitmap of its own, or give it
     * other bounds, before it opens the page (PostCard's documents, whose
     * bounds would have cleared the application's code and stack). */
    gaddr bits = rd32(port + GrafPort_portBits_off);
    qrect b = qrect_get(port + GrafPort_portBits_off + 6);
    uint32_t n = (uint32_t)(rd16(port + GrafPort_portBits_off + 4) & 0x3FFF) * (uint32_t)(b.bottom > b.top ? b.bottom - b.top : 0);
    if (bits && bits == job_bits) {
        uint32_t size = (uint32_t)tb_GetPtrSize(job_bits);
        gmemset(bits, 0, n < size ? n : size);
    }
    qd_rec_open_page();
    raster_page_begun(port);
    const machine_print_page *pages;
    lw_page_opened(port, qd_rec_pages(&pages)); /* (an EPS preview's first page) */
}

void tb_PrClosePage(gaddr pPrPort)
{
    if (print_own()) {
        OWN(0x1800040C, 0, pPrPort);
        return;
    }
    lw_page_closed(pPrPort);
    qd_rec_close_page();
    iw_keep(pPrPort == job_port ? job_port : 0);
}

/* The serial printers' page: drawn again at their resolution when it
 * differs from the record's (rasterprint.c). */
static void raster_page_begun(gaddr port)
{
    if (port == job_port && job_print && rd32(job_print) && raster_model() >= 0)
        raster_open_page(port, rd32(job_print));
}


static void iw_forget(void)
{
    for (int i = 0; i < iw_count; i++)
        bb_free(iw_pages[i].bits);
    bb_free(iw_pages);
    iw_pages = NULL;
    iw_count = iw_cap = 0;
}

/* A page closed: its bitmap kept when an ImageWriter is to print it. */
static void iw_keep(gaddr port)
{
    int model = raster_model();
    if (model < 0 || (model == 2 && !stylewriter_on_port(g_chooser.printer)) || !port)
        return;
    if (iw_count == iw_cap) {
        int cap = iw_cap ? iw_cap * 2 : 8;
        iw_page *g = bb_realloc(iw_pages, sizeof *g * (size_t)cap, BB_BYTES);
        if (!g)
            return;
        iw_pages = g;
        iw_cap = cap;
    }
    if (raster_close_page(port, job_print && rd32(job_print) ? rd32(job_print) : 0, &iw_pages[iw_count]))
        iw_count++;
}

/* The next document's file (the Carbon Printing Manager's destination,
 * PMSessionSetDestination): a PDF or PostScript file, written there
 * instead of going where the Chooser says. */
static char file_dest[1024];
static bool file_dest_pdf;

void print_set_file_destination(const char *path, bool pdf)
{
    snprintf(file_dest, sizeof file_dest, "%s", path ? path : "");
    file_dest_pdf = pdf;
}

/* A job printed where a printer spec says (the Chooser's choice now, or
 * a spool file's): a LaserWriter over PAP, an ImageWriter on its port, a
 * host printer, an AirPrint printer (the host's IPP), PDF files in a
 * folder or the print panel. */
bool print_dispatch(const machine_print_job *in, const char *spec, const char *folder, const iw_page *bitmaps,
                    int nbitmaps)
{
    machine_print_job job = *in;
    job.printer[0] = job.folder[0] = 0;
    job.destination = MACHINE_PRINT_TO_PANEL;
    if (!strcmp(spec, "pdf") && folder && folder[0]) {
        snprintf(job.folder, sizeof job.folder, "%s", folder);
        job.destination = MACHINE_PRINT_TO_PDF;
    } else if (!strncmp(spec, "host:", 5)) {
        snprintf(job.printer, sizeof job.printer, "%s", spec + 5);
        job.destination = MACHINE_PRINT_TO_HOST;
    } else if (!strncmp(spec, "airprint:", 9)) {
        /* what its Setup chose, as it is now (a spool file's job too) */
        snprintf(job.printer, sizeof job.printer, "%s", spec + 9);
        airprint_options(spec + 9, job.options, sizeof job.options);
        job.destination = MACHINE_PRINT_TO_AIRPRINT;
    }
    /* (a StyleWriter's pages go through the Mac when its port connects to nothing) */
    if (imagewriter_port(spec) >= 0 && imagewriter_model(spec) != 2 && !job.save_pdf)
        return imagewriter_print(bitmaps, nbitmaps, &job, spec);
    if (stylewriter_on_port(spec) && !job.save_pdf)
        return stylewriter_print(bitmaps, nbitmaps, &job, spec);
    if (!job.save_pdf && !strncmp(spec, "laserwriter:", 12)) {
        /* NAME@ZONE as the NBP entity NAME:LaserWriter@ZONE, in MacRoman */
        const char *at = strrchr(spec + 12, '@');
        char obj[160], zone[160], nbp[200];
        snprintf(obj, sizeof obj, "%.*s", at ? (int)(at - spec - 12) : 0, spec + 12);
        snprintf(zone, sizeof zone, "%s", at ? at + 1 : "*");
        uint8_t mo[40], mz[40];
        size_t no = utf8_to_macroman(obj, mo, 32), nz = utf8_to_macroman(zone, mz, 32);
        snprintf(nbp, sizeof nbp, "%.*s:LaserWriter@%.*s", (int)no, (const char *)mo, (int)nz, (const char *)mz);
        return pap_print(&job, nbp);
    }
    if (print_fn) {
        t1_prepare_job(&job); /* (the text in its Type 1 fonts, where the Mac has them) */
        return print_fn(&job, print_ctx);
    }
    LOGF(LOG_UNIMPL, "Printing Manager: no host, %d page(s) not printed\n", job.npages);
    return false;
}

/* LaserWriter 8's cover page: who printed what, when, from which program
 * and to which printer, as text ops on a page of its own. */
uint32_t mac_now(void); /* osutil.c */
enum { COVER_LINES = 6 };
static machine_print_op cover_ops[COVER_LINES];
static uint8_t cover_text[COVER_LINES][120];
static mprect cover_clip;

static machine_print_page cover_page(const machine_print_job *job)
{
    char lines[COVER_LINES][120];
    char app[64] = "", user[64], when[64] = "", printer[80] = "";
    pstr_to_c(LM_CurApName, app, sizeof app);
    snprintf(user, sizeof user, "%s", g_chooser.user);
    uint32_t t = mac_now();
    gaddr dt = tb_NewPtr(16, false, true);
    tb_SecondsToDate(t, dt);
    snprintf(when, sizeof when, "%d/%d/%d %d:%02d", rd16(dt + 2), rd16(dt + 4), rd16(dt), rd16(dt + 6), rd16(dt + 8));
    tb_DisposePtr(dt);
    char nbp[200] = "";
    if (chooser_laserwriter(nbp, sizeof nbp)) {
        char *colon = strchr(nbp, ':');
        snprintf(printer, sizeof printer, "%.*s", colon ? (int)(colon - nbp) : 60, nbp);
    }
    uint8_t title[256];
    size_t tn = utf8_to_macroman(job->title, title, 100);
    title[tn] = 0;
    snprintf(lines[0], sizeof lines[0], "User: %s", user);
    snprintf(lines[1], sizeof lines[1], "Application: %s", app);
    snprintf(lines[2], sizeof lines[2], "Document: %s", tn ? (const char *)title : "Untitled");
    snprintf(lines[3], sizeof lines[3], "Date: %s", when);
    snprintf(lines[4], sizeof lines[4], "Printer: %s", printer);
    snprintf(lines[5], sizeof lines[5], "Pages: %d", job->npages);
    int left = job->page.left + 72 * (job->hres > 0 ? job->hres : 72) / 72;
    int top = job->page.top + 72 * (job->vres > 0 ? job->vres : 72) / 72;
    int lh = 18 * (job->vres > 0 ? job->vres : 72) / 72, size = 12 * (job->vres > 0 ? job->vres : 72) / 72;
    cover_clip = job->paper;
    memset(cover_ops, 0, sizeof cover_ops);
    for (int i = 0; i < COVER_LINES; i++) {
        machine_print_op *op = &cover_ops[i];
        size_t n = strlen(lines[i]);
        memcpy(cover_text[i], lines[i], n);
        op->kind = MACHINE_PRINT_TEXT;
        op->h0 = (int16_t)left;
        op->v0 = (int16_t)(top + lh * (i + 1));
        op->r = (mprect){ (int16_t)(op->v0 - size), (int16_t)left, (int16_t)(op->v0 + size / 4), job->page.right };
        snprintf(op->font_name, sizeof op->font_name, "Helvetica");
        op->font_id = 21;
        op->size = (int16_t)size;
        op->face = i == 2 ? 1 : 0; /* the document in bold */
        op->fg_black = true;
        op->mode = 1; /* srcOr */
        op->len = (int)n;
        op->text = cover_text[i];
        op->nclip = 1;
        op->clip = &cover_clip;
    }
    return (machine_print_page){ COVER_LINES, cover_ops };
}

/* The recorded pages, printed where the Chooser says on the paper the
 * print record describes: now, or spooled for Background Printing; for a
 * LaserWriter, the pages the record's range leaves out dropped, as its
 * driver dropped them. */
static void send_pages(gaddr h)
{
    gaddr p = h ? rd32(h) : 0;
    const machine_print_page *pages;
    int n = qd_rec_pages(&pages);
    if (n > 0 && print_error == noErr && p) {
        machine_print_job job;
        memset(&job, 0, sizeof job);
        int first = (int16_t)rd16(p + 62), last = (int16_t)rd16(p + 64);
        machine_print_page *kept = NULL;
        int nb = iw_count;
        const iw_page *bitmaps = iw_pages;
        /* (a LaserWriter's: its Print dialog chose the range; elsewhere the
         * host's panel chooses it once the pages are drawn) */
        bool ranged = lw_current_ppd(NULL) != NULL || raster_model() >= 0;
        if (ranged && (first > 1 || (last >= first && last < n))) {
            kept = bb_malloc(sizeof *kept * (size_t)n, BB_BYTES);
            int k = 0;
            for (int i = 0; kept && i < n; i++)
                if (i + 1 >= first && i + 1 <= last)
                    kept[k++] = pages[i];
            if (kept) {
                pages = kept;
                n = k;
            }
            if (nb > first - 1) { /* the ImageWriter's bitmaps likewise */
                bitmaps += first - 1;
                nb -= first - 1;
                if (nb > n)
                    nb = n;
            }
        }
        job.npages = n;
        job.pages = pages;
        qrect page = qrect_get(p + 8), paper = qrect_get(p + 16);
        job.page = (mprect){ page.top, page.left, page.bottom, page.right };
        job.paper = (mprect){ paper.top, paper.left, paper.bottom, paper.right };
        job.copies = rd16(p + 66);
        job.vres = res_of(p, 4);
        job.hres = res_of(p, 6);
        job.save_pdf = save_pdf;
        gaddr front = tb_FrontWindow();
        gaddr th = front ? rd32(front + WindowRecord_titleHandle_off) : 0;
        if (th && rd32(th)) {
            char t[256];
            pstr_to_c(rd32(th), t, sizeof t);
            macroman_to_utf8((const uint8_t *)t, strlen(t), job.title, sizeof job.title);
        }
        /* a LaserWriter's: what its dialogs chose, on the job */
        lw_prepared *lw = lw_current_ppd(NULL) ? lw_job_prepare(&job, h) : NULL;
        n = job.npages;
        /* the Print dialog's Cover Page, before or after the pages, from
         * its own paper source */
        machine_print_page *with_cover = NULL;
        int cover = lw ? lw_job_cover() : LW_COVER_NONE;
        if (cover != LW_COVER_NONE && n > 0 && (with_cover = bb_malloc(sizeof *with_cover * (size_t)(n + 1), BB_BYTES))) {
            machine_print_page c = cover_page(&job);
            c.setup = lw_job_cover_setup(lw);
            int k = 0;
            if (cover == LW_COVER_FIRST)
                with_cover[k++] = c;
            for (int i = 0; i < n; i++)
                with_cover[k++] = job.pages[i];
            /* after a cover page of its own source, the document's own */
            if (cover == LW_COVER_FIRST && c.setup && !with_cover[1].setup)
                with_cover[1].setup = lw_job_rest_setup(lw);
            if (cover == LW_COVER_LAST)
                with_cover[k++] = c;
            job.pages = with_cover;
            job.npages = n + 1;
        }
        /* copies collated: the document again for each */
        machine_print_page *collated = NULL;
        if (lw && lw_job_collated() && job.copies > 1 && job.npages > 0 &&
            (collated = bb_malloc(sizeof *collated * (size_t)job.npages * (size_t)job.copies, BB_BYTES))) {
            for (int c = 0; c < job.copies; c++)
                memcpy(collated + c * job.npages, job.pages, sizeof *collated * (size_t)job.npages);
            job.pages = collated;
            job.npages *= job.copies;
            job.copies = 1;
        }
        /* the printer, and for a serial one what its dialogs chose */
        char spec[300];
        raster_job_spec(raster_model() >= 0 ? p : 0, spec, sizeof spec);
        char file[PATH_MAX];
        bool sent = false, documented = false;
        if (n <= 0) {
            /* nothing in the range */
        } else if (file_dest[0] && file_dest_pdf) {
            /* the program's destination: a PDF file (print_dispatch's
             * folder, when not a folder, is the file) */
            sent = print_dispatch(&job, "pdf", file_dest, bitmaps, nb);
        } else if (!file_dest[0] && !save_pdf && lw_job_to_file(file, sizeof file) &&
                   lw_job_file_format() == LW_FILE_PDF) {
            /* Destination: File, its Format PDF */
            sent = print_dispatch(&job, "pdf", file, bitmaps, nb);
        } else if (file_dest[0] || (!save_pdf && lw_job_to_file(file, sizeof file))) {
            if (file_dest[0])
                snprintf(file, sizeof file, "%s", file_dest);
            /* Destination: File, the PostScript written there (EPS: the
             * first page alone, as Encapsulated PostScript, with its Mac
             * preview) */
            int format = file_dest[0] ? LW_FILE_PS : lw_job_file_format();
            bool eps = format == LW_FILE_EPS || format == LW_FILE_EPS_STANDARD || format == LW_FILE_EPS_ENHANCED;
            if (eps)
                job.npages = 1;
            size_t len = 0;
            char *ps = machine_postscript(&job, &len);
            if (ps && eps && len > 15 && !strncmp(ps, "%!PS-Adobe-3.0\n", 15)) {
                char *e = bb_malloc(len + 10, BB_BYTES);
                if (e) {
                    memcpy(e, "%!PS-Adobe-3.0 EPSF-3.0\n", 24);
                    memcpy(e + 24, ps + 15, len - 15);
                    len += 9;
                    bb_free(ps);
                    ps = e;
                }
            }
            FILE *f = ps ? fopen(file, "wb") : NULL;
            if (f) {
                fwrite(ps, 1, len, f);
                fclose(f);
                uint8_t finfo[16] = { 'T', 'E', 'X', 'T', 'v', 'g', 'r', 'd' };
                if (eps)
                    memcpy(finfo, "EPSF", 4);
                fm_set_info(file, finfo, NULL, 0, 0);
                if (eps && format != LW_FILE_EPS)
                    lw_eps_preview(file, format == LW_FILE_EPS_ENHANCED, &job);
                LOGF(LOG_TRAPS, "  LaserWriter: %d page(s) written as %s to %s\n", n, eps ? "EPS" : "PostScript", file);
                sent = true;
            }
            lw_job_document(lw, &job, ps, len, sent ? "saved" : "not saved");
            documented = true;
            bb_free(ps);
        } else if (spool_wanted(&job) && spool_job(&job, bitmaps, nb, spec, g_chooser.folder, job.features)) {
            /* printed in the background, at the time chosen */
            lw_job_spooled(spool_last());
            lw_job_document(lw, &job, NULL, 0, "spooled for background printing");
            documented = true;
        } else {
            /* Where the Chooser says: a host printer, PDF files, the panel (the
             * job dialog's Save as PDF still asks where). */
            sent = print_dispatch(&job, spec, g_chooser.folder, bitmaps, nb);
        }
        if (n > 0 && !documented)
            lw_job_document(lw, &job, NULL, 0, sent ? "printed" : "not printed");
        lw_job_release(lw);
        bb_free(with_cover);
        bb_free(collated);
        bb_free(kept);
    }
    lw_job_done();
    iw_forget();
    file_dest[0] = 0;
}

void tb_PrCloseDoc(gaddr port)
{
    if (print_own()) {
        OWN(0x08000484, 0, port);
        return;
    }
    if (port != job_port || !job_port)
        return;
    send_pages(job_print);
    qd_rec_end();
    save_pdf = false;
    tb_ClosePort(port);
    if (job_owns_port)
        tb_DisposePtr(port);
    tb_DisposePtr(job_bits);
    job_port = job_print = job_bits = 0;
}

void tb_PrPicFile(gaddr h, gaddr pPrPort, gaddr pIOBuf, gaddr pDevBuf, gaddr prStatus)
{
    if (print_own())
        OWN(0x60051480, 0, h, pPrPort, pIOBuf, pDevBuf, prStatus);
}

/* PrJobMerge: one job dialog's answers (prJob: pages, copies, the loop)
 * for each document printed, a record of each's own taking them. */
void tb_PrJobMerge(gaddr hPrintSrc, gaddr hPrintDst)
{
    if (print_own()) {
        OWN(0x5804089C, 0, hPrintSrc, hPrintDst);
        return;
    }
    tb_PrValidate(hPrintSrc);
    tb_PrValidate(hPrintDst);
    if (hPrintSrc && hPrintDst && rd32(hPrintSrc) && rd32(hPrintDst))
        gmemcpy(rd32(hPrintDst) + 62, rd32(hPrintSrc) + 62, 20);
    set_print_error(noErr);
}

/* ---------------------------------------------------------------------- */
/* The low-level calls: the printer driver's control calls (PrCtlCall, or
 * Control to .Print), which printed text as it came, bitmaps, and the
 * screen or front window (Command-Shift-4's screen dump), a page at a time:
 * iPrDevCtl opens and closes documents and pages and feeds lines,
 * iPrIOCtl sends text, iPrBitsCtl a bitmap, iPrEvtCtl the screen or the
 * front window.  They are drawn into a printing port of our own and go
 * where the Chooser says when the document closes (lPrDocClose, a reset,
 * PrDrvrClose or PrClose). */
enum { iPrBitsCtl = 4, iPrIOCtl = 5, iPrEvtCtl = 6, iPrDevCtl = 7 };
enum { lPrPageEnd = 0x00020000, lPrDocOpen = 0x00010000, lPrPageOpen = 0x00040000, lPrDocClose = 0x00050000,
       lPrLineFeed = 0x00030000, lPrLFStd = 0x0003FFFF, lPrLFEighth = 0x0003FFFE, lPrEvtAll = 0x0002FFFD,
       lPrEvtTop = 0x0001FFFD };

static struct {
    gaddr print, port, bits;
    bool page_open;
    int h, v, line;
} ll;

static void ll_reset(void) { memset(&ll, 0, sizeof ll); }

static void ll_begin(void)
{
    if (ll.port)
        return;
    ll.print = tb_NewHandle(TPrint_SIZE, false, true);
    if (!ll.print)
        return;
    tb_PrintDefault(ll.print);
    ll.port = tb_NewPtr(TPrPort_SIZE, false, true);
    qrect page = qrect_get(rd32(ll.print) + 8);
    int w = page.right - page.left, hgt = page.bottom - page.top;
    uint32_t row = (uint32_t)((w + 15) / 16 * 2);
    ll.bits = tb_NewPtr((int32_t)(row * (uint32_t)hgt), false, true);
    gaddr saved = qd_port();
    tb_OpenPort(ll.port);
    wr32(ll.port + GrafPort_portBits_off, ll.bits);
    wr16(ll.port + GrafPort_portBits_off + 4, (uint16_t)row);
    qrect_put(ll.port + GrafPort_portBits_off + 6, page);
    qrect_put(ll.port + GrafPort_portRect_off, page);
    tb_RectRgn(GrafPort_visRgn(ll.port), ll.port + GrafPort_portRect_off);
    tb_SetPort(saved);
    qd_rec_begin(ll.port);
    ll.page_open = false;
}

static void ll_page(void)
{
    ll_begin();
    if (!ll.port || ll.page_open)
        return;
    qd_rec_open_page();
    ll.page_open = true;
    ll.h = 36;
    ll.line = 12;
    ll.v = 36 + 10;
}

static void ll_page_end(void)
{
    if (ll.page_open) {
        qd_rec_close_page();
        iw_keep(ll.port);
    }
    ll.page_open = false;
}

static void ll_finish(void)
{
    if (!ll.port)
        return;
    ll_page_end();
    send_pages(ll.print);
    qd_rec_end();
    tb_ClosePort(ll.port);
    tb_DisposePtr(ll.port);
    tb_DisposePtr(ll.bits);
    tb_DisposeHandle(ll.print);
    memset(&ll, 0, sizeof ll);
}

/* Text as it came: Monaco, as the ImageWriter's draft text looked; a
 * return starts a line, a form feed a page. */
static void ll_text(gaddr p, int32_t n)
{
    gaddr saved = qd_port();
    for (int32_t i = 0; i < n; i++) {
        ll_page();
        if (!ll.port)
            break;
        tb_SetPort(ll.port);
        tb_TextFont(4);
        tb_TextSize(10);
        uint8_t c = rd8(p + (uint32_t)i);
        qrect page = qrect_get(ll.port + GrafPort_portRect_off);
        if (c == 13 || c == 10) {
            if (c == 13 || i == 0 || rd8(p + (uint32_t)i - 1) != 13) {
                ll.h = 36;
                ll.v += ll.line;
            }
        } else if (c == 12) {
            ll_page_end();
        } else if (c >= 32) {
            if (ll.h + tb_CharWidth(c) > page.right - 36) { /* the margin: on the next line */
                ll.h = 36;
                ll.v += ll.line;
            }
            tb_MoveTo((int16_t)ll.h, (int16_t)ll.v);
            tb_DrawChar(c);
            ll.h += tb_CharWidth(c);
        }
        if (ll.v > page.bottom - 36)
            ll_page_end();
    }
    tb_SetPort(saved);
}

/* A bitmap centred across the page, below what was printed. */
static void ll_bits(gaddr bitmap, gaddr r)
{
    ll_page();
    if (!ll.port || !bitmap || !r)
        return;
    qrect src = qrect_get(r);
    int w = src.right - src.left, h = src.bottom - src.top;
    qrect page = qrect_get(ll.port + GrafPort_portRect_off);
    if (ll.v + h > page.bottom && ll.v > 46) {
        ll_page_end();
        ll_page();
    }
    int top = ll.v - 10, left = page.left + (page.right - page.left - w) / 2;
    gaddr dst = tb_NewPtr(8, false, true);
    qrect_put(dst, (qrect){ (int16_t)top, (int16_t)left, (int16_t)(top + h), (int16_t)(left + w) });
    gaddr saved = qd_port();
    tb_SetPort(ll.port);
    tb_CopyBits(bitmap, ll.port + GrafPort_portBits_off, r, dst, 0, 0);
    tb_SetPort(saved);
    tb_DisposePtr(dst);
    ll.v = top + h + 10 + ll.line;
}

void tb_PrCtlCall(int16_t iWhichCtl, int32_t lParam1, int32_t lParam2, int32_t lParam3)
{
    if (print_own()) {
        print_own_ctl_call(iWhichCtl, lParam1, lParam2, lParam3);
        return;
    }
    set_print_error(noErr);
    switch (iWhichCtl) {
    case iPrDevCtl:
        if (lParam1 == lPrDocOpen) { /* also lPrReset: a new document */
            ll_finish();
            ll_begin();
        } else if (lParam1 == lPrDocClose) {
            ll_finish();
        } else if (lParam1 == lPrPageOpen) {
            ll_page();
        } else if (lParam1 == lPrPageEnd) {
            ll_page_end();
        } else if (lParam1 == lPrLFStd || lParam1 == lPrLFEighth) {
            ll_page();
            ll.v += lParam1 == lPrLFStd ? 12 : 9;
            ll.h = 36;
        } else if ((lParam1 & 0xFFFF0000) == lPrLineFeed) {
            ll_page();
            ll.v += (int16_t)(lParam1 & 0xFFFF);
            ll.h = 36;
        }
        break;
    case iPrIOCtl: ll_text((gaddr)lParam1, lParam2 & 0xFFFF); break;
    case iPrBitsCtl: ll_bits((gaddr)lParam1, (gaddr)lParam2); break; /* (screen or paint bits alike) */
    case iPrEvtCtl: {
        /* the screen, or the front window's content */
        gaddr bm = tb_NewPtr(14, false, true), r = tb_NewPtr(8, false, true);
        gaddr port = tb_NewPtr(GrafPort_SIZEOF, false, true);
        gaddr saved = qd_port();
        tb_OpenPort(port); /* a port on the screen: its bitmap */
        gmemcpy(bm, port + GrafPort_portBits_off, 14);
        qrect area = qrect_get(port + GrafPort_portRect_off);
        gaddr w = tb_FrontWindow();
        if ((lParam1 & 0xFFFF0000) == (lPrEvtTop & 0xFFFF0000) && w) {
            qrect pr = qrect_get(w + GrafPort_portRect_off);
            qrect b = qrect_get(w + GrafPort_portBits_off + 6);
            area = (qrect){ (int16_t)(pr.top - b.top), (int16_t)(pr.left - b.left), (int16_t)(pr.bottom - b.top),
                            (int16_t)(pr.right - b.left) };
        }
        qrect_put(r, area);
        tb_ClosePort(port);
        tb_SetPort(saved);
        ll_bits(bm, r);
        tb_DisposePtr(bm);
        tb_DisposePtr(r);
        tb_DisposePtr(port);
        break;
    }
    default: break;
    }
}

/* The .Print driver: Control calls are PrCtlCall's, csParam its three
 * parameters. */
static int16_t print_control(gaddr pb, bool async)
{
    (void)async;
    int16_t code = (int16_t)rd16(pb + CntrlParam_csCode_off);
    gaddr cp = pb + CntrlParam_csParam_off;
    tb_PrCtlCall(code, (int32_t)rd32(cp), (int32_t)rd32(cp + 4), (int32_t)rd32(cp + 8));
    return print_error;
}

static int16_t print_close(gaddr pb)
{
    (void)pb;
    ll_finish();
    return noErr;
}

const native_driver print_driver = { ".Print", 2, NULL, print_close, print_control, NULL, NULL, NULL, NULL };

/* A document being printed (PrOpenDoc, or the low-level calls' document). */
bool print_job_in_progress(void) { return job_port || ll.port; }

/* ---------------------------------------------------------------------- */
/* The printer driver's resource file, for the Printing Manager's old glue */

/* Before the _PrGlue trap (Inside Macintosh II's PrLink), a program's own
 * glue did the Printing Manager's work: PrOpen opened the .Print driver
 * and the resource file 'STR ' -8192 names (the chosen printer's driver,
 * in the System Folder), and each call loaded one of its 'PDEF's and
 * jumped into the jump table at its start, the arguments on the stack as
 * for the trap: PDEF 0 to 3 (the draft, spool and the driver's own
 * document loops, as the print record's bJDocLoop says) PrOpenDoc,
 * PrCloseDoc, PrOpenPage and PrClosePage; PDEF 4 the dialogs; PDEF 5
 * PrPicFile.  Our Printing Manager is no driver file, so when that file
 * isn't there one is made: its 'PDEF's jump to ours.  (CinC's glue used
 * the 'PDEF' it didn't find and ran into nothing.) */
static uint32_t pdef_ret(cpu68k *c) { return cpu_pop32(c); }
static void pdef_bool(cpu68k *c, uint32_t ret, int8_t r)
{
    wr16(c->a[7], (uint16_t)((uint8_t)r << 8));
    cpu_push32(c, ret);
}

static void pdef_PrOpenDoc(cpu68k *c, uint16_t tw)
{
    (void)tw;
    uint32_t ret = pdef_ret(c);
    gaddr io = cpu_pop32(c), port = cpu_pop32(c), h = cpu_pop32(c);
    gaddr r = tb_PrOpenDoc(h, port, io);
    wr32(c->a[7], r);
    cpu_push32(c, ret);
}

static void pdef_PrCloseDoc(cpu68k *c, uint16_t tw)
{
    (void)tw;
    uint32_t ret = pdef_ret(c);
    tb_PrCloseDoc(cpu_pop32(c));
    cpu_push32(c, ret);
}

static void pdef_PrOpenPage(cpu68k *c, uint16_t tw)
{
    (void)tw;
    uint32_t ret = pdef_ret(c);
    gaddr frame = cpu_pop32(c), port = cpu_pop32(c);
    tb_PrOpenPage(port, frame);
    cpu_push32(c, ret);
}

static void pdef_PrClosePage(cpu68k *c, uint16_t tw)
{
    (void)tw;
    uint32_t ret = pdef_ret(c);
    tb_PrClosePage(cpu_pop32(c));
    cpu_push32(c, ret);
}

static void pdef_PrintDefault(cpu68k *c, uint16_t tw)
{
    (void)tw;
    uint32_t ret = pdef_ret(c);
    tb_PrintDefault(cpu_pop32(c));
    cpu_push32(c, ret);
}

static void pdef_PrStlDialog(cpu68k *c, uint16_t tw)
{
    (void)tw;
    uint32_t ret = pdef_ret(c);
    pdef_bool(c, ret, tb_PrStlDialog(cpu_pop32(c)));
}

static void pdef_PrJobDialog(cpu68k *c, uint16_t tw)
{
    (void)tw;
    uint32_t ret = pdef_ret(c);
    pdef_bool(c, ret, tb_PrJobDialog(cpu_pop32(c)));
}

static void pdef_PrStlInit(cpu68k *c, uint16_t tw)
{
    (void)tw;
    uint32_t ret = pdef_ret(c);
    gaddr r = tb_PrStlInit(cpu_pop32(c));
    wr32(c->a[7], r);
    cpu_push32(c, ret);
}

static void pdef_PrJobInit(cpu68k *c, uint16_t tw)
{
    (void)tw;
    uint32_t ret = pdef_ret(c);
    gaddr r = tb_PrJobInit(cpu_pop32(c));
    wr32(c->a[7], r);
    cpu_push32(c, ret);
}

static void pdef_PrDlgMain(cpu68k *c, uint16_t tw)
{
    (void)tw;
    uint32_t ret = pdef_ret(c);
    gaddr init = cpu_pop32(c), h = cpu_pop32(c);
    pdef_bool(c, ret, tb_PrDlgMain(h, init));
}

static void pdef_PrValidate(cpu68k *c, uint16_t tw)
{
    (void)tw;
    uint32_t ret = pdef_ret(c);
    pdef_bool(c, ret, tb_PrValidate(cpu_pop32(c)));
}

static void pdef_PrJobMerge(cpu68k *c, uint16_t tw)
{
    (void)tw;
    uint32_t ret = pdef_ret(c);
    gaddr dst = cpu_pop32(c), src = cpu_pop32(c);
    tb_PrJobMerge(src, dst);
    cpu_push32(c, ret);
}

static void pdef_PrPicFile(cpu68k *c, uint16_t tw)
{
    (void)tw;
    uint32_t ret = pdef_ret(c);
    gaddr status = cpu_pop32(c), dev = cpu_pop32(c), io = cpu_pop32(c), port = cpu_pop32(c), h = cpu_pop32(c);
    tb_PrPicFile(h, port, io, dev, status);
    cpu_push32(c, ret);
}

typedef struct {
    native_fn fn;
    const char *name;
} pdef_routine;

static const pdef_routine doc_loop[] = {
    { pdef_PrOpenDoc, "PDEF PrOpenDoc" },
    { pdef_PrCloseDoc, "PDEF PrCloseDoc" },
    { pdef_PrOpenPage, "PDEF PrOpenPage" },
    { pdef_PrClosePage, "PDEF PrClosePage" },
};
static const pdef_routine dialogs[] = {
    { pdef_PrintDefault, "PDEF PrintDefault" }, { pdef_PrStlDialog, "PDEF PrStlDialog" },
    { pdef_PrJobDialog, "PDEF PrJobDialog" },   { pdef_PrStlInit, "PDEF PrStlInit" },
    { pdef_PrJobInit, "PDEF PrJobInit" },       { pdef_PrDlgMain, "PDEF PrDlgMain" },
    { pdef_PrValidate, "PDEF PrValidate" },     { pdef_PrJobMerge, "PDEF PrJobMerge" },
};
static const pdef_routine pic_file[] = { { pdef_PrPicFile, "PDEF PrPicFile" } };

/* A 'PDEF': its jump table (a BRA.W for each routine, four bytes apart, as
 * the glue counts them), each to a JMP to our routine. */
static uint8_t *pdef_code(const pdef_routine *r, int n, uint32_t *len)
{
    *len = (uint32_t)(4 * n + 6 * n);
    uint8_t *p = bb_malloc(*len, BB_BYTES);
    if (!p)
        return NULL;
    for (int k = 0; k < n; k++) {
        uint32_t at = (uint32_t)(4 * k), body = (uint32_t)(4 * n + 6 * k), disp = body - (at + 2);
        gaddr stub = native_stub_for(r[k].fn, r[k].name, 0);
        uint8_t e[4] = { 0x60, 0x00, (uint8_t)(disp >> 8), (uint8_t)disp };
        uint8_t j[6] = { 0x4E, 0xF9, (uint8_t)(stub >> 24), (uint8_t)(stub >> 16), (uint8_t)(stub >> 8), (uint8_t)stub };
        memcpy(p + at, e, 4);
        memcpy(p + body, j, 6);
    }
    return p;
}

/* Whether path is where the chosen printer's driver file would be, the
 * System Folder or its Extensions, and it isn't there. */
static bool driver_place(const char *path)
{
    const char *slash = strrchr(path, '/');
    char name[64];
    chooser_driver_name(name, sizeof name);
    if (!slash || strcmp(slash + 1, name) || fm_host_exists(path))
        return false;
    char dir[PATH_MAX], full[PATH_MAX], sys[PATH_MAX], ext[PATH_MAX], want[PATH_MAX];
    snprintf(dir, sizeof dir, "%.*s", (int)(slash - path), path);
    snprintf(want, sizeof want, "%s/Extensions", fm_system_folder_host());
    if (!realpath(dir, full) || !realpath(fm_system_folder_host(), sys))
        return false;
    return !strcmp(full, sys) || (realpath(want, ext) && !strcmp(full, ext));
}

/* The chosen printer's driver file, looked for in the System Folder by old
 * printing glue, in its Extensions instead, where System 7 keeps it and
 * found it for them, when the driver's own code prints (print_own.c);
 * otherwise the glue gets ours (CinC's glue opened StyleWriter 7.2.3 so). */
bool print_driver_elsewhere(const char *path, char *out, size_t size)
{
    if (!print_own() || !driver_place(path))
        return false;
    snprintf(out, size, "%s/Extensions/%s", fm_system_folder_host(), strrchr(path, '/') + 1);
    return fm_host_exists(out);
}

/* Whether path is the chosen printer's driver file in the System Folder
 * (or its Extensions), and there is none there or in Extensions. */
bool print_driver_path(const char *path)
{
    char ext[PATH_MAX];
    return driver_place(path) && !print_driver_elsewhere(path, ext, sizeof ext);
}

/* That file, made: ours, its 'PDEF's. */
bool print_driver_file(const char *path, uint8_t **fork, size_t *len)
{
    if (!print_driver_path(path))
        return false;
    rsrc_spec specs[6];
    uint8_t *code[6] = { 0 };
    bool ok = true;
    for (int id = 0; id < 6; id++) {
        const pdef_routine *r = id < 4 ? doc_loop : id == 4 ? dialogs : pic_file;
        int n = id < 4 ? 4 : id == 4 ? 8 : 1;
        uint32_t n_bytes = 0;
        code[id] = pdef_code(r, n, &n_bytes);
        ok = ok && code[id];
        specs[id] = (rsrc_spec){ .type = fourcc("PDEF"), .id = (int16_t)id, .data = code[id], .len = n_bytes };
    }
    ok = ok && rsrc_build(specs, 6, fork, len);
    for (int id = 0; id < 6; id++)
        bb_free(code[id]);
    LOGF(LOG_TRAPS, "  %s: the printer's driver, ours\n", path);
    return ok;
}
