/*
 * Definition procedures as native callbacks (docs/SDK.md): a program's own
 * WDEF, CDEF, MDEF and LDEF.  Register...Definition(resID, spec) puts a
 * definition resource of that ID in the program's resource file whose code
 * is a jump to the procedure's 68k stub (a slot, as every native callback
 * has), so the Window, Control, Menu and List Managers find it as they
 * find any definition (NewWindow's procID, a CNTL's, a MENU's MDEF, LNew's
 * proc) and call it as 68k code.  The natives here take the Pascal
 * arguments off the stack and give the program host copies of the records
 * a message points at.  Also LGetCell, whose data comes back by pointer.
 */
#include <stdlib.h>
#include <string.h>

#include "lowmem_gen.h"
#include "ppc_bridge.h"
#include "sdk_internal.h"

static int kind_wdef = -1, kind_cdef = -1, kind_mdef = -1, kind_ldef = -1;

static Rect rect_from(gaddr g)
{
    Rect r = { (short)rd16(g), (short)rd16(g + 2), (short)rd16(g + 4), (short)rd16(g + 6) };
    return r;
}

static void rect_to(gaddr g, const Rect *r)
{
    wr16(g, (uint16_t)r->top);
    wr16(g + 2, (uint16_t)r->left);
    wr16(g + 4, (uint16_t)r->bottom);
    wr16(g + 6, (uint16_t)r->right);
}

static Point point_from(uint32_t packed)
{
    Point p = { (short)(packed >> 16), (short)(packed & 0xFFFF) };
    return p;
}

/* ---------------------------------------------------------------------- */
/* Window definitions: FUNCTION (varCode, theWindow, message, param): LONGINT */

static void wdef_native(cpu68k *c, uint16_t trapword)
{
    (void)trapword;
    WindowDefProcPtr proc = (WindowDefProcPtr)sdk_callback_proc(kind_wdef, (int)(c->d[0] & 0xFFFF));
    uint32_t ret = cpu_pop32(c);
    gaddr param = cpu_pop32(c);
    SInt16 message = (SInt16)cpu_pop16(c);
    gaddr window = cpu_pop32(c);
    SInt16 var = (SInt16)cpu_pop16(c);
    long p = (long)(int32_t)param, r = 0;
    Rect grow;
    UInt32 features = 0;
    GetWindowRegionRec region;
    GetGrowImageRegionRec image;
    switch (message) {
    case wGrow:
        grow = rect_from(param);
        p = (long)&grow;
        break;
    case kWindowMsgGetFeatures:
        features = rd32(param);
        p = (long)&features;
        break;
    case kWindowMsgGetRegion:
        region.winRgn = (RgnHandle)SDK_N(rd32(param));
        region.regionCode = rd16(param + 4);
        p = (long)&region;
        break;
    case kWindowMsgGetGrowImageRegion:
        image.growRect = rect_from(param);
        image.growImageRegion = (RgnHandle)SDK_N(rd32(param + 8));
        p = (long)&image;
        break;
    default: break;
    }
    if (proc) {
        sdk_owner saved = sdk_callback_enter();
        r = proc(var, (WindowRef)SDK_N(window), message, p);
        sdk_callback_leave(saved);
    }
    if (message == kWindowMsgGetFeatures && proc)
        wr32(param, features);
    wr32(c->a[7], (uint32_t)r);
    cpu_push32(c, ret);
}

/* ---------------------------------------------------------------------- */
/* Control definitions: FUNCTION (varCode, theControl, message, param): LONGINT */

