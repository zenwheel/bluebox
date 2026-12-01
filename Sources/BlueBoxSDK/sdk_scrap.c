/*
 * The Scrap Manager for native programs (docs/SDK.md): the classic desk
 * scrap's calls (scrap.c) and Carbon's ScrapRef calls (carbon_scrap.c,
 * each a function on a PowerPC register frame, called as sdk_ot.c calls
 * Open Transport's), on the same scrap the host's pasteboard is bridged
 * to.  Data goes in and out by host pointer and native handle, as it is
 * (a scrap's flavours are bytes: 'TEXT' is MacRoman, 'PICT' a picture as
 * a Mac keeps it).
 */
#include <stdlib.h>
#include <string.h>

#include "ppc_bridge.h"
#include "sdk_internal.h"

/* A routine descriptor for 68k code, as the Carbon calls take a UPP
 * (carbon_svc.c). */
gaddr svc_upp_for_68k(gaddr code, uint32_t procinfo);
enum { uppScrapPromiseKeeperProcInfo = 0x00000FF0 };

/* ---------------------------------------------------------------------- */
/* The classic calls */

OSStatus ZeroScrap(void)
{
    sdk_frame f;
    sdk_enter(&f, "ZeroScrap");
    OSStatus r = (OSStatus)tb_ZeroScrap();
    sdk_leave(&f);
    return r;
}

OSStatus LoadScrap(void)
{
    sdk_frame f;
    sdk_enter(&f, "LoadScrap");
    OSStatus r = (OSStatus)tb_LoadScrap();
    sdk_leave(&f);
    return r;
}

OSStatus UnloadScrap(void)
{
    sdk_frame f;
    sdk_enter(&f, "UnloadScrap");
    OSStatus r = (OSStatus)tb_UnloadScrap();
    sdk_leave(&f);
    return r;
}

OSStatus PutScrap(SInt32 length, ScrapFlavorType theType, const void *source)
{
    if (length < 0 || length > 0x7FFF0000 || (length && !source))
        return paramErr;
    sdk_frame f;
    sdk_enter(&f, "PutScrap");
    gaddr g = sdk_buf_in(&f, source ? source : "", (size_t)length);
    OSStatus r = (OSStatus)tb_PutScrap(length, (int32_t)theType, g);
    sdk_leave(&f);
    return r;
}

long GetScrap(Handle destination, ScrapFlavorType theType, SInt32 *offset)
{
    sdk_frame f;
    sdk_enter(&f, "GetScrap");
    gaddr gh = destination ? tb_NewHandle(0, false, false) : 0, go = sdk_alloc(&f, 4);
    wr32(go, 0);
    int32_t n = tb_GetScrap(gh, (int32_t)theType, go);
    if (n >= 0 && destination) {
        SetHandleSize(destination, n);
        if (MemError() == noErr && n)
            gget(*destination, rd32(gh), (uint32_t)n);
        else if (MemError())
            n = MemError();
    }
    if (offset)
        *offset = (SInt32)rd32(go);
    if (gh)
        tb_DisposeHandle(gh);
    sdk_leave(&f);
    return (long)n;
}

/* The scrap's description, brought up to date at each call. */
static ScrapStuff info;
static Str255 info_name;

ScrapStuffPtr InfoScrap(void)
{
    sdk_frame f;
    sdk_enter(&f, "InfoScrap");
    gaddr g = tb_InfoScrap();
    info.scrapSize = (SInt32)rd32(g);
    info.scrapHandle = (TBHandle)SDK_N(rd32(g + 4));
    info.scrapCount = (SInt16)rd16(g + 8);
    info.scrapState = (SInt16)rd16(g + 10);
    gaddr name = rd32(g + 12);
    info.scrapName = NULL;
    if (name) {
        sdk_pstr_out(name, info_name);
        info.scrapName = info_name;
    }
    sdk_leave(&f);
    return &info;
}

/* ---------------------------------------------------------------------- */
/* Carbon's calls */

typedef void (*sc_impl)(ppc_cpu *);

static OSStatus sc_call(const char *name, const uint32_t *args, int n)
{
    sc_impl fn = (sc_impl)cfm_export_fn(name);
    if (!fn)
        return unimpErr;
    ppc_cpu *regs = calloc(1, sizeof *regs);
    if (!regs)
        return memFullErr;
    for (int i = 0; i < n; i++)
        regs->gpr[3 + i] = args[i];
    fn(regs);
    OSStatus r = (OSStatus)regs->gpr[3];
    free(regs);
    return r;
}

