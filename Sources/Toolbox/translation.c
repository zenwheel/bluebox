/*
 * The Translation Manager (Macintosh Easy Open 1.1; Translation.h and
 * TranslationExtensions.h): _TranslationDispatch ($ABFC) for 68k code,
 * TranslationLib and CarbonLib's same names for PowerPC code.  Which file
 * types an application opens by itself, whether a document can be opened,
 * how a document in one format becomes another, and the same for scraps.
 *
 * Translators ("translation extensions", Inside Macintosh: More Macintosh
 * Toolbox, chapter 7) are components of type 'xlat' in 'thng' files.  As
 * Easy Open did, the Extensions folder is looked through for them (and
 * the folders in it, where MacLinkPlus and the like keep theirs), and so
 * are the System Folder's own folders of translators; a program's own
 * registered 'xlat' components count too.  Each tells its translations in
 * a FileTranslationList (DoGetFileTranslationList, selector 0) or a
 * ScrapTranslationList (10): groups, each a list of source formats any of
 * which it makes into any of the group's destination formats.  A document
 * is matched to a translator's sources by what the translator says it is
 * (DoIdentifyFile, 1), or else by its file type and creator; a
 * translation is one translator's step from one format to another (the
 * FileTranslationSpec names the component and both FileTypeSpecs).
 *
 * The host is a translator too, unless turned off
 * (machine_set_host_translators, or BLUEBOX_HOST_TRANSLATORS=0): RTF, Word
 * and OpenDocument text to styled text, text to RTF, and the host's image
 * formats to and from PICT (hostxlat.c).
 *
 * Easy Open's hooks: Standard File's open dialog lists the documents a
 * translator makes into the types asked for and gives the program the
 * translated one (stdfile.c); a document opened in an application that
 * doesn't open its type is translated first (an Open Documents event from
 * outside, aem.c); one whose own application is missing is translated for
 * one that is there (the Finder's open, aem.c); and GetScrap of a type the
 * scrap doesn't have translates what it does have (scrap.c).  When there
 * is more than one way, a dialog of ours asks which (one way is taken
 * without asking); a translation that takes a while shows its progress.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "carbonrest.h"
#include "filemgr_internal.h"
#include "qd_internal.h"
#include "tb_internal.h"
#include "trap.h"

enum {
    noTypeErr = -102,
    userCanceledErr = -128,
    dupFNErr = -48,
    invalidTranslationPathErr = -3025,
    noTranslationPathErr = -3030,
    badTranslationSpecErr = -3031,
    afpItemNotFound = -5012,
    badComponentSelector = (int32_t)0x80008002,
};
enum { domCannot = 0, domNative = 1, domTranslateFirst = 2, domWildcard = 3 };
enum { kSupportsFileTranslation = 1, kSupportsScrapTranslation = 2, kTranslatorCanGenerateFilename = 4 };
enum { taDstDocNeedsResourceFork = 1, taDstIsAppTranslation = 2 };
enum {
    kTranslateGetFileTranslationList = 0, kTranslateIdentifyFile = 1, kTranslateTranslateFile = 2,
    kTranslateGetTranslatedFilename = 3, kTranslateGetScrapTranslationList = 10, kTranslateIdentifyScrap = 11,
    kTranslateTranslateScrap = 12,
};
enum { kMaxTypes = 64, kFileTranslationSpecSize = 48, kFileTypeSpecSize = 20, kScrapTypeSpecSize = 8 };
#define T(s) fourcc(s)

/* ---- The translators ---- */

/* A FileTypeSpec (format, hint, flags, catInfoType, catInfoCreator), or a
 * ScrapTypeSpec's format and hint. */
typedef struct {
    uint32_t format;
    int32_t hint;
    uint32_t flags, type, creator;
} tspec;

#define MAX_XLATORS 48
#define MAX_GROUPS 512
#define MAX_SPECS 4096
static struct {
    uint32_t cid, sig, cflags;
} xlators[MAX_XLATORS];
static struct {
    uint16_t xlator, src, nsrc, dst, ndst;
    bool scrap;
} groups[MAX_GROUPS];
static tspec specs[MAX_SPECS];
static int nxlators, ngroups, nspecs;
static bool scanned;          /* the folders looked through, this run */
static bool host_xlators_off; /* the host's translators not offered */
static bool always_pick;      /* choose the first way without asking (tests, scripted runs) */

void machine_set_host_translators(bool on) { host_xlators_off = !on; }
void machine_set_translation_autopick(bool on) { always_pick = on; }

static void scrap_cache_reset(void);

/* A new run: nothing known yet. */
void translation_reset(void)
{
    nxlators = ngroups = nspecs = 0;
    scanned = false;
    scrap_cache_reset();
}

/* A translator's routine (TranslationExtensions.h's Do... calls): the
 * arguments after the instance, each a long, laid out as the glue pushes
 * them (the last first) with the instance after them. */
static int32_t xcall(uint32_t ci, int16_t what, int n, const uint32_t *args)
{
    uint32_t size = 4u * (uint32_t)n;
    gaddr p = tb_NewPtr((int32_t)(8 + size), false, true);
    if (!p)
        return memFullErr;
    wr8(p + 1, (uint8_t)size);
    wr16(p + 2, (uint16_t)what);
    for (int i = 0; i < n; i++)
        wr32(p + 4 + 4u * (uint32_t)(n - 1 - i), args[i]);
    wr32(p + 4 + size, ci);
    int32_t r = components_call(ci, p);
    tb_DisposePtr(p);
    return r;
}

static uint32_t xopen(int x)
{
    int16_t err;
    return components_open_component(xlators[x].cid, &err);
}

/* A translation list's groups (FileTranslationList, ScrapTranslationList):
 * modDate, groupCount, then each group's sources and destinations, a
 * count and an entry size before each. */
static void read_list(int x, gaddr h, bool scrap)
{
    uint32_t size = h && rd32(h) ? (uint32_t)tb_GetHandleSize(h) : 0, off = 8;
    if (size < 8)
        return;
    uint32_t count = rd32(rd32(h) + 4), least = scrap ? kScrapTypeSpecSize : kFileTypeSpecSize;
    for (uint32_t g = 0; g < count && ngroups < MAX_GROUPS; g++) {
        uint16_t first[2], n[2];
        for (int side = 0; side < 2; side++) {
            if (off + 8 > size)
                return;
            uint32_t cnt = rd32(rd32(h) + off), esz = rd32(rd32(h) + off + 4);
            off += 8;
            if (esz < least || cnt > MAX_SPECS || off + cnt * esz > size)
                return;
            first[side] = (uint16_t)nspecs;
            for (uint32_t i = 0; i < cnt && nspecs < MAX_SPECS; i++) {
                gaddr e = rd32(h) + off + i * esz;
                tspec *s = &specs[nspecs++];
                memset(s, 0, sizeof *s);
                s->format = rd32(e);
                s->hint = (int32_t)rd32(e + 4);
                if (!scrap) {
                    s->flags = rd32(e + 8);
                    s->type = rd32(e + 12);
                    s->creator = rd32(e + 16);
                }
            }
            n[side] = (uint16_t)(nspecs - first[side]);
            off += cnt * esz;
        }
        groups[ngroups].xlator = (uint16_t)x;
        groups[ngroups].scrap = scrap;
        groups[ngroups].src = first[0];
        groups[ngroups].nsrc = n[0];
        groups[ngroups].dst = first[1];
        groups[ngroups].ndst = n[1];
        ngroups++;
    }
}

/* A translator's lists, asked of it once: a handle with an empty list in
 * it (a modDate of 0, so a translator comparing it with its own always
 * fills it). */
