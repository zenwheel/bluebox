/*
 * The Printing Manager for native programs (docs/SDK.md): the calls that
 * keep a print record, PrGeneral's blocks, and the Carbon Printing
 * Manager's session calls.
 *
 * A THPrint is the program's handle, in host memory and host order.  Each
 * call is given a guest copy (sdk_TPrint_handle_in), copied back after it;
 * the document's own copy is kept from PrOpenDoc to PrCloseDoc, as the
 * driver keeps the record, and calls with that record in between are
 * given it, brought up to date with the program's first.
 *
 * The Carbon calls are carbon_print.c's, each a function on a PowerPC
 * register frame (cfm_export_fn), called as sdk_ot.c calls Open
 * Transport's; their objects are the Toolbox's, behind references, and
 * their rectangles and resolutions doubles (big-endian in the guest).
 */
#include <stdlib.h>
#include <string.h>

#include "ppc.h"
#include "ppc_bridge.h"
#include "sdk_internal.h"

enum { GUEST_TPRINT = 120 };

/* The open document's record: the program's handle and its guest copy. */
static Handle job_native;
static gaddr job_guest;
/* A print dialog's record (PrJobInit's or PrStlInit's, until PrDlgMain is
 * done with it): the dialog keeps the guest copy, so the program's calls
 * with that handle meanwhile are given it. */
static Handle dlg_native;
static gaddr dlg_guest;
static bool in_dlg_main;

/* A native THPrint big enough for the host's record (a program may have
 * made it with the classic size). */
static bool room(Handle h)
{
    if (!h)
        return false;
    if (GetHandleSize(h) < (Size)sizeof(TPrint)) {
        Size was = GetHandleSize(h);
        SetHandleSize(h, sizeof(TPrint));
        if (MemError())
            return false;
        memset(*h + was, 0, sizeof(TPrint) - (size_t)was);
    }
    return true;
}

gaddr sdk_TPrint_handle_in(Handle h)
{
    if (!room(h))
        return 0;
    if (h == dlg_native && dlg_guest && in_dlg_main)
        return dlg_guest; /* the dialog's, as PrDlgMain has it */
    gaddr g = h == job_native && job_guest ? job_guest
              : h == dlg_native && dlg_guest ? dlg_guest
                                             : tb_NewHandle(GUEST_TPRINT, false, true);
    if (!g)
        return 0;
    sdk_put_TPrint(rd32(g), (const TPrint *)*h);
    return g;
}

void sdk_TPrint_handle_out(Handle h, gaddr g)
{
    if (!g)
        return;
    if (h && *h)
        sdk_get_TPrint(rd32(g), (TPrint *)*h);
    if (g != job_guest && g != dlg_guest)
        tb_DisposeHandle(g);
}

TPPrPort PrOpenDoc(THPrint hPrint, TPPrPort pPrPort, Ptr pIOBuf)
{
    (void)pIOBuf; /* the driver's own buffer */
    sdk_frame f;
    sdk_enter(&f, "PrOpenDoc");
    if (job_guest) /* a document left open: its record goes */
        tb_DisposeHandle(job_guest);
    job_native = NULL;
    job_guest = 0;
    gaddr g = sdk_TPrint_handle_in((Handle)hPrint);
    gaddr port = tb_PrOpenDoc(g, SDK_G(pPrPort), 0);
    if (g && hPrint)
        sdk_get_TPrint(rd32(g), *hPrint);
    if (port) {
        job_native = (Handle)hPrint;
        job_guest = g;
    } else if (g) {
        tb_DisposeHandle(g);
    }
    sdk_leave(&f);
    return (TPPrPort)SDK_N(port);
}

void PrCloseDoc(TPPrPort pPrPort)
{
    sdk_frame f;
    sdk_enter(&f, "PrCloseDoc");
    tb_PrCloseDoc(SDK_G(pPrPort));
    if (job_guest) {
        if (job_native && *job_native)
            sdk_get_TPrint(rd32(job_guest), (TPrint *)*job_native);
        tb_DisposeHandle(job_guest);
    }
    job_native = NULL;
    job_guest = 0;
    sdk_leave(&f);
}

