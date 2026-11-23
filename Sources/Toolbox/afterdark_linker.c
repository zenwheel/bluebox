/*
 * After Dark 3's linker ('ADdl'), its 68k half: what the 68k modules of
 * After Dark 3 and 4 link their code with (afterdark.c has the half the
 * PowerPC modules use, the resource databases, and the table itself).
 *
 * A module's 68k code is in segments, each named by a 'JOHN' resource
 * (8 bytes: the code's size and the data's) and made of the resources
 * with its ID:
 *
 *   CODE  the code, no header
 *   DATA  the segment's globals as they start
 *   JUMP  its jump table: 8 bytes an entry, the first word the routine's
 *         offset in the code
 *   SYMS  what it exports: 14 bytes a symbol, the long at 0 the offset of
 *         its name in NAME, the word at 10 says code (1: the offset at 12
 *         is into the segment's jump table) or data (0: into its globals)
 *   NAME  the names: Pascal strings, each after a word (its record's size)
 *   CREL  the code's relocations, DREL the data's: 12 bytes each, the
 *         long at 2 the offset of what to change, the word at 6 its kind,
 *         the long at 8 what it refers to: a name in NAME (> 0), the
 *         segment's own globals (0), its own jump table (-1), or nothing
 *         to change (-2, -4)
 *
 * A module's own segments are its file's 'JOHN' resources; the libraries
 * its 'dll#' names (a count, then Pascal strings: LIB510_Canvas ...) are
 * segments by those names in the library file it gives (":Module
 * Resources:After Dark 4.0 Library", whose "Runtime" segment comes first).
 * Linking makes one A5 world for them all, as an application's: the
 * globals below A5, the libraries' first and then the module's, each
 * segment's in a place of its own; 32 bytes; then the jump tables, the
 * runtime's, the libraries', the module's.  Each jump table entry becomes
 * a JMP to its routine; the exports go in one table by name; then a word
 * a CREL entry points at (an A5 offset) has the symbol's A5 offset, its
 * segment's globals' or jump table's added, and a DREL entry's long gets
 * the symbol's address or its segment's globals' or jump table's added.
 * The module's main is the symbol it names (module_main), called with A5
 * at the world.  Each connection's code is its own copy, relocated for its
 * world.
 *
 * The routines, by their offset in the table (Pascal; Berkeley Systems'
 * own 68k code, After Dark 4.0's control panel, has them so):
 *
 *    2 Link(params, dll, entry, *conn): OSErr     the default library
 *   62 LinkLibrary(params, dll, entry, *conn, path): OSErr
 *   70 LinkWith(record, *conn): OSErr   { dll; entry; FSSpec library,
 *                                       module; Handle segment IDs }
 *    6 Unlink(conn)      10 GetMain(conn, *main, *a5)
 *   14 FindSymbol(conn, name): Ptr     18 DoneLinking(conn)
 *   22 ReleaseLinkData(conn)   (the symbols and relocations: nothing kept)
 *   42 EnterModule()  46 LeaveModule(): the resource files the module
 *      opened go back on the chain while it runs, and off it between calls
 *   50 GetSharedCode(*FSSpec): OSErr    54 GetDatabaseName(name)
 *   58 GetSoundName(name)   66 SharedFileExists(x, path): OSErr
 *   74 MakeSpec(*FSSpec, path): OSErr   (a path from the After Dark Files
 *      folder, as the libraries' and databases' are)
 *
 * After Dark 3's own format (SYMT, CRLT, DRLT, MAIN and PORT) is refused:
 * nothing in the archive was linked with it.
 *
 * Gestalt 'ADfd' is After Dark 3's: a routine, pascal OSErr
 * (short *vRefNum, long *dirID), giving the After Dark Files folder, the
 * one a module's shared files are found from; -1 means the module's own.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tb_internal.h"

enum { ADL_CONNS = 4, ADL_SEGS = 48, JT_GAP = 32 };
enum { errUnresolvedCode = 7, errBadReloc = 8, errUnresolvedData = 9 };

typedef struct {
    int16_t rn, id;
    int32_t data_off;   /* its globals, from A5 */
    int32_t jt_off;     /* its jump table, from the world's */
    gaddr code;         /* its CODE, detached and locked: this connection's copy */
} adl_seg;

