/*
 * The Apple Shared Library Manager (ASLM 1.1 for 68k code, 2.0 for
 * PowerPC code): libraries of C++ classes and C function sets that
 * programs (and other libraries) load by an ID, not a file name.
 *
 * What a program links (ASLM's client glue, LibraryManager.o, and the
 * stubs LibraryBuilder made from a library's exports file) and what a
 * library is made of fix the interface; ASLM itself is ours.
 *
 * The manager's global (in the system heap; the 68k glue finds it at the
 * Expand Memory record's $10C, the PowerPC glue through the fragment
 * "SLMGlobal"'s export __gSLMGlobal, aslm_ppc.c) holds:
 *
 *   $10  the root TLibraryManager (an object: its vtable at 0)
 *   $3C  a count the PowerPC glue raises and lowers round its calls
 *   $64  LoadLibraryManager (68k, D0 1 load, 2 unload): ours is there
 *        already
 *   $78  the dispatcher for a class's destructor stubs, $7C its
 *        constructors', $80 its virtual methods', $84 its other
 *        methods', $88 a function set's functions'
 *
 * A stub record (16 bytes, in the caller's globals): +0 the routine once
 * bound (the stub jumps there directly after), +4 the ID record of the
 * class or function set, +12 the function's index (a word).  An ID record:
 * +0..11 the manager's (it caches what it found there), +12 the version
 * wanted and +14 the oldest that will do (words, $0120 is 1.2), +16 the
 * ID, a C string ("!$fset", "OTKrnl$mps", "appl:exam$TSample").  A 68k
 * stub calls the dispatcher with A0 at its record, D0 the caller's
 * TLibraryManager and the caller's stack as it was; the dispatcher binds
 * the record and jumps to the routine.  A class's constructor and
 * destructor stubs count the class's instances (+4 of the ID record's
 * +0, its +12, that one's +8) when bound, and come to the dispatcher
 * only when unbound (or when the count would go below zero).
 *
 * A library is a 'libr' resource (68k code; 'Libr' PowerPC) in a file
 * of type 'libr' in the Extensions folder, or beside the program:
 *
 *   C string    the library's ID ("OTLib$Proxy,0.4"), padded to a word
 *   OSType      the type of its code resources
 *   word        $0110 (the template's version)
 *   word        the library's version
 *   word        flags ($8000)
 *   word        $0001
 *   long 0, long its heap's size, word, word the sets' count, then each
 *   set: long its flags (4 a function set, $100 a class, 2 one
 *   NewObject makes), word its version, word the oldest it stands for,
 *   its ID (C string, padded), a word count of parent classes and their
 *   IDs.
 *
 * Its 68k code is resources of that type, as an application's CODE in
 * MPW's far model: ID 0 the jump table's header and entries (the sizes
 * above and below A5 at 0 and 4), each segment a $28-byte header (the A5
 * relocations at $14, the segment's own at $1C) and its code.  The world
 * below A5 is the library's own globals, its jump table above.  The first
 * far entry is the library's entry: a C routine (selector, a, b):
 *
 *   0 (A5, jt)   its globals made (MPW's data initialization), the
 *                routines' addresses resolved through the jump table,
 *                and its static constructors run
 *   1 (record)   the library's record kept; at its +$14 the manager it
 *                calls (TLibraryManager)
 *   2            its static destructors (before it goes)
 *   3            its exports: the manager's NewExportList(count) (vtable
 *                +$4C), AddExport(list, initProc, idRecord) (+$50) for
 *                each set; the list returned
 *
 * A set's initProc(cookie), called when the set is first needed, gives
 * the manager its export table with SetExportTable(cookie, table, 0)
 * (+$58): a pointer to its routines' names (C strings, 0-ended, or 0),
 * then the routines; a function's index is its place after that, from 1.
 * A class's gives SetClassExports(cookie, vtable, table, parent, size,
 * flags) (+$54): its vtable (the parent's methods copied into it from the
 * parent's class record, +$64), a table whose +0 points to its other
 * exported methods (count of them, before the table), +4 the constructor
 * NewObject runs, the destructor at +8 and the constructors after it, the
 * parent's ID record, its size (negative if NewObject may not make it)
 * and flags.  A constructor stub's index is its place in the table (#1
 * NewObject's, #3 the first of the class's own: what Apple's support
 * libraries' NewObject constructors call, and the root classes' numbers
 * in RealPlayer G2's glue), a destructor stub's the destructor; a virtual
 * method stub's (the $80 dispatcher) its vtable slot, as Apple's manager
 * takes it for both processors (8-byte entries, the routine at +4, for a
 * class whose flags' low byte is 1, Symantec's layout), and another
 * method's (the $84 dispatcher) its place in the table's +0 list, from 0.
 * The library's own calls to other libraries go through stubs as a
 * program's do; its 'libi' resource lists the ID records it uses (A5
 * offsets after a 12-byte header).
 *
 * Every program is its own run, so a library is loaded once in the run
 * that wants it; it goes when its last client lets it go (aslm_class.c,
 * with TLibraryManager's methods by class ID).  The libraries stay the
 * run's own, not in the shared system heap a sharing run has: each run
 * loads its own copy, so another run could make no use of one there.
 */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "aslm.h"
#include "forks.h"
#include "machine.h"
#include "ppc_bridge.h"
#include "tb_internal.h"

extern char g_app_path[1024];

#define LM_EXPAND_MEM 0x02B6
enum { kSLMGlobalOffset = 0x10C, kExpandMemMin = 0x200 };

/* ---- The registry: libraries and their sets ---- */

aslm_lib aslm_libs[ASLM_MAX_LIBS];
int aslm_nlibs;
aslm_set aslm_sets[ASLM_MAX_SETS];
int aslm_nsets;
int aslm_loading = -1;
int aslm_clients;
static bool scanned;
static char scan_app[1024]; /* the program the registry was made for */

