/*
 * The Translation Manager (Macintosh Easy Open; Translation.h, $ABFC):
 * which file types an application opens by itself, whether a document can
 * be opened, and how a document in one format becomes another.  The
 * translators are components ("translation extensions") that a Mac had
 * installed; none is here, so the only way to open a document is the
 * application's own, and translating a file or a scrap needs a path that
 * does not exist: noTranslationPathErr, as on a Mac with Easy Open and no
 * translator for the pair.  A scrap whose source can give the format asked
 * for needs none, and is simply fetched.
 */
#include <stdio.h>
#include <string.h>

#include "carbonrest.h"

enum {
    invalidTranslationPathErr = -3025,
    noTranslationPathErr = -3030,
    badTranslationSpecErr = -3031,
    afpItemNotFound = -5012,
};
enum { domCannot = 0, domNative = 1, domTranslateFirst = 2, domWildcard = 3 };
enum { kMaxTypes = 64, kFileTranslationSpecSize = 48 };
#define T(s) fourcc(s)

/* The application with a signature: an FSSpec for it, found in the
 * Desktop Database of a volume (the hint's, else the startup volume's). */
static int16_t find_app(int16_t vref_hint, uint32_t signature, gaddr spec)
{
    gaddr pb = tb_NewPtr(DTPBRec_SIZEOF, false, true), name = tb_NewPtr(64, false, true);
    if (!pb || !name) {
        if (pb)
            tb_DisposePtr(pb);
        if (name)
            tb_DisposePtr(name);
        return memFullErr;
    }
    int16_t err = afpItemNotFound;
    int16_t vols[2] = { vref_hint, 0 };
    for (int i = 0; i < 2 && err; i++) {
        gmemset(pb, 0, DTPBRec_SIZEOF);
        wr16(pb + DTPBRec_ioVRefNum_off, (uint16_t)vols[i]);
        wr32(pb + DTPBRec_ioNamePtr_off, 0);
        if (tb_PBDTGetPath(pb) != noErr)
            continue;
        wr32(pb + DTPBRec_ioNamePtr_off, name);
        wr32(pb + DTPBRec_ioFileCreator_off, signature);
        wr16(pb + DTPBRec_ioIndex_off, 0);
        if (tb_PBDTGetAPPL(pb, false) == noErr)
            err = tb_FSMakeFSSpec((int16_t)rd16(pb + DTPBRec_ioVRefNum_off), (int32_t)rd32(pb + DTPBRec_ioAPPLParID_off),
                                  name, spec);
    }
    tb_DisposePtr(pb);
    tb_DisposePtr(name);
    return err;
}

/* The maps in the resource chain: a file opened to look into it is closed
 * after only when it wasn't open already (the application itself, or the
 * file an installer has just opened). */
static int chain_length(void)
{
    int n = 0;
    for (gaddr m = rd32(LM_TopMapHndl); m && rd32(m) && n < 256; m = rd32(rd32(m) + 16))
        n++;
    return n;
}

/* An 'open' resource (Easy Open's list of the types an application opens
 * by itself): its signature, a zero word, the count and the types, at
 * most a TypesBlock's 64, as Easy Open checks it. */
static bool open_valid(gaddr h)
{
    int32_t size = h && rd32(h) ? tb_GetHandleSize(h) : 0;
    if (size < 8 || rd16(rd32(h) + 4))
        return false;
    int16_t n = (int16_t)rd16(rd32(h) + 6);
    return n >= 0 && n <= kMaxTypes && n == (size - 8) / 4;
}

/* A 'kind' resource (the Finder's kind strings for an application's
 * documents): its signature, region code, a zero word, the count, then
 * each file type and its string, word-aligned. */
static bool kind_valid(gaddr h)
{
    int32_t size = h && rd32(h) ? tb_GetHandleSize(h) : 0;
    return size >= 10 && rd16(rd32(h) + 6) == 0;
}

/* The kind string a 'kind' resource gives a type, if it gives one. */
static bool kind_lookup(gaddr h, uint32_t type, char *out, size_t max)
{
    gaddr p = rd32(h);
    uint32_t size = (uint32_t)tb_GetHandleSize(h), off = 10;
    int16_t count = (int16_t)rd16(p + 8);
    for (int16_t i = 0; i < count && off + 5 <= size; i++) {
        uint32_t len = rd8(p + off + 4);
        if (off + 5 + len > size)
            break;
        if (rd32(p + off) == type) {
            rest_pstr_get(p + off + 4, out, max);
            return true;
        }
        off = (off + 5 + len + 1) & ~1u;
    }
    return false;
}