static void add_xlator(uint32_t cid)
{
    if (nxlators >= MAX_XLATORS)
        return;
    uint32_t type, sub, manu;
    if (!components_describe(cid, &type, &sub, &manu))
        return;
    int x = nxlators++;
    xlators[x].cid = cid;
    xlators[x].sig = manu; /* a translator's signature: Easy Open's are told apart by manufacturer */
    xlators[x].cflags = components_flags(cid);
    uint32_t ci = xopen(x);
    if (!ci)
        return;
    uint32_t f = xlators[x].cflags & (kSupportsFileTranslation | kSupportsScrapTranslation);
    for (int scrap = 0; scrap < 2; scrap++) {
        if (f && !(f & (scrap ? kSupportsScrapTranslation : kSupportsFileTranslation)))
            continue;
        gaddr h = tb_NewHandle(8, false, true);
        if (!h)
            break;
        int32_t r = xcall(ci, scrap ? kTranslateGetScrapTranslationList : kTranslateGetFileTranslationList, 1,
                          (uint32_t[]){ h });
        if (!r)
            read_list(x, h, scrap);
        LOGF(LOG_TRAPS, "  translator '%.4s': %s list %d\n", (char *)&(uint32_t){ __builtin_bswap32(manu) },
             scrap ? "scrap" : "file", (int)r);
        tb_DisposeHandle(h);
    }
    components_close(ci);
}

/* Whether a translator is still registered. */
static bool alive(int x)
{
    uint32_t t, s, m;
    return components_describe(xlators[x].cid, &t, &s, &m) && t == T("xlat");
}

static int chain_length(void);

/* The files in a folder (and the folders in it, to depth) with 'thng'
 * resources of translators, registered. */
static void scan_folder(int16_t vref, int32_t dir, int depth)
{
    gaddr pb = tb_NewPtr(CInfoPBRec_SIZEOF, false, true), name = tb_NewPtr(256, false, true),
          spec = tb_NewPtr(FSSpec_SIZEOF, false, true);
    for (int16_t i = 1; pb && name && spec && i < 400; i++) {
        gmemset(pb, 0, CInfoPBRec_SIZEOF);
        wr8(name, 0);
        wr32(pb + HFileInfo_ioNamePtr_off, name);
        wr16(pb + HFileInfo_ioVRefNum_off, (uint16_t)vref);
        wr32(pb + HFileInfo_ioDirID_off, (uint32_t)dir);
        wr16(pb + HFileInfo_ioFDirIndex_off, (uint16_t)i);
        if (tb_PBGetCatInfo(pb, false) != noErr)
            break;
        bool folder = rd8(pb + HFileInfo_ioFlAttrib_off) & 0x10;
        if (folder) {
            if (depth > 0)
                scan_folder(vref, (int32_t)rd32(pb + DirInfo_ioDrDirID_off), depth - 1);
            continue;
        }
        if (tb_FSMakeFSSpec(vref, dir, name, spec) != noErr)
            continue;
        int16_t before = tb_CurResFile();
        int maps = chain_length();
        int16_t rn = tb_FSpOpenResFile(spec, 1 /* fsRdPerm */);
        if (rn > 0) {
            int n = components_register_file(rn, T("xlat"));
            if (n) {
                char file[64];
                rest_pstr_get(name, file, sizeof file);
                LOGF(LOG_TRAPS, "  Translation Manager: %d translators in %s\n", n, file);
            }
            if (chain_length() > maps) /* not a file the program has open */
                tb_CloseResFile(rn);
        }
        if (before)
            tb_UseResFile(before);
    }
    if (pb)
        tb_DisposePtr(pb);
    if (name)
        tb_DisposePtr(name);
    if (spec)
        tb_DisposePtr(spec);
    set_res_err(noErr);
}

/* The System Folder's own folders of translators: Easy Open's
 * "Translators", DataViz's (MacLinkPlus put theirs in the System Folder
 * when the Extensions folder wasn't where it looked). */
static bool translators_folder(gaddr name)
{
    char s[64];
    rest_pstr_get(name, s, sizeof s);
    for (char *c = s; *c; c++)
        if (*c >= 'a' && *c <= 'z')
            *c = (char)(*c - 32);
    return strstr(s, "TRANSLAT") || strstr(s, "MACLINK") || strstr(s, "DATAVIZ") || strstr(s, "EASY OPEN");
}

static void scan_folders(void)
{
    gaddr vp = tb_NewPtr(8, false, true);
    if (!vp)
        return;
    if (tb_FindFolder(-1, (int32_t)T("extn"), 0, vp, vp + 2) == noErr)
        scan_folder((int16_t)rd16(vp), (int32_t)rd32(vp + 2), 2);
    if (tb_FindFolder(-1, (int32_t)T("macs"), 0, vp, vp + 2) == noErr) {
        int16_t vref = (int16_t)rd16(vp);
        int32_t sys = (int32_t)rd32(vp + 2);
        gaddr pb = tb_NewPtr(CInfoPBRec_SIZEOF, false, true), name = tb_NewPtr(256, false, true);
        for (int16_t i = 1; pb && name && i < 400; i++) {
            gmemset(pb, 0, CInfoPBRec_SIZEOF);
            wr8(name, 0);
            wr32(pb + HFileInfo_ioNamePtr_off, name);
            wr16(pb + HFileInfo_ioVRefNum_off, (uint16_t)vref);
            wr32(pb + HFileInfo_ioDirID_off, (uint32_t)sys);
            wr16(pb + HFileInfo_ioFDirIndex_off, (uint16_t)i);
            if (tb_PBGetCatInfo(pb, false) != noErr)
                break;
            if ((rd8(pb + HFileInfo_ioFlAttrib_off) & 0x10) && translators_folder(name))
                scan_folder(vref, (int32_t)rd32(pb + DirInfo_ioDrDirID_off), 1);
        }
        if (pb)
            tb_DisposePtr(pb);
        if (name)
            tb_DisposePtr(name);
    }
    tb_DisposePtr(vp);
}

uint32_t hostxlat_register(void); /* hostxlat.c */

/* Every translator, its lists asked for once: the folders' (looked
 * through at the first call of a run), the host's, and any a program
 * registered itself since. */
static void refresh(void)
{
    if (!g_cpu)
        return;
    if (!scanned) {
        scanned = true;
        const char *env = getenv("BLUEBOX_HOST_TRANSLATORS");
        if (!host_xlators_off && !(env && !strcmp(env, "0")))
            hostxlat_register();
        scan_folders();
    }
    for (uint32_t c = components_find_next(0, T("xlat"), 0, 0); c; c = components_find_next(c, T("xlat"), 0, 0)) {
        bool known = false;
        for (int x = 0; x < nxlators && !known; x++)
            known = xlators[x].cid == c;
        if (!known)
            add_xlator(c);
    }
}

/* The type a translation's destination is made as. */
static uint32_t dst_type(const tspec *s) { return s->type ? s->type : s->format; }

static void put_tspec(gaddr p, const tspec *s)
{
    wr32(p, s->format);
    wr32(p + 4, (uint32_t)s->hint);
    wr32(p + 8, s->flags);
    wr32(p + 12, s->type);
    wr32(p + 16, s->creator);
}

static tspec get_tspec(gaddr p)
{
    return (tspec){ rd32(p), (int32_t)rd32(p + 4), rd32(p + 8), rd32(p + 12), rd32(p + 16) };
}

/* ---- Documents and their translations ---- */

/* One way to translate a document: a translator, its source format for
 * the document and a destination format. */
typedef struct {
    int x;
    tspec src, dst;
} xpath;

#define MAX_PATHS 64

static int16_t doc_info(gaddr doc, uint32_t *type, uint32_t *creator)
{
    gaddr info = tb_NewPtr(16, false, true);
    if (!info)
        return memFullErr;
    int16_t err = tb_FSpGetFInfo(doc, info);
    *type = rd32(info);
    *creator = rd32(info + 4);
    tb_DisposePtr(info);
    return err;
}

static bool creator_matches(uint32_t want, uint32_t creator)
{
    return !want || want == T("????") || want == creator;
}

/* Every way the translators make the document into a type (0: any), at
 * most max; the number. */