void PrClosePage(TPPrPort pPrPort)
{
    sdk_frame f;
    sdk_enter(&f, "PrClosePage");
    tb_PrClosePage(SDK_G(pPrPort));
    sdk_leave(&f);
    /* the job's idle procedure, as the driver calls it while spooling;
     * the open document's record is the program's */
    if (job_native && *job_native && pPrPort) {
        PrIdleUPP idle = ((TPrint *)*job_native)->prJob.pIdleProc;
        if (idle)
            InvokePrIdleUPP(idle);
    }
}

/* A Pascal procedure with no arguments: the program's own, through its
 * stub.  Anything else in pIdleProc (a host pointer the record kept) is
 * not called. */
void InvokePrIdleUPP(PrIdleUPP userUPP)
{
    if (!userUPP || (uintptr_t)userUPP > UINT32_MAX || sdk_callback_slot_of(SDK_G(userUPP)) < 0)
        return;
    sdk_frame f;
    sdk_enter(&f, "InvokePrIdleUPP");
    guest_call(SDK_G(userUPP));
    sdk_leave(&f);
}

/* ---------------------------------------------------------------------- */
/* The classic dialogs' hooks */

/* TPrDlg: a DialogRecord, then the filter at 170, the item procedure at
 * 174, the record at 178, fDoIt at 182 and fDone at 183 (print.c). */
enum { PrDlg_pFltrProc = 170, PrDlg_pItemProc = 174, PrDlg_hPrintUsr = 178, PrDlg_fDoIt = 182, PrDlg_fDone = 183 };

/* The dialog's record kept for h: a guest copy made (or brought up to
 * date) unless PrDlgMain is running the dialog already. */
static gaddr dlg_record(THPrint h)
{
    if (in_dlg_main && (Handle)h == dlg_native)
        return dlg_guest;
    if ((Handle)h != dlg_native && dlg_guest && !in_dlg_main) {
        tb_DisposeHandle(dlg_guest); /* a dialog made and never run */
        dlg_guest = 0;
    }
    if (!room((Handle)h))
        return 0;
    dlg_native = (Handle)h;
    if (!dlg_guest)
        dlg_guest = tb_NewHandle(GUEST_TPRINT, false, true);
    if (dlg_guest)
        sdk_put_TPrint(rd32(dlg_guest), (const TPrint *)*h);
    return dlg_guest;
}

static TPPrDlg dlg_init(const char *name, gaddr (*init)(gaddr), THPrint hPrint)
{
    sdk_frame f;
    sdk_enter(&f, name);
    gaddr g = dlg_record(hPrint);
    gaddr d = g ? init(g) : 0;
    if (g && hPrint && *hPrint)
        sdk_get_TPrint(rd32(g), *hPrint);
    sdk_leave(&f);
    return (TPPrDlg)SDK_N(d);
}

TPPrDlg PrJobInit(THPrint hPrint) { return dlg_init("PrJobInit", tb_PrJobInit, hPrint); }
TPPrDlg PrStlInit(THPrint hPrint) { return dlg_init("PrStlInit", tb_PrStlInit, hPrint); }

/* The program's init procedure: Pascal FUNCTION (hPrint): TPPrDlg, given
 * the program's THPrint for the dialog's record. */
static int kind_dlg_init = -1;

static void dlg_init_native(cpu68k *c, uint16_t trapword)
{
    (void)trapword;
    PDlgInitProcPtr proc = (PDlgInitProcPtr)sdk_callback_proc(kind_dlg_init, (int)(c->d[0] & 0xFFFF));
    uint32_t ret = cpu_pop32(c);
    gaddr h = cpu_pop32(c);
    TPPrDlg d = NULL;
    if (proc) {
        sdk_owner saved = sdk_callback_enter();
        d = proc(h == dlg_guest ? (THPrint)dlg_native : NULL);
        sdk_callback_leave(saved);
    }
    wr32(c->a[7], SDK_G(d));
    cpu_push32(c, ret);
}

PDlgInitUPP NewPDlgInitUPP(PDlgInitProcPtr proc)
{
    if (kind_dlg_init < 0)
        kind_dlg_init = sdk_callback_kind_add("native PDlgInitUPP", dlg_init_native);
    return (PDlgInitUPP)SDK_N(sdk_callback_new(kind_dlg_init, (void (*)(void))proc));
}

void DisposePDlgInitUPP(PDlgInitUPP upp) { sdk_callback_dispose(kind_dlg_init, SDK_G(upp)); }

/* The program's own procedure is called directly; another (68k code) is
 * given the dialog's record as PrDlgMain would give it. */