typedef struct {
    gaddr handle;       /* what the module holds */
    int16_t lib_rn;     /* the library file, opened here */
    gaddr world;        /* the A5 world's block */
    gaddr a5, main;
    int nsegs;
    adl_seg seg[ADL_SEGS];
} adl_conn;

static struct {
    adl_conn c[ADL_CONNS];
    gaddr aside;        /* the module's resource files, off the chain between its calls */
    gaddr saved_top;    /* the chain's top when it was called */
    bool entered;       /* EnterModule called, LeaveModule not yet */
} adl;

static const char *const shared_names[3] = { ":Shared Resources:Shared Code", ":Shared Resources:Resource Database",
                                             ":Shared Resources:Shared Sound" };

/* ------------------------------------------------------------------ */
/* The symbols, while linking (the host's, gone when Link answers) */

typedef struct {
    uint32_t hash, name; /* name: its offset in the pool (a length byte, then the text) */
    gaddr addr;
} sym;

static struct {
    sym *tab;
    uint32_t cap, n;
    uint8_t *pool;
    uint32_t pool_len, pool_cap;
} st;

static uint32_t name_hash(const uint8_t *s)
{
    uint32_t h = 2166136261u;
    for (int i = 0; i <= s[0]; i++)
        h = (h ^ s[i]) * 16777619u;
    return h;
}

static sym *sym_slot(const uint8_t *s, uint32_t h)
{
    for (uint32_t i = h & (st.cap - 1);; i = (i + 1) & (st.cap - 1)) {
        sym *e = &st.tab[i];
        if (!e->addr && !e->name && !e->hash)
            return e;
        const uint8_t *t = st.pool + e->name;
        if (e->hash == h && t[0] == s[0] && !memcmp(t + 1, s + 1, s[0]))
            return e;
    }
}

static bool sym_grow(void)
{
    uint32_t cap = st.cap ? st.cap * 2 : 1024;
    sym *old = st.tab;
    uint32_t ocap = st.cap;
    st.tab = bb_malloc(cap * sizeof(sym), BB_BYTES);
    if (!st.tab) {
        st.tab = old;
        return false;
    }
    memset(st.tab, 0, cap * sizeof(sym));
    st.cap = cap;
    for (uint32_t i = 0; i < ocap; i++)
        if (old[i].hash || old[i].name || old[i].addr)
            *sym_slot(st.pool + old[i].name, old[i].hash) = old[i];
    bb_free(old);
    return true;
}

/* Later definitions win, as in After Dark's table. */
static bool sym_add(const uint8_t *s, gaddr addr)
{
    if ((st.n + 1) * 2 > st.cap && !sym_grow())
        return false;
    uint32_t h = name_hash(s);
    sym *e = sym_slot(s, h);
    if (e->hash || e->name || e->addr) {
        e->addr = addr;
        return true;
    }
    uint32_t need = (uint32_t)s[0] + 1;
    if (st.pool_len + need > st.pool_cap) {
        uint32_t cap = st.pool_cap ? st.pool_cap * 2 : 65536;
        while (cap < st.pool_len + need)
            cap *= 2;
        uint8_t *p = bb_malloc(cap, BB_BYTES);
        if (!p)
            return false;
        if (st.pool)
            memcpy(p, st.pool, st.pool_len);
        bb_free(st.pool);
        st.pool = p;
        st.pool_cap = cap;
        e = sym_slot(s, h); /* the pool moved, not the table */
    }
    memcpy(st.pool + st.pool_len, s, need);
    e->hash = h;
    e->name = st.pool_len;
    e->addr = addr;
    st.pool_len += need;
    st.n++;
    return true;
}

static gaddr sym_find(const uint8_t *s)
{
    if (!st.cap)
        return 0;
    sym *e = sym_slot(s, name_hash(s));
    return e->hash || e->name ? e->addr : 0;
}

static void sym_free(void)
{
    bb_free(st.tab);
    bb_free(st.pool);
    memset(&st, 0, sizeof st);
}

/* ------------------------------------------------------------------ */
/* Segments */

static int32_t res_size(uint32_t type, int16_t id)
{
    gaddr h = tb_Get1Resource((int32_t)type, id);
    return h && rd32(h) ? tb_GetHandleSize(h) : 0;
}