static int doc_paths(gaddr doc, uint32_t want, xpath *out, int max)
{
    uint32_t type, creator;
    if (!doc || doc_info(doc, &type, &creator))
        return 0;
    refresh();
    int n = 0;
    gaddr found = tb_NewPtr(4, false, true);
    for (int x = 0; x < nxlators && n < max; x++) {
        if (!alive(x))
            continue;
        bool has = false;
        for (int g = 0; g < ngroups && !has; g++)
            has = groups[g].xlator == x && !groups[g].scrap;
        if (!has)
            continue;
        /* What the translator says the document is; one that can't say
         * (no such routine) has it matched by type and creator. */
        uint32_t ci = xopen(x), format = 0;
        int32_t r = badComponentSelector;
        if (ci && found) {
            wr32(found, 0);
            r = xcall(ci, kTranslateIdentifyFile, 2, (uint32_t[]){ doc, found });
            format = rd32(found);
            components_close(ci);
        }
        if (r && r != badComponentSelector)
            continue;
        for (int g = 0; g < ngroups && n < max; g++) {
            if (groups[g].xlator != x || groups[g].scrap)
                continue;
            const tspec *src = NULL;
            for (int i = 0; i < groups[g].nsrc && !src; i++) {
                const tspec *s = &specs[groups[g].src + i];
                if (r == noErr ? s->format == format
                               : (s->type ? s->type == type : s->format == type) && creator_matches(s->creator, creator))
                    src = s;
            }
            if (!src)
                continue;
            for (int i = 0; i < groups[g].ndst && n < max; i++) {
                const tspec *d = &specs[groups[g].dst + i];
                if (d->format == src->format || (want && dst_type(d) != want))
                    continue;
                bool dup = false;
                for (int k = 0; k < n && !dup; k++)
                    dup = out[k].x == x && out[k].dst.format == d->format && dst_type(&out[k].dst) == dst_type(d);
                if (!dup)
                    out[n++] = (xpath){ x, *src, *d };
            }
        }
    }
    if (found)
        tb_DisposePtr(found);
    return n;
}

static void put_path(gaddr out, const xpath *p)
{
    if (!out)
        return;
    wr32(out, xlators[p->x].sig);
    wr32(out + 4, xlators[p->x].cid); /* translationSystemInfo: ours */
    put_tspec(out + 8, &p->src);
    put_tspec(out + 8 + kFileTypeSpecSize, &p->dst);
}

/* The translator a FileTranslationSpec names: by the component we put in
 * it, else by its signature; -1 for none. */
static int spec_xlator(gaddr spec)
{
    if (!spec)
        return -1;
    refresh();
    for (int x = 0; x < nxlators; x++)
        if (xlators[x].cid == rd32(spec + 4) && xlators[x].sig == rd32(spec) && alive(x))
            return x;
    for (int x = 0; x < nxlators; x++)
        if (xlators[x].sig == rd32(spec) && alive(x))
            return x;
    return -1;
}

static void clear_spec(gaddr spec)
{
    if (spec)
        gmemset(spec, 0, kFileTranslationSpecSize);
}

/* ---- Applications ---- */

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

static void add_type(uint32_t *types, int *n, int max, uint32_t type)
{
    for (int j = 0; j < *n; j++)
        if (types[j] == type)
            return;
    if (*n < max)
        types[(*n)++] = type;
}

/* The file types the current resource file's application opens by itself:
 * its 'open' resources', else (as Easy Open does without them) those its
 * FREFs name, not applications. */
static int current_types(uint32_t *types, int max)
{
    int n = 0;
    bool listed = false;
    int16_t count = tb_Count1Resources((int32_t)T("open"));
    for (int16_t i = 1; i <= count; i++) {
        gaddr h = get1_ind(T("open"), i);
        if (!open_valid(h))
            continue;
        listed = true;
        for (int16_t k = 0; k < (int16_t)rd16(rd32(h) + 6); k++)
            add_type(types, &n, max, rd32(rd32(h) + 8 + 4u * (uint32_t)k));
    }
    count = listed ? 0 : tb_Count1Resources((int32_t)T("FREF"));
    for (int16_t i = 1; i <= count; i++) {
        gaddr h = get1_ind(T("FREF"), i);
        if (!h || !rd32(h) || tb_GetHandleSize(h) < 4)
            continue;
        uint32_t type = rd32(rd32(h));
        if (type != T("APPL"))
            add_type(types, &n, max, type);
    }
    return n;
}

