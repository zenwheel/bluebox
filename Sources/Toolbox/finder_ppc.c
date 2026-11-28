/*
 * What Mac OS 8 and 9's PowerPC Finders import that nothing else does
 * (M21 phase 3): Mac OS 8's "Memory Manager" library of heaps apart from
 * the zones, and the private calls PrivateInterfaceLib carries for the
 * Finder.  None of these is documented; their arguments are what the
 * Finder's call sites pass (Finder 8.1's, read with its import names), and
 * each says where that is a guess.
 */
#include <string.h>

#include "ppc.h"
#include "ppc_bridge.h"
#include "tb_internal.h"

#define RETURN(v) do { c->gpr[3] = (uint32_t)(v); c->pc = c->lr; } while (0)

/* ---- The "Memory Manager" library ----
 * Mac OS 8's new memory manager, of heaps that are not zones (the Finder
 * keeps its objects, "Finder Object Heap", in one).  The Finder calls
 *   MMNewHeap(kind, initialSize, growSize, name) -> heap or nil
 *   MMAllocateIn(size, heap) / MMAllocateClearIn(size, heap) -> pointer
 *   MMFree(pointer)
 *   MMGetFreeSpace(heap, &free, &largest)
 * (kind 2 and 64K sizes at its startup; nil from MMNewHeap is its SysError
 * 413).  A heap here is a record naming itself, and its blocks are
 * nonrelocatable blocks of the application zone, which is what temporary
 * memory is in a Blue Box run: freed by MMFree, counted by FreeMem. */

#define MM_HEAP_MAGIC 0x4D4D6870 /* 'MMhp' */

static gaddr mm_zone_of(gaddr heap)
{
    (void)heap;
    return rd32(LM_ApplZone);
}

static void ppc_MMNewHeap(ppc_cpu *c)
{
    gaddr h = mm_new_ptr_in(rd32(LM_SysZone), 48, true);
    if (h) {
        wr32(h, MM_HEAP_MAGIC);
        wr32(h + 4, c->gpr[3]); /* kind */
        wr32(h + 8, c->gpr[4]); /* initial size */
        wr32(h + 12, c->gpr[5]); /* growth */
        gaddr name = c->gpr[6];
        for (uint32_t i = 0; name && i < 31; i++) {
            uint8_t ch = rd8(name + i);
            if (!ch)
                break;
            wr8(h + 16 + i, ch);
        }
    }
    RETURN(h);
}

static gaddr mm_alloc(ppc_cpu *c, bool clear)
{
    uint32_t size = c->gpr[3];
    gaddr heap = c->gpr[4];
    if (heap && rd32(heap) != MM_HEAP_MAGIC)
        return 0;
    return mm_new_ptr_in(mm_zone_of(heap), size ? size : 1, clear);
}

static void ppc_MMAllocateIn(ppc_cpu *c) { RETURN(mm_alloc(c, false)); }
static void ppc_MMAllocateClearIn(ppc_cpu *c) { RETURN(mm_alloc(c, true)); }

static void ppc_MMFree(ppc_cpu *c)
{
    if (c->gpr[3])
        tb_DisposePtr(c->gpr[3]);
    RETURN(0);
}

static void ppc_MMGetFreeSpace(ppc_cpu *c)
{
    gaddr saved = rd32(LM_TheZone);
    wr32(LM_TheZone, mm_zone_of(c->gpr[3]));
    uint32_t free_ = (uint32_t)tb_FreeMem(false), largest = (uint32_t)tb_MaxBlock(false);
    wr32(LM_TheZone, saved);
    if (c->gpr[4])
        wr32(c->gpr[4], free_);
    if (c->gpr[5])
        wr32(c->gpr[5], largest);
    RETURN(0);
}

/* ---- PrivateInterfaceLib's Finder calls ----
 * Most are the 68k Finder's private calls under the names Mac OS 8 gave
 * them, with the arguments in the same order (finder.c). */

extern int16_t tb_RequestVolumeNotification(gaddr proc, int32_t refcon);
extern int16_t tb_DeclineVolumeNotification(gaddr proc, int32_t refcon);
extern int16_t tb_SystemHeapRoom(gaddr grow_room, gaddr free_room);
extern int16_t tb_NewDesktopWindow(gaddr out);
extern int16_t tb_SetLabel(int16_t label, gaddr color, gaddr str);
extern int16_t tb_AddAppleMenuItem(gaddr name, int16_t key, int16_t a, gaddr icon_suite, int16_t b, int32_t ref1,
                                   int32_t ref2);
