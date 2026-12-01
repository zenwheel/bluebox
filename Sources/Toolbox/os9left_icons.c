/*
 * IconServicesLib's remaining exports, on the IconRefs of iconservices.c.
 * Several are the names Mac OS 8.0 and 8.1's private Icon Services had,
 * before 8.5 made it public under other names; Mac OS 9's library still
 * exports them, and the only callers known are those Finders.  Their
 * arguments are what Finder 8.1's call sites pass:
 *
 *   GetIconRefByName(creator, type, *iconRef): the icon registered (or the
 *     system's) for a creator and type, GetIconRef's without a volume.
 *   FlushIconRefsByName(creator, type)
 *   RegisterIconRef(creator, type, iconSuite, *iconRef): an icon suite's
 *     icons registered for a creator and type.
 *   NewIconSuiteFromIconRef(whichIcons, *suite, usageFlags, iconRef)
 *   GetIconRefFromFileInfo(fsspec, *iconRef, creator, type, hasCustomIcon):
 *     the file's own icon when it has one, else its kind's.  (Mac OS X's
 *     call of the same name, by FSRef and catalog information, is told
 *     apart by its second argument, a name's length, never a pointer.)
 *   GetIconRefFromFolderInfo(vRefNum, folderID, *iconRef, type,
 *     hasCustomIcon): a folder's icon, its own or, for a type other than
 *     0 and 'fldr' (a shared folder, a drop box), the system's of that type.
 *
 * And Blue Box's guesses, from the names alone:
 *
 *   NewIconSuiteByName(creator, type, whichIcons, *suite)
 *   RegisterIconRefFromFile(creator, type, fsspec, *iconRef): the icon the
 *     file has (as GetIconRefFromFile gives it), registered so.
 *   OverrideIconRefFromFile(iconRef, fsspec): the file's icon is shown for
 *     iconRef.
 *   GetIconRefFromFileTypeAndCreator(fileType, creator, *iconRef)
 *   NewIconFamilyFromIconRef(iconRef, whichIcons, *family) and
 *     NewIconSuiteFromFile(fsspec, whichIcons, *suite)
 */
#include <string.h>

#include "ppc_bridge.h"
#include "tb_internal.h"
#include "os9left.h"

enum { noSuchIconErr = -2581, kAllAvailable = -1 };

#define SYSTEM_CREATOR 0x6D616373u /* 'macs' */

static void ic_GetIconRefByName(ppc_cpu *c)
{
    if (!R(2))
        RETURN(paramErr);
    RETURN(tb_GetIconRef(0, (int32_t)R(0), (int32_t)R(1), R(2)));
}

static void ic_FlushIconRefsByName(ppc_cpu *c) { RETURN(tb_FlushIconRefs((int32_t)R(0), (int32_t)R(1))); }

/* An out cell for a result: the cell's long, and gone after. */
static int16_t family_of(gaddr ref, uint32_t which, gaddr *fam)
{
    gaddr cell = tb_NewPtr(4, false, true);
    if (!cell)
        return memFullErr;
    int16_t e = tb_IconRefToIconFamily(ref, which, cell);
    *fam = rd32(cell);
    tb_DisposePtr(cell);
    return e;
}

static void ic_NewIconFamilyFromIconRef(ppc_cpu *c)
{
    if (!R(2))
        RETURN(paramErr);
    RETURN(tb_IconRefToIconFamily(R(0), R(1), R(2)));
}

/* A suite of the icons of a ref. */
static int16_t suite_of(gaddr ref, uint32_t which, gaddr out)
{
    gaddr fam;
    int16_t e = family_of(ref, which, &fam);
    if (e)
        return e;
    e = tb_IconFamilyToIconSuite(fam, which, out);
    tb_DisposeHandle(fam);
    return e;
}

static void ic_NewIconSuiteFromIconRef(ppc_cpu *c)
{
    if (!R(1))
        RETURN(paramErr);
    RETURN(suite_of(R(3), R(0), R(1)));
}