/* Count1Resources and Get1IndResource over one type, loaded. */
static gaddr get1_ind(uint32_t type, int16_t i)
{
    gaddr h = tb_Get1IndResource((int32_t)type, i);
    if (h)
        tb_LoadResource(h);
    return h;
}

/* The file types an application opens by itself: its 'open' resources',
 * else (as Easy Open does without them) those its FREFs name, not
 * applications. */
static int app_types(gaddr spec, uint32_t *types, int max)
{
    int16_t before = tb_CurResFile();
    int maps = chain_length();
    int16_t rn = tb_FSpOpenResFile(spec, 1);
    int n = 0;
    if (rn >= 0) {
        bool opened = chain_length() > maps;
        tb_UseResFile(rn);
        bool listed = false;
        int16_t count = tb_Count1Resources((int32_t)T("open"));
        for (int16_t i = 1; i <= count; i++) {
            gaddr h = get1_ind(T("open"), i);
            if (!open_valid(h))
                continue;
            listed = true;
            for (int16_t k = 0; k < (int16_t)rd16(rd32(h) + 6) && n < max; k++) {
                uint32_t type = rd32(rd32(h) + 8 + 4u * (uint32_t)k);
                bool seen = false;
                for (int j = 0; j < n; j++)
                    seen = seen || types[j] == type;
                if (!seen)
                    types[n++] = type;
            }
        }
        count = listed ? 0 : tb_Count1Resources((int32_t)T("FREF"));
        for (int16_t i = 1; i <= count && n < max; i++) {
            gaddr h = get1_ind(T("FREF"), i);
            if (!h || !rd32(h) || tb_GetHandleSize(h) < 4)
                continue;
            uint32_t type = rd32(rd32(h));
            if (type == T("APPL"))
                continue;
            bool seen = false;
            for (int k = 0; k < n; k++)
                seen = seen || types[k] == type;
            if (!seen)
                types[n++] = type;
        }
        if (opened)
            tb_CloseResFile(rn);
        if (before)
            tb_UseResFile(before);
    }
    set_res_err(noErr);
    return n;
}

/* The kind string an application's 'kind' resources give a type. */
static bool app_kind(gaddr spec, uint32_t type, char *out, size_t max)
{
    int16_t before = tb_CurResFile();
    int maps = chain_length();
    int16_t rn = tb_FSpOpenResFile(spec, 1);
    bool found = false;
    if (rn >= 0) {
        bool opened = chain_length() > maps;
        tb_UseResFile(rn);
        int16_t count = tb_Count1Resources((int32_t)T("kind"));
        for (int16_t i = 1; i <= count && !found; i++) {
            gaddr h = get1_ind(T("kind"), i);
            found = kind_valid(h) && kind_lookup(h, type, out, max);
        }
        if (opened)
            tb_CloseResFile(rn);
        if (before)
            tb_UseResFile(before);
    }
    set_res_err(noErr);
    return found;
}

/* GetFileTypesThatAppCanNativelyOpen(appVRefNumHint, appSignature, nativeTypes):
 * the types of its 'open' resources or its FREFs in a TypesBlock (64 OSTypes, the rest zero); an
 * application not found is afpItemNotFound. */
int16_t tb_GetFileTypesThatAppCanNativelyOpen(int16_t appVRefNumHint, int32_t appSignature, gaddr nativeTypes)
{
    if (!nativeTypes)
        return paramErr;
    gmemset(nativeTypes, 0, kMaxTypes * 4);
    gaddr spec = tb_NewPtr(FSSpec_SIZEOF, true, true);
    if (!spec)
        return memFullErr;
    int16_t err = find_app(appVRefNumHint, (uint32_t)appSignature, spec);
    if (!err) {
        uint32_t types[kMaxTypes];
        int n = app_types(spec, types, kMaxTypes);
        for (int i = 0; i < n; i++)
            wr32(nativeTypes + 4u * (uint32_t)i, types[i]);
    }
    tb_DisposePtr(spec);
    return err;
}