TPPrDlg InvokePDlgInitUPP(THPrint hPrint, PDlgInitUPP userUPP)
{
    if (!userUPP)
        return NULL;
    int slot = kind_dlg_init >= 0 ? sdk_callback_slot_of(SDK_G(userUPP)) : -1;
    PDlgInitProcPtr proc = slot >= 0 ? (PDlgInitProcPtr)sdk_callback_proc(kind_dlg_init, slot) : NULL;
    if (proc)
        return proc(hPrint);
    if ((uintptr_t)userUPP > UINT32_MAX) /* not a guest address */
        return NULL;
    sdk_frame f;
    sdk_enter(&f, "InvokePDlgInitUPP");
    gaddr g = dlg_record(hPrint);
    cpu_push32(g_cpu, 0);
    cpu_push32(g_cpu, g);
    guest_call(SDK_G(userUPP));
    gaddr d = cpu_pop32(g_cpu);
    if (g && hPrint && *hPrint)
        sdk_get_TPrint(rd32(g), *hPrint);
    sdk_leave(&f);
    return (TPPrDlg)SDK_N(d);
}

Boolean PrDlgMain(THPrint hPrint, PDlgInitUPP pDlgInit)
{
    sdk_frame f;
    sdk_enter(&f, "PrDlgMain");
    gaddr g = dlg_record(hPrint);
    Boolean r = false;
    if (g) {
        in_dlg_main = true;
        r = tb_PrDlgMain(g, SDK_G(pDlgInit)) != 0;
        in_dlg_main = false;
        if (hPrint && *hPrint)
            sdk_get_TPrint(rd32(g), *hPrint);
        tb_DisposeHandle(g);
    }
    dlg_native = NULL;
    dlg_guest = 0;
    sdk_leave(&f);
    return r;
}

PItemUPP GetPrDlgItemProc(TPPrDlg dialog) { return dialog ? (PItemUPP)SDK_N(rd32(SDK_G(dialog) + PrDlg_pItemProc)) : NULL; }

void SetPrDlgItemProc(TPPrDlg dialog, PItemUPP itemProc)
{
    if (dialog)
        wr32(SDK_G(dialog) + PrDlg_pItemProc, SDK_G(itemProc));
}

ModalFilterUPP GetPrDlgFilterProc(TPPrDlg dialog)
{
    return dialog ? (ModalFilterUPP)SDK_N(rd32(SDK_G(dialog) + PrDlg_pFltrProc)) : NULL;
}

void SetPrDlgFilterProc(TPPrDlg dialog, ModalFilterUPP filterProc)
{
    if (dialog)
        wr32(SDK_G(dialog) + PrDlg_pFltrProc, SDK_G(filterProc));
}

THPrint GetPrDlgPrintRecord(TPPrDlg dialog)
{
    return dialog && dlg_guest && rd32(SDK_G(dialog) + PrDlg_hPrintUsr) == dlg_guest ? (THPrint)dlg_native : NULL;
}

Boolean GetPrDlgDoIt(TPPrDlg dialog) { return dialog && rd8(SDK_G(dialog) + PrDlg_fDoIt); }
void SetPrDlgDoIt(TPPrDlg dialog, Boolean doIt)
{
    if (dialog)
        wr8(SDK_G(dialog) + PrDlg_fDoIt, doIt ? 1 : 0);
}

Boolean GetPrDlgDone(TPPrDlg dialog) { return dialog && rd8(SDK_G(dialog) + PrDlg_fDone); }
void SetPrDlgDone(TPPrDlg dialog, Boolean done)
{
    if (dialog)
        wr8(SDK_G(dialog) + PrDlg_fDone, done ? 1 : 0);
}

/* The item procedure the program replaced (the Printing Manager's own, a
 * 68k native, or another program procedure): Pascal (dialog, item). */
void InvokePItemUPP(DialogRef theDialog, SInt16 item, PItemUPP userUPP)
{
    if (!userUPP)
        return;
    sdk_frame f;
    sdk_enter(&f, "InvokePItemUPP");
    cpu_push32(g_cpu, SDK_G(theDialog));
    cpu_push16(g_cpu, (uint16_t)item);
    guest_call(SDK_G(userUPP));
    sdk_leave(&f);
}