/* Make a ref with a cell, run `then` on it, release it. */
static int16_t with_ref(int16_t (*get)(gaddr cell, void *a), void *a, int16_t (*then)(gaddr ref, void *b), void *b)
{
    gaddr cell = tb_NewPtr(4, false, true);
    if (!cell)
        return memFullErr;
    int16_t e = get(cell, a);
    if (!e) {
        gaddr ref = rd32(cell);
        e = then(ref, b);
        tb_ReleaseIconRef(ref);
    }
    tb_DisposePtr(cell);
    return e;
}

struct suite_req {
    uint32_t which;
    gaddr out;
};
static int16_t get_file(gaddr cell, void *a) { return tb_GetIconRefFromFile((gaddr)(uintptr_t)a, cell, 0); }
static int16_t make_suite(gaddr ref, void *b)
{
    struct suite_req *r = b;
    return suite_of(ref, r->which, r->out);
}

static void ic_NewIconSuiteFromFile(ppc_cpu *c)
{
    if (!R(0) || !R(2))
        RETURN(paramErr);
    struct suite_req r = { R(1), R(2) };
    RETURN(with_ref(get_file, (void *)(uintptr_t)R(0), make_suite, &r));
}

struct kind {
    int32_t creator, type;
};
static int16_t get_kind(gaddr cell, void *a)
{
    struct kind *k = a;
    return tb_GetIconRef(0, k->creator, k->type, cell);
}

static void ic_NewIconSuiteByName(ppc_cpu *c)
{
    if (!R(3))
        RETURN(paramErr);
    struct kind k = { (int32_t)R(0), (int32_t)R(1) };
    struct suite_req r = { R(2), R(3) };
    RETURN(with_ref(get_kind, &k, make_suite, &r));
}

/* ---- Registering and overriding ---- */

static void ic_RegisterIconRef(ppc_cpu *c)
{
    if (!R(2))
        RETURN(paramErr);
    gaddr cell = tb_NewPtr(4, false, true);
    if (!cell)
        RETURN(memFullErr);
    int16_t e = tb_IconSuiteToIconFamily(R(2), (uint32_t)kAllAvailable, cell);
    if (!e) {
        gaddr fam = rd32(cell);
        e = tb_RegisterIconRefFromIconFamily((int32_t)R(0), (int32_t)R(1), fam, R(3) ? R(3) : cell);
        tb_DisposeHandle(fam);
        if (!e && !R(3))
            tb_ReleaseIconRef(rd32(cell)); /* it stays, registered */
    }
    tb_DisposePtr(cell);
    RETURN(e);
}

struct reg_req {
    int32_t creator, type;
    gaddr out;
};
static int16_t register_ref(gaddr ref, void *b)
{
    struct reg_req *r = b;
    gaddr fam;
    int16_t e = family_of(ref, (uint32_t)kAllAvailable, &fam);
    if (e)
        return e;
    e = tb_RegisterIconRefFromIconFamily(r->creator, r->type, fam, r->out);
    tb_DisposeHandle(fam);
    return e;
}

static void ic_RegisterIconRefFromFile(ppc_cpu *c)
{
    if (!R(2) || !R(3))
        RETURN(paramErr);
    struct reg_req r = { (int32_t)R(0), (int32_t)R(1), R(3) };
    RETURN(with_ref(get_file, (void *)(uintptr_t)R(2), register_ref, &r));
}

static int16_t override_with(gaddr ref, void *b) { return tb_OverrideIconRef((gaddr)(uintptr_t)b, ref); }

static void ic_OverrideIconRefFromFile(ppc_cpu *c)
{
    if (!R(1))
        RETURN(paramErr);
    if (!tb_IsValidIconRef(R(0)))
        RETURN(-2580);
    RETURN(with_ref(get_file, (void *)(uintptr_t)R(1), override_with, (void *)(uintptr_t)R(0)));
}

/* ---- Getting by file type, FSRef, folder ---- */

static void ic_GetIconRefFromFileTypeAndCreator(ppc_cpu *c)
{
    if (!R(2))
        RETURN(paramErr);
    RETURN(tb_GetIconRef(0, (int32_t)R(1), (int32_t)R(0), R(2)));
}

enum { kFSCatInfoFinderInfo = 0x800, CI_NODEFLAGS = 0, CI_FINDERINFO = 72 };