/* A resource's bytes, copied (the handle can move under the next call). */
static uint8_t *res_copy(uint32_t type, int16_t id, uint32_t *len)
{
    *len = 0;
    gaddr h = tb_Get1Resource((int32_t)type, id);
    if (!h || !rd32(h))
        return NULL;
    int32_t n = tb_GetHandleSize(h);
    uint8_t *b = n > 0 ? bb_malloc((size_t)n, BB_BYTES) : NULL;
    if (b) {
        memcpy(b, gptr(mem_strip(rd32(h))), (size_t)n);
        *len = (uint32_t)n;
    }
    return b;
}

static void put_bytes(gaddr dst, const void *src, uint32_t n)
{
    memcpy(gptr(dst), src, n);
    mem_wrote(dst, n);
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }

/* A segment by its 'JOHN' resource. */
static int16_t add_seg(adl_conn *k, int16_t rn, gaddr john)
{
    if (!john || !rd32(john))
        return -192; /* resNotFound */
    if (k->nsegs == ADL_SEGS)
        return -108;
    gaddr idp = mm_scratch_ptr(2, true);
    tb_GetResInfo(john, idp, 0, 0);
    int16_t id = (int16_t)rd16(idp);
    tb_DisposePtr(idp);
    for (int i = 0; i < k->nsegs; i++)
        if (k->seg[i].rn == rn && k->seg[i].id == id)
            return 0;
    if (res_size(fourcc("SYMT"), id))
        return errBadReloc; /* After Dark 3's own format */
    adl_seg *g = &k->seg[k->nsegs++];
    memset(g, 0, sizeof *g);
    g->rn = rn;
    g->id = id;
    return 0;
}

/* The exports of a segment, or the address of one name in them (find). */
static gaddr exports(adl_conn *k, adl_seg *g, gaddr jtbase, const uint8_t *find)
{
    uint32_t nsyms, nnames;
    uint8_t *syms = res_copy(fourcc("SYMS"), g->id, &nsyms);
    uint8_t *names = res_copy(fourcc("NAME"), g->id, &nnames);
    gaddr found = 0;
    for (uint32_t i = 0; syms && i + 14 <= nsyms; i += 14) {
        uint32_t no = be32(syms + i);
        if (!names || no >= nnames || no + 1 + names[no] > nnames)
            continue;
        gaddr addr = (be16(syms + i + 10) ? jtbase + (uint32_t)g->jt_off : k->a5 + (uint32_t)g->data_off) +
                     (uint32_t)(int32_t)(int16_t)be16(syms + i + 12);
        if (find) {
            if (names[no] == find[0] && !memcmp(names + no + 1, find + 1, find[0]))
                found = addr;
        } else if (!sym_add(names + no, addr)) {
            found = 1;
            break;
        }
    }
    bb_free(syms);
    bb_free(names);
    return found;
}

/* The CREL (code) or DREL (data) relocations of a segment. */
static int16_t relocate(adl_conn *k, adl_seg *g, gaddr jtbase, bool data)
{
    uint32_t n, nnames;
    uint8_t *rel = res_copy(fourcc(data ? "DREL" : "CREL"), g->id, &n);
    uint8_t *names = res_copy(fourcc("NAME"), g->id, &nnames);
    gaddr base = data ? k->a5 + (uint32_t)g->data_off : mem_strip(rd32(g->code));
    gaddr own_data = k->a5 + (uint32_t)g->data_off, own_jt = jtbase + (uint32_t)g->jt_off;
    int16_t err = 0;
    for (uint32_t i = 0; rel && i + 12 <= n && !err; i += 12) {
        gaddr at = base + be32(rel + i + 2);
        int16_t kind = (int16_t)be16(rel + i + 6);
        int32_t ref = (int32_t)be32(rel + i + 8);
        if (ref > 0) {
            gaddr s = 0;
            if (names && (uint32_t)ref < nnames && (uint32_t)ref + 1 + names[ref] <= nnames)
                s = sym_find(names + ref);
            if (!s) {
                LOGF(LOG_TRAPS, "  After Dark's linker: %.*s isn't defined\n", names ? names[ref] : 0,
                     names ? (const char *)names + ref + 1 : "");
                err = data ? errUnresolvedData : errUnresolvedCode;
            } else if (!data) {
                if (kind == -4 || kind == -5)
                    wr32(at - 2, rd32(at - 2) + (s - k->a5));
                else
                    wr16(at, (uint16_t)(rd16(at) + (uint16_t)(s - k->a5)));
            } else if (kind == 0) {
                wr16(at, (uint16_t)(rd16(at) + (uint16_t)(s - k->a5)));
            } else if (kind == -1) {
                wr32(at, s);
            } else {
                wr32(at, rd32(at) + (s - k->a5));
            }
        } else if (ref == 0) {
            if (data)
                wr32(at, rd32(at) + own_data);
            else
                wr16(at, (uint16_t)(rd16(at) + (uint16_t)(own_data - k->a5)));
        } else if (ref == -1) {
            if (data)
                wr32(at, rd32(at) + own_jt);
            else
                wr16(at, (uint16_t)(rd16(at) + (uint16_t)(own_jt - k->a5)));
        } else if (!data && (ref == -2 || ref == -4)) {
            /* an A5 offset that stays */
        } else if (!data && (ref == -5 || ref == -6)) {
            wr32(at - 2, rd32(at - 2) + be32(rel + i + 2) - 2);
        } else {
            err = errBadReloc;
        }
    }
    bb_free(rel);
    bb_free(names);
    return err;
}