/* PrGeneral's blocks: iOpCode 0, iError 2, lReserved 4, then the op's. */
void PrGeneral(Ptr pData)
{
    if (!pData)
        return;
    sdk_frame f;
    sdk_enter(&f, "PrGeneral");
    TGnlData *gd = (TGnlData *)pData;
    gaddr g = sdk_alloc(&f, 20 + 27 * 4);
    gmemset(g, 0, 20 + 27 * 4);
    wr16(g, (uint16_t)gd->iOpCode);
    THPrint hp = NULL;
    gaddr gh = 0;
    switch (gd->iOpCode) {
    case setRslOp: {
        TSetRslBlk *b = (TSetRslBlk *)pData;
        hp = b->hPrint;
        gh = sdk_TPrint_handle_in((Handle)hp);
        wr32(g + 8, gh);
        wr16(g + 12, (uint16_t)b->iXRsl);
        wr16(g + 14, (uint16_t)b->iYRsl);
        break;
    }
    case draftBitsOp:
    case noDraftBitsOp:
    case getRotnOp:
        hp = ((TDftBitsBlk *)pData)->hPrint;
        gh = sdk_TPrint_handle_in((Handle)hp);
        wr32(g + 8, gh);
        break;
    }
    tb_PrGeneral(g);
    gd->iError = (SInt16)rd16(g + 2);
    switch (gd->iOpCode) {
    case getRslDataOp: {
        TGetRslBlk *b = (TGetRslBlk *)pData;
        b->iRgType = (SInt16)rd16(g + 8);
        b->xRslRg.iMin = (SInt16)rd16(g + 10);
        b->xRslRg.iMax = (SInt16)rd16(g + 12);
        b->yRslRg.iMin = (SInt16)rd16(g + 14);
        b->yRslRg.iMax = (SInt16)rd16(g + 16);
        b->iRslRecCnt = (SInt16)rd16(g + 18);
        for (int i = 0; i < 27 && i < b->iRslRecCnt; i++) {
            b->rgRslRec[i].iXRsl = (SInt16)rd16(g + 20 + 4 * (uint32_t)i);
            b->rgRslRec[i].iYRsl = (SInt16)rd16(g + 22 + 4 * (uint32_t)i);
        }
        break;
    }
    case getRotnOp: {
        TGetRotnBlk *b = (TGetRotnBlk *)pData;
        b->fLandscape = rd8(g + 12) ? true : false;
        b->bXtra = (SInt8)rd8(g + 13);
        break;
    }
    }
    if (gh)
        sdk_TPrint_handle_out((Handle)hp, gh);
    sdk_leave(&f);
}

/* ---------------------------------------------------------------------- */
/* The Carbon Printing Manager */

typedef void (*pm_impl)(ppc_cpu *);

/* The call with integer arguments (r3 ...) and, if any, one double (f1). */
static OSStatus pm_call(const char *name, const uint32_t *args, int n, const double *fp)
{
    pm_impl fn = (pm_impl)cfm_export_fn(name);
    if (!fn)
        return kPMNotImplemented;
    ppc_cpu *regs = calloc(1, sizeof *regs);
    if (!regs)
        return memFullErr;
    for (int i = 0; i < n; i++)
        regs->gpr[3 + i] = args[i];
    if (fp)
        ppc_set_fpr(regs, 1, *fp);
    fn(regs);
    OSStatus r = (OSStatus)regs->gpr[3];
    free(regs);
    return r;
}

#define PM(name, ...)                                                                                       \
    pm_call(name, (const uint32_t[]){ __VA_ARGS__ }, (int)(sizeof((uint32_t[]){ __VA_ARGS__ }) / 4), NULL)

/* A big-endian double, as the guest keeps one. */
static double rdd(gaddr p)
{
    uint64_t v = (uint64_t)rd32(p) << 32 | rd32(p + 4);
    double d;
    memcpy(&d, &v, 8);
    return d;
}

static void wrd(gaddr p, double d)
{
    uint64_t v;
    memcpy(&v, &d, 8);
    wr32(p, (uint32_t)(v >> 32));
    wr32(p + 4, (uint32_t)v);
}

/* A call with one out parameter of n bytes, read back by get. */
static OSStatus out_call(const char *call, uint32_t a0, uint32_t n, void (*get)(gaddr, void *), void *out,
                         int place)
{
    sdk_frame f;
    sdk_enter(&f, call);
    gaddr g = out ? sdk_alloc(&f, n) : 0;
    if (g)
        gmemset(g, 0, n);
    OSStatus e = place == 0 ? PM(call, g) : PM(call, a0, g);
    if (g)
        get(g, out);
    sdk_leave(&f);
    return e;
}