/* Mac OS X's form: by FSRef or catalog information. */
static void fileinfo_x(ppc_cpu *c)
{
    gaddr out = R(6);
    if (!out)
        RETURN(paramErr);
    wr32(out, 0);
    if (R(0)) {
        gaddr spec = tb_NewPtr(70, false, true);
        if (!spec)
            RETURN(memFullErr);
        int16_t e = tb_FSGetCatalogInfo(R(0), 0, 0, 0, spec, 0);
        if (!e)
            e = tb_GetIconRefFromFile(spec, out, R(7));
        tb_DisposePtr(spec);
        RETURN(e);
    }
    if (!R(4) || !(R(3) & kFSCatInfoFinderInfo))
        RETURN(paramErr);
    if (rd16(R(4) + CI_NODEFLAGS) & 0x10) { /* a folder */
        RETURN(tb_GetIconRef(0, SYSTEM_CREATOR, 0x666C6472 /* 'fldr' */, out));
    }
    uint32_t type = rd32(R(4) + CI_FINDERINFO), creator = rd32(R(4) + CI_FINDERINFO + 4);
    if (R(7))
        wr16(R(7), 0);
    RETURN(tb_GetIconRef(0, (int32_t)creator, (int32_t)type, out));
}

static void ic_GetIconRefFromFileInfo(ppc_cpu *c)
{
    if (R(1) < 0x10000) /* a name's length: Mac OS X's call */
        return fileinfo_x(c);
    /* Mac OS 8's: (fsspec, *iconRef, creator, type, hasCustomIcon) */
    gaddr out = R(1);
    wr32(out, 0);
    int16_t e = noSuchIconErr;
    if (R(0) && (R(4) & 0xFF))
        e = tb_GetIconRefFromFile(R(0), out, 0);
    if (e)
        e = tb_GetIconRef(0, (int32_t)R(2), (int32_t)R(3), out);
    if (e && R(0))
        e = tb_GetIconRefFromFile(R(0), out, 0);
    RETURN(e);
}

static void ic_GetIconRefFromFolderInfo(ppc_cpu *c)
{
    gaddr out = R(2);
    uint32_t type = R(3);
    if (!out)
        RETURN(paramErr);
    /* A special folder FindFolder finds there is that folder whatever the
     * kind says; else the kind, Mac OS 8.1's Finder's own codes ('apsƒ'
     * Application Support, 'dexƒ' Extensions (Disabled) ...) as Icon
     * Services' types.  (A kind with no icon here, as 'netƒ', is a plain
     * folder, not the generic document's.) */
    uint32_t icon = iconservices_folder_icon_type((int16_t)R(0), (int32_t)R(1));
    if (!icon && type != 0x666C6472 /* 'fldr' */)
        icon = iconservices_finder_kind_icon(type);
    if (!(R(4) & 0xFF) && icon && tb_GetIconRef(0, SYSTEM_CREATOR, (int32_t)icon, out) == noErr)
        RETURN(0);
    RETURN(tb_GetIconRefFromFolder((int16_t)R(0), 0, (int32_t)R(1), 0, 0, out));
}

void os9left_ui_reset(void) {}

const ppc_export os9left_ui_exports[] = {
    { "FlushIconRefsByName", ic_FlushIconRefsByName },
    { "GetIconRefByName", ic_GetIconRefByName },
    { "GetIconRefFromFileInfo", ic_GetIconRefFromFileInfo },
    { "GetIconRefFromFileTypeAndCreator", ic_GetIconRefFromFileTypeAndCreator },
    { "GetIconRefFromFolderInfo", ic_GetIconRefFromFolderInfo },
    { "NewIconFamilyFromIconRef", ic_NewIconFamilyFromIconRef },
    { "NewIconSuiteByName", ic_NewIconSuiteByName },
    { "NewIconSuiteFromFile", ic_NewIconSuiteFromFile },
    { "NewIconSuiteFromIconRef", ic_NewIconSuiteFromIconRef },
    { "OverrideIconRefFromFile", ic_OverrideIconRefFromFile },
    { "RegisterIconRef", ic_RegisterIconRef },
    { "RegisterIconRefFromFile", ic_RegisterIconRefFromFile },
};
const unsigned os9left_ui_export_count = sizeof os9left_ui_exports / sizeof os9left_ui_exports[0];