static gaddr jt_base(const adl_conn *k) { return k->a5 + JT_GAP; }

/* ------------------------------------------------------------------ */
/* Connections */

static adl_conn *conn_of(gaddr h)
{
    for (int i = 0; h && i < ADL_CONNS; i++)
        if (adl.c[i].handle == h)
            return &adl.c[i];
    return NULL;
}

static void unlink_conn(adl_conn *k)
{
    for (int i = 0; i < k->nsegs; i++)
        if (k->seg[i].code) {
            tb_HUnlock(k->seg[i].code);
            tb_DisposeHandle(k->seg[i].code);
        }
    if (k->world)
        tb_DisposePtr(k->world);
    if (k->lib_rn > 0)
        tb_CloseResFile(k->lib_rn);
    if (k->handle)
        tb_DisposePtr(k->handle);
    memset(k, 0, sizeof *k);
}

/* Link a module: the library file at lib (a host path), the module's
 * segments from its file (or by the IDs in ids), the libraries dll names. */
static int16_t link_module(const char *lib, int16_t module_rn, gaddr dll, gaddr entry, gaddr ids, gaddr *out)
{
    *out = 0;
    adl_conn *k = NULL;
    for (int i = 0; i < ADL_CONNS && !k; i++)
        if (!adl.c[i].handle)
            k = &adl.c[i];
    if (!k)
        return -108;
    memset(k, 0, sizeof *k);
    k->handle = tb_NewPtr(8, false, true);
    if (!k->handle)
        return -108;
    wr32(k->handle, fourcc("ADdl"));
    int16_t saved = tb_CurResFile();
    int16_t err = 0;
    k->lib_rn = lib ? afterdark_open_res_file(lib) : -43;
    if (k->lib_rn <= 0)
        err = k->lib_rn;

    /* The segments: the runtime, the libraries, the module's own. */
    gaddr name = mm_scratch_ptr(256, true);
    if (!err) {
        tb_UseResFile(k->lib_rn);
        wr8(name, 7);
        memcpy(gptr(name + 1), "Runtime", 7);
        gaddr rt = tb_Get1NamedResource((int32_t)fourcc("JOHN"), name);
        if (rt)
            err = add_seg(k, k->lib_rn, rt);
    }
    if (!err && dll && rd32(dll)) {
        tb_HLock(dll);
        gaddr p = mem_strip(rd32(dll));
        int n = (int16_t)rd16(p);
        p += 2;
        for (int i = 0; i < n && !err; i++) {
            gmemcpy(name, p, (uint32_t)rd8(p) + 1);
            p += (uint32_t)rd8(p) + 1;
            tb_UseResFile(k->lib_rn);
            gaddr john = tb_Get1NamedResource((int32_t)fourcc("JOHN"), name);
            if (!john)
                LOGF(LOG_TRAPS, "  After Dark's linker: no library %.*s\n", rd8(name), (const char *)gptr(name + 1));
            err = add_seg(k, k->lib_rn, john);
        }
        tb_HUnlock(dll);
    }
    int first_own = k->nsegs;
    if (!err) {
        tb_UseResFile(module_rn);
        if (ids && rd32(ids)) {
            int n = (int16_t)rd16(mem_strip(rd32(ids)));
            for (int i = 0; i < n && !err; i++)
                err = add_seg(k, module_rn,
                              tb_Get1Resource((int32_t)fourcc("JOHN"), (int16_t)rd16(mem_strip(rd32(ids)) + 2 + 2 * (uint32_t)i)));
        } else {
            int n = tb_Count1Resources((int32_t)fourcc("JOHN"));
            for (int i = 1; i <= n && !err; i++)
                err = add_seg(k, module_rn, tb_Get1IndResource((int32_t)fourcc("JOHN"), (int16_t)i));
        }
    }
    tb_DisposePtr(name);

    /* Where each one's globals and jump table go. */
    int32_t below = 0, jt = 0;
    for (int i = 0; i < k->nsegs && !err; i++) {
        adl_seg *g = &k->seg[i];
        tb_UseResFile(g->rn);
        int32_t dsize = res_size(fourcc("DATA"), g->id), jsize = res_size(fourcc("JUMP"), g->id);
        below += (dsize + 1) & ~1;
        g->data_off = -below;
        g->jt_off = jt;
        jt += jsize;
    }
    if (!err && (below > 0x8000 || jt + JT_GAP > 0x8000))
        err = -108; /* past what a word's A5 offset reaches */
    if (!err) {
        k->world = tb_NewPtr(below + JT_GAP + jt, false, true);
        if (!k->world)
            err = -108;
    }
    if (!err) {
        k->a5 = k->world + (uint32_t)below;
        /* QuickDraw's globals, as the program's A5 world has them. */
        wr32(k->a5, rd32(rd32(LM_CurrentA5)));
    }

    /* Each one's code (a copy of its own), jump table, globals and exports. */
    for (int i = 0; i < k->nsegs && !err; i++) {
        adl_seg *g = &k->seg[i];
        tb_UseResFile(g->rn);
        gaddr code = tb_Get1Resource((int32_t)fourcc("CODE"), g->id);
        if (!code || !rd32(code)) {
            err = -192;
            break;
        }
        tb_HNoPurge(code);
        tb_DetachResource(code);
        tb_HLock(code);
        g->code = code;
        gaddr cp = mem_strip(rd32(code));
        LOGF(LOG_TRAPS, "  After Dark's linker: segment %d of file %d, code %08X-%08X, globals at A5%+d\n", g->id, g->rn,
             cp, cp + (uint32_t)tb_GetHandleSize(code), g->data_off);
        uint32_t n;
        uint8_t *jump = res_copy(fourcc("JUMP"), g->id, &n);
        for (uint32_t j = 0; jump && j + 8 <= n; j += 8) {
            gaddr e = jt_base(k) + (uint32_t)g->jt_off + j;
            wr16(e, 0);
            wr16(e + 2, 0x4EF9); /* JMP (abs).L */
            wr32(e + 4, cp + (uint32_t)(int32_t)(int16_t)be16(jump + j));
        }
        bb_free(jump);
        uint8_t *dat = res_copy(fourcc("DATA"), g->id, &n);
        if (dat)
            put_bytes(k->a5 + (uint32_t)g->data_off, dat, n);
        bb_free(dat);
        if (exports(k, g, jt_base(k), NULL))
            err = -108;
    }
    for (int i = 0; i < k->nsegs && !err; i++) {
        tb_UseResFile(k->seg[i].rn);
        err = relocate(k, &k->seg[i], jt_base(k), false);
        if (!err)
            err = relocate(k, &k->seg[i], jt_base(k), true);
    }
    if (!err && entry && rd8(entry)) {
        uint8_t e[256];
        memcpy(e, gptr(entry), (size_t)rd8(entry) + 1);
        k->main = sym_find(e);
        if (!k->main)
            err = errUnresolvedCode;
    }
    sym_free();
    tb_UseResFile(saved);
    tb_FlushCodeCache();
    LOGF(LOG_TRAPS, "  After Dark's linker: %d segments (%d the module's), A5 %08X, main %08X -> %d\n", k->nsegs,
         k->nsegs - first_own, k->a5, k->main, err);
    if (err) {
        unlink_conn(k);
        return err;
    }
    *out = k->handle;
    return 0;
}