static void get_ref(gaddr g, void *out) { *(void **)out = SDK_N(rd32(g)); }
static void get_u32(gaddr g, void *out) { *(UInt32 *)out = rd32(g); }
static void get_u16(gaddr g, void *out) { *(UInt16 *)out = rd16(g); }
static void get_double(gaddr g, void *out) { *(double *)out = rdd(g); }

static void get_rect(gaddr g, void *out)
{
    PMRect *r = out;
    r->top = rdd(g), r->left = rdd(g + 8), r->bottom = rdd(g + 16), r->right = rdd(g + 24);
}

static void get_res(gaddr g, void *out)
{
    PMResolution *r = out;
    r->hRes = rdd(g), r->vRes = rdd(g + 8);
}

static OSStatus simple(const char *call, const uint32_t *args, int n)
{
    sdk_frame f;
    sdk_enter(&f, call);
    OSStatus e = pm_call(call, args, n, NULL);
    sdk_leave(&f);
    return e;
}

#define SIMPLE(name, ...) simple(name, (const uint32_t[]){ __VA_ARGS__ }, (int)(sizeof((uint32_t[]){ __VA_ARGS__ }) / 4))

OSStatus PMRetain(PMObject object) { return SIMPLE("PMRetain", SDK_G(object)); }
OSStatus PMRelease(PMObject object) { return SIMPLE("PMRelease", SDK_G(object)); }
OSStatus PMCreateSession(PMPrintSession *session)
{
    return out_call("PMCreateSession", 0, 4, get_ref, session, 0);
}
OSStatus PMCreatePageFormat(PMPageFormat *pageFormat)
{
    return out_call("PMCreatePageFormat", 0, 4, get_ref, pageFormat, 0);
}
OSStatus PMCreatePrintSettings(PMPrintSettings *printSettings)
{
    return out_call("PMCreatePrintSettings", 0, 4, get_ref, printSettings, 0);
}
OSStatus PMSessionDefaultPageFormat(PMPrintSession session, PMPageFormat pageFormat)
{
    return SIMPLE("PMSessionDefaultPageFormat", SDK_G(session), SDK_G(pageFormat));
}
OSStatus PMSessionDefaultPrintSettings(PMPrintSession session, PMPrintSettings printSettings)
{
    return SIMPLE("PMSessionDefaultPrintSettings", SDK_G(session), SDK_G(printSettings));
}

/* (session, object, &Boolean) */
static OSStatus with_bool(const char *call, uint32_t a0, uint32_t a1, uint32_t a2, int nargs, Boolean *out)
{
    sdk_frame f;
    sdk_enter(&f, call);
    gaddr g = out ? sdk_alloc(&f, 4) : 0;
    if (g)
        wr32(g, 0);
    uint32_t args[4] = { a0, a1, a2, 0 };
    args[nargs - 1] = g;
    OSStatus e = pm_call(call, args, nargs, NULL);
    if (g)
        *out = rd8(g) ? true : false;
    sdk_leave(&f);
    return e;
}

OSStatus PMSessionValidatePageFormat(PMPrintSession session, PMPageFormat pageFormat, Boolean *changed)
{
    return with_bool("PMSessionValidatePageFormat", SDK_G(session), SDK_G(pageFormat), 0, 3, changed);
}
OSStatus PMSessionValidatePrintSettings(PMPrintSession session, PMPrintSettings printSettings, Boolean *changed)
{
    return with_bool("PMSessionValidatePrintSettings", SDK_G(session), SDK_G(printSettings), 0, 3, changed);
}
OSStatus PMSessionPageSetupDialog(PMPrintSession session, PMPageFormat pageFormat, Boolean *accepted)
{
    return with_bool("PMSessionPageSetupDialog", SDK_G(session), SDK_G(pageFormat), 0, 3, accepted);
}
OSStatus PMSessionPrintDialog(PMPrintSession session, PMPrintSettings printSettings, PMPageFormat pageFormat,
                              Boolean *accepted)
{
    return with_bool("PMSessionPrintDialog", SDK_G(session), SDK_G(printSettings), SDK_G(pageFormat), 4, accepted);
}
OSStatus PMSessionBeginDocument(PMPrintSession session, PMPrintSettings printSettings, PMPageFormat pageFormat)
{
    return SIMPLE("PMSessionBeginDocument", SDK_G(session), SDK_G(printSettings), SDK_G(pageFormat));
}
OSStatus PMSessionEndDocument(PMPrintSession session) { return SIMPLE("PMSessionEndDocument", SDK_G(session)); }

