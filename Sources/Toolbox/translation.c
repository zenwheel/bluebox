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
#include <sys/stat.h>
#include <unistd.h>

#include "carbonrest.h"
#include "filemgr_internal.h"
#include "hibernate.h"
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
static int nchains; /* the two-translator ways handed out (chains, below) */
static bool scanned;          /* the folders looked through, this run */
static bool host_xlators_off; /* the host's translators not offered */
static bool always_pick;      /* choose the first way without asking (tests, scripted runs) */

void machine_set_host_translators(bool on) { host_xlators_off = !on; }
void machine_set_translation_autopick(bool on) { always_pick = on; }

static void scrap_cache_reset(void);
static void private_reset(void);

/* A new run: nothing known yet. */
void translation_reset(void)
{
    nxlators = ngroups = nspecs = nchains = 0;
    scanned = false;
    scrap_cache_reset();
    private_reset();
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

/* ---- The lists kept between runs ----
 * Easy Open kept the translators' lists in the desktop database, so a
 * startup asked only the translators that had changed.  Here they are
 * kept in a host file of the cache folder ("Translator Lists"): a line
 * for each translator file's component, with the file's and its resource
 * fork's sizes and dates, what DoGetFileTranslationList and
 * DoGetScrapTranslationList answered and the lists they gave.  A line
 * whose file has changed is asked again, and all of them after Blue Box
 * itself changes (the first line names its build: a translator that ran
 * into something since put right shouldn't keep what it said then). */

#define MAX_KEPT 96
typedef struct {
    char path[1024];
    uint32_t type, sub, manu;
    int64_t stamp[4];  /* the data fork's and the ._ file's sizes and dates */
    int32_t result[2]; /* the file and scrap lists' answers (1: not asked) */
    uint8_t *list[2];
    uint32_t len[2];
    bool power_mac; /* asked on a Power Mac: a safe-fat translator ran its PowerPC half */
} kept_list;
BB_HOST static char cache_dir[1024];
BB_HOST static kept_list *kept;
BB_HOST static int nkept;
BB_HOST static bool kept_loaded, kept_dirty, kept_bypass;
/* Documents given to a program translated for it (the translate-documents
 * setting; machine_set_translate_documents). */
BB_HOST static bool translate_given = true, translate_chosen;

void machine_set_translate_documents(bool on, bool chosen)
{
    translate_given = on;
    translate_chosen = chosen;
}

/* A program that opens any kind of document ('****') beside kinds of its
 * own, given a translated copy: what SimpleText wants, but a viewer may
 * want the file as it is (DataViz FileView), which the setting gives it.
 * Said in the log only, the translation being no fault. */
static void translated_for_wildcard(bool wildcard)
{
    if (wildcard && !translate_chosen)
        LOGF(LOG_TRAPS, "  it opens any kind of document ('****') and was given a translated copy: "
                        "bluebox set <app> translate-documents off gives it the file as it is\n");
}

static void kept_free(void)
{
    for (int i = 0; i < nkept; i++)
        for (int k = 0; k < 2; k++)
            bb_host_free(kept[i].list[k]);
    bb_host_free(kept);
    kept = NULL;
    nkept = 0;
    kept_loaded = kept_dirty = false;
}

void machine_set_translator_cache(const char *dir)
{
    kept_free();
    snprintf(cache_dir, sizeof cache_dir, "%s", dir ? dir : "");
}

static bool kept_on(void)
{
    const char *env = getenv("BLUEBOX_TRANSLATOR_CACHE");
    if (env && !strcmp(env, "0"))
        return false;
    return cache_dir[0] != 0;
}

static int64_t mtime_ns(const struct stat *st)
{
#ifdef __APPLE__
    return (int64_t)st->st_mtimespec.tv_sec * 1000000000 + st->st_mtimespec.tv_nsec;
#else
    return (int64_t)st->st_mtim.tv_sec * 1000000000 + st->st_mtim.tv_nsec;
#endif
}

/* A translator file's sizes and dates, its data fork's and its resource
 * fork's (the ._ file beside it, where the host keeps that). */
static void file_stamp(const char *path, int64_t out[4])
{
    struct stat st;
    memset(out, 0, 4 * sizeof *out);
    if (!stat(path, &st)) {
        out[0] = (int64_t)st.st_size;
        out[1] = mtime_ns(&st);
    }
    char side[1100];
    const char *slash = strrchr(path, '/');
    if (slash)
        snprintf(side, sizeof side, "%.*s/._%s", (int)(slash - path), path, slash + 1);
    else
        snprintf(side, sizeof side, "._%s", path);
    if (!stat(side, &st)) {
        out[2] = (int64_t)st.st_size;
        out[3] = mtime_ns(&st);
    }
}

static const char kept_name[] = "Translator Lists";

static uint8_t *hex_in(const char *s, uint32_t *len)
{
    *len = 0;
    if (!strcmp(s, "-"))
        return NULL;
    size_t n = strlen(s) / 2;
    uint8_t *b = bb_host_malloc(n ? n : 1);
    for (size_t i = 0; i < n; i++) {
        unsigned v;
        if (sscanf(s + 2 * i, "%2x", &v) != 1)
            break;
        b[i] = (uint8_t)v;
    }
    *len = (uint32_t)n;
    return b;
}

/* Lines of: "xlat1", type, subtype, manufacturer, the four stamps, then
 * for the file list and the scrap list its answer and its bytes in hex
 * ("-" for none), "ppc" when asked on a Power Mac (a safe-fat translator
 * answers from its PowerPC half there, with hints of its own) or empty,
 * and the file's path, separated by tabs. */
static void kept_load(void)
{
    if (kept_loaded)
        return;
    kept_loaded = true;
    char path[1100];
    snprintf(path, sizeof path, "%s/%s", cache_dir, kept_name);
    FILE *f = fopen(path, "rb");
    if (!f)
        return;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *text = size > 0 ? bb_host_malloc((size_t)size + 1) : NULL;
    if (!text || fread(text, 1, (size_t)size, f) != (size_t)size) {
        bb_host_free(text);
        fclose(f);
        return;
    }
    fclose(f);
    text[size] = 0;
    kept = bb_host_calloc(MAX_KEPT, sizeof *kept);
    char build[33], first[48];
    hb_build_id(build);
    snprintf(first, sizeof first, "build %s\n", build);
    if (strncmp(text, first, strlen(first))) {
        bb_host_free(text);
        return;
    }
    for (char *line = text + strlen(first), *next; line && *line && nkept < MAX_KEPT; line = next) {
        next = strchr(line, '\n');
        if (next)
            *next++ = 0;
        char *field[14];
        int nf = 0;
        for (char *p = line; p && nf < 14; nf++) {
            field[nf] = p;
            p = strchr(p, '\t');
            if (p)
                *p++ = 0;
        }
        if (nf != 14 || strcmp(field[0], "xlat1") || !field[13][0])
            continue;
        kept_list *k = &kept[nkept++];
        memset(k, 0, sizeof *k);
        k->type = (uint32_t)strtoul(field[1], NULL, 16);
        k->sub = (uint32_t)strtoul(field[2], NULL, 16);
        k->manu = (uint32_t)strtoul(field[3], NULL, 16);
        for (int i = 0; i < 4; i++)
            k->stamp[i] = strtoll(field[4 + i], NULL, 10);
        for (int i = 0; i < 2; i++) {
            k->result[i] = (int32_t)strtol(field[8 + 2 * i], NULL, 10);
            k->list[i] = hex_in(field[9 + 2 * i], &k->len[i]);
        }
        k->power_mac = !strcmp(field[12], "ppc");
        snprintf(k->path, sizeof k->path, "%s", field[13]);
    }
    bb_host_free(text);
}

static void kept_save(void)
{
    if (!kept_dirty || !kept_on())
        return;
    kept_dirty = false;
    char path[1100], tmp[1120];
    snprintf(path, sizeof path, "%s/%s", cache_dir, kept_name);
    snprintf(tmp, sizeof tmp, "%s.%d", path, (int)getpid());
    /* the folder, as the JIT's is made */
    char dir[1024];
    snprintf(dir, sizeof dir, "%s", cache_dir);
    for (char *p = dir + 1; *p; p++)
        if (*p == '/') {
            *p = 0;
            mkdir(dir, 0755);
            *p = '/';
        }
    mkdir(dir, 0755);
    FILE *f = fopen(tmp, "w");
    if (!f)
        return;
    char build[33];
    hb_build_id(build);
    fprintf(f, "build %s\n", build);
    for (int i = 0; i < nkept; i++) {
        const kept_list *k = &kept[i];
        fprintf(f, "xlat1\t%08X\t%08X\t%08X", k->type, k->sub, k->manu);
        for (int j = 0; j < 4; j++)
            fprintf(f, "\t%lld", (long long)k->stamp[j]);
        for (int j = 0; j < 2; j++) {
            fprintf(f, "\t%d\t", (int)k->result[j]);
            if (!k->list[j])
                fputc('-', f);
            for (uint32_t b = 0; b < k->len[j]; b++)
                fprintf(f, "%02X", k->list[j][b]);
        }
        fprintf(f, "\t%s\t%s\n", k->power_mac ? "ppc" : "", k->path);
    }
    if (fclose(f) || rename(tmp, path))
        remove(tmp);
}

/* Whether the run is a Power Mac's, where a safe-fat translator (MacLinkPlus
 * 9's) runs its PowerPC code. */
static bool power_mac(void) { return gestalt_value(fourcc("sysa"), 1) == 2; }

/* The kept lists of a translator, if its file hasn't changed since. */
static kept_list *kept_find(const char *path, uint32_t type, uint32_t sub, uint32_t manu, const int64_t stamp[4])
{
    if (!kept_on() || kept_bypass)
        return NULL;
    kept_load();
    for (int i = 0; i < nkept; i++)
        if (!strcmp(kept[i].path, path) && kept[i].type == type && kept[i].sub == sub && kept[i].manu == manu &&
            kept[i].power_mac == power_mac())
            return memcmp(kept[i].stamp, stamp, sizeof kept[i].stamp) ? NULL : &kept[i];
    return NULL;
}

static void kept_store(const char *path, uint32_t type, uint32_t sub, uint32_t manu, const int64_t stamp[4],
                       const int32_t result[2], gaddr const lists[2])
{
    if (!kept_on())
        return;
    kept_load();
    if (!kept)
        kept = bb_host_calloc(MAX_KEPT, sizeof *kept);
    kept_list *k = NULL;
    for (int i = 0; i < nkept && !k; i++)
        if (!strcmp(kept[i].path, path) && kept[i].type == type && kept[i].sub == sub && kept[i].manu == manu &&
            kept[i].power_mac == power_mac())
            k = &kept[i];
    if (!k) {
        if (nkept >= MAX_KEPT)
            return;
        k = &kept[nkept++];
    }
    for (int j = 0; j < 2; j++)
        bb_host_free(k->list[j]);
    memset(k, 0, sizeof *k);
    snprintf(k->path, sizeof k->path, "%s", path);
    k->type = type;
    k->sub = sub;
    k->manu = manu;
    k->power_mac = power_mac();
    memcpy(k->stamp, stamp, sizeof k->stamp);
    for (int j = 0; j < 2; j++) {
        k->result[j] = result[j];
        gaddr h = lists[j];
        uint32_t len = h && rd32(h) && !result[j] ? (uint32_t)tb_GetHandleSize(h) : 0;
        if (len) {
            k->list[j] = bb_host_malloc(len);
            gget(k->list[j], rd32(h), len);
            k->len[j] = len;
        }
    }
    kept_dirty = true;
}

/* A translator's lists, asked of it once (or kept from an earlier run
 * when its file hasn't changed): a handle with an empty list in it (a
 * modDate of 0, so a translator comparing it with its own always fills
 * it). */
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
    char path[1024];
    int64_t stamp[4];
    bool from_file = components_path(cid, path, sizeof path);
    if (from_file)
        file_stamp(path, stamp);
    kept_list *k = from_file ? kept_find(path, type, sub, manu, stamp) : NULL;
    if (k) {
        for (int scrap = 0; scrap < 2; scrap++) {
            if (k->result[scrap] || !k->list[scrap])
                continue;
            gaddr h = tb_NewHandle((int32_t)k->len[scrap], false, true);
            if (!h)
                break;
            gput(rd32(h), k->list[scrap], k->len[scrap]);
            read_list(x, h, scrap);
            tb_DisposeHandle(h);
        }
        LOGF(LOG_TRAPS, "  translator '%.4s': lists kept from an earlier run\n",
             (char *)&(uint32_t){ __builtin_bswap32(manu) });
        return;
    }
    uint32_t ci = xopen(x);
    if (!ci)
        return;
    uint32_t f = xlators[x].cflags & (kSupportsFileTranslation | kSupportsScrapTranslation);
    int32_t result[2] = { 1, 1 };
    gaddr lists[2] = { 0, 0 };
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
        if (getenv("BLUEBOX_XLAT_DUMP") && !r) {
            uint32_t n = (uint32_t)tb_GetHandleSize(h);
            for (uint32_t i = 0; i < n; i += 4)
                fprintf(stderr, "%08X%c", rd32(rd32(h) + i), (i / 4) % 8 == 7 ? '\n' : ' ');
            fprintf(stderr, "\n");
        }
        result[scrap] = r;
        lists[scrap] = h;
    }
    components_close(ci);
    if (from_file)
        kept_store(path, type, sub, manu, stamp, result, lists);
    for (int scrap = 0; scrap < 2; scrap++)
        if (lists[scrap])
            tb_DisposeHandle(lists[scrap]);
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