/* A library's path (a Pascal string) as the host's. */
static const char *lib_path(gaddr s, char *out, size_t outsize)
{
    char name[256];
    snprintf(name, sizeof name, "%.*s", rd8(s), (const char *)gptr(s + 1));
    return afterdark_find_file(name, out, outsize) ? out : NULL;
}

/* ------------------------------------------------------------------ */
/* The routines */

/* 2: Link(params, dll, entry, *conn): OSErr, with After Dark 3's library */
static void adl_link_default(cpu68k *c, uint16_t tw)
{
    uint32_t ret = cpu_pop32(c);
    gaddr connp = cpu_pop32(c), entry = cpu_pop32(c), dll = cpu_pop32(c);
    cpu_pop32(c); /* params */
    char path[1100];
    bool found = afterdark_find_file(shared_names[0], path, sizeof path);
    gaddr conn;
    int16_t err = link_module(found ? path : NULL, afterdark_module_file(), dll, entry, 0, &conn);
    if (connp)
        wr32(connp, conn);
    wr16(c->a[7], (uint16_t)err);
    cpu_push32(c, ret);
}

/* 62: LinkLibrary(params, dll, entry, *conn, path): OSErr */
static void adl_link_library(cpu68k *c, uint16_t tw)
{
    uint32_t ret = cpu_pop32(c);
    gaddr path = cpu_pop32(c), connp = cpu_pop32(c), entry = cpu_pop32(c), dll = cpu_pop32(c);
    cpu_pop32(c); /* params */
    char host[1100];
    const char *lib = lib_path(path && rd8(path) ? path : 0, host, sizeof host);
    if (!path || !rd8(path))
        lib = afterdark_find_file(shared_names[0], host, sizeof host) ? host : NULL;
    gaddr conn;
    int16_t err = link_module(lib, afterdark_module_file(), dll, entry, 0, &conn);
    if (connp)
        wr32(connp, conn);
    wr16(c->a[7], (uint16_t)err);
    cpu_push32(c, ret);
}