#define SC(name, ...) sc_call(name, (const uint32_t[]){ __VA_ARGS__ }, (int)(sizeof((uint32_t[]){ __VA_ARGS__ }) / 4))

OSStatus GetCurrentScrap(ScrapRef *scrap)
{
    if (!scrap)
        return paramErr;
    sdk_frame f;
    sdk_enter(&f, "GetCurrentScrap");
    gaddr g = sdk_alloc(&f, 4);
    OSStatus r = SC("GetCurrentScrap", g);
    *scrap = (ScrapRef)SDK_N(rd32(g));
    sdk_leave(&f);
    return r;
}

OSStatus ClearCurrentScrap(void)
{
    sdk_frame f;
    sdk_enter(&f, "ClearCurrentScrap");
    OSStatus r = sc_call("ClearCurrentScrap", NULL, 0);
    sdk_leave(&f);
    return r;
}

OSStatus GetScrapFlavorFlags(ScrapRef scrap, ScrapFlavorType flavorType, ScrapFlavorFlags *flavorFlags)
{
    sdk_frame f;
    sdk_enter(&f, "GetScrapFlavorFlags");
    gaddr g = flavorFlags ? sdk_alloc(&f, 4) : 0;
    OSStatus r = SC("GetScrapFlavorFlags", SDK_G(scrap), flavorType, g);
    if (g)
        *flavorFlags = rd32(g);
    sdk_leave(&f);
    return r;
}

OSStatus GetScrapFlavorSize(ScrapRef scrap, ScrapFlavorType flavorType, Size *byteCount)
{
    sdk_frame f;
    sdk_enter(&f, "GetScrapFlavorSize");
    gaddr g = byteCount ? sdk_alloc(&f, 4) : 0;
    OSStatus r = SC("GetScrapFlavorSize", SDK_G(scrap), flavorType, g);
    if (g)
        *byteCount = (Size)(int32_t)rd32(g);
    sdk_leave(&f);
    return r;
}

OSStatus GetScrapFlavorData(ScrapRef scrap, ScrapFlavorType flavorType, Size *byteCount, void *destination)
{
    if (!byteCount || !destination || *byteCount < 0)
        return paramErr;
    sdk_frame f;
    sdk_enter(&f, "GetScrapFlavorData");
    Size want = *byteCount > 0x7FFF0000 ? 0x7FFF0000 : *byteCount;
    gaddr gc = sdk_alloc(&f, 4), gd = sdk_alloc(&f, want ? (size_t)want : 1);
    wr32(gc, (uint32_t)want);
    OSStatus r = SC("GetScrapFlavorData", SDK_G(scrap), flavorType, gc, gd);
    if (r == noErr) {
        Size got = (Size)(int32_t)rd32(gc);
        if (got > want)
            got = want;
        gget(destination, gd, (uint32_t)got);
        *byteCount = (Size)(int32_t)rd32(gc);
    }
    sdk_leave(&f);
    return r;
}

OSStatus PutScrapFlavor(ScrapRef scrap, ScrapFlavorType flavorType, ScrapFlavorFlags flavorFlags, Size flavorSize,
                        const void *flavorData)
{
    if (flavorSize > 0x7FFF0000)
        return memFullErr;
    sdk_frame f;
    sdk_enter(&f, "PutScrapFlavor");
    /* (data NULL is a promise, kept by the promise keeper later) */
    gaddr g = flavorData && flavorSize > 0 ? sdk_buf_in(&f, flavorData, (size_t)flavorSize) : 0;
    if (flavorData && flavorSize == 0)
        g = sdk_alloc(&f, 1);
    OSStatus r = SC("PutScrapFlavor", SDK_G(scrap), flavorType, flavorFlags, (uint32_t)(int32_t)flavorSize, g);
    sdk_leave(&f);
    return r;
}

OSStatus GetScrapFlavorCount(ScrapRef scrap, UInt32 *infoCount)
{
    sdk_frame f;
    sdk_enter(&f, "GetScrapFlavorCount");
    gaddr g = infoCount ? sdk_alloc(&f, 4) : 0;
    OSStatus r = SC("GetScrapFlavorCount", SDK_G(scrap), g);
    if (g)
        *infoCount = rd32(g);
    sdk_leave(&f);
    return r;
}

