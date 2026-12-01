/*
 * The native SDK's hand-written Toolbox calls (docs/SDK.md): those whose
 * classic form has no native meaning as it stands (the Init calls,
 * register-based ones, QuickDraw's globals, pointer-wide refCons), the
 * TBHandle readers and the program's resources as native copies.
 */
#include <stdlib.h>
#include <string.h>

#include "lowmem_gen.h"
#include "sdk_internal.h"
#include "structs_gen.h"

/* ---- The managers: BBRun initialised them ---- */

void InitGraf(void *globalPtr) { (void)globalPtr; }
void InitFonts(void) {}
void InitWindows(void) {}
void InitMenus(void) {}
void TEInit(void) {}
void InitDialogs(void *resumeProc) { (void)resumeProc; }

void FlushEvents(SInt16 whichMask, SInt16 stopMask)
{
    sdk_frame f;
    sdk_enter(&f, "FlushEvents");
    tb_FlushEvents(whichMask, stopMask);
    sdk_leave(&f);
}

void Delay(long ticks, unsigned long *finalTicks)
{
    sdk_frame f;
    sdk_enter(&f, "Delay");
    uint32_t final = 0;
    tb_Delay((int32_t)ticks, &final);
    if (finalTicks)
        *finalTicks = final;
    sdk_leave(&f);
}

/* ---- QuickDraw's globals ---- */

GrafPtr GetQDGlobalsThePort(void)
{
    sdk_frame f;
    sdk_enter(&f, "GetQDGlobalsThePort");
    GrafPtr p = (GrafPtr)SDK_N(rd32(sdk_qd_globals()));
    sdk_leave(&f);
    return p;
}

static Pattern *qd_pattern(Pattern *pat, uint32_t off)
{
    sdk_frame f;
    sdk_enter(&f, "GetQDGlobals pattern");
    gaddr base = sdk_qd_globals() - QDGlobals_thePort_off;
    if (pat)
        gget(pat->pat, base + off, 8);
    sdk_leave(&f);
    return pat;
}

Pattern *GetQDGlobalsBlack(Pattern *pat) { return qd_pattern(pat, QDGlobals_black_off); }
Pattern *GetQDGlobalsWhite(Pattern *pat) { return qd_pattern(pat, QDGlobals_white_off); }
Pattern *GetQDGlobalsGray(Pattern *pat) { return qd_pattern(pat, QDGlobals_gray_off); }
Pattern *GetQDGlobalsLightGray(Pattern *pat) { return qd_pattern(pat, QDGlobals_ltGray_off); }
Pattern *GetQDGlobalsDarkGray(Pattern *pat) { return qd_pattern(pat, QDGlobals_dkGray_off); }

Rect *GetQDGlobalsScreenBounds(Rect *r)
{
    sdk_frame f;
    sdk_enter(&f, "GetQDGlobalsScreenBounds");
    gaddr b = sdk_qd_globals() - QDGlobals_thePort_off + QDGlobals_screenBits_off + BitMap_bounds_off;
    if (r) {
        r->top = (SInt16)rd16(b);
        r->left = (SInt16)rd16(b + 2);
        r->bottom = (SInt16)rd16(b + 4);
        r->right = (SInt16)rd16(b + 6);
    }
    sdk_leave(&f);
    return r;
}

GrafPtr GetWindowPort(WindowRef window) { return window; }
WindowRef GetDialogWindow(DialogRef dialog) { return dialog; }
DialogRef GetDialogFromWindow(WindowRef window) { return window; }
void SetPortWindowPort(WindowRef window) { SetPort(window); }

WindowRef BBEventWindow(const EventRecord *event)
{
    return event ? (WindowRef)SDK_N((uint32_t)event->message) : NULL;
}

/* ---- refCons: the record keeps the low half, a host table the whole ---- */

typedef struct {
    gaddr object; /* a window or a control */
    SRefCon value;
} refcon_entry;
static refcon_entry *refcons;
static int nrefcons;

static void refcon_keep(gaddr object, SRefCon value)
{
    int i = 0;
    while (i < nrefcons && refcons[i].object != object)
        i++;
    if (i == nrefcons) {
        refcon_entry *n = realloc(refcons, (size_t)(nrefcons + 1) * sizeof *refcons);
        if (!n)
            return;
        refcons = n;
        nrefcons++;
    }
    refcons[i] = (refcon_entry){ object, value };
}

/* The table's value while the record still holds its low half (an object
 * disposed of and another made at its address has its own). */
static SRefCon refcon_find(gaddr object, uint32_t low)
{
    for (int i = 0; i < nrefcons; i++)
        if (refcons[i].object == object && (uint32_t)(uintptr_t)refcons[i].value == low)
            return refcons[i].value;
    return (SRefCon)(uintptr_t)low;
}

void SetWRefCon(WindowRef window, SRefCon value)
{
    sdk_frame f;
    sdk_enter(&f, "SetWRefCon");
    gaddr w = SDK_G(window);
    tb_SetWRefCon(w, (int32_t)(uintptr_t)value);
    refcon_keep(w, value);
    sdk_leave(&f);
}