/* ExtendFileTypeList(original, n, extended, *numberExtended): the types
 * with those that translators make into them: none are installed. */
int16_t tb_ExtendFileTypeList(gaddr originalTypeList, int16_t numberOriginalTypes, gaddr extendedTypeList,
                              gaddr numberExtendedTypes)
{
    if (numberOriginalTypes < 0 || (numberOriginalTypes && !originalTypeList) || !extendedTypeList)
        return paramErr;
    for (int16_t i = 0; i < numberOriginalTypes; i++)
        wr32(extendedTypeList + 4u * (uint32_t)i, rd32(originalTypeList + 4u * (uint32_t)i));
    if (numberExtendedTypes)
        wr16(numberExtendedTypes, (uint16_t)numberOriginalTypes);
    return noErr;
}

static void clear_spec(gaddr spec)
{
    if (spec)
        gmemset(spec, 0, kFileTranslationSpecSize);
}

/* CanDocBeOpened(document, appVRefNumHint, appSignature, nativeTypes,
 * onlyNative, *howToOpen, *howToTranslate): domNative when the application
 * (its native types: those given, else its FREFs') opens the document's
 * type; domCannot when nothing else could. */
int16_t tb_CanDocBeOpened(gaddr targetDocument, int16_t appVRefNumHint, int32_t appSignature, gaddr nativeTypes,
                          int8_t onlyNative, gaddr howToOpen, gaddr howToTranslate)
{
    if (!targetDocument || !howToOpen)
        return paramErr;
    clear_spec(howToTranslate);
    gaddr info = tb_NewPtr(16, false, true);
    if (!info)
        return memFullErr;
    int16_t err = tb_FSpGetFInfo(targetDocument, info);
    uint32_t type = rd32(info);
    tb_DisposePtr(info);
    if (err)
        return err;
    uint32_t types[kMaxTypes];
    int n = 0;
    if (nativeTypes) {
        for (; n < kMaxTypes && rd32(nativeTypes + 4u * (uint32_t)n); n++)
            types[n] = rd32(nativeTypes + 4u * (uint32_t)n);
    } else {
        gaddr block = tb_NewPtr(kMaxTypes * 4, true, true);
        if (!block)
            return memFullErr;
        if (!tb_GetFileTypesThatAppCanNativelyOpen(appVRefNumHint, appSignature, block))
            for (; n < kMaxTypes && rd32(block + 4u * (uint32_t)n); n++)
                types[n] = rd32(block + 4u * (uint32_t)n);
        tb_DisposePtr(block);
    }
    wr16(howToOpen, domCannot);
    for (int i = 0; i < n; i++)
        if (types[i] == type)
            wr16(howToOpen, domNative);
    return noErr;
}

/* GetFileTranslationPaths(source, dstDocType, max, results): the number of
 * ways to translate the document to the type; no translators, none. */
int16_t tb_GetFileTranslationPaths(gaddr srcDocument, int32_t dstDocType, uint16_t maxResultCount, gaddr resultBuffer)
{
    return 0;
}

/* GetPathFromTranslationDialog(document, application, typeList, *howToOpen,
 * *howToTranslate): the choice a dialog would offer; with nothing to
 * choose from there is no path. */
int16_t tb_GetPathFromTranslationDialog(gaddr theDocument, gaddr theApplication, gaddr typeList, gaddr howToOpen,
                                        gaddr howToTranslate)
{
    if (howToOpen)
        wr16(howToOpen, domCannot);
    clear_spec(howToTranslate);
    return noTranslationPathErr;
}

/* TranslateFile(source, destination, howToTranslate): the translator named
 * by the spec isn't installed. */
int16_t tb_TranslateFile(gaddr sourceDocument, gaddr destinationDocument, gaddr howToTranslate)
{
    if (!sourceDocument || !destinationDocument || !howToTranslate)
        return paramErr;
    return badTranslationSpecErr;
}

/* GetTranslationExtensionName(spec, name): of the extension that does it. */
int16_t tb_GetTranslationExtensionName(gaddr translationMethod, gaddr extensionName)
{
    if (extensionName)
        wr8(extensionName, 0);
    return translationMethod ? badTranslationSpecErr : paramErr;
}

