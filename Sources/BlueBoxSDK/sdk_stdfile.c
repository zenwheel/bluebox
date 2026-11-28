/*
 * The custom Standard File calls for native programs (docs/SDK.md):
 * CustomGetFile and CustomPutFile, whose file filter, dialog hook, modal
 * filter and activate procedure are native callbacks that also get the
 * program's yourDataPtr.  That pointer is pointer-wide here, a 32-bit
 * token (sdk_refcon_in) in the Toolbox, which hands it back to each
 * procedure as it was given.  stdfile.c runs the hooks as 68k code, so
 * each native is the stub a slot jumps to, taking the Pascal arguments
 * off the stack.
 */
#include <string.h>

#include "sdk_internal.h"

static int kind_filter = -1, kind_hook = -1, kind_modal = -1, kind_activate = -1;

/* FUNCTION (pb, yourDataPtr): BOOLEAN */
static void filter_native(cpu68k *c, uint16_t trapword)
{
    (void)trapword;
    FileFilterYDProcPtr proc = (FileFilterYDProcPtr)sdk_callback_proc(kind_filter, (int)(c->d[0] & 0xFFFF));
    uint32_t ret = cpu_pop32(c);
    uint32_t data = cpu_pop32(c);
    uint32_t pb = cpu_pop32(c);
    Boolean r = false;
    if (proc && pb) {
        CInfoPBRec n;
        Str255 name;
        memset(&n, 0, sizeof n);
        name[0] = 0;
        n.hFileInfo.ioNamePtr = name;
        sdk_get_CInfoPBRec(pb, &n);
        sdk_owner saved = sdk_callback_enter();
        r = proc(&n, sdk_refcon_out(data));
        sdk_callback_leave(saved);
    }
    wr16(c->a[7], (uint16_t)((r ? 1u : 0u) << 8));
    cpu_push32(c, ret);
}

/* FUNCTION (item, theDialog, yourDataPtr): INTEGER */
static void hook_native(cpu68k *c, uint16_t trapword)
{
    (void)trapword;
    DlgHookYDProcPtr proc = (DlgHookYDProcPtr)sdk_callback_proc(kind_hook, (int)(c->d[0] & 0xFFFF));
    uint32_t ret = cpu_pop32(c);
    uint32_t data = cpu_pop32(c);
    gaddr dialog = cpu_pop32(c);
    SInt16 item = (SInt16)cpu_pop16(c);
    SInt16 r = item; /* no hook: the item as it is */
    if (proc) {
        sdk_owner saved = sdk_callback_enter();
        r = proc(item, (DialogRef)SDK_N(dialog), sdk_refcon_out(data));
        sdk_callback_leave(saved);
    }
    wr16(c->a[7], (uint16_t)r);
    cpu_push32(c, ret);
}

/* FUNCTION (theDialog, VAR theEvent, VAR itemHit, yourDataPtr): BOOLEAN */
static void modal_native(cpu68k *c, uint16_t trapword)
{
    (void)trapword;
    ModalFilterYDProcPtr proc = (ModalFilterYDProcPtr)sdk_callback_proc(kind_modal, (int)(c->d[0] & 0xFFFF));
    uint32_t ret = cpu_pop32(c);
    uint32_t data = cpu_pop32(c);
    uint32_t a_hit = cpu_pop32(c);
    uint32_t a_event = cpu_pop32(c);
    gaddr dialog = cpu_pop32(c);
    Boolean r = false;
    if (proc) {
        EventRecord ev;
        memset(&ev, 0, sizeof ev);
        if (a_event)
            sdk_get_EventRecord(a_event, &ev);
        SInt16 hit = a_hit ? (SInt16)rd16(a_hit) : 0;
        sdk_owner saved = sdk_callback_enter();
        r = proc((DialogRef)SDK_N(dialog), a_event ? &ev : NULL, a_hit ? &hit : NULL, sdk_refcon_out(data));
        sdk_callback_leave(saved);
        if (a_event)
            sdk_put_EventRecord(a_event, &ev);
        if (a_hit)
            wr16(a_hit, (uint16_t)hit);
    }
    wr16(c->a[7], (uint16_t)((r ? 1u : 0u) << 8));
    cpu_push32(c, ret);
}

/* PROCEDURE (theDialog, itemNo, activating, yourDataPtr) */
static void activate_native(cpu68k *c, uint16_t trapword)
{
    (void)trapword;
    ActivateYDProcPtr proc = (ActivateYDProcPtr)sdk_callback_proc(kind_activate, (int)(c->d[0] & 0xFFFF));
    uint32_t ret = cpu_pop32(c);
    uint32_t data = cpu_pop32(c);
    Boolean activating = (Boolean)(cpu_pop16(c) >> 8);
    SInt16 item = (SInt16)cpu_pop16(c);
    gaddr dialog = cpu_pop32(c);
    if (proc) {
        sdk_owner saved = sdk_callback_enter();
        proc((DialogRef)SDK_N(dialog), item, activating, sdk_refcon_out(data));
        sdk_callback_leave(saved);
    }
    cpu_push32(c, ret);
}

static void kinds(void)
{
    if (kind_filter < 0) {
        kind_filter = sdk_callback_kind_add("native FileFilterYDUPP", filter_native);
        kind_hook = sdk_callback_kind_add("native DlgHookYDUPP", hook_native);
        kind_modal = sdk_callback_kind_add("native ModalFilterYDUPP", modal_native);
        kind_activate = sdk_callback_kind_add("native ActivateYDUPP", activate_native);
    }
}