/* What the translators' lists say, as a number that changes when they do
 * (never 0): the Finder's openable type lists are good while it holds. */
static uint32_t lists_stamp;

static void lists_changed(void)
{
    uint32_t h = 2166136261u;
    for (int x = 0; x < nxlators; x++)
        h = (h ^ xlators[x].cid ^ xlators[x].sig) * 16777619u;
    for (int i = 0; i < nspecs; i++)
        h = (h ^ specs[i].format ^ specs[i].type) * 16777619u;
    h = (h ^ (uint32_t)ngroups) * 16777619u;
    lists_stamp = h ? h : 1;
}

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
    int before = nxlators;
    for (uint32_t c = components_find_next(0, T("xlat"), 0, 0); c; c = components_find_next(c, T("xlat"), 0, 0)) {
        bool known = false;
        for (int x = 0; x < nxlators && !known; x++)
            known = xlators[x].cid == c;
        if (!known)
            add_xlator(c);
    }
    if (nxlators != before)
        lists_changed();
    kept_save();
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
 * the document and a destination format; or two translators one after
 * the other, the second taking what the first makes (mid, as the first
 * makes it; mid2, as the second takes it), when no one translator makes
 * the document what is wanted.  x < 0: no translation (an application
 * opening the document as it is). */
typedef struct {
    int x;
    tspec src, dst;
    int x2;
    tspec mid, mid2;
} xpath;