/* GetDocumentKindString(vRefNum, docType, docCreator, kindString): as the
 * Finder says it: "application program", the string the creator's
 * application gives the type in its 'kind' resources, "<application>
 * document" for a creator that has an application, else "document". */
int16_t tb_GetDocumentKindString(int16_t docVRefNum, int32_t docType, int32_t docCreator, gaddr kindString)
{
    if (!kindString)
        return paramErr;
    char kind[64] = "document";
    if ((uint32_t)docType == T("APPL")) {
        snprintf(kind, sizeof kind, "application program");
    } else {
        gaddr spec = tb_NewPtr(FSSpec_SIZEOF, true, true);
        if (spec && find_app(docVRefNum, (uint32_t)docCreator, spec) == noErr) {
            char name[64];
            rest_pstr_get(spec + 6, name, sizeof name - 10);
            if (!app_kind(spec, (uint32_t)docType, kind, sizeof kind))
                snprintf(kind, sizeof kind, "%s document", name);
        }
        if (spec)
            tb_DisposePtr(spec);
    }
    rest_pstr_put(kindString, kind, 62);
    return noErr;
}

/* TranslateScrap(sourceDataGetter, refCon, destinationFormat, destinationData,
 * progressDialogID): the destination format asked of the getter, which
 * (OSErr (ScrapType, Handle, refCon)) fills the handle if it has it;
 * otherwise there is no path. */
int16_t tb_TranslateScrap(gaddr sourceDataGetter, gaddr sourceDataGetterRefCon, int32_t destinationFormat,
                          gaddr destinationData, int16_t progressDialogID)
{
    if (!sourceDataGetter || !destinationData)
        return paramErr;
    uint32_t args[3] = { (uint32_t)destinationFormat, destinationData, sourceDataGetterRefCon };
    int16_t err = (int16_t)aem_call_proc(sourceDataGetter, 0x00000FE0, args, 3);
    return err ? noTranslationPathErr : noErr;
}

/* SetTranslationAdvertisement(refNum, advertisement), UpdateTranslationProgress(refNum,
 * percentDone, &canceled): what a translator calls while it translates; no translation
 * is going on, so the reference is no translation's. */
int16_t tb_SetTranslationAdvertisement(int32_t refNum, gaddr advertisement) { return badTranslationSpecErr; }

int16_t tb_UpdateTranslationProgress(int32_t refNum, int16_t percentDone, gaddr canceled)
{
    if (canceled)
        wr8(canceled, 0);
    return badTranslationSpecErr;
}

/* Easy Open's private calls for installers (Installer VISE makes them when
 * Gestalt says there is a Translation Manager).  Easy Open kept what an
 * application's 'open' and 'kind' resources say in the desktop database,
 * as icon records of its own ('paul', 'atco'), so it knew an application's
 * types without opening it.  The Translation Manager here reads them from
 * the application whenever it is asked, through the desktop database's
 * APPL entries, so there is nothing to copy: an installer's registering
 * is done, Easy Open's records aren't needed, and a database never needs
 * rebuilding for them. */

/* AddAppTranslationInfoToDesktop(dtRefNum), $17: with an installed
 * application's file the current resource file, its 'open' and 'kind'
 * resources into the volume's database.  They are read from the
 * application when wanted; Easy Open, too, always answered noErr. */
int16_t tb_AddAppTranslationInfoToDesktop(int16_t dtRefNum) { return noErr; }

/* ShouldAddTranslationDesktopRecord(dtPB), $2B: whether the installer
 * should add the Easy Open record it has (PBDTAddIcon with the parameter
 * block).  No: the information comes from the application itself. */
int8_t tb_ShouldAddTranslationDesktopRecord(gaddr dtPB) { return false; }

/* MarkTranslationDesktopDatabase(dtRefNum), $2F, and
 * CheckTranslationDesktopDatabase(dtRefNum), $30: Easy Open's version
 * record, which says the database has its records for every application
 * (afpItemNotFound when it doesn't): always so here. */
int16_t tb_MarkTranslationDesktopDatabase(int16_t dtRefNum) { return noErr; }

int16_t tb_CheckTranslationDesktopDatabase(int16_t dtRefNum) { return noErr; }