/* 70: LinkWith(record, *conn): OSErr; the record { Handle dll;
 * StringPtr entry; FSSpec library, module; Handle segment IDs }. */
static void adl_link_with(cpu68k *c, uint16_t tw)
{
    uint32_t ret = cpu_pop32(c);
    gaddr connp = cpu_pop32(c), rec = cpu_pop32(c);
    char lib[1100], module[1100];
    int16_t err = -43, rn = 0;
    gaddr conn = 0;
    if (rec && fm_host_path((int16_t)rd16(rec + 8), (int32_t)rd32(rec + 10), rec + 14, true, lib, sizeof lib)) {
        rn = afterdark_module_file();
        if (rd8(rec + 84) &&
            fm_host_path((int16_t)rd16(rec + 78), (int32_t)rd32(rec + 80), rec + 84, true, module, sizeof module)) {
            char own[1100];
            if (!rm_host_path(rn, own, sizeof own) || strcmp(own, module)) {
                rn = afterdark_open_res_file(module);
            }
        }
        err = rn > 0 ? link_module(lib, rn, rd32(rec), rd32(rec + 4), rd32(rec + 148), &conn) : rn;
    }
    if (connp)
        wr32(connp, conn);
    wr16(c->a[7], (uint16_t)err);
    cpu_push32(c, ret);
}

/* 6: Unlink(conn) */
static void adl_unlink(cpu68k *c, uint16_t tw)
{
    uint32_t ret = cpu_pop32(c);
    adl_conn *k = conn_of(cpu_pop32(c));
    if (k)
        unlink_conn(k);
    cpu_push32(c, ret);
}

/* 10: GetMain(conn, *main, *a5) */
static void adl_get_main(cpu68k *c, uint16_t tw)
{
    uint32_t ret = cpu_pop32(c);
    gaddr a5p = cpu_pop32(c), mainp = cpu_pop32(c);
    adl_conn *k = conn_of(cpu_pop32(c));
    if (mainp)
        wr32(mainp, k ? k->main : 0);
    if (a5p)
        wr32(a5p, k ? k->a5 : 0);
    cpu_push32(c, ret);
}