static void cdef_native(cpu68k *c, uint16_t trapword)
{
    (void)trapword;
    ControlDefProcPtr proc = (ControlDefProcPtr)sdk_callback_proc(kind_cdef, (int)(c->d[0] & 0xFFFF));
    uint32_t ret = cpu_pop32(c);
    gaddr param = cpu_pop32(c);
    SInt16 message = (SInt16)cpu_pop16(c);
    gaddr control = cpu_pop32(c);
    SInt16 var = (SInt16)cpu_pop16(c);
    long p = (long)(int32_t)param, r = 0;
    union {
        IndicatorDragConstraint drag;
        ControlCalcSizeRec size;
        ControlTrackingRec track;
        ControlKeyDownRec key;
        ControlDataAccessRec data;
        ControlBackgroundRec back;
        ControlApplyTextColorRec text;
        ControlGetRegionRec region;
    } u;
    void *buf = NULL;
    bool by_pointer = param != 0;
    switch (message) {
    case thumbCntl: /* the mouse's Point first, the limits back */
        u.drag.limitRect = rect_from(param);
        u.drag.slopRect = rect_from(param + 8);
        u.drag.axis = rd16(param + 16);
        break;
    case kControlMsgCalcBestRect:
        u.size.height = (SInt16)rd16(param);
        u.size.width = (SInt16)rd16(param + 2);
        u.size.baseLine = (SInt16)rd16(param + 4);
        break;
    case kControlMsgHandleTracking:
        u.track.startPt = point_from(rd32(param));
        u.track.modifiers = rd16(param + 4);
        u.track.action = (ControlActionUPP)SDK_N(rd32(param + 6));
        break;
    case kControlMsgKeyDown:
        u.key.modifiers = rd16(param);
        u.key.keyCode = (SInt16)rd16(param + 2);
        u.key.charCode = (SInt16)rd16(param + 4);
        break;
    case kControlMsgSetData:
    case kControlMsgGetData: { /* the data through a host buffer */
        u.data.tag = rd32(param);
        u.data.part = rd32(param + 4);
        u.data.size = (Size)(int32_t)rd32(param + 8);
        gaddr d = rd32(param + 12);
        u.data.dataPtr = NULL;
        if (d && u.data.size > 0 && u.data.size < 0x1000000) {
            buf = calloc(1, (size_t)u.data.size);
            if (buf && message == kControlMsgSetData)
                gget(buf, d, (uint32_t)u.data.size);
            u.data.dataPtr = buf;
        }
        break;
    }
    case kControlMsgSetUpBackground:
        u.back.depth = (SInt16)rd16(param);
        u.back.colorDevice = rd8(param + 2);
        break;
    case kControlMsgApplyTextColor:
        u.text.depth = (SInt16)rd16(param);
        u.text.colorDevice = rd8(param + 2);
        u.text.active = rd8(param + 3);
        break;
    case kControlMsgGetRegion:
        u.region.region = (RgnHandle)SDK_N(rd32(param));
        u.region.part = (SInt16)rd16(param + 4);
        break;
    default: by_pointer = false; break;
    }
    if (by_pointer)
        p = (long)&u;
    if (proc) {
        sdk_owner saved = sdk_callback_enter();
        r = proc(var, (ControlRef)SDK_N(control), message, p);
        sdk_callback_leave(saved);
    }
    if (by_pointer) {
        switch (message) {
        case thumbCntl:
            rect_to(param, &u.drag.limitRect);
            rect_to(param + 8, &u.drag.slopRect);
            wr16(param + 16, u.drag.axis);
            break;
        case kControlMsgCalcBestRect:
            wr16(param, (uint16_t)u.size.height);
            wr16(param + 2, (uint16_t)u.size.width);
            wr16(param + 4, (uint16_t)u.size.baseLine);
            break;
        case kControlMsgGetData: {
            gaddr d = rd32(param + 12);
            Size room = (Size)(int32_t)rd32(param + 8);
            if (d && buf)
                gput(d, buf, (uint32_t)(u.data.size < room ? u.data.size : room));
            wr32(param + 8, (uint32_t)u.data.size);
            break;
        }
        default: break;
        }
    }
    free(buf);
    wr32(c->a[7], (uint32_t)r);
    cpu_push32(c, ret);
}

/* ---------------------------------------------------------------------- */
/* Menu definitions: PROCEDURE (message, theMenu, VAR menuRect, hitPt,
 * VAR whichItem) */

static void mdef_native(cpu68k *c, uint16_t trapword)
{
    (void)trapword;
    MenuDefProcPtr proc = (MenuDefProcPtr)sdk_callback_proc(kind_mdef, (int)(c->d[0] & 0xFFFF));
    uint32_t ret = cpu_pop32(c);
    gaddr item = cpu_pop32(c);
    uint32_t hit = cpu_pop32(c);
    gaddr rect = cpu_pop32(c);
    gaddr menu = cpu_pop32(c);
    SInt16 message = (SInt16)cpu_pop16(c);
    Rect r = rect ? rect_from(rect) : (Rect){ 0, 0, 0, 0 };
    SInt16 which = item ? (SInt16)rd16(item) : 0;
    if (proc) {
        sdk_owner saved = sdk_callback_enter();
        proc(message, (MenuRef)SDK_N(menu), &r, point_from(hit), &which);
        sdk_callback_leave(saved);
    }
    if (rect)
        rect_to(rect, &r);
    if (item)
        wr16(item, (uint16_t)which);
    cpu_push32(c, ret);
}