OSStatus PMSessionBeginPage(PMPrintSession session, PMPageFormat pageFormat, const PMRect *pageFrame)
{
    sdk_frame f;
    sdk_enter(&f, "PMSessionBeginPage");
    gaddr g = pageFrame ? sdk_alloc(&f, 32) : 0;
    if (g) {
        wrd(g, pageFrame->top);
        wrd(g + 8, pageFrame->left);
        wrd(g + 16, pageFrame->bottom);
        wrd(g + 24, pageFrame->right);
    }
    OSStatus e = PM("PMSessionBeginPage", SDK_G(session), SDK_G(pageFormat), g);
    sdk_leave(&f);
    return e;
}

OSStatus PMSessionEndPage(PMPrintSession session) { return SIMPLE("PMSessionEndPage", SDK_G(session)); }

OSStatus PMSessionGetGraphicsContext(PMPrintSession session, const void *graphicsContextType, void **graphicsContext)
{
    if (graphicsContextType) /* QuickDraw's (NULL) is the one there is */
        return kPMNotImplemented;
    sdk_frame f;
    sdk_enter(&f, "PMSessionGetGraphicsContext");
    gaddr g = graphicsContext ? sdk_alloc(&f, 4) : 0;
    if (g)
        wr32(g, 0);
    OSStatus e = PM("PMSessionGetGraphicsContext", SDK_G(session), 0, g);
    if (g)
        *graphicsContext = SDK_N(rd32(g));
    sdk_leave(&f);
    return e;
}

OSStatus PMSessionError(PMPrintSession session) { return SIMPLE("PMSessionError", SDK_G(session)); }
OSStatus PMSessionSetError(PMPrintSession session, OSStatus printError)
{
    return SIMPLE("PMSessionSetError", SDK_G(session), (uint32_t)printError);
}

OSStatus PMGetAdjustedPageRect(PMPageFormat pageFormat, PMRect *pageRect)
{
    return out_call("PMGetAdjustedPageRect", SDK_G(pageFormat), 32, get_rect, pageRect, 1);
}
OSStatus PMGetAdjustedPaperRect(PMPageFormat pageFormat, PMRect *paperRect)
{
    return out_call("PMGetAdjustedPaperRect", SDK_G(pageFormat), 32, get_rect, paperRect, 1);
}
OSStatus PMGetUnadjustedPageRect(PMPageFormat pageFormat, PMRect *pageRect)
{
    return out_call("PMGetUnadjustedPageRect", SDK_G(pageFormat), 32, get_rect, pageRect, 1);
}
OSStatus PMGetUnadjustedPaperRect(PMPageFormat pageFormat, PMRect *paperRect)
{
    return out_call("PMGetUnadjustedPaperRect", SDK_G(pageFormat), 32, get_rect, paperRect, 1);
}
OSStatus PMGetResolution(PMPageFormat pageFormat, PMResolution *res)
{
    return out_call("PMGetResolution", SDK_G(pageFormat), 16, get_res, res, 1);
}

OSStatus PMSetResolution(PMPageFormat pageFormat, const PMResolution *res)
{
    sdk_frame f;
    sdk_enter(&f, "PMSetResolution");
    gaddr g = res ? sdk_alloc(&f, 16) : 0;
    if (g) {
        wrd(g, res->hRes);
        wrd(g + 8, res->vRes);
    }
    OSStatus e = PM("PMSetResolution", SDK_G(pageFormat), g);
    sdk_leave(&f);
    return e;
}

OSStatus PMGetScale(PMPageFormat pageFormat, double *scale)
{
    return out_call("PMGetScale", SDK_G(pageFormat), 8, get_double, scale, 1);
}

OSStatus PMSetScale(PMPageFormat pageFormat, double scale)
{
    sdk_frame f;
    sdk_enter(&f, "PMSetScale");
    OSStatus e = pm_call("PMSetScale", (const uint32_t[]){ SDK_G(pageFormat) }, 1, &scale);
    sdk_leave(&f);
    return e;
}