/* 14: FindSymbol(conn, name): Ptr */
static void adl_find_symbol(cpu68k *c, uint16_t tw)
{
    uint32_t ret = cpu_pop32(c);
    gaddr name = cpu_pop32(c);
    adl_conn *k = conn_of(cpu_pop32(c));
    gaddr found = 0;
    if (k && name) {
        uint8_t s[256];
        memcpy(s, gptr(name), (size_t)rd8(name) + 1);
        int16_t saved = tb_CurResFile();
        for (int i = 0; i < k->nsegs; i++) {
            tb_UseResFile(k->seg[i].rn);
            gaddr a = exports(k, &k->seg[i], jt_base(k), s);
            if (a)
                found = a;
        }
        tb_UseResFile(saved);
        LOGF(LOG_TRAPS, "  After Dark's linker: %.*s at %08X\n", s[0], (const char *)s + 1, found);
    }
    wr32(c->a[7], found);
    cpu_push32(c, ret);
}

/* 18: DoneLinking(conn), 22: ReleaseLinkData(conn): what After Dark
 * kept for linking, which nothing here keeps. */
static void adl_conn_noop(cpu68k *c, uint16_t tw)
{
    uint32_t ret = cpu_pop32(c);
    cpu_pop32(c);
    cpu_push32(c, ret);
}

static gaddr map_next(gaddr maph) { return rd32(mem_strip(rd32(maph)) + 16); }
static void map_set_next(gaddr maph, gaddr next) { wr32(mem_strip(rd32(maph)) + 16, next); }

/* 42: EnterModule(): the files the module opened before go back on top. */
static void adl_enter(cpu68k *c, uint16_t tw)
{
    adl.saved_top = rd32(LM_TopMapHndl);
    adl.entered = true;
    if (adl.aside) {
        gaddr h = adl.aside;
        while (map_next(h))
            h = map_next(h);
        map_set_next(h, adl.saved_top);
        wr32(LM_TopMapHndl, adl.aside);
    }
}

/* 46: LeaveModule(): those it opened since are kept aside. */
static void adl_leave(cpu68k *c, uint16_t tw)
{
    if (!adl.entered)
        return;
    adl.entered = false;
    gaddr top = rd32(LM_TopMapHndl), prev = 0, h = top;
    while (h && h != adl.saved_top) {
        prev = h;
        h = map_next(h);
    }
    if (prev && h == adl.saved_top) {
        map_set_next(prev, 0);
        adl.aside = top;
        wr32(LM_TopMapHndl, adl.saved_top);
        /* the current file stays one the chain has */
        bool in = false;
        for (gaddr m = adl.saved_top; m && !in; m = map_next(m))
            in = (int16_t)rd16(mem_strip(rd32(m)) + 20) == tb_CurResFile();
        if (!in && adl.saved_top)
            tb_UseResFile((int16_t)rd16(mem_strip(rd32(adl.saved_top)) + 20));
    } else {
        adl.aside = 0;
    }
}

/* 50: GetSharedCode(*FSSpec): OSErr */
static void adl_shared_code(cpu68k *c, uint16_t tw)
{
    uint32_t ret = cpu_pop32(c);
    gaddr spec = cpu_pop32(c);
    char path[1100];
    int16_t err = afterdark_find_file(shared_names[0], path, sizeof path) ? 0 : -43;
    if (!err && spec)
        fm_spec_for_path(path, spec);
    wr16(c->a[7], (uint16_t)err);
    cpu_push32(c, ret);
}

static void copy_name(gaddr out, int i)
{
    size_t n = strlen(shared_names[i]);
    wr8(out, (uint8_t)n);
    put_bytes(out + 1, shared_names[i], (uint32_t)n);
}

/* 54: GetDatabaseName(name), 58: GetSoundName(name) */
static void adl_database_name(cpu68k *c, uint16_t tw)
{
    uint32_t ret = cpu_pop32(c);
    gaddr out = cpu_pop32(c);
    if (out)
        copy_name(out, 1);
    cpu_push32(c, ret);
}