/* ---------------------------------------------------------------------- */
/* List definitions: PROCEDURE (lMessage, lSelect, lRect, lCell,
 * lDataOffset, lDataLen, lHandle) */

static void ldef_native(cpu68k *c, uint16_t trapword)
{
    (void)trapword;
    ListDefProcPtr proc = (ListDefProcPtr)sdk_callback_proc(kind_ldef, (int)(c->d[0] & 0xFFFF));
    uint32_t ret = cpu_pop32(c);
    gaddr list = cpu_pop32(c);
    SInt16 len = (SInt16)cpu_pop16(c);
    SInt16 off = (SInt16)cpu_pop16(c);
    uint32_t cell = cpu_pop32(c);
    gaddr rect = cpu_pop32(c);
    Boolean sel = (Boolean)(cpu_pop16(c) >> 8);
    SInt16 message = (SInt16)cpu_pop16(c);
    Rect r = rect ? rect_from(rect) : (Rect){ 0, 0, 0, 0 };
    if (proc) {
        sdk_owner saved = sdk_callback_enter();
        proc(message, sel, &r, point_from(cell), off, len, (ListHandle)SDK_N(list));
        sdk_callback_leave(saved);
    }
    cpu_push32(c, ret);
}

/* ---------------------------------------------------------------------- */
/* The procedures, and their resources */

static void kinds(void)
{
    if (kind_wdef >= 0)
        return;
    kind_wdef = sdk_callback_kind_add("native WindowDefUPP", wdef_native);
    kind_cdef = sdk_callback_kind_add("native ControlDefUPP", cdef_native);
    kind_mdef = sdk_callback_kind_add("native MenuDefUPP", mdef_native);
    kind_ldef = sdk_callback_kind_add("native ListDefUPP", ldef_native);
}