static int app_types(gaddr spec, uint32_t *types, int max)
{
    int16_t before = tb_CurResFile();
    int maps = chain_length();
    int16_t rn = tb_FSpOpenResFile(spec, 1);
    int n = 0;
    if (rn >= 0) {
        bool opened = chain_length() > maps;
        tb_UseResFile(rn);
        n = current_types(types, max);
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

/* What the translations' formats are called when no application of the
 * creator says (the choice dialog's lines). */
static const struct {
    const char *type, *kind;
} known_kinds[] = {
    { "TEXT", "text" }, { "ttro", "read-only text" }, { "RTF ", "RTF document" },
    { "PICT", "PICT picture" }, { "JPEG", "JPEG picture" }, { "PNGf", "PNG picture" }, { "GIFf", "GIF picture" },
    { "TIFF", "TIFF picture" }, { "BMPp", "BMP picture" }, { "BMPf", "BMP picture" }, { "8BPS", "Photoshop picture" },
    { "jp2 ", "JPEG 2000 picture" }, { "WDBN", "Microsoft Word document" }, { "W6BN", "Microsoft Word 6 document" },
    { "W8BN", "Microsoft Word 97-2004 document" }, { "WXBN", "Microsoft Word document" },
    { "ODT ", "OpenDocument text" }, { "CWWP", "ClarisWorks word processing" }, { "MWPd", "MacWrite Pro document" },
    { "MWII", "MacWrite II document" }, { "WORD", "MacWrite document" }, { "XLS ", "Microsoft Excel worksheet" },
};

/* A document's kind as the Finder says it (GetDocumentKindString). */
static void kind_of(int16_t vref, uint32_t type, uint32_t creator, char *kind, size_t max)
{
    snprintf(kind, max, "document");
    if (type == T("APPL")) {
        snprintf(kind, max, "application program");
        return;
    }
    gaddr spec = tb_NewPtr(FSSpec_SIZEOF, true, true);
    if (spec && find_app(vref, creator, spec) == noErr) {
        char name[64];
        rest_pstr_get(spec + 6, name, sizeof name - 10);
        if (!app_kind(spec, type, kind, max))
            snprintf(kind, max, "%s document", name);
    }
    if (spec)
        tb_DisposePtr(spec);
}

/* ---- The choice of a translation ---- */

/* One way to open a document: an application (or none, for a list of
 * types given) and the translation that makes the document its type. */
typedef struct {
    xpath p;
    char app[64];
    char path[1024]; /* the application's host file, when one was chosen among all */
} choice;

/* The dialog Easy Open showed: the document, then each way (the
 * application, what the document becomes and by whose translator), the
 * first chosen; Open (1) or Cancel (2).  One way is taken without
 * asking.  The index chosen, or -1 for Cancel. */
static int ask_choice(const char *docname, const choice *c, int n)
{
    if (n <= 0)
        return -1;
    if (n == 1 || always_pick)
        return 0;
    if (n > 12)
        n = 12;
    uint8_t buf[4096];
    size_t at = 2;
    int count = 0;
    int width = 400, height = 80 + n * 20 + 40;
    #define ITEM(t, l, b, r, kind, text)                                                                               \
        do {                                                                                                           \
            size_t len = strlen(text) > 200 ? 200 : strlen(text);                                                      \
            memset(buf + at, 0, 4);                                                                                    \
            int16_t rc[4] = { (int16_t)(t), (int16_t)(l), (int16_t)(b), (int16_t)(r) };                                \
            for (int q = 0; q < 4; q++) {                                                                              \
                buf[at + 4 + q * 2] = (uint8_t)((uint16_t)rc[q] >> 8);                                                 \
                buf[at + 5 + q * 2] = (uint8_t)rc[q];                                                                  \
            }                                                                                                          \
            buf[at + 12] = (uint8_t)(kind);                                                                            \
            buf[at + 13] = (uint8_t)len;                                                                               \
            memcpy(buf + at + 14, text, len);                                                                          \
            at += 14 + len + (len & 1);                                                                                \
            count++;                                                                                                   \
        } while (0)
    ITEM(height - 30, width - 80, height - 10, width - 10, 4, "Open");
    ITEM(height - 30, width - 160, height - 10, width - 90, 4, "Cancel");
    char prompt[256];
    if (c[0].app[0])
        snprintf(prompt, sizeof prompt, "Choose how to open \xD2%s\xD3: the application to open it with, and the "
                                        "translation that makes it a document it opens.", docname);
    else
        snprintf(prompt, sizeof prompt, "Choose what to translate \xD2%s\xD3 into:", docname);
    ITEM(10, 10, 58, width - 10, 8 | 0x80, prompt);
    for (int i = 0; i < n; i++) {
        char line[256], kind[64];
        uint32_t t = dst_type(&c[i].p.dst);
        kind_of(0, t, c[i].p.dst.creator, kind, sizeof kind);
        if (!strcmp(kind, "document")) {
            snprintf(kind, sizeof kind, "\xD4%.4s\xD5 document", (char *)&(uint32_t){ __builtin_bswap32(t) });
            for (size_t k = 0; k < sizeof known_kinds / sizeof known_kinds[0]; k++)
                if (T(known_kinds[k].type) == t)
                    snprintf(kind, sizeof kind, "%s", known_kinds[k].kind);
        }
        char via[64];
        if (!components_name(xlators[c[i].p.x].cid, via, sizeof via) || !via[0])
            snprintf(via, sizeof via, "a translator");
        if (c[i].app[0])
            snprintf(line, sizeof line, "%s: %s, by %s", c[i].app, kind, via);
        else
            snprintf(line, sizeof line, "%c%s, by %s", kind[0] >= 'a' && kind[0] <= 'z' ? kind[0] - 32 : kind[0], kind + 1, via);
        ITEM(66 + i * 20, 20, 84 + i * 20, width - 10, 6 /* ctrlItem + radCtrl */, line);
    }
    #undef ITEM
    buf[0] = (uint8_t)((count - 1) >> 8);
    buf[1] = (uint8_t)(count - 1);
    gaddr items = tb_NewHandle((int32_t)at, false, false);
    gaddr r = tb_NewPtr(8, false, true), title = tb_NewPtr(32, false, true);
    if (!items || !r || !title)
        return 0;
    gput(rd32(items), buf, (uint32_t)at);
    qrect_put(r, (qrect){ 60, 60, (int16_t)(60 + height), (int16_t)(60 + width) });
    rest_pstr_put(title, "Translation Choices", 30);
    gaddr d = tb_NewDialog(0, r, title, 1, 5 /* movableDBoxProc */, (gaddr)-1, 0, 0, items);
    tb_DisposePtr(r);
    tb_DisposePtr(title);
    if (!d)
        return 0;
    tb_SetDialogDefaultItem(d, 1);
    tb_SetDialogCancelItem(d, 2);
    gaddr kind = tb_NewPtr(2, false, true), h = tb_NewPtr(4, false, true), box = tb_NewPtr(8, false, true),
          hit = tb_NewPtr(2, false, true);
    int picked = 0;
    for (;;) {
        for (int i = 0; i < n; i++) {
            tb_GetDialogItem(d, (int16_t)(4 + i), kind, h, box);
            tb_SetControlValue(rd32(h), i == picked);
        }
        tb_ModalDialog(0, hit);
        int16_t item = (int16_t)rd16(hit);
        if (item == 1 || item == 2) {
            if (item == 2)
                picked = -1;
            break;
        }
        if (item >= 4 && item < 4 + n)
            picked = item - 4;
    }
    tb_DisposePtr(kind);
    tb_DisposePtr(h);
    tb_DisposePtr(box);
    tb_DisposePtr(hit);
    tb_DisposeDialog(d);
    return picked;
}

/* The ways into any of the types, each type's application named. */
static int paths_into(gaddr doc, const uint32_t *types, int ntypes, const char *app, choice *out, int max)
{
    xpath ps[MAX_PATHS];
    int np = doc_paths(doc, 0, ps, MAX_PATHS), n = 0;
    for (int t = 0; t < ntypes; t++)
        for (int i = 0; i < np && n < max; i++)
            if (dst_type(&ps[i].dst) == types[t]) {
                bool dup = false;
                for (int k = 0; k < n && !dup; k++)
                    dup = out[k].p.x == ps[i].x && out[k].p.dst.format == ps[i].dst.format;
                if (dup)
                    continue;
                memset(&out[n], 0, sizeof out[n]);
                out[n].p = ps[i];
                snprintf(out[n].app, sizeof out[n].app, "%s", app ? app : "");
                n++;
            }
    return n;
}

static bool type_in(uint32_t type, const uint32_t *types, int n)
{
    for (int i = 0; i < n; i++)
        if (types[i] == type || types[i] == T("****"))
            return true;
    return false;
}

/* ---- Translating ---- */

/* The translation going on (TranslationRefNum), and its progress dialog:
 * shown once it has gone on a second, with the advertisement the
 * translator gave and a bar. */
static struct {
    int32_t refnum;
    bool scrap, canceled;
    uint32_t started;
    gaddr dialog, ad;
    int16_t percent;
    char name[64];
} progress;
static int32_t next_refnum = 0x584C0000;

static void begin_progress(const char *name, bool scrap)
{
    memset(&progress, 0, sizeof progress);
    progress.refnum = ++next_refnum;
    progress.scrap = scrap;
    progress.started = tb_TickCount();
    snprintf(progress.name, sizeof progress.name, "%s", name);
}

static void end_progress(void)
{
    if (progress.dialog)
        tb_DisposeDialog(progress.dialog);
    memset(&progress, 0, sizeof progress);
}

/* The progress dialog's items: the advertisement's place (a user item), what
 * is being translated, the bar (a user item) and Cancel. */
static void show_progress(void)
{
    uint8_t buf[512];
    size_t at = 2;
    int count = 0;
    char text[128];
    if (progress.scrap)
        snprintf(text, sizeof text, "Converting the Clipboard\xC9");
    else
        snprintf(text, sizeof text, "Converting \xD2%s\xD3\xC9", progress.name);
    struct {
        int16_t r[4];
        uint8_t kind;
        const char *s;
    } items[] = {
        { { 100, 220, 120, 290 }, 4, "Cancel" },
        { { 8, 10, 52, 290 }, 0 | 0x80, "" },
        { { 58, 10, 74, 290 }, 8 | 0x80, text },
        { { 80, 10, 92, 290 }, 0 | 0x80, "" },
    };
    for (size_t i = 0; i < sizeof items / sizeof items[0]; i++) {
        size_t len = strlen(items[i].s);
        memset(buf + at, 0, 4);
        for (int q = 0; q < 4; q++) {
            buf[at + 4 + q * 2] = (uint8_t)((uint16_t)items[i].r[q] >> 8);
            buf[at + 5 + q * 2] = (uint8_t)items[i].r[q];
        }
        buf[at + 12] = items[i].kind;
        buf[at + 13] = (uint8_t)len;
        memcpy(buf + at + 14, items[i].s, len);
        at += 14 + len + (len & 1);
        count++;
    }
    buf[0] = 0;
    buf[1] = (uint8_t)(count - 1);
    gaddr h = tb_NewHandle((int32_t)at, false, false), r = tb_NewPtr(8, false, true);
    if (!h || !r)
        return;
    gput(rd32(h), buf, (uint32_t)at);
    qrect_put(r, (qrect){ 80, 100, 210, 400 });
    progress.dialog = tb_NewDialog(0, r, 0, 1, 1 /* dBoxProc */, (gaddr)-1, 0, 0, h);
    tb_DisposePtr(r);
}

static void draw_progress(void)
{
    gaddr d = progress.dialog;
    gaddr saved = tb_NewPtr(4, false, true), kind = tb_NewPtr(2, false, true), h = tb_NewPtr(4, false, true),
          box = tb_NewPtr(8, false, true);
    tb_GetPort(saved);
    tb_SetPort(d);
    tb_DrawDialog(d);
    if (progress.ad && rd32(progress.ad)) {
        tb_GetDialogItem(d, 2, kind, h, box);
        tb_DrawPicture(progress.ad, box);
    }
    tb_GetDialogItem(d, 4, kind, h, box);
    tb_FrameRect(box);
    qrect q = qrect_get(box);
    q.left = (int16_t)(q.left + 1);
    q.top = (int16_t)(q.top + 1);
    q.bottom = (int16_t)(q.bottom - 1);
    int16_t right = (int16_t)(q.right - 1);
    q.right = (int16_t)(q.left + (right - q.left) * (progress.percent < 0 ? 0 : progress.percent > 100 ? 100 : progress.percent) / 100);
    qrect_put(box, q);
    tb_PaintRect(box);
    tb_SetPort(rd32(saved));
    tb_DisposePtr(saved);
    tb_DisposePtr(kind);
    tb_DisposePtr(h);
    tb_DisposePtr(box);
}

/* The user's Cancel (the button, or Command-period) since the last look. */
static void check_cancel(void)
{
    gaddr ev = tb_NewPtr(16, false, true), which = tb_NewPtr(4, false, true), item = tb_NewPtr(2, false, true);
    while (ev && tb_GetNextEvent(0x000A /* mouseDown, keyDown */, ev)) {
        int16_t what = (int16_t)rd16(ev);
        if (what == 3 && (rd16(ev + 14) & 0x0100) && (rd32(ev + 2) & 0xFF) == '.')
            progress.canceled = true;
        else if (what == 1 && tb_IsDialogEvent(ev) && tb_DialogSelect(ev, which, item) && rd32(which) == progress.dialog &&
                 rd16(item) == 1)
            progress.canceled = true;
    }
    if (ev)
        tb_DisposePtr(ev);
    tb_DisposePtr(which);
    tb_DisposePtr(item);
}

/* SetTranslationAdvertisement(refNum, advertisement): the picture at the
 * top of the progress dialog. */
int16_t tb_SetTranslationAdvertisement(int32_t refNum, gaddr advertisement)
{
    if (!progress.refnum || refNum != progress.refnum)
        return paramErr;
    progress.ad = advertisement;
    if (progress.dialog)
        draw_progress();
    return noErr;
}

/* UpdateTranslationProgress(refNum, percentDone, &canceled): the bar, and
 * whether the user cancelled. */
int16_t tb_UpdateTranslationProgress(int32_t refNum, int16_t percentDone, gaddr canceled)
{
    if (canceled)
        wr8(canceled, 0);
    if (!progress.refnum || refNum != progress.refnum)
        return paramErr;
    progress.percent = percentDone;
    if (!progress.dialog && tb_TickCount() - progress.started >= 60 && percentDone < 90)
        show_progress();
    if (progress.dialog) {
        draw_progress();
        check_cancel();
    }
    if (canceled)
        wr8(canceled, progress.canceled);
    return noErr;
}

static bool host_path_of(gaddr spec, char *out, size_t n)
{
    return fm_resolve((int16_t)rd16(spec + FSSpec_vRefNum_off), (int32_t)rd32(spec + FSSpec_parID_off),
                      spec + FSSpec_name_off, out, n) == noErr;
}

/* The destination, made as the translation says (type, creator, a
 * resource fork if it needs one).  A file there already is used if it is
 * empty (a program that made it before asking for the translation), else
 * dupFNErr.  *made: whether it is ours to delete when the translation
 * fails. */
static int16_t make_dest(gaddr dst, const tspec *d, uint32_t creator, bool *made)
{
    *made = false;
    uint32_t type = dst_type(d);
    if (!creator)
        creator = d->creator ? d->creator : T("????");
    int16_t err = tb_FSpCreate(dst, (int32_t)creator, (int32_t)type, 0);
    if (err == dupFNErr) {
        char path[1024];
        gaddr info = tb_NewPtr(16, false, true);
        uint8_t *data;
        size_t len = 1;
        if (host_path_of(dst, path, sizeof path) && fm_read_data(path, &data, &len) == noErr)
            bb_free(data);
        if (len || !info || tb_FSpGetFInfo(dst, info)) {
            if (info)
                tb_DisposePtr(info);
            return dupFNErr;
        }
        wr32(info, type);
        wr32(info + 4, creator);
        tb_FSpSetFInfo(dst, info);
        tb_DisposePtr(info);
    } else if (err) {
        return err;
    } else {
        *made = true;
    }
    if (d->flags & taDstDocNeedsResourceFork) {
        tb_FSpCreateResFile(dst, (int32_t)creator, (int32_t)type, 0);
        set_res_err(noErr);
    }
    return noErr;
}

/* One translation: the translator's DoTranslateFile into a destination
 * made for it (creator 0: the translation's). */
static int16_t translate(gaddr src, gaddr dst, int x, const tspec *s, const tspec *d, uint32_t creator)
{
    bool made;
    int16_t err = make_dest(dst, d, creator, &made);
    if (err)
        return err;
    char name[64];
    rest_pstr_get(src + FSSpec_name_off, name, sizeof name);
    begin_progress(name, false);
    int32_t refnum = progress.refnum;
    uint32_t ci = xopen(x);
    int32_t r = ci ? xcall(ci, kTranslateTranslateFile, 7,
                           (uint32_t[]){ (uint32_t)refnum, src, s->format, (uint32_t)s->hint, dst, d->format,
                                         (uint32_t)d->hint })
                   : badTranslationSpecErr;
    if (ci)
        components_close(ci);
    if (!r && progress.canceled)
        r = userCanceledErr;
    end_progress();
    LOGF(LOG_TRAPS, "  TranslateFile '%.4s' -> '%.4s': %d\n", (char *)&(uint32_t){ __builtin_bswap32(s->format) },
         (char *)&(uint32_t){ __builtin_bswap32(d->format) }, (int)r);
    if (r && made)
        tb_FSpDelete(dst);
    return (int16_t)r;
}

/* The name for a translated copy: "Name (Converted)", "Name (Converted
 * 2)" ... (Easy Open's), or the translator's own when it makes one
 * (kTranslatorCanGenerateFilename), in the document's folder, else the
 * Temporary Items folder when that can't be written. */
static bool converted_spec(gaddr doc, int x, const tspec *d, gaddr out)
{
    char base[64], dir[1024], path[1024];
    rest_pstr_get(doc + FSSpec_name_off, base, sizeof base);
    int16_t vref = (int16_t)rd16(doc + FSSpec_vRefNum_off);
    int32_t parent = (int32_t)rd32(doc + FSSpec_parID_off);
    bool here = host_path_of(doc, path, sizeof path);
    if (here) {
        snprintf(dir, sizeof dir, "%s", path);
        char *slash = strrchr(dir, '/');
        if (slash)
            *slash = 0;
        here = fm_writable(dir);
    }
    if (!here) {
        gaddr vp = tb_NewPtr(8, false, true);
        if (!vp || tb_FindFolder(-1, (int32_t)T("temp"), 1, vp, vp + 2)) {
            if (vp)
                tb_DisposePtr(vp);
            return false;
        }
        vref = (int16_t)rd16(vp);
        parent = (int32_t)rd32(vp + 2);
        tb_DisposePtr(vp);
    }
    gaddr name = tb_NewPtr(64, false, true);
    if (!name)
        return false;
    bool named = false;
    if (xlators[x].cflags & kTranslatorCanGenerateFilename) {
        gaddr spec = tb_NewPtr(FSSpec_SIZEOF, false, true);
        if (spec) {
            gmemcpy(spec, doc, FSSpec_SIZEOF);
            uint32_t ci = xopen(x);
            if (ci && !xcall(ci, kTranslateGetTranslatedFilename, 3, (uint32_t[]){ d->format, (uint32_t)d->hint, spec }) &&
                rd8(spec + FSSpec_name_off)) {
                rest_pstr_get(spec + FSSpec_name_off, base, sizeof base);
                named = true;
            }
            if (ci)
                components_close(ci);
            tb_DisposePtr(spec);
        }
    }
    for (int k = 1; k < 100; k++) {
        char s[96];
        if (named && k == 1)
            snprintf(s, sizeof s, "%s", base);
        else {
            char suffix[24];
            snprintf(suffix, sizeof suffix, k == 1 ? " (Converted)" : " (Converted %d)", k);
            size_t keep = strlen(base) + strlen(suffix) > 31 ? 31 - strlen(suffix) : strlen(base);
            snprintf(s, sizeof s, "%.*s%s", (int)keep, base, suffix);
        }
        rest_pstr_put(name, s, 31);
        int16_t err = tb_FSMakeFSSpec(vref, parent, name, out);
        if (err == fnfErr) {
            tb_DisposePtr(name);
            return true;
        }
        if (err && err != noErr)
            break;
    }
    tb_DisposePtr(name);
    return false;
}

/* Open a document as one of these types (an application's, Standard
 * File's list): translated beside it when it isn't one of them and a
 * translator can make it one (the user choosing when there are several
 * ways), into out.  False when it is of them already, can't be made one,
 * or the user cancelled (*err says which: noErr, noTranslationPathErr,
 * userCanceledErr or the translation's). */
static bool open_as(gaddr doc, const uint32_t *types, int ntypes, const char *app, uint32_t creator, gaddr out,
                    int16_t *err)
{
    uint32_t type, dcreator;
    *err = doc_info(doc, &type, &dcreator);
    if (*err || type_in(type, types, ntypes))
        return false;
    choice *c = bb_calloc(MAX_PATHS, sizeof *c, BB_BYTES);
    int n = paths_into(doc, types, ntypes, app, c, MAX_PATHS);
    char docname[64];
    rest_pstr_get(doc + FSSpec_name_off, docname, sizeof docname);
    int k = n ? ask_choice(docname, c, n) : -1;
    *err = !n ? noTranslationPathErr : k < 0 ? userCanceledErr : noErr;
    if (k >= 0) {
        if (!converted_spec(doc, c[k].p.x, &c[k].p.dst, out))
            *err = dupFNErr;
        else
            *err = translate(doc, out, c[k].p.x, &c[k].p.src, &c[k].p.dst, creator);
    }
    bb_free(c);
    return k >= 0 && !*err;
}

/* For Standard File: a document the user chose among those offered for
 * the program's types, translated when it is of another (host paths). */
bool xlat_open_chosen(const char *path, const uint32_t *types, int ntypes, char *out, size_t outsize)
{
    if (!g_cpu || ntypes <= 0 || !types)
        return false;
    gaddr doc = tb_NewPtr(FSSpec_SIZEOF, false, true), conv = tb_NewPtr(FSSpec_SIZEOF, false, true);
    bool done = false;
    int16_t err;
    if (doc && conv) {
        fm_spec_for_path(path, doc);
        done = open_as(doc, types, ntypes, NULL, 0, conv, &err) &&
               host_path_of(conv, out, outsize);
    }
    if (doc)
        tb_DisposePtr(doc);
    if (conv)
        tb_DisposePtr(conv);
    return done;
}

/* The types Standard File offers for a program's list: the list and the
 * types translators make into them, at most max. */
int xlat_extend_types(const uint32_t *types, int ntypes, uint32_t *out, int max)
{
    int n = 0;
    for (int i = 0; i < ntypes && n < max; i++)
        add_type(out, &n, max, types[i]);
    if (!g_cpu)
        return n;
    refresh();
    for (int g = 0; g < ngroups; g++) {
        if (groups[g].scrap || !alive(groups[g].xlator))
            continue;
        bool into = false;
        for (int i = 0; i < groups[g].ndst && !into; i++)
            into = type_in(dst_type(&specs[groups[g].dst + i]), types, ntypes);
        for (int i = 0; into && i < groups[g].nsrc; i++) {
            const tspec *s = &specs[groups[g].src + i];
            add_type(out, &n, max, s->type ? s->type : s->format);
        }
    }
    return n;
}

/* An Open Documents event from outside for this program: each document of
 * a type it doesn't open, translated for it when that can be done (the
 * user choosing when there are several ways).  The event's list is
 * changed in place. */
void xlat_open_event(gaddr evt)
{
    if (!g_cpu || !evt || g_is_finder)
        return;
    uint32_t types[kMaxTypes];
    int16_t before = tb_CurResFile(), app = (int16_t)rd16(LM_CurApRefNum);
    if (app <= 0)
        return;
    tb_UseResFile(app);
    int ntypes = current_types(types, kMaxTypes);
    if (before)
        tb_UseResFile(before);
    set_res_err(noErr);
    /* '****' alone: it opens anything.  Beside types of its own (SimpleText's
     * FREFs, so the Finder lets any document be dropped on it), only those
     * are what it opens. */
    int own = 0;
    for (int i = 0; i < ntypes; i++)
        if (types[i] != T("****"))
            types[own++] = types[i];
    ntypes = own;
    if (!ntypes)
        return;
    gaddr list = tb_NewPtr(AEDesc_SIZEOF, false, true), count = tb_NewPtr(4, false, true),
          spec = tb_NewPtr(FSSpec_SIZEOF, false, true), conv = tb_NewPtr(FSSpec_SIZEOF, false, true),
          kw = tb_NewPtr(4, false, true), ty = tb_NewPtr(4, false, true), sz = tb_NewPtr(4, false, true);
    char name[64];
    rest_pstr_get(LM_CurApName, name, sizeof name);
    bool changed = false;
    if (list && count && spec && conv && kw && ty && sz &&
        tb_AEGetParamDesc(evt, (int32_t)T("----"), (int32_t)T("list"), list) == noErr) {
        if (tb_AECountItems(list, count) == noErr)
            for (int32_t i = 1; i <= (int32_t)rd32(count); i++) {
                int16_t err;
                if (tb_AEGetNthPtr(list, i, (int32_t)T("fss "), kw, ty, spec, FSSpec_SIZEOF, sz) == noErr &&
                    open_as(spec, types, ntypes, name, 0, conv, &err)) {
                    tb_AEPutPtr(list, i, (int32_t)T("fss "), conv, FSSpec_SIZEOF);
                    changed = true;
                }
            }
        if (changed)
            tb_AEPutParamDesc(evt, (int32_t)T("----"), list);
        tb_AEDisposeDesc(list);
    }
    gaddr ps[] = { list, count, spec, conv, kw, ty, sz };
    for (size_t i = 0; i < sizeof ps / sizeof ps[0]; i++)
        if (ps[i])
            tb_DisposePtr(ps[i]);
}

/* A document whose own application is missing (the Finder's open): the
 * applications there are and what each opens, the ways of making the
 * document one of those, and the one the user picks; the translated
 * document and its application (host paths). */
int16_t xlat_open_without_app(const char *doc_path, char *app, size_t appsize, char *out, size_t outsize)
{
    if (!g_cpu)
        return noTranslationPathErr;
    gaddr doc = tb_NewPtr(FSSpec_SIZEOF, false, true), aspec = tb_NewPtr(FSSpec_SIZEOF, false, true),
          conv = tb_NewPtr(FSSpec_SIZEOF, false, true);
    choice *c = bb_calloc(MAX_PATHS, sizeof *c, BB_BYTES);
    int n = 0;
    int16_t err = noTranslationPathErr;
    if (doc && aspec && conv) {
        fm_spec_for_path(doc_path, doc);
        xpath ps[MAX_PATHS];
        int np = doc_paths(doc, 0, ps, MAX_PATHS);
        char path[1024];
        uint32_t creator;
        for (int a = 0; np && n < MAX_PATHS && a < 400 && fm_appl_at(a, path, sizeof path, &creator); a++) {
            if (!fm_host_exists(path))
                continue;
            fm_spec_for_path(path, aspec);
            uint32_t types[kMaxTypes];
            int nt = app_types(aspec, types, kMaxTypes);
            for (int i = 0; i < np && n < MAX_PATHS; i++) {
                if (!type_in(dst_type(&ps[i].dst), types, nt) || type_in(T("****"), types, nt))
                    continue;
                bool dup = false;
                for (int k = 0; k < n && !dup; k++)
                    dup = !strcmp(c[k].path, path) && c[k].p.x == ps[i].x && c[k].p.dst.format == ps[i].dst.format;
                if (dup)
                    continue;
                c[n].p = ps[i];
                rest_pstr_get(aspec + FSSpec_name_off, c[n].app, sizeof c[n].app);
                snprintf(c[n].path, sizeof c[n].path, "%s", path);
                c[n].p.dst.creator = creator;
                n++;
            }
        }
        char docname[64];
        rest_pstr_get(doc + FSSpec_name_off, docname, sizeof docname);
        int k = n ? ask_choice(docname, c, n) : -1;
        err = !n ? noTranslationPathErr : k < 0 ? userCanceledErr : noErr;
        if (k >= 0) {
            err = converted_spec(doc, c[k].p.x, &c[k].p.dst, conv)
                      ? translate(doc, conv, c[k].p.x, &c[k].p.src, &c[k].p.dst, c[k].p.dst.creator)
                      : dupFNErr;
            if (!err && host_path_of(conv, out, outsize) && strlen(c[k].path) < appsize)
                strcpy(app, c[k].path);
            else if (!err)
                err = -37; /* bdNamErr */
        }
    }
    bb_free(c);
    gaddr ps[] = { doc, aspec, conv };
    for (size_t i = 0; i < 3; i++)
        if (ps[i])
            tb_DisposePtr(ps[i]);
    return err;
}

/* ---- The calls ---- */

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
 * with those the translators make into them (at most a TypesBlock's). */
int16_t tb_ExtendFileTypeList(gaddr originalTypeList, int16_t numberOriginalTypes, gaddr extendedTypeList,
                              gaddr numberExtendedTypes)
{
    if (numberOriginalTypes < 0 || (numberOriginalTypes && !originalTypeList) || !extendedTypeList)
        return paramErr;
    uint32_t in[kMaxTypes], out[kMaxTypes];
    int n = numberOriginalTypes > kMaxTypes ? kMaxTypes : numberOriginalTypes;
    for (int i = 0; i < n; i++)
        in[i] = rd32(originalTypeList + 4u * (uint32_t)i);
    int m = xlat_extend_types(in, n, out, kMaxTypes);
    for (int i = 0; i < m; i++)
        wr32(extendedTypeList + 4u * (uint32_t)i, out[i]);
    if (numberExtendedTypes)
        wr16(numberExtendedTypes, (uint16_t)m);
    return noErr;
}

/* CanDocBeOpened(document, appVRefNumHint, appSignature, nativeTypes,
 * onlyNative, *howToOpen, *howToTranslate): domNative when the application
 * (its native types: those given, else its own) opens the document's
 * type, domWildcard when it opens any ('****'), domTranslateFirst with the
 * way when a translator makes the document one it opens (unless only its
 * own types are asked about), else domCannot. */
int16_t tb_CanDocBeOpened(gaddr targetDocument, int16_t appVRefNumHint, int32_t appSignature, gaddr nativeTypes,
                          int8_t onlyNative, gaddr howToOpen, gaddr howToTranslate)
{
    if (!targetDocument || !howToOpen)
        return paramErr;
    clear_spec(howToTranslate);
    uint32_t type, creator;
    int16_t err = doc_info(targetDocument, &type, &creator);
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
        if (types[i] == type) {
            wr16(howToOpen, domNative);
            return noErr;
        }
    for (int i = 0; i < n; i++)
        if (types[i] == T("****")) {
            wr16(howToOpen, domWildcard);
            return noErr;
        }
    if (!onlyNative && n) {
        choice c[1];
        if (paths_into(targetDocument, types, n, NULL, c, 1)) {
            wr16(howToOpen, domTranslateFirst);
            put_path(howToTranslate, &c[0].p);
        }
    }
    return noErr;
}

/* GetFileTranslationPaths(source, dstDocType, max, results): the ways to
 * translate the document into the type (0: any), at most max of them in
 * the buffer; the number (all of them, with no buffer or max). */
int16_t tb_GetFileTranslationPaths(gaddr srcDocument, int32_t dstDocType, uint16_t maxResultCount, gaddr resultBuffer)
{
    if (!srcDocument)
        return paramErr;
    xpath ps[MAX_PATHS];
    int n = doc_paths(srcDocument, (uint32_t)dstDocType, ps, MAX_PATHS);
    if (!resultBuffer || !maxResultCount)
        return (int16_t)n;
    if (n > maxResultCount)
        n = maxResultCount;
    for (int i = 0; i < n; i++)
        put_path(resultBuffer + (uint32_t)i * kFileTranslationSpecSize, &ps[i]);
    return (int16_t)n;
}

/* GetPathFromTranslationDialog(document, application, typeList, *howToOpen,
 * *howToTranslate): how to open the document in the application (or as
 * one of the types: a TypesBlock, zero-ended), the user choosing among
 * the ways when there are several: domNative when it needs no
 * translation; userCanceledErr, or noTranslationPathErr when there is no
 * way. */
int16_t tb_GetPathFromTranslationDialog(gaddr theDocument, gaddr theApplication, gaddr typeList, gaddr howToOpen,
                                        gaddr howToTranslate)
{
    if (howToOpen)
        wr16(howToOpen, domCannot);
    clear_spec(howToTranslate);
    if (!theDocument)
        return paramErr;
    uint32_t types[kMaxTypes], type, creator;
    int n = 0;
    char app[64] = "";
    if (typeList)
        for (; n < kMaxTypes && rd32(typeList + 4u * (uint32_t)n); n++)
            types[n] = rd32(typeList + 4u * (uint32_t)n);
    if (theApplication) {
        rest_pstr_get(theApplication + FSSpec_name_off, app, sizeof app);
        if (!n)
            n = app_types(theApplication, types, kMaxTypes);
    }
    int16_t err = doc_info(theDocument, &type, &creator);
    if (err)
        return err;
    if (type_in(type, types, n)) {
        if (howToOpen)
            wr16(howToOpen, domNative);
        return noErr;
    }
    choice *c = bb_calloc(MAX_PATHS, sizeof *c, BB_BYTES);
    int np = paths_into(theDocument, types, n, app[0] ? app : NULL, c, MAX_PATHS);
    char docname[64];
    rest_pstr_get(theDocument + FSSpec_name_off, docname, sizeof docname);
    int k = np ? ask_choice(docname, c, np) : -1;
    err = !np ? noTranslationPathErr : k < 0 ? userCanceledErr : noErr;
    if (k >= 0) {
        if (howToOpen)
            wr16(howToOpen, domTranslateFirst);
        put_path(howToTranslate, &c[k].p);
    }
    bb_free(c);
    return err;
}

/* TranslateFile(source, destination, howToTranslate): the translation the
 * spec names, into a destination the Translation Manager makes. */
int16_t tb_TranslateFile(gaddr sourceDocument, gaddr destinationDocument, gaddr howToTranslate)
{
    if (!sourceDocument || !destinationDocument || !howToTranslate)
        return paramErr;
    int x = spec_xlator(howToTranslate);
    if (x < 0)
        return badTranslationSpecErr;
    tspec s = get_tspec(howToTranslate + 8), d = get_tspec(howToTranslate + 8 + kFileTypeSpecSize);
    return translate(sourceDocument, destinationDocument, x, &s, &d, 0);
}

/* GetTranslationExtensionName(spec, name): of the extension that does it. */
int16_t tb_GetTranslationExtensionName(gaddr translationMethod, gaddr extensionName)
{
    if (extensionName)
        wr8(extensionName, 0);
    if (!translationMethod || !extensionName)
        return paramErr;
    int x = spec_xlator(translationMethod);
    if (x < 0)
        return badTranslationSpecErr;
    char name[64];
    components_name(xlators[x].cid, name, sizeof name);
    rest_pstr_put(extensionName, name, 31);
    return noErr;
}

/* GetDocumentKindString(vRefNum, docType, docCreator, kindString): as the
 * Finder says it: "application program", the string the creator's
 * application gives the type in its 'kind' resources, "<application>
 * document" for a creator that has an application, else "document". */
int16_t tb_GetDocumentKindString(int16_t docVRefNum, int32_t docType, int32_t docCreator, gaddr kindString)
{
    if (!kindString)
        return paramErr;
    char kind[64];
    kind_of(docVRefNum, (uint32_t)docType, (uint32_t)docCreator, kind, sizeof kind);
    rest_pstr_put(kindString, kind, 62);
    return noErr;
}

/* ---- Scraps ---- */

/* Where a scrap translation's source comes from: a GetScrapDataProcPtr of
 * the program's (OSErr (ScrapType, Handle, refCon)), or the scrap itself. */
typedef int16_t (*scrap_source)(uint32_t format, gaddr h, void *ctx);

typedef struct {
    gaddr proc, refcon;
} guest_getter;

static int16_t from_getter(uint32_t format, gaddr h, void *ctx)
{
    const guest_getter *g = ctx;
    uint32_t args[3] = { format, h, g->refcon };
    return (int16_t)aem_call_proc(g->proc, 0x00000FE0, args, 3);
}

/* A scrap in the format asked for: from the source if it has it, else
 * from what it has that a scrap translator makes into it. */
static int16_t scrap_translate(scrap_source get, void *ctx, uint32_t want, gaddr dest, bool direct)
{
    if (direct && get(want, dest, ctx) == noErr)
        return noErr;
    refresh();
    gaddr src = tb_NewHandle(0, false, true);
    if (!src)
        return memFullErr;
    int32_t r = noTranslationPathErr;
    for (int g = 0; g < ngroups && r == noTranslationPathErr; g++) {
        if (!groups[g].scrap || !alive(groups[g].xlator))
            continue;
        const tspec *d = NULL;
        for (int i = 0; i < groups[g].ndst && !d; i++)
            if (specs[groups[g].dst + i].format == want)
                d = &specs[groups[g].dst + i];
        if (!d)
            continue;
        for (int i = 0; i < groups[g].nsrc && r == noTranslationPathErr; i++) {
            const tspec *s = &specs[groups[g].src + i];
            if (s->format == want)
                continue;
            tb_SetHandleSize(src, 0);
            if (get(s->format, src, ctx) != noErr || !rd32(src))
                continue;
            int x = groups[g].xlator;
            uint32_t ci = xopen(x);
            if (!ci)
                continue;
            begin_progress("", true);
            int32_t refnum = progress.refnum;
            tb_HLock(src);
            tb_SetHandleSize(dest, 0);
            r = xcall(ci, kTranslateTranslateScrap, 8,
                      (uint32_t[]){ (uint32_t)refnum, rd32(src), (uint32_t)tb_GetHandleSize(src), s->format,
                                    (uint32_t)s->hint, dest, d->format, (uint32_t)d->hint });
            tb_HUnlock(src);
            if (!r && progress.canceled)
                r = userCanceledErr;
            end_progress();
            components_close(ci);
            LOGF(LOG_TRAPS, "  TranslateScrap '%.4s' -> '%.4s': %d\n",
                 (char *)&(uint32_t){ __builtin_bswap32(s->format) }, (char *)&(uint32_t){ __builtin_bswap32(want) },
                 (int)r);
            if (r && r != userCanceledErr)
                r = noTranslationPathErr; /* another translator may do it */
        }
    }
    tb_DisposeHandle(src);
    return (int16_t)r;
}

/* TranslateScrap(sourceDataGetter, refCon, destinationFormat, destinationData,
 * progressDialogID): the format asked of the getter, which (OSErr
 * (ScrapType, Handle, refCon)) fills the handle if it has it; else what
 * it has in a format a scrap translator makes into the one asked for,
 * translated. */
int16_t tb_TranslateScrap(gaddr sourceDataGetter, gaddr sourceDataGetterRefCon, int32_t destinationFormat,
                          gaddr destinationData, int16_t progressDialogID)
{
    (void)progressDialogID;
    if (!sourceDataGetter || !destinationData)
        return paramErr;
    guest_getter g = { sourceDataGetter, sourceDataGetterRefCon };
    return scrap_translate(from_getter, &g, (uint32_t)destinationFormat, destinationData, true);
}

/* GetScrap of a type the scrap lacks (scrap.c): what a scrap translator
 * makes of what it has, kept until the scrap changes (programs ask the
 * same many times, with no handle, to enable Paste).  Only a translation
 * extension's: none of the host's translates scraps (the host's clipboard
 * gives text and pictures already).  The length, or noTypeErr. */
static struct {
    int16_t count;
    uint32_t type;
    gaddr data;
    bool valid;
} scrap_cache;

static void scrap_cache_reset(void) { memset(&scrap_cache, 0, sizeof scrap_cache); }

int32_t scrap_entry(uint32_t type, gaddr h); /* scrap.c: GetScrap without translation */

static int16_t from_scrap(uint32_t format, gaddr h, void *ctx)
{
    (void)ctx;
    int32_t n = scrap_entry(format, h);
    return n < 0 ? (int16_t)n : noErr;
}

int32_t xlat_scrap_lookup(uint32_t type, gaddr h)
{
    if (!g_cpu)
        return noTypeErr;
    refresh();
    bool any = false;
    for (int g = 0; g < ngroups && !any; g++)
        if (groups[g].scrap && alive(groups[g].xlator))
            for (int i = 0; i < groups[g].ndst && !any; i++)
                any = specs[groups[g].dst + i].format == type;
    if (!any)
        return noTypeErr;
    int16_t count = (int16_t)rd16(LM_ScrapCount);
    if (!scrap_cache.valid || scrap_cache.count != count || scrap_cache.type != type) {
        if (scrap_cache.data)
            tb_DisposeHandle(scrap_cache.data);
        scrap_cache.data = tb_NewHandle(0, true, false);
        scrap_cache.valid = scrap_cache.data != 0;
        scrap_cache.count = count;
        scrap_cache.type = type;
        if (scrap_cache.data && scrap_translate(from_scrap, NULL, type, scrap_cache.data, false) != noErr) {
            tb_DisposeHandle(scrap_cache.data);
            scrap_cache.data = 0;
        }
    }
    if (!scrap_cache.data)
        return noTypeErr;
    int32_t n = tb_GetHandleSize(scrap_cache.data);
    if (h) {
        tb_SetHandleSize(h, n);
        if (rd16(LM_MemErr))
            return memFullErr;
        gmemcpy(rd32(h), rd32(scrap_cache.data), (uint32_t)n);
    }
    return n;
}

/* ---- Easy Open's private calls for installers ----
 * Installer VISE makes them when Gestalt says there is a Translation
 * Manager.  Easy Open kept what an application's 'open' and 'kind'
 * resources say in the desktop database, as icon records of its own
 * ('paul', 'atco'), so it knew an application's types without opening it.
 * The Translation Manager here reads them from the application whenever it
 * is asked, through the desktop database's APPL entries, so there is
 * nothing to copy: an installer's registering is done, Easy Open's
 * records aren't needed, and a database never needs rebuilding for them. */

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