static uint16_t be16p(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static uint32_t be32p(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

/* A C string in a resource; the offset after it, rounded up to a word. */
static size_t cstr_at(const uint8_t *p, size_t at, size_t len, char *out, size_t outsize)
{
    size_t i = 0;
    while (at + i < len && p[at + i]) {
        if (i + 1 < outsize)
            out[i] = (char)p[at + i];
        i++;
    }
    out[i < outsize ? i : outsize - 1] = 0;
    at += i + 1;
    return (at + 1) & ~(size_t)1;
}

void aslm_cstr(gaddr p, char *out, size_t outsize)
{
    size_t i = 0;
    for (; p && i + 1 < outsize && rd8(p + (uint32_t)i); i++)
        out[i] = (char)rd8(p + (uint32_t)i);
    out[i] = 0;
}

/* Whether a set is the one an ID names.  An ID a program passes as a
 * string may end in the version it wants ("dvz:read$Word4FuncSet,1.1",
 * DataViz's; the glue's ID records keep it apart, at +12): the set must
 * stand for it, from its oldest to its own version ($0110 is 1.1, $0123
 * 1.2.3). */
bool aslm_id_matches(const aslm_set *S, const char *id)
{
    const char *comma = strchr(id, ',');
    if (!comma)
        return !strcmp(S->id, id);
    size_t n = (size_t)(comma - id);
    if (strncmp(S->id, id, n) || S->id[n])
        return false;
    unsigned v[3] = { 0, 0, 0 };
    if (sscanf(comma + 1, "%u.%u.%u", &v[0], &v[1], &v[2]) < 1)
        return true;
    uint16_t want = (uint16_t)((v[0] & 0xFF) << 8 | (v[1] & 0xF) << 4 | (v[2] & 0xF));
    return !S->version || (want <= S->version && want >= S->min_version);
}

/* A library unregistered (UnregisterLibraryFile) keeps its place, so the
 * cookies and stubs that name its sets by index stay good: its ID and its
 * sets' have their first character's top bit set, which no ID (ASCII) has,
 * so no lookup finds them until the file is registered again. */
static bool hidden(const char *id) { return (uint8_t)id[0] & 0x80; }

static void show_lib(int li, bool show)
{
    aslm_lib *L = &aslm_libs[li];
    if (hidden(L->id) == !show)
        return;
    L->id[0] ^= (char)0x80;
    for (int i = 0; i < aslm_nsets; i++)
        if (aslm_sets[i].lib == li && aslm_sets[i].id[0])
            aslm_sets[i].id[0] ^= (char)0x80;
}

/* A 'libr' (or 'Libr') resource: the library and its sets.  The first
 * library to name a set keeps it (the Extensions folder's before the
 * program's folder's). */
void aslm_register_libr(const char *path, const uint8_t *r, size_t len, int16_t rid, bool ppc)
{
    if (len < 0x20)
        return;
    /* Unregistered and registered again: shown again, however full the
     * table is (when it was full, DataViz's "kas" library stayed hidden
     * after its translator registered its folder a second time). */
    for (int i = 0; i < aslm_nlibs; i++) {
        aslm_lib *O = &aslm_libs[i];
        if (O->ppc == ppc && O->rid == rid && hidden(O->id) && !strcmp(O->path, path)) {
            show_lib(i, true);
            return;
        }
    }
    if (aslm_nlibs >= ASLM_MAX_LIBS) {
        LOGF(LOG_UNIMPL, "aslm: no room for another library (%s): more than %d\n", path, ASLM_MAX_LIBS);
        return;
    }
    aslm_lib *L = &aslm_libs[aslm_nlibs];
    memset(L, 0, sizeof *L);
    size_t at = cstr_at(r, 0, len, L->id, sizeof L->id);
    if (at + 24 > len)
        return;
    for (int i = 0; i < aslm_nlibs; i++) {
        aslm_lib *O = &aslm_libs[i];
        if (!strcmp(O->id, L->id) && O->ppc == ppc)
            return; /* the same library in another file: the first found is it */
    }
    snprintf(L->path, sizeof L->path, "%s", path);
    L->rid = rid;
    L->ppc = ppc;
    L->code_type = be32p(r + at);
    L->version = be16p(r + at + 6);
    L->flags = be16p(r + at + 8);
    L->heap = be32p(r + at + 16);
    int n = be16p(r + at + 22);
    at += 24;
    int li = aslm_nlibs++;
    LOGF(LOG_SEG, "aslm: library %s ('%s' %d in %s), version %04X, %d sets\n", L->id, ppc ? "Libr" : "libr", rid, path,
         L->version, n);
    for (int i = 0; i < n && at + 8 <= len && aslm_nsets < ASLM_MAX_SETS; i++) {
        aslm_set *S = &aslm_sets[aslm_nsets];
        memset(S, 0, sizeof *S);
        S->flags = be32p(r + at);
        S->version = be16p(r + at + 4);
        S->min_version = be16p(r + at + 6);
        at = cstr_at(r, at + 8, len, S->id, sizeof S->id);
        if (at + 2 > len)
            break;
        int np = be16p(r + at);
        at += 2;
        for (int k = 0; k < np && at < len; k++) {
            char p[ASLM_ID_LEN];
            at = cstr_at(r, at, len, p, sizeof p);
            if (S->nparents < ASLM_MAX_PARENTS)
                snprintf(S->parents[S->nparents++], ASLM_ID_LEN, "%s", p);
        }
        S->lib = li;
        S->ppc = ppc;
        bool named = false;
        for (int k = 0; k < aslm_nsets && !named; k++)
            named = !strcmp(aslm_sets[k].id, S->id) && aslm_sets[k].ppc == ppc;
        if (named)
            continue;
        aslm_nsets++;
        LOGF(LOG_SEG, "aslm:   %s %s, version %04X (from %04X)%s%s\n",
             (S->flags & ASLM_FUNCTION_SET) ? "function set" : "class", S->id, S->version, S->min_version,
             S->nparents ? ", from " : "", S->nparents ? S->parents[0] : "");
    }
}

static void scan_file(const char *path)
{
    mac_file mf;
    if (!appledouble_read_meta(path, &mf))
        return;
    rsrc_index idx;
    char err[128];
    if (mf.rsrc && rsrc_parse(mf.rsrc, mf.rsrc_len, &idx, err, sizeof err)) {
        for (size_t i = 0; i < idx.count; i++) {
            uint32_t t = idx.entries[i].type;
            if (t == 0x6C696272u || t == 0x4C696272u) /* 'libr', 'Libr' */
                aslm_register_libr(path, rsrc_data(mf.rsrc, &idx, &idx.entries[i]), idx.entries[i].data_len,
                                   idx.entries[i].id, t == 0x4C696272u);
        }
        rsrc_index_free(&idx);
    }
    mac_file_free(&mf);
}

static void scan_dir(const char *dir, int depth)
{
    DIR *d = opendir(dir);
    if (!d)
        return;
    struct dirent *e;
    while ((e = readdir(d))) {
        char path[1024];
        struct stat st;
        /* A "._" sidecar alone is a file with only a resource fork, as
         * the File Manager lists it: a library's file has no data. */
        if (e->d_name[0] == '.' && e->d_name[1] == '_' && e->d_name[2]) {
            snprintf(path, sizeof path, "%s/%s", dir, e->d_name + 2);
            if (lstat(path, &st))
                scan_file(path);
            continue;
        }
        if (e->d_name[0] == '.')
            continue;
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        if (stat(path, &st))
            continue;
        if (S_ISDIR(st.st_mode)) {
            if (depth > 0)
                scan_dir(path, depth - 1);
            continue;
        }
        scan_file(path);
    }
    closedir(d);
}

/* The libraries a run can load: the Extensions folder's (and the folders
 * in it), then those in the program's folder and the folders in it, where
 * a program's archive keeps the library its installer would have put in
 * the Extensions folder (IPNetRouter's OTModl$Proxy). */
void aslm_scan(void)
{
    if (scanned && !strcmp(scan_app, g_app_path))
        return;
    scanned = true;
    snprintf(scan_app, sizeof scan_app, "%s", g_app_path);
    char ext[1100];
    snprintf(ext, sizeof ext, "%s/Extensions", fm_system_folder_host());
    scan_dir(ext, 2);
    char dir[1024];
    snprintf(dir, sizeof dir, "%s", g_app_path);
    char *slash = strrchr(dir, '/');
    if (slash && slash != dir) {
        *slash = 0;
        scan_dir(dir, 2);
    }
}

/* A library file the program registers (RegisterLibraryFile, the tests):
 * its libraries are added. */
void aslm_register_file(const char *path)
{
    aslm_scan();
    scan_file(path);
}

/* RegisterLibraryFile(TFileSpec *) and UnregisterLibraryFile(TFileSpec *,
 * force) (the root function set's, aslm_root.c), for a library file or a
 * folder of them: DataViz's translators keep their libraries in the System
 * Folder's "DataViz" folder and register it when they start.  A folder's
 * files are taken, not the folders in it.  Unregistering leaves a loaded
 * library registered (its stubs and objects still lead to it). */
int16_t aslm_register_path(const char *path, bool add)
{
    struct stat st;
    bool dir = !stat(path, &st) && S_ISDIR(st.st_mode);
    char side[1100];
    const char *slash = strrchr(path, '/');
    snprintf(side, sizeof side, "%.*s/._%s", slash ? (int)(slash - path) : 0, path, slash ? slash + 1 : path);
    if (!dir && stat(path, &st) && stat(side, &st))
        return -43; /* fnfErr */
    aslm_scan();
    if (add) {
        if (dir)
            scan_dir(path, 0);
        else
            scan_file(path);
        LOGF(LOG_TRAPS, "aslm: RegisterLibraryFile(%s)\n", path);
        return 0;
    }
    size_t n = strlen(path);
    for (int i = 0; i < aslm_nlibs; i++) {
        const aslm_lib *L = &aslm_libs[i];
        bool in = dir ? !strncmp(L->path, path, n) && L->path[n] == '/' && !strchr(L->path + n + 1, '/')
                      : !strcmp(L->path, path);
        if (in && !L->loaded)
            show_lib(i, false);
    }
    LOGF(LOG_TRAPS, "aslm: UnregisterLibraryFile(%s)\n", path);
    return 0;
}

/* ---- 68k calls ---- */

uint32_t aslm_call68(gaddr code, int n, const uint32_t *args)
{
    uint32_t pi = 1 | (3u << 4); /* kCStackBased, a long result */
    for (int i = 0; i < n; i++)
        pi |= 3u << (6 + 2 * i);
    return mm_call(code, pi, args, n);
}

static void return_c(cpu68k *c, uint32_t result)
{
    c->d[0] = result;
    uint32_t sp = c->a[7];
    c->pc = rd32(sp);
    c->a[7] = sp + 4;
}

static uint32_t arg68(cpu68k *c, int i) { return rd32(c->a[7] + 4 + 4 * (uint32_t)i); }

/* ---- Loading a 68k library ---- */

static const uint8_t *res_of(const rsrc_index *idx, const mac_file *mf, uint32_t type, int16_t id, size_t *len)
{
    for (size_t i = 0; i < idx->count; i++)
        if (idx->entries[i].type == type && idx->entries[i].id == id) {
            *len = idx->entries[i].data_len;
            return rsrc_data(mf->rsrc, idx, &idx->entries[i]);
        }
    return NULL;
}

/* A value in the compressed form MPW's runtime uses. */
static size_t rd_var(const uint8_t *p, size_t at, size_t len, uint32_t *v)
{
    if (at >= len) {
        *v = 0;
        return at;
    }
    uint8_t b = p[at++];
    if (b < 0x80) {
        *v = b;
    } else if (!(b & 0x40)) {
        *v = (uint32_t)(b & 0x3F) << 8 | (at < len ? p[at] : 0);
        at++;
    } else if (!(b & 0x20)) {
        *v = at + 2 <= len ? (uint32_t)(b & 0x1F) << 16 | (uint32_t)p[at] << 8 | p[at + 1] : 0;
        at += 2;
    } else {
        *v = at + 4 <= len ? be32p(p + at) : 0;
        at += 4;
    }
    return at;
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24), p[1] = (uint8_t)(v >> 16), p[2] = (uint8_t)(v >> 8), p[3] = (uint8_t)v;
}

/* A far-model segment's relocation list: each entry the distance to the
 * next long to change, in words: a byte n (< $80); $80|n m, 15 bits; 0
 * then a byte with bit 7 set and three more, 31 bits; 0 then n (< $80)
 * then a count, n words that many times; 0 0 ends.  The long there gets
 * delta added. */
static void relocate(uint8_t *code, size_t len, size_t at, uint32_t delta)
{
    uint32_t off = 0;
    while (at < len) {
        uint32_t count = 1, step;
        uint8_t b = code[at++];
        if (b == 0) {
            if (at >= len)
                return;
            b = code[at++];
            if (b == 0)
                return;
            if (b & 0x80) {
                if (at + 3 > len)
                    return;
                step = ((uint32_t)b << 24 | (uint32_t)code[at] << 16 | (uint32_t)code[at + 1] << 8 | code[at + 2]) &
                       0x7FFFFFFFu;
                at += 3;
            } else {
                step = b;
                at = rd_var(code, at, len, &count);
            }
        } else if (b & 0x80) {
            if (at >= len)
                return;
            step = (uint32_t)(b & 0x7F) << 8 | code[at++];
        } else {
            step = b;
        }
        while (count--) {
            off += step * 2;
            if (off + 4 > len)
                return;
            put32(code + off, be32p(code + off) + delta);
        }
    }
}

void aslm_free_lib68(aslm_lib *L)
{
    for (int s = 0; s < ASLM_MAX_SEGS; s++)
        if (L->seg[s]) {
            tb_DisposePtr(L->seg[s]);
            L->seg[s] = 0;
        }
    if (L->world)
        tb_DisposePtr(L->world);
    if (L->record)
        tb_DisposePtr(L->record);
    L->world = L->a5 = L->record = L->entry = L->exports = 0;
    L->nseg = 0;
    memset(L->seglen, 0, sizeof L->seglen);
}

/* The code and globals of a 68k library, made ready as the Shared Library
 * Manager made them: its world allocated, its segments loaded and
 * relocated, its jump table's entries made jumps, and its entry called
 * to make its globals, take its record and give its exports. */
static bool load_lib68(int li)
{
    aslm_lib *L = &aslm_libs[li];
    if (L->loaded)
        return true;
    if (L->failed)
        return false;
    L->failed = true;
    mac_file mf;
    char err[256];
    if (!appledouble_read(L->path, &mf, err, sizeof err)) {
        LOGF(LOG_UNIMPL, "aslm: %s: %s\n", L->id, err);
        return false;
    }
    rsrc_index idx;
    if (!mf.rsrc || !rsrc_parse(mf.rsrc, mf.rsrc_len, &idx, err, sizeof err)) {
        mac_file_free(&mf);
        return false;
    }
    size_t len = 0;
    const uint8_t *c0 = res_of(&idx, &mf, L->code_type, 0, &len);
    bool ok = c0 && len >= 16;
    uint32_t jtsize = 0, jtoff = 0;
    if (ok) {
        L->above = be32p(c0);
        L->below = be32p(c0 + 4);
        jtsize = be32p(c0 + 8);
        jtoff = be32p(c0 + 12);
        ok = jtoff + jtsize <= L->above && 16 + jtsize <= len && L->below < 0x1000000 && L->above < 0x100000;
    }
    if (ok) {
        /* The world: the globals, cleared, then the jump table above A5. */
        L->world = tb_NewPtr((int32_t)(L->below + L->above), true, true);
        ok = L->world != 0;
    }
    if (ok) {
        L->a5 = L->world + L->below;
        gput(L->a5 + jtoff, c0 + 16, jtsize);
        for (int16_t id = 1; id < ASLM_MAX_SEGS && ok; id++) {
            const uint8_t *s = res_of(&idx, &mf, L->code_type, id, &len);
            if (!s)
                continue;
            gaddr p = tb_NewPtr((int32_t)len, true, false);
            uint8_t *copy = p ? bb_malloc(len, BB_BYTES) : NULL;
            if (!copy) {
                if (p)
                    tb_DisposePtr(p);
                ok = false;
                break;
            }
            memcpy(copy, s, len);
            if (len >= 0x28 && be16p(copy) == 0xFFFF) {
                /* The far model's header: where the A5 and the segment's
                 * relocations are, and the A5 and place they were made
                 * for (0 in the file). */
                uint32_t a5was = be32p(copy + 0x10), segwas = be32p(copy + 0x18);
                relocate(copy, len, be32p(copy + 0x14), L->a5 - a5was);
                relocate(copy, len, be32p(copy + 0x1C), p + 0x28 - segwas);
                put32(copy + 0x10, L->a5);
                put32(copy + 0x18, p + 0x28);
            }
            gput(p, copy, (uint32_t)len);
            bb_free(copy);
            L->seg[id] = p;
            L->seglen[id] = (uint32_t)len;
            if (id >= L->nseg)
                L->nseg = id + 1;
            LOGF(LOG_SEG, "aslm: %s segment %d at %08X (%u bytes)\n", L->id, id, p, (unsigned)len);
        }
    }
    rsrc_index_free(&idx);
    mac_file_free(&mf);
    if (!ok) {
        LOGF(LOG_UNIMPL, "aslm: %s: its code ('%c%c%c%c') could not be loaded\n", L->id, (char)(L->code_type >> 24),
             (char)(L->code_type >> 16), (char)(L->code_type >> 8), (char)L->code_type);
        aslm_free_lib68(L);
        return false;
    }
    /* The jump table: each entry for a segment there a JMP to its routine
     * (the far model's entries: segment, _LoadSeg, the offset from the
     * segment's start; the near model's: offset, MOVE.W #seg, _LoadSeg). */
    for (gaddr e = L->a5 + jtoff; e + 8 <= L->a5 + jtoff + jtsize; e += 8) {
        uint16_t w0 = rd16(e), w1 = rd16(e + 2);
        if (w1 == 0xA9F0 && w0 < ASLM_MAX_SEGS && L->seg[w0]) {
            wr16(e + 2, 0x4EF9);
            wr32(e + 4, L->seg[w0] + rd32(e + 4));
            if (!L->entry)
                L->entry = e + 2;
        } else if (w1 == 0x3F3C && rd16(e + 6) == 0xA9F0 && rd16(e + 4) < ASLM_MAX_SEGS && L->seg[rd16(e + 4)]) {
            gaddr target = L->seg[rd16(e + 4)] + 4 + w0;
            wr16(e + 2, 0x4EF9);
            wr32(e + 4, target);
        }
    }
    if (!L->entry) {
        LOGF(LOG_UNIMPL, "aslm: %s has no entry in its jump table\n", L->id);
        aslm_free_lib68(L);
        return false;
    }
    L->loaded = true;
    L->failed = false;
    aslm_prepare68();
    L->record = tb_NewPtr(ASLM_LIBREC_SIZE, true, true);
    if (L->record) {
        wr32(L->record + ASLM_LIBREC_MGR, aslm_library_side68());
        wr32(L->record + ASLM_LIBREC_A5, L->a5);
    }
    LOGF(LOG_SEG, "aslm: %s loaded, A5 %08X, entry %08X\n", L->id, L->a5, L->entry);
    uint32_t a[3] = { 0, L->a5, L->a5 };
    aslm_call68(L->entry, 3, a);
    a[0] = 1, a[1] = L->record, a[2] = 0;
    aslm_call68(L->entry, 3, a);
    int was = aslm_loading;
    aslm_loading = li;
    a[0] = 3, a[1] = 0, a[2] = 0;
    L->exports = aslm_call68(L->entry, 3, a);
    aslm_loading = was;
    return !g_cpu->halted;
}

/* A library loaded (68k or PowerPC). */
bool aslm_load_lib(int li)
{
    if (li < 0 || li >= aslm_nlibs)
        return false;
    if (aslm_libs[li].ppc)
        return aslm_load_lib_ppc(li);
    return load_lib68(li);
}

/* A set made ready: its library loaded and its initProc called, which
 * gives its export table.  False where it can't be. */
bool aslm_set_ready(int si)
{
    aslm_set *S = &aslm_sets[si];
    if (S->exports)
        return true;
    if (S->lib < 0 || !aslm_load_lib(S->lib))
        return false;
    if (!S->init_proc) {
        LOGF(LOG_UNIMPL, "aslm: %s gave no exports for %s\n", aslm_libs[S->lib].id, S->id);
        return false;
    }
    uint32_t cookie = ASLM_COOKIE(si);
    if (S->ppc)
        ppc_call(S->init_proc, &cookie, 1);
    else
        aslm_call68(S->init_proc, 1, &cookie);
    if (!S->exports)
        LOGF(LOG_UNIMPL, "aslm: %s gave no export table\n", S->id);
    return S->exports != 0;
}

/* The routine at a set's index (a function set's from 1), 0 if none. */
gaddr aslm_set_routine(int si, int index)
{
    if (!aslm_set_ready(si))
        return 0;
    aslm_set *S = &aslm_sets[si];
    if (index < 0 || (uint32_t)index > S->nexports || (index == 0 && (S->flags & ASLM_FUNCTION_SET)))
        return 0;
    return rd32(S->exports + 4 * (uint32_t)index);
}

/* A class's routine for a stub of a kind (ASLM_K_*), as the header says;
 * 0 if none. */
gaddr aslm_class_routine(int si, int kind, int index)
{
    if (!aslm_set_ready(si))
        return 0;
    aslm_set *S = &aslm_sets[si];
    if (index < 0 || index > 0x7FFF)
        return 0;
    if (kind == ASLM_K_DTOR) /* the destructor's (#0 or #2) */
        return S->exports ? rd32(S->exports + 8) : 0;
    if (kind == ASLM_K_CTOR) /* a constructor's: its place in the table (#1 NewObject's, #3 on the class's own) */
        return S->exports && index >= 1 ? rd32(S->exports + 4 * (uint32_t)index) : 0;
    if (kind == ASLM_K_METHOD) { /* the export table's +0 list, from 0 */
        gaddr methods = S->exports ? rd32(S->exports) : 0;
        return methods ? rd32(methods + 4 * (uint32_t)index) : 0;
    }
    if (!S->vtable)
        return 0;
    /* a virtual method: its vtable slot, as Apple's manager finds it by
     * the flags' low byte (1: Symantec's 8-byte entries, the routine at
     * +4; else 4-byte ones) */
    if ((aslm_class_flags(si) & 0xFF) == 1)
        return rd32(S->vtable + 8 * (uint32_t)index + 4);
    return rd32(S->vtable + 4 * (uint32_t)index);
}

/* A function set's routine by its name, 0 if none (GetFunctionPointer). */
gaddr aslm_set_routine_named(int si, const char *name)
{
    if (!aslm_set_ready(si))
        return 0;
    aslm_set *S = &aslm_sets[si];
    gaddr names = rd32(S->exports);
    for (uint32_t k = 1; names && k <= S->nexports; k++) {
        char nm[256];
        aslm_cstr(rd32(names + 4 * (k - 1)), nm, sizeof nm);
        if (!strcmp(nm, name))
            return rd32(S->exports + 4 * k);
    }
    return 0;
}

/* What a library's code gives the manager as its entry 3 runs (the
 * vtable's +$4C, +$50) and as a set's initProc runs (+$58). */
gaddr aslm_new_export_list(uint32_t count)
{
    (void)count;
    return tb_NewPtr(8, true, true); /* the list is ours to keep: only that it is one matters */
}

void aslm_add_export(gaddr init_proc, gaddr idrec)
{
    char id[ASLM_ID_LEN];
    aslm_cstr(idrec + ASLM_IDREC_ID, id, sizeof id);
    int li = aslm_loading;
    for (int i = 0; i < aslm_nsets; i++)
        if (aslm_sets[i].lib == li && !strcmp(aslm_sets[i].id, id)) {
            aslm_sets[i].init_proc = init_proc;
            aslm_sets[i].rec = idrec;
            LOGF(LOG_SEG, "aslm: %s exports %s\n", li >= 0 ? aslm_libs[li].id : "?", id);
            return;
        }
    LOGF(LOG_UNIMPL, "aslm: %s exports %s, which its 'libr' doesn't name\n", li >= 0 ? aslm_libs[li].id : "?", id);
}

void aslm_set_class_exports(uint32_t cookie, gaddr vtable, gaddr table, gaddr parent, int32_t size, uint32_t flags)
{
    int si = ASLM_COOKIE_SET(cookie);
    if (si < 0 || si >= aslm_nsets || !table)
        return;
    aslm_set *S = &aslm_sets[si];
    S->exports = table;
    S->vtable = vtable;
    S->methods = rd32(table);
    S->nexports = 0;
    aslm_class_exports(si, vtable, table, parent, size, flags);
    LOGF(LOG_SEG, "aslm: class %s: vtable %08X, table %08X, %d bytes, flags %X\n", S->id, vtable, table, size, flags);
}

void aslm_set_exports(uint32_t cookie, gaddr table)
{
    int si = ASLM_COOKIE_SET(cookie);
    if (si < 0 || si >= aslm_nsets || !table)
        return;
    aslm_set *S = &aslm_sets[si];
    S->exports = table;
    uint32_t n = 0;
    while (n < 4096 && rd32(table + 4 * (n + 1)))
        n++;
    S->nexports = n;
    LOGF(LOG_SEG, "aslm: %s: %u routines\n", S->id, n);
}

/* ---- The 68k global, the manager and the dispatchers ---- */

/* Two vtables: TLibraryManager's (the root's and each client's), and the
 * one of the object a library's record holds at $14, which its code
 * gives its exports to. */
enum { VT_MANAGER, VT_LIBRARY, VT_TABLES };
static gaddr g68, root68, vt68, libside68, vtlib68;
static gaddr disp68[ASLM_KINDS]; /* the dispatchers at $78, $7C, $80, $88, $84 */
static gaddr vt_stub[ASLM_VT_SLOTS];
static gaddr vtlib_stub[ASLM_VT_SLOTS];
static gaddr missing68, loader_stub;

gaddr aslm_root68(void) { return root68; }
gaddr aslm_global68(void) { return g68; }
gaddr aslm_library_side68(void) { return libside68; }

/* A slot's offset, from its native's trap word (bit 11 set so the trap
 * dispatcher passes it as it is; the slot below): known however the
 * slot is reached (a jump, or Mixed Mode from native code). */
static int vt_slot_of(uint16_t tw) { return (tw & 0x0800) ? (int)(tw & 0x7F) * 4 : -1; }

/* A client: the program, or a library of its, that called
 * InitLibraryManager.  Its TLibraryManager is a block of ours. */
static gaddr new_manager68(gaddr pool)
{
    gaddr lm = tb_NewPtr(ASLM_MGR_SIZE, true, true);
    if (lm) {
        wr32(lm, vt68);
        wr32(lm + ASLM_MGR_POOL, pool);
        wr32(lm + ASLM_MGR_POOL2, pool);
        wr32(lm + ASLM_MGR_USERS, 1);
    }
    return lm;
}

static uint32_t init_client68(gaddr var)
{
    gaddr lm = new_manager68(0);
    if (!lm)
        return (uint32_t)(int32_t)ASLM_ERR_NO_MEMORY;
    if (var)
        wr32(var, lm);
    aslm_clients++;
    aslm_set_current_client(lm);
    LOGF(LOG_TRAPS, "aslm: InitLibraryManager -> %08X\n", lm);
    return 0;
}

static void cleanup_client68(gaddr var)
{
    gaddr lm = var ? rd32(var) : 0;
    if (lm && lm != root68) {
        uint32_t users = rd32(lm + ASLM_MGR_USERS);
        if (users > 1) {
            wr32(lm + ASLM_MGR_USERS, users - 1);
            return;
        }
        if (aslm_current_client() == lm)
            aslm_set_current_client(0);
        aslm_client_gone(lm);
        tb_DisposePtr(lm);
        if (aslm_clients > 0)
            aslm_clients--;
    }
    if (var)
        wr32(var, 0);
}

/* TLibraryManager's routines (as vtable offsets).  ASLM 1.0's glue (a
 * FoxPro program's) and 1.1's (Open Transport's, RealPlayer's) reach
 * InitLibraryManager by different slots; $70 is the older glue's
 * CleanupLibraryManager on the root and the newer's call on a client
 * that inits again. */
static void mgr_call(cpu68k *c, int slot)
{
    gaddr self = arg68(c, 0);
    uint32_t r = 0;
    switch (slot) {
    case 0x6C: /* InitLibraryManager(&gLibraryManager, frame, poolSize, zone, memType), ASLM 1.0's */
    case 0x9C: /* InitLibraryManager(&gLibraryManager, frame, poolSize, zone, memType, nonApp) */
        r = init_client68(arg68(c, 1));
        break;
    case 0x70:
        if (self == root68) /* CleanupLibraryManager(&gLibraryManager), ASLM 1.0's */
            cleanup_client68(arg68(c, 1));
        else if (self) /* InitLibraryManager by a client that has one: one more use */
            wr32(self + ASLM_MGR_USERS, rd32(self + ASLM_MGR_USERS) + 1);
        break;
    case 0xA0: /* CleanupLibraryManager(&gLibraryManager, nonApp): whether to unload the manager (no) */
        cleanup_client68(arg68(c, 1));
        break;
    case 0x94: /* LeaveCodeResource(a5, client), the glue's: the A5 and the client its EnterCodeResource
                  replaced (the root function set's SetCurrentClient's answer) put back; the code's A5 */
        r = c->a[5];
        c->a[5] = arg68(c, 1);
        aslm_set_current_client(arg68(c, 2));
        break;
    default: {
        /* A client's methods by class ID (aslm_class.c): FoxPro's
         * LoadFunctionSet and GetFunctionPointer among them. */
        uint32_t a[6];
        for (int i = 0; i < 6; i++)
            a[i] = arg68(c, i);
        if (slot >= 0 && aslm_client_method(slot, a, false, &r))
            break;
        LOGF(LOG_UNIMPL, "aslm: TLibraryManager +$%02X(%08X, %08X, %08X, %08X) not supported (from %08X)\n", slot, self,
             arg68(c, 1), arg68(c, 2), arg68(c, 3), rd32(c->a[7]));
        break;
    }
    }
    return_c(c, r);
}

/* What a library's code calls as its entry 3 and its sets' initProcs run. */
static void lib_call(cpu68k *c, int slot)
{
    uint32_t r = 0;
    switch (slot) {
    case 0x4C: /* NewExportList(count) */
        r = aslm_new_export_list(arg68(c, 1));
        break;
    case 0x50: /* AddExport(list, initProc, idRecord): the list */
        aslm_add_export(arg68(c, 2), arg68(c, 3));
        r = arg68(c, 1);
        break;
    case 0x54: /* SetClassExports(cookie, vtable, table, parent's ID record, size, flags) */
        aslm_set_class_exports(arg68(c, 1), arg68(c, 2), arg68(c, 3), arg68(c, 4), (int32_t)arg68(c, 5), arg68(c, 6));
        break;
    case 0x58: /* SetExportTable(cookie, table, x) */
        aslm_set_exports(arg68(c, 1), arg68(c, 2));
        break;
    case 0x64: /* a class's record (idRecord, load): a parent's, its vtable at +0 */
        r = aslm_class_record(arg68(c, 1), arg68(c, 2) != 0, false);
        break;
    default:
        LOGF(LOG_UNIMPL, "aslm: a library's call +$%02X(%08X, %08X, %08X, %08X) not supported (from %08X)\n", slot,
             arg68(c, 0), arg68(c, 1), arg68(c, 2), arg68(c, 3), rd32(c->a[7]));
        break;
    }
    return_c(c, r);
}

/* Each implemented slot a native of its own, so it is known however it
 * is reached. */
#define MGR_SLOT(off) \
    static void mgr_##off(cpu68k *c, uint16_t tw) \
    { \
        (void)tw; \
        mgr_call(c, off); \
    }
#define LIB_SLOT(off) \
    static void lib_##off(cpu68k *c, uint16_t tw) \
    { \
        (void)tw; \
        lib_call(c, off); \
    }
MGR_SLOT(0x40)
MGR_SLOT(0x44)
MGR_SLOT(0x4C)
MGR_SLOT(0x24)
MGR_SLOT(0x28)
MGR_SLOT(0x30)
MGR_SLOT(0x34)
MGR_SLOT(0x38)
MGR_SLOT(0x3C)
MGR_SLOT(0x48)
MGR_SLOT(0x50)
MGR_SLOT(0x6C)
MGR_SLOT(0x70)
MGR_SLOT(0x94)
MGR_SLOT(0x9C)
MGR_SLOT(0xA0)
LIB_SLOT(0x4C)
LIB_SLOT(0x50)
LIB_SLOT(0x54)
LIB_SLOT(0x58)
LIB_SLOT(0x64)
static const struct {
    int table, slot;
    native_fn fn;
} vt_fns[] = { { VT_MANAGER, 0x40, mgr_0x40 }, { VT_MANAGER, 0x44, mgr_0x44 }, { VT_MANAGER, 0x4C, mgr_0x4C },
               { VT_MANAGER, 0x6C, mgr_0x6C },
               { VT_MANAGER, 0x70, mgr_0x70 }, { VT_MANAGER, 0x94, mgr_0x94 }, { VT_MANAGER, 0x9C, mgr_0x9C },
               { VT_MANAGER, 0xA0, mgr_0xA0 },
               { VT_LIBRARY, 0x4C, lib_0x4C }, { VT_LIBRARY, 0x50, lib_0x50 }, { VT_LIBRARY, 0x54, lib_0x54 },
               { VT_LIBRARY, 0x58, lib_0x58 }, { VT_LIBRARY, 0x64, lib_0x64 }, { VT_MANAGER, 0x24, mgr_0x24 },
               { VT_MANAGER, 0x28, mgr_0x28 }, { VT_MANAGER, 0x30, mgr_0x30 }, { VT_MANAGER, 0x34, mgr_0x34 },
               { VT_MANAGER, 0x38, mgr_0x38 }, { VT_MANAGER, 0x3C, mgr_0x3C }, { VT_MANAGER, 0x48, mgr_0x48 },
               { VT_MANAGER, 0x50, mgr_0x50 } };

/* The others: which slot it is from the stub run (logged as not supported). */
static void mgr_other(cpu68k *c, uint16_t tw) { mgr_call(c, vt_slot_of(tw)); }

static void lib_other(cpu68k *c, uint16_t tw) { lib_call(c, vt_slot_of(tw)); }

static gaddr make_vtable68(int table, gaddr *stubs)
{
    gaddr vt = tb_NewPtr(4 * ASLM_VT_SLOTS, true, true);
    for (int i = 0; vt && i < ASLM_VT_SLOTS; i++) {
        native_fn fn = table == VT_LIBRARY ? lib_other : mgr_other;
        for (unsigned k = 0; k < sizeof vt_fns / sizeof vt_fns[0]; k++)
            if (vt_fns[k].table == table && vt_fns[k].slot == i * 4)
                fn = vt_fns[k].fn;
        stubs[i] = native_register(fn, table == VT_LIBRARY ? "ASLM library call" : "TLibraryManager",
                                   (uint16_t)(0x0800 | i));
        wr32(vt + 4 * (uint32_t)i, stubs[i]);
    }
    return vt;
}

/* A call to a routine no set has: C, nothing popped, an error in D0. */
static void missing(cpu68k *c, uint16_t tw)
{
    (void)tw;
    return_c(c, (uint32_t)(int32_t)ASLM_ERR_NOT_FOUND);
}

/* The class's instance count block (+0 of a class's ID record once
 * bound): its +4 and +12 lead back to it, the count at +8. */
gaddr aslm_class_counter(int si)
{
    if (si < 0 || si >= aslm_nsets)
        return 0;
    aslm_set *S = &aslm_sets[si];
    if (!S->counter) {
        S->counter = tb_NewPtr(16, true, true);
        if (S->counter) {
            wr32(S->counter + 4, S->counter);
            wr32(S->counter + 12, S->counter);
        }
    }
    return S->counter;
}

/* Bind a stub record: A0 the record, the stack the caller's; kind the
 * dispatcher's place (0 destructors, 1 constructors, 2 methods, 3
 * functions). */
void aslm_dispatch68(cpu68k *c, int kind)
{
    gaddr rec = c->a[0], idrec = rd32(rec + 4);
    int index = rd16(rec + 12);
    if ((kind == ASLM_K_VIRTUAL) && (index & 0x8000)) { /* a second parent's method: not kept apart */
        LOGF(LOG_UNIMPL, "aslm: a stub for a method of a class's parent #%d (multiple inheritance) taken as the class's\n",
             (int16_t)rd16(rec + 14));
        index &= 0x7FFF;
    }
    char id[ASLM_ID_LEN];
    aslm_cstr(idrec + ASLM_IDREC_ID, id, sizeof id);
    int si = -1;
    gaddr target = aslm_resolve68(id, rd16(idrec + ASLM_IDREC_VERSION), kind, index, &si);
    if (!target) {
        LOGF(LOG_UNIMPL, "aslm: %s #%d not there (from %08X)\n", id, index, rd32(c->a[7]));
        c->pc = missing68;
        return;
    }
    LOGF(LOG_TRAPS, "aslm: %s #%d -> %08X\n", id, index, target);
    wr32(rec, target);
    aslm_note_bound(rec, si, c->d[0]); /* D0 the caller's TLibraryManager */
    if (kind == ASLM_K_DTOR || kind == ASLM_K_CTOR) { /* a destructor's or constructor's: the count */
        gaddr k = aslm_class_counter(si);
        if (k) {
            if (!rd32(idrec))
                wr32(idrec, k);
            if (kind == ASLM_K_CTOR)
                wr32(k + 8, rd32(k + 8) + 1);
            else if (rd32(k + 8))
                wr32(k + 8, rd32(k + 8) - 1);
        }
    }
    c->pc = target;
}

static void dispatch_dtor68(cpu68k *c, uint16_t tw) { (void)tw, aslm_dispatch68(c, 0); }
static void dispatch_ctor68(cpu68k *c, uint16_t tw) { (void)tw, aslm_dispatch68(c, 1); }
static void dispatch_method68(cpu68k *c, uint16_t tw) { (void)tw, aslm_dispatch68(c, 2); }
static void dispatch_function68(cpu68k *c, uint16_t tw) { (void)tw, aslm_dispatch68(c, 3); }
static void dispatch_nonvirtual68(cpu68k *c, uint16_t tw) { (void)tw, aslm_dispatch68(c, 4); }

/* The routine of a class or function set at an index for 68k code: ours
 * (the root's, Open Transport's) or a library's. */
gaddr aslm_resolve68(const char *id, uint16_t version, int kind, int index, int *set_out)
{
    (void)version;
    gaddr t = aslm_root_export(id, kind, index, false);
    if (t)
        return t;
    t = ot_68k_routine(id, index);
    if (t)
        return t;
    aslm_scan();
    for (int i = 0; i < aslm_nsets; i++)
        if (!aslm_sets[i].ppc && !strcmp(aslm_sets[i].id, id)) {
            if (set_out)
                *set_out = i;
            if (aslm_sets[i].flags & ASLM_FUNCTION_SET)
                return aslm_set_routine(i, index);
            return aslm_class_routine(i, kind, index);
        }
    return 0;
}

/* LoadLibraryManager's routine at the global's $64 (D0 1 load, 2
 * unload): ours is always loaded; D0 true. */
static void loader68(cpu68k *c, uint16_t tw)
{
    (void)tw;
    return_c(c, 1);
}

/* The manager's global, made when 68k code first looks for it (Gestalt
 * asked for Open Transport, whose glue goes on to it) or when a library
 * loads: the Expand Memory record grown to hold its pointer. */
void aslm_prepare68(void)
{
    if (!g68 || !root68) {
        memset(vt_stub, 0, sizeof vt_stub);
        memset(vtlib_stub, 0, sizeof vtlib_stub);
        g68 = tb_NewPtr(ASLM_GLOBAL_SIZE, true, true);
        if (!g68)
            return;
        vt68 = make_vtable68(VT_MANAGER, vt_stub);
        vtlib68 = make_vtable68(VT_LIBRARY, vtlib_stub);
        libside68 = tb_NewPtr(16, true, true);
        if (!vt68 || !vtlib68 || !libside68)
            return;
        wr32(libside68, vtlib68);
        root68 = new_manager68(0);
        static const char *const names[ASLM_KINDS] = { "ASLM destructor dispatch", "ASLM constructor dispatch",
                                                       "ASLM method dispatch", "ASLM function dispatch",
                                                       "ASLM non-virtual method dispatch" };
        static const native_fn fns[ASLM_KINDS] = { dispatch_dtor68, dispatch_ctor68, dispatch_method68,
                                                   dispatch_function68, dispatch_nonvirtual68 };
        for (int k = 0; k < ASLM_KINDS; k++) {
            disp68[k] = native_register(fns[k], names[k], 0);
            wr32(g68 + aslm_dispatch_at[k], disp68[k]);
        }
        missing68 = native_register(missing, "ASLM missing routine", 0);
        loader_stub = native_register(loader68, "ASLM LoadLibraryManager", 0);
        wr32(g68 + ASLM_G_ROOT, root68);
        wr32(g68 + ASLM_G_LOADER, loader_stub);
    }
    gaddr em = rd32(LM_EXPAND_MEM);
    if (!em || tb_GetPtrSize(em) < kExpandMemMin) {
        gaddr grown = tb_NewPtr(kExpandMemMin, true, true);
        if (grown) {
            if (em)
                gmemcpy(grown, em, (uint32_t)tb_GetPtrSize(em));
            wr32(LM_EXPAND_MEM, grown);
            em = grown;
        }
    }
    if (em)
        wr32(em + kSLMGlobalOffset, g68);
}

/* At startup, as the manager's INIT ran then: programs that look for it
 * before anything else (the glue's IsLibraryManagerLoaded, FoxPro's
 * SET LIBRARY) find it. */
void aslm_boot(void) { aslm_prepare68(); }

void aslm_reset(void)
{
    g68 = root68 = vt68 = libside68 = vtlib68 = missing68 = loader_stub = 0;
    memset(disp68, 0, sizeof disp68);
    memset(vt_stub, 0, sizeof vt_stub);
    memset(vtlib_stub, 0, sizeof vtlib_stub);
    memset(aslm_libs, 0, sizeof aslm_libs);
    memset(aslm_sets, 0, sizeof aslm_sets);
    aslm_nlibs = aslm_nsets = 0;
    aslm_clients = 0;
    aslm_loading = -1;
    scanned = false;
    scan_app[0] = 0;
    aslm_root_reset();
    aslm_rootc_reset();
    aslm_ppc_reset();
    aslm_class_reset();
}

/* Whether a class or function set is there for 68k code, its library
 * loaded (LoadFunctionSet, LoadClass). */
bool aslm_load_set68(const char *id)
{
    if (aslm_root_has(id) || ot_68k_has_set(id))
        return true;
    aslm_scan();
    for (int i = 0; i < aslm_nsets; i++)
        if (!aslm_sets[i].ppc && !strcmp(aslm_sets[i].id, id))
            return aslm_set_ready(i);
    return false;
}

/* ---- What other managers ask ---- */

bool aslm_is_code68(gaddr a)
{
    for (int i = 0; i < aslm_nlibs; i++) {
        const aslm_lib *L = &aslm_libs[i];
        if (!L->loaded || L->ppc)
            continue;
        for (int s = 1; s < L->nseg; s++)
            if (L->seg[s] && a >= L->seg[s] && a < L->seg[s] + L->seglen[s])
                return true;
        if (a >= L->a5 && a < L->a5 + L->above) /* a jump table entry */
            return true;
    }
    return false;
}

/* A function set's routine by name for 68k code, its library loaded:
 * Open Transport's STREAMS modules on a 68k Mac ("OTModl$Proxy",
 * "GetOTProxyInstallInfo"). */
gaddr aslm_function68(const char *set, const char *name)
{
    aslm_scan();
    for (int i = 0; i < aslm_nsets; i++)
        if (!aslm_sets[i].ppc && !strcmp(aslm_sets[i].id, set)) {
            aslm_pin_lib(aslm_sets[i].lib); /* Open Transport keeps the module's library for the run */
            return aslm_set_routine_named(i, name);
        }
    return 0;
}

/* Whether a 68k library exports the set (without loading it). */
bool aslm_has_set68(const char *set)
{
    aslm_scan();
    for (int i = 0; i < aslm_nsets; i++)
        if (!aslm_sets[i].ppc && !strcmp(aslm_sets[i].id, set))
            return true;
    return false;
}