extern int16_t tb_ClearAppleMenuItems(int32_t reserved);
extern int16_t tb_InsertResourceFile(int16_t refNum, int16_t where);
extern int16_t tb_FSpOpenOrphanResFile(gaddr spec, int8_t permission, gaddr refNum);

static void ppc_RequestVolumeNotification(ppc_cpu *c)
{
    RETURN((int32_t)tb_RequestVolumeNotification(c->gpr[3], (int32_t)c->gpr[4]));
}

static void ppc_DeclineVolumeNotification(ppc_cpu *c)
{
    RETURN((int32_t)tb_DeclineVolumeNotification(c->gpr[3], (int32_t)c->gpr[4]));
}

/* SysZoneFloatSizes(&growRoom, &freeRoom): OSDispatch $47's call. */
static void ppc_SysZoneFloatSizes(ppc_cpu *c) { RETURN((int32_t)tb_SystemHeapRoom(c->gpr[3], c->gpr[4])); }

/* NewDesktopLayerOwner(&window): the desktop's window, OSDispatch $14's
 * (the Finder makes it with the system zone current, and stops with
 * SysError 411 on an error). */
static void ppc_NewDesktopLayerOwner(ppc_cpu *c) { RETURN((int32_t)tb_NewDesktopWindow(c->gpr[3])); }

static void ppc_SetLabel(ppc_cpu *c)
{
    RETURN((int32_t)tb_SetLabel((int16_t)c->gpr[3], c->gpr[4], c->gpr[5]));
}

static void ppc_AddAppleMenuItem(ppc_cpu *c)
{
    RETURN((int32_t)tb_AddAppleMenuItem(c->gpr[3], (int16_t)c->gpr[4], (int16_t)c->gpr[5], c->gpr[6],
                                        (int16_t)c->gpr[7], (int32_t)c->gpr[8], (int32_t)c->gpr[9]));
}

/* DeleteAppleMenuItem(item): the Finder passes 0 before filling the menu
 * again, which (a guess) empties it, as OSDispatch $32 does. */
static void ppc_DeleteAppleMenuItem(ppc_cpu *c)
{
    RETURN(c->gpr[3] ? 0 : (int32_t)tb_ClearAppleMenuItems(0));
}

/* FindLayer(where, &layer): the layer whose window is under a point (the
 * Finder takes the current layer when it answers nil, over the desktop). */
static void ppc_FindLayer(ppc_cpu *c)
{
    gaddr w = wm_window_at(c->gpr[3]);
    gaddr layer = w ? tb_GetParent(w) : 0;
    if (c->gpr[4])
        wr32(c->gpr[4], layer);
    RETURN(0);
}

/* The Icon Utilities' device: the screen whose depth icons are drawn for
 * (the Finder sets an offscreen world's while it draws into one, and puts
 * back what it got).  Nil, the default, is the main screen's. */
static gaddr icon_device;

static void ppc_GetIconDevice(ppc_cpu *c)
{
    if (c->gpr[3])
        wr32(c->gpr[3], icon_device);
    RETURN(0);
}

static void ppc_SetIconDevice(ppc_cpu *c)
{
    icon_device = c->gpr[3];
    RETURN(0);
}

/* The Resource Manager's: OpenResFileUnderSystemMap(spec, permission) opens
 * a resource file into the chain below the System file's map, where fonts
 * and the like are found after everything else; its close is CloseResFile's. */
static void ppc_OpenResFileUnderSystemMap(ppc_cpu *c)
{
    gaddr out = mm_scratch_ptr(2, true);
    int16_t rn = -1;
    if (out && tb_FSpOpenOrphanResFile(c->gpr[3], (int8_t)c->gpr[4], out) == noErr) {
        rn = (int16_t)rd16(out);
        tb_InsertResourceFile(rn, 0 /* kRsrcChainBelowSystemMap */);
    }
    if (out)
        tb_DisposePtr(out);
    RETURN((int32_t)rn);
}