SRefCon GetWRefCon(WindowRef window)
{
    sdk_frame f;
    sdk_enter(&f, "GetWRefCon");
    gaddr w = SDK_G(window);
    SRefCon v = refcon_find(w, (uint32_t)tb_GetWRefCon(w));
    sdk_leave(&f);
    return v;
}

/* A control's contrlRfCon, pointer-wide the same way (a CDEF of the
 * program's own keeps its state there). */
void SetControlReference(ControlRef control, SRefCon value)
{
    sdk_frame f;
    sdk_enter(&f, "SetControlReference");
    gaddr c = SDK_G(control);
    tb_SetControlReference(c, (int32_t)(uintptr_t)value);
    refcon_keep(c, value);
    sdk_leave(&f);
}

SRefCon GetControlReference(ControlRef control)
{
    sdk_frame f;
    sdk_enter(&f, "GetControlReference");
    gaddr c = SDK_G(control);
    SRefCon v = refcon_find(c, (uint32_t)tb_GetControlReference(c));
    sdk_leave(&f);
    return v;
}

void SetCRefCon(ControlRef control, SRefCon value) { SetControlReference(control, value); }
SRefCon GetCRefCon(ControlRef control) { return GetControlReference(control); }

/* ---- Strings ---- */

void CopyCStringToPascal(const char *src, Str255 dst)
{
    size_t n = src ? strlen(src) : 0;
    if (n > 255)
        n = 255;
    memmove(dst + 1, src, n);
    dst[0] = (unsigned char)n;
}

void CopyPascalStringToC(ConstStr255Param src, char *dst)
{
    size_t n = src ? src[0] : 0;
    memmove(dst, src + 1, n);
    dst[n] = 0;
}

/* ---- Handles the Toolbox made ---- */

Size TBGetHandleSize(TBHandle h)
{
    sdk_frame f;
    sdk_enter(&f, "TBGetHandleSize");
    gaddr g = SDK_G(h);
    Size n = g && rd32(g) ? tb_GetHandleSize(g) : 0;
    sdk_leave(&f);
    return n < 0 ? 0 : n;
}

Size TBHandleCopy(TBHandle h, void *dst, Size max)
{
    Size n = TBGetHandleSize(h);
    if (n > max)
        n = max;
    if (n > 0 && dst)
        gget(dst, rd32(SDK_G(h)), (uint32_t)n);
    return n;
}

Handle TBHandleToHandle(TBHandle h)
{
    Size n = TBGetHandleSize(h);
    if (!h || !rd32(SDK_G(h)))
        return NULL;
    Handle c = NewHandle(n);
    if (c && n)
        gget(*c, rd32(SDK_G(h)), (uint32_t)n);
    return c;
}

TBHandle TBNewHandle(const void *data, Size len)
{
    if (len < 0 || len > 0x7FFFFFF0)
        return NULL;
    sdk_frame f;
    sdk_enter(&f, "TBNewHandle");
    gaddr g = tb_NewHandle((int32_t)len, false, true);
    if (g && data && len)
        gput(rd32(g), data, (uint32_t)len);
    sdk_leave(&f);
    return (TBHandle)SDK_N(g);
}

void TBDisposeHandle(TBHandle h)
{
    sdk_frame f;
    sdk_enter(&f, "TBDisposeHandle");
    if (h)
        tb_DisposeHandle(SDK_G(h));
    sdk_leave(&f);
}

/* ---- Resources: native copies ---- */

static Handle resource_copy(gaddr res)
{
    if (!res || !rd32(res))
        return NULL;
    int32_t n = tb_GetHandleSize(res);
    Handle c = NewHandle(n > 0 ? n : 0);
    if (c && n > 0)
        gget(*c, rd32(res), (uint32_t)n);
    return c;
}

Handle GetResource(ResType type, SInt16 id)
{
    sdk_frame f;
    sdk_enter(&f, "GetResource");
    Handle c = resource_copy(tb_GetResource((int32_t)type, id));
    sdk_leave(&f);
    return c;
}

Handle Get1Resource(ResType type, SInt16 id)
{
    sdk_frame f;
    sdk_enter(&f, "Get1Resource");
    Handle c = resource_copy(tb_Get1Resource((int32_t)type, id));
    sdk_leave(&f);
    return c;
}

void ReleaseResource(Handle h) { DisposeHandle(h); }

OSErr ResError(void) { return (OSErr)rd16(LM_ResErr); }

/* ---- Mac OS 8.5's names for the Menu Manager's item calls ---- */

void EnableMenuItem(MenuRef menu, SInt16 item) { EnableItem(menu, item); }
void DisableMenuItem(MenuRef menu, SInt16 item) { DisableItem(menu, item); }
void CheckMenuItem(MenuRef menu, SInt16 item, Boolean checked) { CheckItem(menu, item, checked); }