static void adl_sound_name(cpu68k *c, uint16_t tw)
{
    uint32_t ret = cpu_pop32(c);
    gaddr out = cpu_pop32(c);
    if (out)
        copy_name(out, 2);
    cpu_push32(c, ret);
}

/* 66: SharedFileExists(x, path): OSErr */
static void adl_file_exists(cpu68k *c, uint16_t tw)
{
    uint32_t ret = cpu_pop32(c);
    gaddr path = cpu_pop32(c);
    cpu_pop32(c);
    char host[1100];
    wr16(c->a[7], (uint16_t)(path && lib_path(path, host, sizeof host) ? 0 : -43));
    cpu_push32(c, ret);
}

/* 74: MakeSpec(*FSSpec, path): OSErr */
static void adl_make_spec(cpu68k *c, uint16_t tw)
{
    uint32_t ret = cpu_pop32(c);
    gaddr path = cpu_pop32(c), spec = cpu_pop32(c);
    char host[1100];
    int16_t err = path && lib_path(path, host, sizeof host) ? 0 : -43;
    if (!err && spec)
        fm_spec_for_path(host, spec);
    wr16(c->a[7], (uint16_t)err);
    cpu_push32(c, ret);
}

/* Gestalt 'ADfd': pascal OSErr (short *vRefNum, long *dirID), the After
 * Dark Files folder, which a module's shared files are found from; -1:
 * there's none, the module's own folder. */
static void adl_find_folder(cpu68k *c, uint16_t tw)
{
    uint32_t ret = cpu_pop32(c);
    gaddr dirp = cpu_pop32(c), vrefp = cpu_pop32(c);
    int16_t err = -1;
    char dir[1100];
    if (afterdark_files_folder(dir, sizeof dir - 2)) {
        /* A name in the folder: the folder is its parent. */
        gaddr spec = mm_scratch_ptr(70, true);
        strcat(dir, "/x");
        fm_spec_for_path(dir, spec);
        if (vrefp)
            wr16(vrefp, rd16(spec));
        if (dirp)
            wr32(dirp, rd32(spec + 2));
        tb_DisposePtr(spec);
        err = 0;
    }
    LOGF(LOG_TRAPS, "  After Dark: the After Dark Files folder -> %d\n", err);
    wr16(c->a[7], (uint16_t)err);
    cpu_push32(c, ret);
}

static gaddr find_folder_stub;

/* The routines' stubs, in the table's slots (slot n at offset 2 + 4n). */
void adl_register(gaddr *stubs, int n)
{
    static const struct {
        int slot;
        native_fn fn;
        const char *name;
    } r[] = {
        { 0, adl_link_default, "AD Link" },           { 1, adl_unlink, "AD Unlink" },
        { 2, adl_get_main, "AD GetMain" },            { 3, adl_find_symbol, "AD FindSymbol" },
        { 4, adl_conn_noop, "AD DoneLinking" },       { 5, adl_conn_noop, "AD ReleaseLinkData" },
        { 10, adl_enter, "AD EnterModule" },          { 11, adl_leave, "AD LeaveModule" },
        { 12, adl_shared_code, "AD GetSharedCode" },  { 13, adl_database_name, "AD GetDatabaseName" },
        { 14, adl_sound_name, "AD GetSoundName" },    { 15, adl_link_library, "AD LinkLibrary" },
        { 16, adl_file_exists, "AD SharedFileExists" }, { 17, adl_link_with, "AD LinkWith" },
        { 18, adl_make_spec, "AD MakeSpec" },
    };
    for (size_t i = 0; i < sizeof r / sizeof r[0]; i++)
        if (r[i].slot < n)
            stubs[r[i].slot] = native_register(r[i].fn, r[i].name, 0);
    find_folder_stub = native_register(adl_find_folder, "AD FindFolder", 0);
}

gaddr adl_find_folder_proc(void) { return find_folder_stub; }

/* The module's run is over: its connections and the files it kept aside. */
void adl_end(void)
{
    if (adl.aside) {
        adl.saved_top = rd32(LM_TopMapHndl);
        adl_enter(NULL, 0);
    }
    adl.aside = adl.saved_top = 0;
    adl.entered = false;
    for (int i = 0; i < ADL_CONNS; i++)
        if (adl.c[i].handle)
            unlink_conn(&adl.c[i]);
}