static void ppc_CloseResFileUnderSystemMap(ppc_cpu *c)
{
    tb_CloseResFile((int16_t)c->gpr[3]);
    RETURN(0);
}

/* Get/SetOverrideAttributes(map): a map's override attributes, which the
 * Finder reads and clears bit 3 of on the System file's.  Blue Box's maps
 * have no overrides, so these are kept, per map, and nothing more. */
#define MAX_OVERRIDES 16
static struct {
    gaddr map;
    uint32_t attrs;
} overrides[MAX_OVERRIDES];

int8_t tb_GetOverrideAttributes(gaddr map)
{
    for (int i = 0; i < MAX_OVERRIDES; i++)
        if (overrides[i].map && overrides[i].map == map)
            return (int8_t)overrides[i].attrs;
    return 0;
}

void tb_SetOverrideAttributes(gaddr map, int8_t attrs)
{
    int free_ = -1;
    for (int i = 0; i < MAX_OVERRIDES; i++) {
        if (overrides[i].map == map) {
            overrides[i].attrs = (uint8_t)attrs;
            return;
        }
        if (!overrides[i].map && free_ < 0)
            free_ = i;
    }
    if (free_ >= 0 && map) {
        overrides[free_].map = map;
        overrides[free_].attrs = (uint8_t)attrs;
    }
}

static void ppc_GetOverrideAttributes(ppc_cpu *c) { RETURN((uint8_t)tb_GetOverrideAttributes(c->gpr[3])); }

static void ppc_SetOverrideAttributes(ppc_cpu *c)
{
    tb_SetOverrideAttributes(c->gpr[3], (int8_t)c->gpr[4]);
    RETURN(0);
}

/* GetScanOverride(): whether override maps are scanned (SetScanOverride's
 * is InterfaceLib's, from the trap's glue; the 68k selector 8 is
 * GetOverrideAttributes). */
int8_t tb_GetScanOverride(void); /* rsrcmgr.c */
static void ppc_GetScanOverride(ppc_cpu *c) { RETURN((uint8_t)tb_GetScanOverride()); }

/* ResolveIDConflicts(refNum): renumbers a font file's resources that clash
 * with the System file's as it is opened into the chain.  Blue Box's fonts
 * are found by name and family through its own font list, so there is
 * nothing to renumber. */
static void ppc_ResolveIDConflicts(ppc_cpu *c) { RETURN(0); }

/* RebuildKeybdMenu(): the keyboard menu, which Blue Box has none of. */
static void ppc_RebuildKeybdMenu(ppc_cpu *c) { RETURN(0); }

/* DrawMBARString(name, script, justification): the Process Manager's
 * drawing of a name in the menu bar.  The menu bar is the host's or Blue
 * Box's own, which draws its titles itself. */
static void ppc_DrawMBARString(ppc_cpu *c) { RETURN(0); }

/* QuitEditionPack(): the Edition Manager unloaded; there is nothing to
 * unload. */
static void ppc_QuitEditionPack(ppc_cpu *c) { RETURN(0); }

/* DrawPreview(preview, kind, rect) (a guess from Get Info's call): a
 * file's preview drawn in a rectangle.  A picture is drawn; other kinds
 * are left blank. */
static void ppc_DrawPreview(ppc_cpu *c)
{
    gaddr h = c->gpr[3];
    if (h && rd32(h) && (c->gpr[4] == 0x50494354 /* 'PICT' */ || c->gpr[4] == 0))
        tb_DrawPicture(h, c->gpr[5]);
    RETURN(0);
}

/* FragGetAppLocator(spec, name, &locator, &where): where an application's
 * code fragment is, which the Finder's Get Info sizes its memory from.
 * Answered "no such fragment" (cfragNoLibraryErr): Get Info then shows
 * the SIZE resource's numbers alone. */
static void ppc_FragGetAppLocator(ppc_cpu *c) { RETURN(-2801); }

/* FragRelease(&connection): CloseConnection's older name. */
static void ppc_FragRelease(ppc_cpu *c)
{
    void (*close)(ppc_cpu *) = cfm_export_fn("CloseConnection");
    if (close)
        close(c);
    else
        RETURN(0);
}