OSStatus PMGetOrientation(PMPageFormat pageFormat, PMOrientation *orientation)
{
    return out_call("PMGetOrientation", SDK_G(pageFormat), 2, get_u16, orientation, 1);
}
OSStatus PMSetOrientation(PMPageFormat pageFormat, PMOrientation orientation, Boolean lock)
{
    return SIMPLE("PMSetOrientation", SDK_G(pageFormat), orientation, lock);
}
OSStatus PMGetFirstPage(PMPrintSettings printSettings, UInt32 *first)
{
    return out_call("PMGetFirstPage", SDK_G(printSettings), 4, get_u32, first, 1);
}
OSStatus PMSetFirstPage(PMPrintSettings printSettings, UInt32 first, Boolean lock)
{
    return SIMPLE("PMSetFirstPage", SDK_G(printSettings), first, lock);
}
OSStatus PMGetLastPage(PMPrintSettings printSettings, UInt32 *last)
{
    return out_call("PMGetLastPage", SDK_G(printSettings), 4, get_u32, last, 1);
}
OSStatus PMSetLastPage(PMPrintSettings printSettings, UInt32 last, Boolean lock)
{
    return SIMPLE("PMSetLastPage", SDK_G(printSettings), last, lock);
}
OSStatus PMSetPageRange(PMPrintSettings printSettings, UInt32 minPage, UInt32 maxPage)
{
    return SIMPLE("PMSetPageRange", SDK_G(printSettings), minPage, maxPage);
}

OSStatus PMGetPageRange(PMPrintSettings printSettings, UInt32 *minPage, UInt32 *maxPage)
{
    sdk_frame f;
    sdk_enter(&f, "PMGetPageRange");
    gaddr g = sdk_alloc(&f, 8);
    gmemset(g, 0, 8);
    OSStatus e = PM("PMGetPageRange", SDK_G(printSettings), g, g + 4);
    if (minPage)
        *minPage = rd32(g);
    if (maxPage)
        *maxPage = rd32(g + 4);
    sdk_leave(&f);
    return e;
}

OSStatus PMGetCopies(PMPrintSettings printSettings, UInt32 *copies)
{
    return out_call("PMGetCopies", SDK_G(printSettings), 4, get_u32, copies, 1);
}
OSStatus PMSetCopies(PMPrintSettings printSettings, UInt32 copies, Boolean lock)
{
    return SIMPLE("PMSetCopies", SDK_G(printSettings), copies, lock);
}

OSStatus PMSessionMakeOldPrintRecord(PMPrintSession session, PMPrintSettings printSettings, PMPageFormat pageFormat,
                                     THPrint *printRecord)
{
    if (!printRecord)
        return paramErr;
    *printRecord = NULL;
    sdk_frame f;
    sdk_enter(&f, "PMSessionMakeOldPrintRecord");
    gaddr g = sdk_alloc(&f, 4);
    wr32(g, 0);
    OSStatus e = PM("PMSessionMakeOldPrintRecord", SDK_G(session), SDK_G(printSettings), SDK_G(pageFormat), g);
    gaddr gh = rd32(g);
    if (e == noErr && gh) {
        Handle h = NewHandleClear(sizeof(TPrint));
        if (h) {
            sdk_get_TPrint(rd32(gh), (TPrint *)*h);
            *printRecord = (THPrint)h;
        } else {
            e = memFullErr;
        }
    }
    if (gh)
        tb_DisposeHandle(gh);
    sdk_leave(&f);
    return e;
}

OSStatus PMSessionConvertOldPrintRecord(PMPrintSession session, THPrint printRecord, PMPrintSettings *printSettings,
                                        PMPageFormat *pageFormat)
{
    sdk_frame f;
    sdk_enter(&f, "PMSessionConvertOldPrintRecord");
    gaddr gh = printRecord ? sdk_TPrint_handle_in((Handle)printRecord) : 0;
    gaddr g = sdk_alloc(&f, 8);
    gmemset(g, 0, 8);
    OSStatus e = PM("PMSessionConvertOldPrintRecord", SDK_G(session), gh, printSettings ? g : 0,
                    pageFormat ? g + 4 : 0);
    if (printSettings)
        *printSettings = (PMPrintSettings)SDK_N(rd32(g));
    if (pageFormat)
        *pageFormat = (PMPageFormat)SDK_N(rd32(g + 4));
    if (gh)
        sdk_TPrint_handle_out((Handle)printRecord, gh);
    sdk_leave(&f);
    return e;
}