#define YD_UPP(Name, Proc, kind)                                                                            \
    Name##UPP New##Name##UPP(Proc proc)                                                                     \
    {                                                                                                       \
        kinds();                                                                                            \
        return (Name##UPP)SDK_N(sdk_callback_new(kind, (void (*)(void))proc));                              \
    }                                                                                                       \
    void Dispose##Name##UPP(Name##UPP upp) { sdk_callback_dispose(kind, SDK_G(upp)); }

YD_UPP(FileFilterYD, FileFilterYDProcPtr, kind_filter)
YD_UPP(DlgHookYD, DlgHookYDProcPtr, kind_hook)
YD_UPP(ModalFilterYD, ModalFilterYDProcPtr, kind_modal)
YD_UPP(ActivateYD, ActivateYDProcPtr, kind_activate)

/* A procedure's stub, or 0: a UPP not made by this SDK is refused. */
static gaddr stub_of(const void *upp, int kind, bool *bad)
{
    if (!upp)
        return 0;
    int slot = sdk_callback_slot_of(SDK_G(upp));
    if (slot < 0 || !sdk_callback_proc(kind, slot)) {
        *bad = true;
        return 0;
    }
    return SDK_G(upp);
}

void CustomGetFile(FileFilterYDUPP fileFilter, SInt16 numTypes, const OSType *typeList, StandardFileReply *reply,
                   SInt16 dlgID, Point where, DlgHookYDUPP dlgHook, ModalFilterYDUPP filterProc,
                   ActivationOrderListPtr activeList, ActivateYDUPP activateProc, void *yourDataPtr)
{
    if (!reply)
        return;
    kinds();
    bool bad = false;
    gaddr ff = stub_of(fileFilter, kind_filter, &bad), hook = stub_of(dlgHook, kind_hook, &bad),
          mf = stub_of(filterProc, kind_modal, &bad), act = stub_of(activateProc, kind_activate, &bad);
    if (bad) {
        memset(reply, 0, sizeof *reply);
        return;
    }
    sdk_frame f;
    sdk_enter(&f, "CustomGetFile");
    int n = typeList && numTypes > 0 ? numTypes : 0;
    gaddr gt = typeList ? sdk_alloc(&f, (size_t)(n ? n : 1) * 4u) : 0;
    for (int i = 0; i < n; i++)
        wr32(gt + (uint32_t)i * 4u, (uint32_t)typeList[i]);
    gaddr gl = 0;
    if (activeList) { /* the count, then the item numbers */
        int cnt = activeList[0] > 0 ? activeList[0] : 0;
        gl = sdk_alloc(&f, (size_t)(cnt + 1) * 2u);
        for (int i = 0; i <= cnt; i++)
            wr16(gl + (uint32_t)i * 2u, (uint16_t)activeList[i]);
    }
    gaddr gr = sdk_alloc(&f, sdk_guest_size_StandardFileReply);
    sdk_put_StandardFileReply(gr, reply);
    gaddr gw = sdk_alloc(&f, 4);
    wr16(gw, (uint16_t)where.v);
    wr16(gw + 2, (uint16_t)where.h);
    tb_CustomGetFile(ff, (int16_t)numTypes, gt, gr, dlgID, rd32(gw), hook, mf, gl, act, sdk_refcon_in(yourDataPtr));
    sdk_get_StandardFileReply(gr, reply);
    sdk_leave(&f);
}

void CustomPutFile(ConstStr255Param prompt, ConstStr255Param defaultName, StandardFileReply *reply, SInt16 dlgID,
                   Point where, DlgHookYDUPP dlgHook, ModalFilterYDUPP filterProc,
                   ActivationOrderListPtr activeList, ActivateYDUPP activateProc, void *yourDataPtr)
{
    if (!reply)
        return;
    kinds();
    bool bad = false;
    gaddr hook = stub_of(dlgHook, kind_hook, &bad), mf = stub_of(filterProc, kind_modal, &bad),
          act = stub_of(activateProc, kind_activate, &bad);
    if (bad) {
        memset(reply, 0, sizeof *reply);
        return;
    }
    sdk_frame f;
    sdk_enter(&f, "CustomPutFile");
    gaddr gp = sdk_pstr_in(&f, prompt), gn = sdk_pstr_in(&f, defaultName);
    gaddr gl = 0;
    if (activeList) {
        int cnt = activeList[0] > 0 ? activeList[0] : 0;
        gl = sdk_alloc(&f, (size_t)(cnt + 1) * 2u);
        for (int i = 0; i <= cnt; i++)
            wr16(gl + (uint32_t)i * 2u, (uint16_t)activeList[i]);
    }
    gaddr gr = sdk_alloc(&f, sdk_guest_size_StandardFileReply);
    sdk_put_StandardFileReply(gr, reply);
    gaddr gw = sdk_alloc(&f, 4);
    wr16(gw, (uint16_t)where.v);
    wr16(gw + 2, (uint16_t)where.h);
    tb_CustomPutFile(gp, gn, gr, dlgID, rd32(gw), hook, mf, gl, act, sdk_refcon_in(yourDataPtr));
    sdk_get_StandardFileReply(gr, reply);
    sdk_leave(&f);
}