/* ---- The Translation Manager's Finder calls ----
 * Macintosh Easy Open's private half, which only the Finder calls (the
 * public half is translation.c): translation lists the Finder keeps
 * for highlighting the applications a dragged document could open in,
 * the desktop database's translator icons, and the double-click dialog.
 * Their arguments aren't documented, so the lists stay empty and every
 * question is answered "no translation", which the Finder takes as the
 * documents opening only in their own applications; a document opened
 * from it is still translated for the program it goes to when that
 * doesn't open its type (an Open Documents event, translation.c). */
enum { noTranslationPathErr = -3025 };

static gaddr xlat_globals_ptr;

/* GetTranslatorMgrGlobalsLocation(): where the manager's globals pointer
 * is.  The Finder reads a flag at +$28 of them; all zero here. */
static void ppc_GetTranslatorMgrGlobalsLocation(ppc_cpu *c)
{
    if (!xlat_globals_ptr) {
        xlat_globals_ptr = mm_new_ptr_in(rd32(LM_SysZone), 4 + 0x100, true);
        if (xlat_globals_ptr)
            wr32(xlat_globals_ptr, xlat_globals_ptr + 4);
    }
    RETURN(xlat_globals_ptr);
}

static void ppc_xlat_noErr(ppc_cpu *c) { RETURN(0); }
static void ppc_xlat_none(ppc_cpu *c) { RETURN(noTranslationPathErr); }
static void ppc_xlat_false(ppc_cpu *c) { RETURN(0); }

/* ---- Mac OS 9's Finder ---- */

/* FontObjects: FOActivateFontFile(spec, options, reserved) and
 * FODeactivateFontFile(spec), for a font file dropped into the Fonts
 * folder or taken out: FMActivateFonts and FMDeactivateFonts' work. */
static void ppc_FOActivateFontFile(ppc_cpu *c)
{
    void (*fn)(ppc_cpu *) = cfm_export_fn("FMActivateFonts");
    if (fn)
        fn(c);
    else
        RETURN(0);
}

static void ppc_FODeactivateFontFile(ppc_cpu *c)
{
    void (*fn)(ppc_cpu *) = cfm_export_fn("FMDeactivateFonts");
    if (fn)
        fn(c);
    else
        RETURN(0);
}

/* ToolboxUtils: RegisterToolboxListener(proc, event, refCon), the Finder
 * asking to hear of Toolbox changes by a four-character event ('vfnt', the
 * views font; 'thme', the theme).  Kept; Blue Box sends none of these
 * notices yet, and the Finder looks again when it opens a window. */
#define MAX_LISTENERS 8
static struct {
    gaddr proc;
    uint32_t event, refcon;
} listeners[MAX_LISTENERS];

static void ppc_RegisterToolboxListener(ppc_cpu *c)
{
    for (int i = 0; i < MAX_LISTENERS; i++)
        if (!listeners[i].proc || (listeners[i].proc == c->gpr[3] && listeners[i].event == c->gpr[4])) {
            listeners[i].proc = c->gpr[3];
            listeners[i].event = c->gpr[4];
            listeners[i].refcon = c->gpr[5];
            RETURN(0);
            return;
        }
    RETURN(memFullErr);
}

static void ppc_UnregisterToolboxListener(ppc_cpu *c)
{
    for (int i = 0; i < MAX_LISTENERS; i++)
        if (listeners[i].proc == c->gpr[3] && listeners[i].event == c->gpr[4])
            listeners[i].proc = 0;
    RETURN(0);
}

/* DesktopItemsLib: Mac OS 9's packages (a folder with its bundle bit that
 * the Finder shows as one item).  DI_IsContainedInPackage(spec, &inside)
 * and DI_GetPackageInformation(spec, &info, ...) (arguments from the
 * Finder's calls; the information's layout is unknown).  Blue Box's
 * volumes are the host's folders, where no folder is a Mac OS 9 package,
 * so nothing is inside one and nothing is one. */
static void ppc_DI_IsContainedInPackage(ppc_cpu *c)
{
    if (c->gpr[4])
        wr8(c->gpr[4], 0);
    RETURN(0);
}

static void ppc_DI_GetPackageInformation(ppc_cpu *c) { RETURN(paramErr); }

/* VM_GetHoldableBytes(): how much memory can be held resident, which the
 * Finder checks before it holds a buffer; without virtual memory, all of
 * it: what is free in the application zone. */