#define UPP_CALLS(Name, Proc, kind)                                                                         \
    Name##UPP New##Name##UPP(Proc proc)                                                                     \
    {                                                                                                       \
        kinds();                                                                                            \
        return (Name##UPP)SDK_N(sdk_callback_new(kind, (void (*)(void))proc));                              \
    }                                                                                                       \
    void Dispose##Name##UPP(Name##UPP upp) { sdk_callback_dispose(kind, SDK_G(upp)); }

UPP_CALLS(WindowDef, WindowDefProcPtr, kind_wdef)
UPP_CALLS(ControlDef, ControlDefProcPtr, kind_cdef)
UPP_CALLS(MenuDef, MenuDefProcPtr, kind_mdef)
UPP_CALLS(ListDef, ListDefProcPtr, kind_ldef)

/* A definition's code: JMP to the procedure's stub, in a locked handle
 * (as a definition resource loaded and locked by its manager is). */
static gaddr def_code(gaddr stub)
{
    gaddr h = tb_NewHandle(6, true, true);
    if (!h || !rd32(h))
        return 0;
    wr16(rd32(h), 0x4EF9); /* JMP (xxx).L */
    wr32(rd32(h) + 2, stub);
    tb_HLock(h);
    return h;
}

/* The definition resource type/id in the program's own resource file,
 * replacing one there (stub 0: removed). */
static OSErr register_def(const char *name, uint32_t type, SInt16 id, gaddr stub)
{
    if (stub && sdk_callback_slot_of(stub) < 0)
        return paramErr;
    sdk_frame f;
    sdk_enter(&f, name);
    int16_t cur = tb_CurResFile();
    tb_UseResFile((int16_t)rd16(LM_CurApRefNum));
    gaddr old = tb_Get1Resource((int32_t)type, id);
    if (old)
        tb_RemoveResource(old);
    OSErr err = noErr;
    if (stub) {
        gaddr h = def_code(stub);
        gaddr nm = sdk_alloc(&f, 2);
        wr8(nm, 0);
        if (h) {
            tb_AddResource(h, (int32_t)type, id, nm);
            err = (OSErr)tb_ResError();
        } else {
            err = memFullErr;
        }
    }
    tb_UseResFile(cur);
    sdk_leave(&f);
    return err;
}

OSStatus RegisterWindowDefinition(SInt16 inResID, const WindowDefSpec *inDefSpec)
{
    if (inDefSpec && inDefSpec->defType != kWindowDefProcPtr)
        return paramErr;
    return register_def("RegisterWindowDefinition", 'WDEF', inResID, inDefSpec ? SDK_G(inDefSpec->u.defProc) : 0);
}

OSStatus RegisterControlDefinition(SInt16 inCDEFResID, const ControlDefSpec *inControlDef, void *inConversionProc)
{
    (void)inConversionProc; /* (a Collection's conversion: NewControl's own arguments are what a CDEF gets) */
    if (inControlDef && inControlDef->defType != kControlDefProcPtr)
        return paramErr;
    return register_def("RegisterControlDefinition", 'CDEF', inCDEFResID,
                        inControlDef ? SDK_G(inControlDef->u.defProc) : 0);
}

OSStatus RegisterMenuDefinition(SInt16 inResID, const MenuDefSpec *inDefSpec)
{
    if (inDefSpec && inDefSpec->defType != kMenuDefProcPtr)
        return paramErr;
    return register_def("RegisterMenuDefinition", 'MDEF', inResID, inDefSpec ? SDK_G(inDefSpec->u.defProc) : 0);
}

OSStatus RegisterListDefinition(SInt16 inResID, const ListDefSpec *inDefSpec)
{
    if (inDefSpec && inDefSpec->defType != kListDefUserProcType)
        return paramErr;
    return register_def("RegisterListDefinition", 'LDEF', inResID, inDefSpec ? SDK_G(inDefSpec->u.userProc) : 0);
}

/* A menu's definition replaced: MenuInfo's menuProc (at 6) is the code's
 * handle, and the menu measured by it. */
OSStatus SetMenuDefinition(MenuRef menu, const MenuDefSpec *defSpec)
{
    if (!menu || !defSpec || defSpec->defType != kMenuDefProcPtr ||
        sdk_callback_slot_of(SDK_G(defSpec->u.defProc)) < 0)
        return paramErr;
    sdk_frame f;
    sdk_enter(&f, "SetMenuDefinition");
    gaddr h = def_code(SDK_G(defSpec->u.defProc));
    if (h) {
        wr32(rd32(SDK_G(menu)) + 6, h);
        tb_CalcMenuSize(SDK_G(menu));
    }
    sdk_leave(&f);
    return h ? noErr : memFullErr;
}

/* A list with a definition of its own: registered for the call under an
 * ID kept for it, then LNew. */
enum { CUSTOM_LDEF_ID = -16455 };

OSStatus CreateCustomList(const Rect *rView, const Rect *dataBounds, Point cellSize, const ListDefSpec *theSpec,
                          WindowRef theWindow, Boolean drawIt, Boolean hasGrow, Boolean scrollHoriz,
                          Boolean scrollVert, ListHandle *outList)
{
    if (!rView || !dataBounds || !theSpec || !outList)
        return paramErr;
    SInt16 id = 0;
    if (theSpec->defType == kListDefUserProcType) {
        id = CUSTOM_LDEF_ID;
        OSStatus err = RegisterListDefinition(id, theSpec);
        if (err)
            return err;
    } else if (theSpec->defType != kListDefStandardTextType) {
        return paramErr;
    }
    *outList = LNew(rView, dataBounds, cellSize, id, theWindow, drawIt, hasGrow, scrollHoriz, scrollVert);
    if (id)
        RegisterListDefinition(id, NULL); /* the list keeps its handle */
    return *outList ? noErr : memFullErr;
}

/* ---------------------------------------------------------------------- */
/* Carbon's custom windows and controls: the Toolbox's CreateCustomWindow
 * and CreateCustomControl take a UPP that is a routine descriptor, so the
 * native procedure's stub gets one (a 68k routine of the definition
 * procedures' own signature, which both share) for the call; the manager
 * copies it into the definition it keeps. */

enum { uppDefProcInfo = 0x00003BB0 };

static gaddr def_descriptor(gaddr stub)
{
    return sdk_callback_slot_of(stub) < 0 ? 0 : tb_NewRoutineDescriptor(stub, uppDefProcInfo, 0 /* kM68kISA */);
}

OSStatus CreateNewWindow(WindowClass windowClass, WindowAttributes attributes, const Rect *contentBounds,
                         WindowRef *outWindow)
{
    if (!contentBounds || !outWindow)
        return paramErr;
    sdk_frame f;
    sdk_enter(&f, "CreateNewWindow");
    gaddr r = sdk_alloc(&f, 8), out = sdk_alloc(&f, 4);
    rect_to(r, contentBounds);
    wr32(out, 0);
    OSStatus err = tb_CreateNewWindow(windowClass, attributes, r, out);
    *outWindow = err ? NULL : (WindowRef)SDK_N(rd32(out));
    sdk_leave(&f);
    return err;
}

OSStatus CreateCustomWindow(const WindowDefSpec *def, WindowClass windowClass, WindowAttributes attributes,
                            const Rect *contentBounds, WindowRef *outWindow)
{
    if (!def || !contentBounds || !outWindow)
        return paramErr;
    if (def->defType != kWindowDefProcPtr)
        return paramErr;
    void (*fn)(ppc_cpu *) = cfm_export_fn("CreateCustomWindow");
    gaddr desc = def_descriptor(SDK_G(def->u.defProc));
    if (!fn || !desc)
        return paramErr;
    sdk_frame f;
    sdk_enter(&f, "CreateCustomWindow");
    gaddr spec = sdk_alloc(&f, 8), r = sdk_alloc(&f, 8), out = sdk_alloc(&f, 4);
    wr32(spec, kWindowDefProcPtr);
    wr32(spec + 4, desc);
    rect_to(r, contentBounds);
    wr32(out, 0);
    ppc_cpu *regs = calloc(1, sizeof *regs);
    OSStatus err = memFullErr;
    if (regs) {
        regs->gpr[3] = spec;
        regs->gpr[4] = windowClass;
        regs->gpr[5] = attributes;
        regs->gpr[6] = r;
        regs->gpr[7] = out;
        fn(regs);
        err = (OSStatus)regs->gpr[3];
        free(regs);
    }
    *outWindow = err ? NULL : (WindowRef)SDK_N(rd32(out));
    tb_DisposeRoutineDescriptor(desc);
    sdk_leave(&f);
    return err;
}

OSStatus CreateCustomControl(WindowRef owningWindow, const Rect *contBounds, const ControlDefSpec *def,
                             Collection initData, ControlRef *outControl)
{
    if (outControl)
        *outControl = NULL;
    if (!owningWindow || !contBounds || !def || !outControl || def->defType != kControlDefProcPtr)
        return paramErr;
    gaddr desc = def_descriptor(SDK_G(def->u.defProc));
    if (!desc)
        return paramErr;
    sdk_frame f;
    sdk_enter(&f, "CreateCustomControl");
    gaddr spec = sdk_alloc(&f, 8), r = sdk_alloc(&f, 8), out = sdk_alloc(&f, 4);
    wr32(spec, kControlDefProcPtr);
    wr32(spec + 4, desc);
    rect_to(r, contBounds);
    wr32(out, 0);
    OSStatus err = tb_CreateCustomControl(SDK_G(owningWindow), r, spec, SDK_G(initData), out);
    *outControl = err ? NULL : (ControlRef)SDK_N(rd32(out));
    tb_DisposeRoutineDescriptor(desc);
    sdk_leave(&f);
    return err;
}

/* ---------------------------------------------------------------------- */
/* LGetCell: up to *dataLen bytes of the cell's data into dataPtr, *dataLen
 * becoming how many. */

void LGetCell(void *dataPtr, SInt16 *dataLen, Cell theCell, ListHandle lHandle)
{
    if (!dataLen)
        return;
    sdk_frame f;
    sdk_enter(&f, "LGetCell");
    int16_t max = *dataLen > 0 ? *dataLen : 0;
    gaddr gd = sdk_alloc(&f, (size_t)(max ? max : 1)), gl = sdk_alloc(&f, 2);
    wr16(gl, (uint16_t)max);
    tb_LGetCell(gd, gl, (uint32_t)(uint16_t)theCell.v << 16 | (uint16_t)theCell.h, SDK_G(lHandle));
    int16_t got = (int16_t)rd16(gl);
    if (got > max)
        got = max;
    if (got > 0 && dataPtr)
        gget(dataPtr, gd, (uint32_t)got);
    *dataLen = got;
    sdk_leave(&f);
}