#define MAX_PATHS 64

static xpath one_step(int x, const tspec *src, const tspec *dst)
{
    return (xpath){ x, *src, *dst, -1, { 0 }, { 0 } };
}

/* The same way: the same translators to the same format. */
static bool same_way(const xpath *a, const xpath *b)
{
    return a->x == b->x && a->x2 == b->x2 && a->dst.format == b->dst.format && dst_type(&a->dst) == dst_type(&b->dst);
}

/* The translator that makes the destination (the second of two). */
static int last_xlator(const xpath *p) { return p->x2 >= 0 ? p->x2 : p->x; }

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

/* Whether a translator's source takes what another's destination makes:
 * the same format, or a source of the file type it is made as. */
static bool feeds(const tspec *made, const tspec *src)
{
    return src->format == made->format || (src->type && src->type == dst_type(made));
}

/* Every way the translators make the document into a type (0: any), at
 * most max; the number.  Two translators one after the other only make
 * what no one of them does. */
static int doc_paths(gaddr doc, uint32_t want, xpath *out, int max)
{
    uint32_t type, creator;
    if (!doc || doc_info(doc, &type, &creator))
        return 0;
    refresh();
    xpath one[MAX_PATHS];
    int n1 = 0;
    gaddr found = tb_NewPtr(4, false, true);
    for (int x = 0; x < nxlators && n1 < MAX_PATHS; x++) {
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
        LOGF(LOG_TRAPS, "  translator '%.4s' identifies '%.4s' as '%.4s': %d\n",
             (char *)&(uint32_t){ __builtin_bswap32(xlators[x].sig) }, (char *)&(uint32_t){ __builtin_bswap32(type) },
             (char *)&(uint32_t){ __builtin_bswap32(format) }, (int)r);
        if (r && r != badComponentSelector)
            continue;
        /* By the format it said; when none of its sources is that format
         * (MacLinkPlus names a Word 5 document 'MSW5' and lists the
         * 'WDBN' type), by the type and creator, as for one that can't say. */
        bool by_format = false;
        for (int g = 0; g < ngroups && r == noErr && !by_format; g++)
            for (int i = 0; groups[g].xlator == x && !groups[g].scrap && i < groups[g].nsrc && !by_format; i++)
                by_format = specs[groups[g].src + i].format == format;
        for (int g = 0; g < ngroups && n1 < MAX_PATHS; g++) {
            if (groups[g].xlator != x || groups[g].scrap)
                continue;
            const tspec *src = NULL;
            for (int i = 0; i < groups[g].nsrc && !src; i++) {
                const tspec *s = &specs[groups[g].src + i];
                if (by_format ? s->format == format
                              : (s->type ? s->type == type : s->format == type) && creator_matches(s->creator, creator))
                    src = s;
            }
            if (!src)
                continue;
            for (int i = 0; i < groups[g].ndst && n1 < MAX_PATHS; i++) {
                const tspec *d = &specs[groups[g].dst + i];
                if (d->format == src->format)
                    continue;
                xpath p = one_step(x, src, d);
                bool dup = false;
                for (int k = 0; k < n1 && !dup; k++)
                    dup = same_way(&one[k], &p);
                if (!dup)
                    one[n1++] = p;
            }
        }
    }
    if (found)
        tb_DisposePtr(found);
    int n = 0;
    for (int k = 0; k < n1 && n < max; k++)
        if (!want || dst_type(&one[k].dst) == want)
            out[n++] = one[k];
    /* Two steps: what one translator makes taken by another's source. */
    for (int k = 0; k < n1 && n < max; k++) {
        const xpath *a = &one[k];
        for (int g = 0; g < ngroups && n < max; g++) {
            int y = groups[g].xlator;
            if (groups[g].scrap || y == a->x || !alive(y))
                continue;
            const tspec *mid2 = NULL;
            for (int i = 0; i < groups[g].nsrc && !mid2; i++)
                if (feeds(&a->dst, &specs[groups[g].src + i]))
                    mid2 = &specs[groups[g].src + i];
            if (!mid2)
                continue;
            for (int i = 0; i < groups[g].ndst && n < max; i++) {
                const tspec *d = &specs[groups[g].dst + i];
                if (d->format == mid2->format || d->format == a->src.format || d->format == a->dst.format ||
                    dst_type(d) == type || (want && dst_type(d) != want))
                    continue;
                bool direct = false;
                for (int j = 0; j < n1 && !direct; j++)
                    direct = one[j].dst.format == d->format || dst_type(&one[j].dst) == dst_type(d);
                if (direct)
                    continue;
                xpath p = { a->x, a->src, *d, y, a->dst, *mid2 };
                bool dup = false;
                for (int j = 0; j < n && !dup; j++)
                    dup = out[j].x2 >= 0 && out[j].dst.format == p.dst.format && dst_type(&out[j].dst) == dst_type(&p.dst);
                if (!dup)
                    out[n++] = p;
            }
        }
    }
    return n;
}

/* The two-translator ways handed out in FileTranslationSpecs: the spec's
 * translationSystemInfo names one of them ('XC' and its number). */
#define MAX_CHAINS 32
#define CHAIN_TAG 0x58430000u
static xpath chains[MAX_CHAINS];

static uint32_t chain_id(const xpath *p)
{
    for (int i = 0; i < nchains; i++)
        if (same_way(&chains[i], p) && chains[i].src.format == p->src.format)
            return CHAIN_TAG | (uint32_t)i;
    int i = nchains < MAX_CHAINS ? nchains++ : MAX_CHAINS - 1;
    chains[i] = *p;
    return CHAIN_TAG | (uint32_t)i;
}