static void ppc_VM_GetHoldableBytes(ppc_cpu *c)
{
    gaddr saved = rd32(LM_TheZone);
    wr32(LM_TheZone, rd32(LM_ApplZone));
    int32_t n = tb_FreeMem(false);
    wr32(LM_TheZone, saved);
    RETURN(n);
}

const ppc_export finder_exports[] = {
    { "AddAppleMenuItem", ppc_AddAppleMenuItem },
    { "BeginTranslate", ppc_xlat_none },
    { "CloseResFileUnderSystemMap", ppc_CloseResFileUnderSystemMap },
    { "DeclineVolumeNotification", ppc_DeclineVolumeNotification },
    { "DeleteAppleMenuItem", ppc_DeleteAppleMenuItem },
    { "DrawMBARString", ppc_DrawMBARString },
    { "DrawPreview", ppc_DrawPreview },
    { "EndTranslate", ppc_xlat_noErr },
    { "FindAlternateCreator", ppc_xlat_none },
    { "DI_GetPackageInformation", ppc_DI_GetPackageInformation },
    { "DI_IsContainedInPackage", ppc_DI_IsContainedInPackage },
    { "FindLayer", ppc_FindLayer },
    { "FOActivateFontFile", ppc_FOActivateFontFile },
    { "FODeactivateFontFile", ppc_FODeactivateFontFile },
    { "FragGetAppLocator", ppc_FragGetAppLocator },
    { "FragRelease", ppc_FragRelease },
    { "GetIconDevice", ppc_GetIconDevice },
    { "GetOpenableTypeList", ppc_xlat_none },
    { "GetOverrideAttributes", ppc_GetOverrideAttributes },
    { "GetScanOverride", ppc_GetScanOverride },
    { "GetTranslatorMgrGlobalsLocation", ppc_GetTranslatorMgrGlobalsLocation },
    { "HandleOpenDocument", ppc_xlat_none },
    { "InitDialogSequence", ppc_xlat_noErr },
    { "InstallDesktopResources", ppc_xlat_noErr },
    { "IsOpenableTypeListValid", ppc_xlat_false },
    { "LeaveOurMarkOnTheTree", ppc_xlat_noErr },
    { "MMAllocateClearIn", ppc_MMAllocateClearIn },
    { "MMAllocateIn", ppc_MMAllocateIn },
    { "MMFree", ppc_MMFree },
    { "MMGetFreeSpace", ppc_MMGetFreeSpace },
    { "MMNewHeap", ppc_MMNewHeap },
    { "NewDesktopLayerOwner", ppc_NewDesktopLayerOwner },
    { "OpenResFileUnderSystemMap", ppc_OpenResFileUnderSystemMap },
    { "PreflightPaulIconInstall", ppc_xlat_noErr },
    { "QuitEditionPack", ppc_QuitEditionPack },
    { "RebuildAllTranslationLists", ppc_xlat_noErr },
    { "RegisterToolboxListener", ppc_RegisterToolboxListener },
    { "RebuildKeybdMenu", ppc_RebuildKeybdMenu },
    { "RequestVolumeNotification", ppc_RequestVolumeNotification },
    { "ResetDoubleClickFlag", ppc_xlat_noErr },
    { "ResolveIDConflicts", ppc_ResolveIDConflicts },
    { "SetIconDevice", ppc_SetIconDevice },
    { "SetLabel", ppc_SetLabel },
    { "SetOverrideAttributes", ppc_SetOverrideAttributes },
    { "SysZoneFloatSizes", ppc_SysZoneFloatSizes },
    { "UnregisterToolboxListener", ppc_UnregisterToolboxListener },
    { "VM_GetHoldableBytes", ppc_VM_GetHoldableBytes },
    { "WeveBeenToThisTreeBefore", ppc_xlat_noErr }, /* "yes": no scan */
};
const unsigned finder_export_count = sizeof finder_exports / sizeof finder_exports[0];

/* A new run: no icon device, no overrides. */
void finder_ppc_reset(void)
{
    icon_device = 0;
    xlat_globals_ptr = 0;
    memset(listeners, 0, sizeof listeners);
    memset(overrides, 0, sizeof overrides);
}