OSStatus GetScrapFlavorInfoList(ScrapRef scrap, UInt32 *infoCount, ScrapFlavorInfo info_[])
{
    if (!infoCount)
        return paramErr;
    sdk_frame f;
    sdk_enter(&f, "GetScrapFlavorInfoList");
    uint32_t max = *infoCount > 1024 ? 1024 : *infoCount;
    gaddr gc = sdk_alloc(&f, 4), gi = info_ && max ? sdk_alloc(&f, 8 * max) : 0;
    wr32(gc, max);
    OSStatus r = SC("GetScrapFlavorInfoList", SDK_G(scrap), gc, gi);
    if (r == noErr) {
        *infoCount = rd32(gc);
        for (uint32_t i = 0; gi && i < *infoCount && i < max; i++) {
            info_[i].flavorType = rd32(gi + 8 * i);
            info_[i].flavorFlags = rd32(gi + 8 * i + 4);
        }
    }
    sdk_leave(&f);
    return r;
}

OSStatus CallInScrapPromises(void)
{
    sdk_frame f;
    sdk_enter(&f, "CallInScrapPromises");
    OSStatus r = sc_call("CallInScrapPromises", NULL, 0);
    sdk_leave(&f);
    return r;
}

/* The promise keeper: Pascal (scrap, flavorType, userData): OSStatus. */
static int kind_keeper = -1;

static void keeper_native(cpu68k *c, uint16_t trapword)
{
    (void)trapword;
    ScrapPromiseKeeperProcPtr proc =
        (ScrapPromiseKeeperProcPtr)sdk_callback_proc(kind_keeper, (int)(c->d[0] & 0xFFFF));
    uint32_t ret = cpu_pop32(c);
    uint32_t data = cpu_pop32(c);
    uint32_t type = cpu_pop32(c);
    uint32_t scrap = cpu_pop32(c);
    OSStatus r = noErr;
    if (proc) {
        sdk_owner saved = sdk_callback_enter();
        r = proc((ScrapRef)SDK_N(scrap), type, sdk_refcon_out(data));
        sdk_callback_leave(saved);
    }
    wr32(c->a[7], (uint32_t)r);
    cpu_push32(c, ret);
}

ScrapPromiseKeeperUPP NewScrapPromiseKeeperUPP(ScrapPromiseKeeperProcPtr proc)
{
    if (kind_keeper < 0)
        kind_keeper = sdk_callback_kind_add("native ScrapPromiseKeeperUPP", keeper_native);
    return (ScrapPromiseKeeperUPP)SDK_N(sdk_callback_new(kind_keeper, (void (*)(void))proc));
}

void DisposeScrapPromiseKeeperUPP(ScrapPromiseKeeperUPP upp) { sdk_callback_dispose(kind_keeper, SDK_G(upp)); }

/* The program's own keeper directly; 68k code as the Scrap Manager would
 * call it, userData kept as a token. */
OSStatus InvokeScrapPromiseKeeperUPP(ScrapRef scrap, ScrapFlavorType flavorType, void *userData,
                                     ScrapPromiseKeeperUPP userUPP)
{
    if (!userUPP)
        return paramErr;
    int slot = kind_keeper >= 0 ? sdk_callback_slot_of(SDK_G(userUPP)) : -1;
    ScrapPromiseKeeperProcPtr proc = slot >= 0 ? (ScrapPromiseKeeperProcPtr)sdk_callback_proc(kind_keeper, slot) : NULL;
    if (proc)
        return proc(scrap, flavorType, userData);
    if ((uintptr_t)userUPP > UINT32_MAX) /* not a guest address */
        return paramErr;
    sdk_frame f;
    sdk_enter(&f, "InvokeScrapPromiseKeeperUPP");
    cpu_push32(g_cpu, 0);
    cpu_push32(g_cpu, SDK_G(scrap));
    cpu_push32(g_cpu, flavorType);
    cpu_push32(g_cpu, sdk_refcon_in(userData));
    guest_call(SDK_G(userUPP));
    OSStatus r = (OSStatus)cpu_pop32(g_cpu);
    sdk_leave(&f);
    return r;
}

OSStatus SetScrapPromiseKeeper(ScrapRef scrap, ScrapPromiseKeeperUPP upp, const void *userData)
{
    sdk_frame f;
    sdk_enter(&f, "SetScrapPromiseKeeper");
    /* the Carbon call keeps a UPP: a descriptor of the 68k stub */
    gaddr d = upp ? svc_upp_for_68k(SDK_G(upp), uppScrapPromiseKeeperProcInfo) : 0;
    OSStatus r = SC("SetScrapPromiseKeeper", SDK_G(scrap), d, sdk_refcon_in(userData));
    sdk_leave(&f);
    return r;
}