static void put_path(gaddr out, const xpath *p)
{
    if (!out || p->x < 0)
        return;
    wr32(out, xlators[p->x].sig);
    /* translationSystemInfo: ours, the component (or the two's way) */
    wr32(out + 4, p->x2 >= 0 ? chain_id(p) : xlators[p->x].cid);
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

/* The way a FileTranslationSpec names (one translator's, or two's); false
 * for none. */
static bool spec_path(gaddr spec, xpath *out)
{
    if (!spec)
        return false;
    uint32_t info = rd32(spec + 4);
    if ((info & 0xFFFF0000u) == CHAIN_TAG && (int)(info & 0xFFFF) < nchains) {
        *out = chains[info & 0xFFFF];
        return alive(out->x) && alive(out->x2) && xlators[out->x].sig == rd32(spec);
    }
    int x = spec_xlator(spec);
    if (x < 0)
        return false;
    tspec s = get_tspec(spec + 8), d = get_tspec(spec + 8 + kFileTypeSpecSize);
    *out = one_step(x, &s, &d);
    return true;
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
    uint32_t creator; /* and its signature */
} choice;

/* Who translates: "<translator>", or "<first> and <second>". */
/* A format's name from the 'kind' resources of the translator's file
 * (MacLinkPlus names its formats so: 'kind' 129, for creator 'mdos',
 * gives 'WStr' "WordStar 3, 4 document"), the one for the creator the
 * translation makes first. */
static bool format_kind(int x, const tspec *d, char *out, size_t max)
{
    int16_t rn = x >= 0 ? components_resfile(xlators[x].cid) : -1;
    if (rn <= 0)
        return false;
    int16_t before = tb_CurResFile();
    tb_UseResFile(rn);
    bool found = false;
    int16_t n = tb_Count1Resources((int32_t)T("kind"));
    for (int pass = 0; pass < 2 && !found; pass++)
        for (int16_t i = 1; i <= n && !found; i++) {
            gaddr h = get1_ind(T("kind"), i);
            if (!kind_valid(h) || (!pass && rd32(rd32(h)) != d->creator))
                continue;
            found = kind_lookup(h, d->format, out, max);
        }
    tb_UseResFile(before);
    set_res_err(noErr);
    return found;
}

static void way_by(const xpath *p, char *out, size_t n)
{
    char a[64], b[64];
    if (!components_name(xlators[p->x].cid, a, sizeof a) || !a[0])
        snprintf(a, sizeof a, "a translator");
    if (p->x2 < 0) {
        snprintf(out, n, "%s", a);
        return;
    }
    if (!components_name(xlators[p->x2].cid, b, sizeof b) || !b[0])
        snprintf(b, sizeof b, "another translator");
    snprintf(out, n, "%s, then %s", a, b);
}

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
    /* More than 12 in columns (a converter of no format offers every kind
     * the translators make: MacLinkPlus's 59 for a Word document), at most
     * 60 in three of 20 */
    if (n > 60)
        n = 60;
    int cols = n > 40 ? 3 : n > 12 ? 2 : 1, rows = (n + cols - 1) / cols;
    uint8_t buf[16384];
    size_t at = 2;
    int count = 0;
    /* one translator for every way: named once, above */
    bool one_by = n > 1 && !c[0].app[0] && c[0].p.x >= 0;
    for (int i = 1; i < n && one_by; i++)
        one_by = c[i].p.x2 == c[0].p.x2 && c[i].p.x == c[0].p.x;
    /* The ways' lines first: a single column is as wide as its longest
     * (MacLinkPlus for ClarisWorks's "Microsoft Word Mac 6.0 document, by
     * MacLinkPlus ClarisWorks" ran past a fixed width). */
    char lines[60][256];
    size_t longest = 0;
    for (int i = 0; i < n; i++) {
        char *line = lines[i];
        if (c[i].p.x < 0) { /* the application opens it as it is */
            snprintf(line, 256, "%s", c[i].app);
        } else {
            char kind[64];
            uint32_t t = dst_type(&c[i].p.dst);
            if (!format_kind(last_xlator(&c[i].p), &c[i].p.dst, kind, sizeof kind))
                kind_of(0, t, c[i].p.dst.creator, kind, sizeof kind);
            if (!strcmp(kind, "document")) {
                snprintf(kind, sizeof kind, "\xD4%.4s\xD5 document", (char *)&(uint32_t){ __builtin_bswap32(t) });
                for (size_t k = 0; k < sizeof known_kinds / sizeof known_kinds[0]; k++)
                    if (T(known_kinds[k].type) == t)
                        snprintf(kind, sizeof kind, "%s", known_kinds[k].kind);
            }
            char via[140];
            way_by(&c[i].p, via, sizeof via);
            char first = kind[0] >= 'a' && kind[0] <= 'z' ? (char)(kind[0] - 32) : kind[0];
            if (one_by)
                snprintf(line, 256, "%c%s", first, kind + 1);
            else if (c[i].app[0])
                snprintf(line, 256, "%s: %s, by %s", c[i].app, kind, via);
            else
                snprintf(line, 256, "%c%s, by %s", first, kind + 1, via);
        }
        if (strlen(line) > longest)
            longest = strlen(line);
    }
    int colw = cols == 3 ? 330 : 390;
    if (cols == 1 && (int)longest * 7 + 50 > colw)
        colw = (int)longest * 7 + 50 > 620 ? 620 : (int)longest * 7 + 50;
    int width = 10 + cols * colw, height = 80 + rows * 20 + 40;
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
    if (one_by) {
        char via[140];
        way_by(&c[0].p, via, sizeof via);
        snprintf(prompt, sizeof prompt, "Choose what to translate \xD2%s\xD3 into, by %s:", docname, via);
    } else if (c[0].app[0])
        snprintf(prompt, sizeof prompt, "Choose how to open \xD2%s\xD3: the application to open it with, and the "
                                        "translation that makes it a document it opens.", docname);
    else
        snprintf(prompt, sizeof prompt, "Choose what to translate \xD2%s\xD3 into:", docname);
    ITEM(10, 10, 58, width - 10, 8 | 0x80, prompt);
    for (int i = 0; i < n; i++) {
        int top = 66 + (i % rows) * 20, left = 20 + (i / rows) * colw, right = left + colw - 20;
        ITEM(top, left, top + 18, right, 6 /* ctrlItem + radCtrl */, lines[i]);
    }
    #undef ITEM
    buf[0] = (uint8_t)((count - 1) >> 8);
    buf[1] = (uint8_t)(count - 1);
    gaddr items = tb_NewHandle((int32_t)at, false, false);
    gaddr r = tb_NewPtr(8, false, true), title = tb_NewPtr(32, false, true);
    if (!items || !r || !title)
        return 0;
    gput(rd32(items), buf, (uint32_t)at);
    int16_t x = cols == 3 ? 10 : 60, y = cols == 1 ? 60 : 30;
    qrect_put(r, (qrect){ y, x, (int16_t)(y + height), (int16_t)(x + width) });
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
                    dup = same_way(&out[k].p, &ps[i]);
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

/* A way: one translator's, or two's through a file in the Temporary
 * Items folder made by the first, taken by the second and deleted. */
static int16_t translate_path(gaddr src, gaddr dst, const xpath *p, uint32_t creator)
{
    if (p->x < 0)
        return badTranslationSpecErr;
    if (p->x2 < 0)
        return translate(src, dst, p->x, &p->src, &p->dst, creator);
    gaddr vp = tb_NewPtr(8, false, true), tmp = tb_NewPtr(FSSpec_SIZEOF, false, true),
          name = tb_NewPtr(64, false, true);
    int16_t err = memFullErr;
    if (vp && tmp && name && (err = tb_FindFolder(-1, (int32_t)T("temp"), 1, vp, vp + 2)) == noErr) {
        char base[64], s[64];
        rest_pstr_get(src + FSSpec_name_off, base, sizeof base);
        err = dupFNErr;
        for (int k = 1; k < 100 && err == dupFNErr; k++) {
            snprintf(s, sizeof s, "%.20s (Translating %d)", base, k);
            rest_pstr_put(name, s, 31);
            if (tb_FSMakeFSSpec((int16_t)rd16(vp), (int32_t)rd32(vp + 2), name, tmp) == fnfErr)
                err = noErr;
        }
        if (!err)
            err = translate(src, tmp, p->x, &p->src, &p->mid, 0);
        if (!err) {
            err = translate(tmp, dst, p->x2, &p->mid2, &p->dst, creator);
            tb_FSpDelete(tmp);
        }
    }
    gaddr ps[] = { vp, tmp, name };
    for (size_t i = 0; i < 3; i++)
        if (ps[i])
            tb_DisposePtr(ps[i]);
    return err;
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
        if (!converted_spec(doc, last_xlator(&c[k].p), &c[k].p.dst, out))
            *err = dupFNErr;
        else
            *err = translate_path(doc, out, &c[k].p, creator);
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

/* The types Standard File offers for a program's list: the list, the
 * types translators make into them, and those two translators one after
 * the other do, at most max. */
int xlat_extend_types(const uint32_t *types, int ntypes, uint32_t *out, int max)
{
    int n = 0;
    for (int i = 0; i < ntypes && n < max; i++)
        add_type(out, &n, max, types[i]);
    if (!g_cpu)
        return n;
    refresh();
    bool *into = bb_calloc((size_t)(ngroups ? ngroups : 1), sizeof *into, BB_BYTES);
    for (int g = 0; g < ngroups; g++) {
        if (groups[g].scrap || !alive(groups[g].xlator))
            continue;
        for (int i = 0; i < groups[g].ndst && !into[g]; i++)
            into[g] = type_in(dst_type(&specs[groups[g].dst + i]), types, ntypes);
        for (int i = 0; into[g] && i < groups[g].nsrc; i++) {
            const tspec *s = &specs[groups[g].src + i];
            add_type(out, &n, max, s->type ? s->type : s->format);
        }
    }
    for (int h = 0; h < ngroups; h++) {
        if (groups[h].scrap || into[h] || !alive(groups[h].xlator))
            continue;
        bool feeding = false;
        for (int g = 0; g < ngroups && !feeding; g++) {
            if (!into[g] || groups[g].xlator == groups[h].xlator)
                continue;
            for (int i = 0; i < groups[h].ndst && !feeding; i++)
                for (int j = 0; j < groups[g].nsrc && !feeding; j++)
                    feeding = feeds(&specs[groups[h].dst + i], &specs[groups[g].src + j]);
        }
        for (int i = 0; feeding && i < groups[h].nsrc; i++) {
            const tspec *s = &specs[groups[h].src + i];
            add_type(out, &n, max, s->type ? s->type : s->format);
        }
    }
    bb_free(into);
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
     * are what it opens, unless the program is to have every document as
     * it is (translate-documents off: DataViz FileView). */
    int own = 0;
    for (int i = 0; i < ntypes; i++)
        if (types[i] != T("****"))
            types[own++] = types[i];
    bool wildcard = own < ntypes;
    ntypes = own;
    if (!ntypes || (wildcard && !translate_given))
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
                    translated_for_wildcard(wildcard);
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

/* The ways of opening a document whose own application is missing: the
 * applications there are that open its type as it is (when native), and
 * those that open what a translator makes of it, at most max. */
static int ways_without_app(gaddr doc, bool native, choice *c, int max)
{
    uint32_t type, dcreator;
    if (doc_info(doc, &type, &dcreator))
        return 0;
    xpath ps[MAX_PATHS];
    int np = doc_paths(doc, 0, ps, MAX_PATHS), n = 0;
    gaddr aspec = tb_NewPtr(FSSpec_SIZEOF, false, true);
    char path[1024];
    uint32_t creator;
    for (int a = 0; aspec && (np || native) && n < max && a < 400 && fm_appl_at(a, path, sizeof path, &creator); a++) {
        if (!fm_host_exists(path))
            continue;
        fm_spec_for_path(path, aspec);
        uint32_t types[kMaxTypes];
        int nt = app_types(aspec, types, kMaxTypes);
        if (type_in(T("****"), types, nt))
            continue; /* anything: not an application for this document */
        bool dup = false;
        for (int k = 0; k < n && !dup; k++)
            dup = !strcmp(c[k].path, path);
        if (dup)
            continue;
        if (native && type_in(type, types, nt)) {
            memset(&c[n], 0, sizeof c[n]);
            c[n].p.x = c[n].p.x2 = -1;
            rest_pstr_get(aspec + FSSpec_name_off, c[n].app, sizeof c[n].app);
            snprintf(c[n].path, sizeof c[n].path, "%s", path);
            c[n].creator = creator;
            n++;
            continue;
        }
        for (int i = 0; i < np && n < max; i++) {
            if (!type_in(dst_type(&ps[i].dst), types, nt))
                continue;
            memset(&c[n], 0, sizeof c[n]);
            c[n].p = ps[i];
            rest_pstr_get(aspec + FSSpec_name_off, c[n].app, sizeof c[n].app);
            snprintf(c[n].path, sizeof c[n].path, "%s", path);
            c[n].creator = creator;
            c[n].p.dst.creator = creator;
            n++;
        }
    }
    if (aspec)
        tb_DisposePtr(aspec);
    return n;
}

/* A document given at launch to a program without high-level events (its
 * AppFiles: CountAppFiles and GetAppFiles read them from AppParmHandle):
 * one of a type it doesn't open, translated for it first when that can be
 * done (the user choosing when there are several ways), as Easy Open did
 * as the Finder launched it.  The program's resource file is the current
 * one.  The translated copy (a host path), or false to give it as it is. */
bool xlat_launch_document(const char *path, char *out, size_t outsize)
{
    if (!g_cpu || g_is_finder)
        return false;
    uint32_t types[kMaxTypes];
    int ntypes = current_types(types, kMaxTypes), own = 0;
    set_res_err(noErr);
    for (int i = 0; i < ntypes; i++)
        if (types[i] != T("****"))
            types[own++] = types[i];
    bool wildcard = own < ntypes;
    if (!own || (wildcard && !translate_given))
        return false;
    gaddr doc = tb_NewPtr(FSSpec_SIZEOF, false, true), conv = tb_NewPtr(FSSpec_SIZEOF, false, true);
    bool done = false;
    if (doc && conv) {
        char name[64];
        rest_pstr_get(LM_CurApName, name, sizeof name);
        int16_t err;
        fm_spec_for_path(path, doc);
        done = open_as(doc, types, own, name, 0, conv, &err) && host_path_of(conv, out, outsize);
        if (done)
            translated_for_wildcard(wildcard);
    }
    if (doc)
        tb_DisposePtr(doc);
    if (conv)
        tb_DisposePtr(conv);
    return done;
}

/* A document whose own application is missing (the Finder's open, for
 * programs that send it): the applications there are and what each opens,
 * the ways of making the document one of those, and the one the user
 * picks; the translated document and its application (host paths). */
int16_t xlat_open_without_app(const char *doc_path, char *app, size_t appsize, char *out, size_t outsize)
{
    if (!g_cpu)
        return noTranslationPathErr;
    gaddr doc = tb_NewPtr(FSSpec_SIZEOF, false, true), conv = tb_NewPtr(FSSpec_SIZEOF, false, true);
    choice *c = bb_calloc(MAX_PATHS, sizeof *c, BB_BYTES);
    int16_t err = noTranslationPathErr;
    if (doc && conv) {
        fm_spec_for_path(doc_path, doc);
        int n = ways_without_app(doc, false, c, MAX_PATHS);
        char docname[64];
        rest_pstr_get(doc + FSSpec_name_off, docname, sizeof docname);
        int k = n ? ask_choice(docname, c, n) : -1;
        err = !n ? noTranslationPathErr : k < 0 ? userCanceledErr : noErr;
        if (k >= 0) {
            err = converted_spec(doc, last_xlator(&c[k].p), &c[k].p.dst, conv)
                      ? translate_path(doc, conv, &c[k].p, c[k].creator)
                      : dupFNErr;
            if (!err && host_path_of(conv, out, outsize) && strlen(c[k].path) < appsize)
                strcpy(app, c[k].path);
            else if (!err)
                err = -37; /* bdNamErr */
        }
    }
    bb_free(c);
    if (doc)
        tb_DisposePtr(doc);
    if (conv)
        tb_DisposePtr(conv);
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
 * spec names (one translator's, or two's one after the other), into a
 * destination the Translation Manager makes. */
int16_t tb_TranslateFile(gaddr sourceDocument, gaddr destinationDocument, gaddr howToTranslate)
{
    if (!sourceDocument || !destinationDocument || !howToTranslate)
        return paramErr;
    xpath p;
    if (!spec_path(howToTranslate, &p))
        return badTranslationSpecErr;
    return translate_path(sourceDocument, destinationDocument, &p, 0);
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

/* ---- Easy Open's private calls ----
 * Mac OS 8's "Mac OS Easy Open" exports them by name from its PowerPC
 * "Translation" library, whose glue calls $ABFC with each one's selector
 * and parameter sizes; their arguments are those and what the Finder (8.1
 * and 9.1's) passes and does with the answers.
 *
 * The installers' four: Easy Open kept what an application's 'open' and
 * 'kind' resources say in the desktop database, as icon records of its own
 * ('paul', 'atco'), so it knew an application's types without opening it.
 * The Translation Manager here reads them from the application whenever it
 * is asked, through the desktop database's APPL entries, so there is
 * nothing to copy: an installer's registering is done, Easy Open's
 * records aren't needed, and a database never needs rebuilding for them. */

/* InstallDesktopResources(dtRefNum), $17: with an installed application's
 * file the current resource file, its 'open' and 'kind' resources into the
 * volume's database.  They are read from the application when wanted;
 * Easy Open, too, always answered noErr. */
int16_t tb_InstallDesktopResources(int16_t dtRefNum) { return noErr; }

/* PreflightPaulIconInstall(dtPB), $2B: whether the installer should add
 * the Easy Open record it has (PBDTAddIcon with the parameter block).  No:
 * the information comes from the application itself. */
int8_t tb_PreflightPaulIconInstall(gaddr dtPB) { return false; }

/* LeaveOurMarkOnTheTree(dtRefNum), $2F, and
 * WeveBeenToThisTreeBefore(dtRefNum), $30: Easy Open's version record,
 * which says the database has its records for every application
 * (afpItemNotFound when it doesn't, and the Finder goes through the disk
 * adding them): always so here. */
int16_t tb_LeaveOurMarkOnTheTree(int16_t dtRefNum) { return noErr; }

int16_t tb_WeveBeenToThisTreeBefore(int16_t dtRefNum) { return noErr; }

/* GetTranslatorMgrGlobalsLocation(), $03: where the manager's globals
 * pointer is.  The Finder reads the control panel's settings at +$28 of
 * them: bit 0, "Translation Choices" on, without which it neither asks
 * HandleOpenDocument about documents dropped on applications nor
 * FindAlternateCreator about one whose application is missing. */
enum { kGlobalsFlags = 0x28, kTranslationChoicesOn = 1 };
static gaddr globals_cell;

gaddr tb_GetTranslatorMgrGlobalsLocation(void)
{
    if (!globals_cell) {
        globals_cell = mm_new_ptr_in(rd32(LM_SysZone), 4 + 0x100, true);
        if (globals_cell) {
            wr32(globals_cell, globals_cell + 4);
            wr32(globals_cell + 4 + kGlobalsFlags, kTranslationChoicesOn);
        }
    }
    return globals_cell;
}

/* GetTranslationPaths(source, dstDocType, max, results), $2C: Easy Open
 * 1.0's GetFileTranslationPaths, with its arguments. */
int16_t tb_GetTranslationPaths(gaddr srcDocument, int32_t dstDocType, uint16_t maxResultCount, gaddr resultBuffer)
{
    return tb_GetFileTranslationPaths(srcDocument, dstDocType, maxResultCount, resultBuffer);
}

/* RebuildAllTranslationLists(), $0D: every translator asked for its lists
 * again (and its kept ones not used), those found since among them. */
int16_t tb_RebuildAllTranslationLists(void)
{
    nxlators = ngroups = nspecs = nchains = 0;
    scanned = false;
    kept_bypass = true;
    refresh();
    kept_bypass = false;
    lists_changed();
    return noErr;
}

/* ZeroScrapTranslationNotification(), $19: the scrap changed, so what was
 * translated from it is gone. */
int16_t tb_ZeroScrapTranslationNotification(void)
{
    if (scrap_cache.data)
        tb_DisposeHandle(scrap_cache.data);
    scrap_cache_reset();
    return noErr;
}

/* The Finder's opening of documents, a sequence of them at a time:
 * InitDialogSequence(count), $0F, then BeginTranslate(count, hasFolders),
 * $33, before the documents dropped on an application or opened from it
 * go through HandleOpenDocument, and EndTranslate(), $34, after.  A
 * double-click's choice of application (FindAlternateCreator) is kept for
 * the HandleOpenDocument of the same document that follows, until
 * ResetDoubleClickFlag(), $32. */
static struct {
    int32_t count;
    bool folders;
    int depth;
} sequence;

static struct {
    bool valid;
    int16_t vref;
    int32_t dir;
    uint8_t name[64];
    uint32_t app;
    xpath p;
} chosen;

int16_t tb_InitDialogSequence(int32_t documentCount)
{
    sequence.count = documentCount;
    return noErr;
}

int16_t tb_BeginTranslate(int32_t documentCount, int8_t hasFolders)
{
    sequence.count = documentCount;
    sequence.folders = hasFolders != 0;
    sequence.depth++;
    return noErr;
}

int16_t tb_EndTranslate(void)
{
    if (sequence.depth > 0)
        sequence.depth--;
    return noErr;
}

static void private_reset(void)
{
    globals_cell = 0;
    lists_stamp = 0;
    memset(&sequence, 0, sizeof sequence);
    memset(&chosen, 0, sizeof chosen);
}

int16_t tb_ResetDoubleClickFlag(void)
{
    memset(&chosen, 0, sizeof chosen);
    return noErr;
}

static bool is_chosen(gaddr doc, uint32_t app)
{
    if (!chosen.valid || chosen.app != app || (int16_t)rd16(doc + FSSpec_vRefNum_off) != chosen.vref ||
        (int32_t)rd32(doc + FSSpec_parID_off) != chosen.dir)
        return false;
    gaddr n = doc + FSSpec_name_off;
    uint32_t len = rd8(n);
    if (len != chosen.name[0])
        return false;
    for (uint32_t i = 1; i <= len; i++)
        if (rd8(n + i) != chosen.name[i])
            return false;
    return true;
}

/* "The document could not be opened": the Finder's double-click of a
 * document whose application is missing and that no application there
 * opens, even translated. */
static void cannot_open(const char *docname)
{
    if (always_pick)
        return;
    char text[256];
    snprintf(text, sizeof text,
             "The document \xD2%s\xD3 could not be opened, because the application program that created it could not "
             "be found, and no translator makes it a document an application here opens.", docname);
    uint8_t buf[512];
    size_t at = 2, len;
    struct {
        int16_t r[4];
        uint8_t kind;
        const char *s;
    } items[] = { { { 90, 300, 110, 370 }, 4, "OK" }, { { 10, 60, 82, 370 }, 8 | 0x80, text } };
    for (size_t i = 0; i < 2; i++) {
        len = strlen(items[i].s) > 250 ? 250 : strlen(items[i].s);
        memset(buf + at, 0, 4);
        for (int q = 0; q < 4; q++) {
            buf[at + 4 + q * 2] = (uint8_t)((uint16_t)items[i].r[q] >> 8);
            buf[at + 5 + q * 2] = (uint8_t)items[i].r[q];
        }
        buf[at + 12] = items[i].kind;
        buf[at + 13] = (uint8_t)len;
        memcpy(buf + at + 14, items[i].s, len);
        at += 14 + len + (len & 1);
    }
    buf[0] = 0;
    buf[1] = 1;
    gaddr h = tb_NewHandle((int32_t)at, false, false), r = tb_NewPtr(8, false, true), hit = tb_NewPtr(2, false, true);
    if (h && r && hit) {
        gput(rd32(h), buf, (uint32_t)at);
        qrect_put(r, (qrect){ 80, 80, 200, 460 });
        gaddr d = tb_NewDialog(0, r, 0, 1, 1 /* dBoxProc */, (gaddr)-1, 0, 0, h);
        if (d) {
            tb_SetDialogDefaultItem(d, 1);
            tb_ModalDialog(0, hit);
            tb_DisposeDialog(d);
        }
    }
    if (r)
        tb_DisposePtr(r);
    if (hit)
        tb_DisposePtr(hit);
}

/* FindAlternateCreator(vRefNum, dirID, name, fileType, fileCreator, ?, ?,
 * &alternateCreator), $10: the Finder's double-click of a document whose
 * application is missing.  The applications there are that open it, as it
 * is or translated, the user choosing among them; the one chosen's
 * signature, which the Finder then opens the document with, and the way
 * kept for its HandleOpenDocument.  None: 0, after saying so (the Finder
 * says nothing then); the user's Cancel: userCanceledErr. */
int16_t tb_FindAlternateCreator(int16_t vRefNum, int32_t dirID, gaddr name, int32_t fileType, int32_t fileCreator,
                                int8_t reserved1, int32_t reserved2, gaddr alternateCreator)
{
    (void)fileType;
    (void)fileCreator;
    (void)reserved1;
    (void)reserved2;
    if (alternateCreator)
        wr32(alternateCreator, 0);
    if (!name || !alternateCreator)
        return paramErr;
    gaddr doc = tb_NewPtr(FSSpec_SIZEOF, false, true);
    if (!doc)
        return memFullErr;
    int16_t err = tb_FSMakeFSSpec(vRefNum, dirID, name, doc);
    if (err) {
        tb_DisposePtr(doc);
        return err;
    }
    choice *c = bb_calloc(MAX_PATHS, sizeof *c, BB_BYTES);
    int n = ways_without_app(doc, true, c, MAX_PATHS);
    char docname[64];
    rest_pstr_get(doc + FSSpec_name_off, docname, sizeof docname);
    int k = n ? ask_choice(docname, c, n) : -1;
    if (!n)
        cannot_open(docname);
    else if (k < 0)
        err = userCanceledErr;
    else {
        wr32(alternateCreator, c[k].creator);
        memset(&chosen, 0, sizeof chosen);
        chosen.valid = c[k].p.x >= 0;
        chosen.vref = (int16_t)rd16(doc + FSSpec_vRefNum_off);
        chosen.dir = (int32_t)rd32(doc + FSSpec_parID_off);
        gget(chosen.name, doc + FSSpec_name_off, 64);
        chosen.app = c[k].creator;
        chosen.p = c[k].p;
    }
    LOGF(LOG_TRAPS, "  FindAlternateCreator \"%s\": %d ways, %d chosen\n", docname, n, k);
    bb_free(c);
    tb_DisposePtr(doc);
    return err;
}

/* The record the Finder passes for a document or an application: its
 * FSSpec, then its file type and creator. */
enum { kItemType = 70, kItemCreator = 74 };

/* A document converter (a Document Converter file: an application of
 * creator 'tran' whose 'dflt' 0 is a FileTranslationSpec after 11 bytes):
 * the document translated into the format it names, beside it. */
static int16_t convert_with(gaddr doc, gaddr app, char *made, size_t madesize)
{
    int16_t before = tb_CurResFile();
    int maps = chain_length();
    int16_t rn = tb_FSpOpenResFile(app, 1);
    tspec want = { 0 };
    uint32_t sig = 0;
    if (rn >= 0) {
        bool opened = chain_length() > maps;
        tb_UseResFile(rn);
        gaddr h = tb_Get1Resource((int32_t)T("dflt"), 0);
        if (h && rd32(h) && tb_GetHandleSize(h) >= 11 + kFileTranslationSpecSize) {
            sig = rd32(rd32(h) + 11);
            want = get_tspec(rd32(h) + 11 + 8 + kFileTypeSpecSize);
        }
        if (opened)
            tb_CloseResFile(rn);
        if (before)
            tb_UseResFile(before);
    }
    set_res_err(noErr);
    xpath ps[MAX_PATHS];
    int np = doc_paths(doc, 0, ps, MAX_PATHS), k = -1;
    /* A converter that names no format (MacLinkPlus's own "Document
     * Converter", the one its converters were made from): the user picks
     * what the document becomes. */
    if (!want.format) {
        if (!np)
            return noTranslationPathErr;
        /* each kind once, by one translator where one does it */
        choice *c = bb_calloc((size_t)np, sizeof *c, BB_BYTES);
        int nc = 0;
        for (int pass = 0; pass < 2; pass++)
            for (int i = 0; i < np; i++) {
                if ((ps[i].x2 >= 0) != pass)
                    continue;
                bool dup = false;
                for (int j = 0; j < nc && !dup; j++)
                    dup = c[j].p.dst.format == ps[i].dst.format;
                if (!dup)
                    c[nc++].p = ps[i];
            }
        char docname[64];
        rest_pstr_get(doc + FSSpec_name_off, docname, sizeof docname);
        int pick = ask_choice(docname, c, nc);
        LOGF(LOG_TRAPS, "  a converter of no format: %d kinds for \"%s\", %d chosen\n", nc, docname, pick);
        if (pick >= 0) {
            want = c[pick].p.dst;
            sig = xlators[last_xlator(&c[pick].p)].sig;
        }
        bb_free(c);
        if (pick < 0)
            return userCanceledErr;
    }
    for (int i = 0; i < np && k < 0; i++) /* the converter's own translator's way first */
        if (ps[i].dst.format == want.format && xlators[last_xlator(&ps[i])].sig == sig)
            k = i;
    for (int i = 0; i < np && k < 0; i++)
        if (ps[i].dst.format == want.format)
            k = i;
    /* a converter made by another version of the translators may name the
     * format otherwise: the kind of file it makes, then */
    for (int i = 0; i < np && k < 0 && want.type; i++)
        if (dst_type(&ps[i].dst) == want.type && (!want.creator || ps[i].dst.creator == want.creator))
            k = i;
    if (k < 0)
        return noTranslationPathErr;
    ps[k].dst.type = want.type ? want.type : ps[k].dst.type;
    ps[k].dst.creator = want.creator ? want.creator : ps[k].dst.creator;
    gaddr out = tb_NewPtr(FSSpec_SIZEOF, false, true);
    int16_t err = !out ? memFullErr
                       : converted_spec(doc, last_xlator(&ps[k]), &ps[k].dst, out)
                             ? translate_path(doc, out, &ps[k], ps[k].dst.creator)
                             : dupFNErr;
    if (!err && made && !host_path_of(out, made, madesize))
        made[0] = 0;
    if (out)
        tb_DisposePtr(out);
    return err;
}

/* A document given at launch to a document converter (creator 'tran'):
 * converted beside it, as Easy Open did when the Finder opened documents
 * with one, the converter itself not run (on its own it only says Easy
 * Open must be there).  The copy's host path in made. */
int16_t xlat_convert_document(const char *doc_path, const char *converter_path, char *made, size_t madesize)
{
    if (!g_cpu)
        return noTranslationPathErr;
    gaddr doc = tb_NewPtr(FSSpec_SIZEOF, false, true), app = tb_NewPtr(FSSpec_SIZEOF, false, true);
    int16_t err = memFullErr;
    if (doc && app) {
        fm_spec_for_path(doc_path, doc);
        fm_spec_for_path(converter_path, app);
        err = convert_with(doc, app, made, madesize);
    }
    if (doc)
        tb_DisposePtr(doc);
    if (app)
        tb_DisposePtr(app);
    return err;
}

/* HandleOpenDocument(document, application, ?, ?, &translated, &canceled,
 * ?, ?), $11: a document dropped on an application or opened in it from
 * the Finder.  One it doesn't open as it is is translated for it (the way
 * the user chose at the double-click, else the one way, else the user
 * choosing), the record changed to the translated copy and translated
 * set; userCanceledErr for the user's Cancel.  A document converter's
 * documents are translated beside them and not opened (an error the
 * Finder takes as that: it leaves the document out of those it opens). */
int16_t tb_HandleOpenDocument(gaddr document, gaddr application, int8_t reserved1, int32_t reserved2,
                              gaddr translated, gaddr canceled, int8_t reserved3, int32_t reserved4)
{
    (void)reserved1;
    (void)reserved2;
    (void)canceled;
    (void)reserved3;
    (void)reserved4;
    if (translated)
        wr8(translated, 0);
    if (!document || !application)
        return noErr;
    uint32_t acreator = rd32(application + kItemCreator);
    if (acreator == T("tran")) {
        int16_t err = convert_with(document, application, NULL, 0);
        return err ? err : 1;
    }
    uint32_t type, dcreator, types[kMaxTypes];
    if (doc_info(document, &type, &dcreator))
        return noErr;
    int n = app_types(application, types, kMaxTypes);
    if (!n || type_in(type, types, n))
        return noErr;
    char app[64], docname[64];
    rest_pstr_get(application + FSSpec_name_off, app, sizeof app);
    rest_pstr_get(document + FSSpec_name_off, docname, sizeof docname);
    choice *c = bb_calloc(MAX_PATHS, sizeof *c, BB_BYTES);
    int np = 0, k = -1;
    if (is_chosen(document, acreator)) {
        c[0].p = chosen.p;
        np = 1;
        k = 0;
        memset(&chosen, 0, sizeof chosen);
    } else {
        np = paths_into(document, types, n, app, c, MAX_PATHS);
        k = np ? ask_choice(docname, c, np) : -1;
    }
    int16_t err = noErr;
    if (np && k < 0)
        err = userCanceledErr;
    else if (k >= 0) {
        gaddr out = tb_NewPtr(FSSpec_SIZEOF, false, true);
        err = !out ? memFullErr
                   : converted_spec(document, last_xlator(&c[k].p), &c[k].p.dst, out)
                         ? translate_path(document, out, &c[k].p, acreator)
                         : dupFNErr;
        if (!err) {
            gmemcpy(document, out, FSSpec_SIZEOF);
            wr32(document + kItemType, dst_type(&c[k].p.dst));
            wr32(document + kItemCreator, acreator);
            if (translated)
                wr8(translated, 1);
        }
        if (out)
            tb_DisposePtr(out);
    }
    LOGF(LOG_TRAPS, "  HandleOpenDocument \"%s\" in %s: %d ways, %d\n", docname, app, np, (int)err);
    bb_free(c);
    return err;
}

/* GetOpenableTypeList(vRefNum, dirID, name, fileType, fileCreator, &stamp,
 * typeList), $13: the types an application opens, as it is or translated
 * (the Finder highlights it under a document of one of them), in a
 * TypesBlock: 64 OSTypes at most, the rest zero; and the stamp the list
 * is good for.  afpItemNotFound when it isn't an application we can read (the
 * Finder then looks for itself). */
int16_t tb_GetOpenableTypeList(int16_t vRefNum, int32_t dirID, gaddr name, int32_t fileType, int32_t fileCreator,
                               gaddr stamp, gaddr typeList)
{
    (void)fileType;
    (void)fileCreator;
    if (!name || !typeList)
        return paramErr;
    gaddr spec = tb_NewPtr(FSSpec_SIZEOF, false, true);
    if (!spec)
        return memFullErr;
    int16_t err = tb_FSMakeFSSpec(vRefNum, dirID, name, spec);
    uint32_t types[kMaxTypes], all[kMaxTypes];
    int n = err ? 0 : app_types(spec, types, kMaxTypes);
    tb_DisposePtr(spec);
    if (err)
        return err;
    if (!n)
        return afpItemNotFound;
    int m = type_in(T("****"), types, n) ? 0 : xlat_extend_types(types, n, all, kMaxTypes - 1);
    if (!m) {
        memcpy(all, types, sizeof types);
        m = n < kMaxTypes - 1 ? n : kMaxTypes - 1;
    }
    gmemset(typeList, 0, kMaxTypes * 4);
    for (int i = 0; i < m; i++)
        wr32(typeList + 4u * (uint32_t)i, all[i]);
    if (stamp) {
        refresh();
        if (!lists_stamp)
            lists_changed();
        wr32(stamp, lists_stamp);
    }
    LOGF(LOG_TRAPS, "  GetOpenableTypeList: %d types, %d with translation\n", n, m);
    return noErr;
}

/* IsOpenableTypeListValid(appSignature, stamp), $12: whether a list
 * GetOpenableTypeList gave is still good (the translators the same). */
int8_t tb_IsOpenableTypeListValid(int32_t appSignature, int32_t stamp)
{
    (void)appSignature;
    refresh();
    if (!lists_stamp)
        lists_changed();
    return stamp && (uint32_t)stamp == lists_stamp;
}
