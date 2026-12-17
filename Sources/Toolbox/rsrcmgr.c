/*
 * Resource Manager.
 *
 * Each open resource file has its map loaded into a guest handle in the
 * original format, chained through the "next map" field from TopMapHndl, so
 * apps that walk maps directly see what they expect.  Reference entries hold
 * the resource's handle once loaded.  Resource data comes from the host copy
 * of the fork and is decompressed on load when needed.
 *
 * Map layout: 16-byte header copy, next map handle (16), refnum (20),
 * file attributes (22), type list offset (24), name list offset (26).
 */
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "filemgr_internal.h"
#include "forks.h"
#include "tb_internal.h"
#include "trap.h"

#define MAX_RESFILES 64

enum { rfNumErr = -51, wrPermErr = -61, dskFulErr = -34 };

typedef struct {
    bool used;
    int16_t refnum;
    char *path;       /* host path, NULL for in-memory files */
    uint8_t *fork;    /* host copy of the resource fork */
    uint32_t len;
    gaddr maph;       /* guest handle to the map */
    bool read_only;
    bool rd_perm;     /* opened with fsRdPerm: its fork isn't written through the File Manager */
    bool gone;        /* its file changed or went while the program hibernated: never written */
    int64_t disk[4];  /* the file as read or last written (fm_disk_stamp) */
} resfile;

/* A compressed resource whose decompressor is not built in: run the
 * 'dcmp' resource the file (or System) supplies, as the Resource Manager
 * did.  Header version 8 gets (source, dest, working buffer, size);
 * version 9 gets (size, source, dest, header).  Execution starts at 0 when
 * bytes 4-7 say 'dcmp', else at the offset in bytes 2-3. */
void dcmp_native(cpu68k *c, uint16_t tw);

static bool guest_decompress(const uint8_t *d, uint32_t len, uint8_t **out, size_t *out_len)
{
    static int depth;
    int version = d[6];
    int16_t id = version == 8 ? (int16_t)((d[14] << 8) | d[15]) : (int16_t)((d[12] << 8) | d[13]);
    uint32_t hdrlen = (uint32_t)((d[4] << 8) | d[5]);
    if (hdrlen == 0) /* left unset by some compressors: the standard 18 */
        hdrlen = 18;
    uint32_t outlen = ((uint32_t)d[8] << 24) | ((uint32_t)d[9] << 16) | ((uint32_t)d[10] << 8) | d[11];
    if ((version != 8 && version != 9) || hdrlen > len || depth > 0 || !g_cpu)
        return false;
    depth++;
    gaddr code = tb_GetResource((int32_t)fourcc("dcmp"), id);
    bool ok = false;
    /* Our own 'dcmp' 0 to 3 would only fail again, on what
     * rsrc_decompress already refused. */
    if (code && rd32(code) && rd16(rd32(code) + 12) == 0x71FF &&
        native_fn_at(rd16(rd32(code) + 14)) == dcmp_native)
        code = 0;
    if (code && rd32(code)) {
        tb_HLock(code);
        gaddr base = rd32(code);
        uint32_t entry = rd32(base + 4) == fourcc("dcmp") ? 0 : rd16(base + 2);
        /* Version 8 decompresses in place, as the Resource Manager does it:
         * the compressed data sits at the end of the destination buffer,
         * which has room for the header's expansion bytes. */
        uint32_t data_len = len - hdrlen;
        uint32_t room = outlen + (version == 8 ? d[13] : 0) + 0x100;
        if (room < data_len + 0x100)
            room = data_len + 0x100;
        gaddr dst = tb_NewPtr((int32_t)room, false, true);
        gaddr in = version == 8 ? 0 : tb_NewPtr((int32_t)(len + 0x100), false, true);
        uint32_t worklen = version == 8 ? (len * 256 < 0x1000000 ? len * 256 : 0x1000000) : 0;
        gaddr work = worklen ? tb_NewPtr((int32_t)worklen, false, true) : 0;
        if (dst && (version == 8 ? work != 0 : in != 0)) {
            gaddr src = version == 8 ? dst + room - data_len : in + hdrlen;
            if (version == 8)
                gput(src, d + hdrlen, data_len);
            else
                gput(in, d, len);
            cpu68k *c = g_cpu;
            uint32_t sp = c->a[7];
            if (version == 8) {
                cpu_push32(c, src);
                cpu_push32(c, dst);
                cpu_push32(c, work);
                cpu_push32(c, data_len);
            } else {
                cpu_push32(c, data_len + 0x100);
                cpu_push32(c, src);
                cpu_push32(c, dst);
                cpu_push32(c, in);
            }
            guest_call(base + entry);
            c->a[7] = sp;
            *out = bb_malloc(outlen ? outlen : 1, BB_BYTES);
            gget(*out, dst, outlen);
            *out_len = outlen;
            ok = !c->halted;
        }
        if (work)
            tb_DisposePtr(work);
        if (dst)
            tb_DisposePtr(dst);
        if (in)
            tb_DisposePtr(in);
        tb_HUnlock(code);
    }
    depth--;
    return ok;
}

/*
 * The System's own 'dcmp' 0 to 3, for programs that get one and call it
 * themselves (Mac OS 8's Disk Tools Finder keeps 'dcmp' 0 for its own
 * segments, and stops with SysError 41 without it).  They take what the
 * Resource Manager gives them: dcmp 0 and 1 (source, destination, working
 * buffer, its size), decoding to the stream's end code; dcmp 2 and 3 (size,
 * source, destination, header), as many bytes as the header says.  The
 * trapword is $0800 plus the id (a trapword without $0800 is taken from
 * D1).
 */
void dcmp_native(cpu68k *c, uint16_t tw)
{
    unsigned id = tw & 0xFF;
    uint32_t ret = cpu_pop32(c);
    uint32_t a1 = cpu_pop32(c), a2 = cpu_pop32(c), a3 = cpu_pop32(c), a4 = cpu_pop32(c);
    cpu_push32(c, ret);
    enum { MAXIO = 16u << 20 };
    if (id <= 1) {
        gaddr src = a4, dst = a3;
        uint64_t avail = 0x100000000ull - src;
        uint8_t *out = bb_host_malloc(MAXIO);
        long n = out ? rsrc_dcmp_stream(id, gptr(src), avail < MAXIO ? (size_t)avail : MAXIO, out, MAXIO) : -1;
        if (n > 0)
            gput(dst, out, (uint32_t)n);
        else if (n < 0)
            LOGF(LOG_RSRC, "rsrc: 'dcmp' %u called on a damaged stream at %08X\n", id, src);
        bb_host_free(out);
        return;
    }
    gaddr hdr = a1, dst = a2, src = a3;
    uint8_t h[18];
    gget(h, hdr, sizeof h);
    uint32_t outlen = ((uint32_t)h[8] << 24) | ((uint32_t)h[9] << 16) | ((uint32_t)h[10] << 8) | h[11];
    uint64_t want = (uint64_t)outlen + outlen / 4 + 4096, avail = 0x100000000ull - src;
    if (want > avail)
        want = avail;
    if (want > MAXIO)
        want = MAXIO;
    uint8_t *in = bb_host_malloc(sizeof h + (size_t)want);
    if (!in)
        return;
    memcpy(in, h, sizeof h);
    gget(in + sizeof h, src, (uint32_t)want);
    uint8_t *out = NULL;
    size_t n = 0;
    char err[128];
    if (rsrc_decompress(in, sizeof h + (size_t)want, &out, &n, err, sizeof err)) {
        gput(dst, out, (uint32_t)n);
        bb_free(out);
    } else {
        LOGF(LOG_RSRC, "rsrc: 'dcmp' %u called: %s\n", id, err);
    }
    bb_host_free(in);
}

static resfile files[MAX_RESFILES];
static int16_t update_file(resfile *f);
static int16_t sys_refnum;

/* FCB-style reference numbers: 2, 96, 190, ... */
static int16_t refnum_for_slot(int i) { return (int16_t)(2 + i * 94); }

static resfile *file_for(int16_t rn)
{
    for (int i = 0; i < MAX_RESFILES; i++)
        if (files[i].used && files[i].refnum == rn)
            return &files[i];
    return NULL;
}

/* The guest map handle of an open resource file, 0 if there is none. */
gaddr rm_map_handle(int16_t rn)
{
    resfile *f = file_for(rn);
    return f ? f->maph : 0;
}

bool rm_fork_of(int16_t rn, const uint8_t **data, uint32_t *len)
{
    resfile *f = file_for(rn);
    if (!f || !f->fork)
        return false;
    *data = f->fork;
    *len = f->len;
    return true;
}

/* The host file behind a resource file's reference number. */
bool rm_host_path(int16_t rn, char *out, size_t outsize)
{
    resfile *f = file_for(rn);
    if (!f || !f->path || strlen(f->path) >= outsize)
        return false;
    strcpy(out, f->path);
    return true;
}

static resfile *file_for_map(gaddr maph)
{
    for (int i = 0; i < MAX_RESFILES; i++)
        if (files[i].used && files[i].maph == maph)
            return &files[i];
    return NULL;
}

/* ---------------------------------------------------------------------- */
/* Map access (offsets, because the map handle can move) */

static inline gaddr mp_of(gaddr maph) { return rd32(maph); }
/* The next map in the chain; none after a handle that holds no map (a
 * TopMapHndl a program wrote over: its "next" in low memory led round
 * and round, and the search never ended). */
static inline gaddr map_next(gaddr maph)
{
    gaddr m = mp_of(maph);
    if (!m)
        return 0;
    gaddr next = rd32(m + 16);
    return next != maph ? next : 0;
}
static inline int16_t map_refnum(gaddr maph) { return (int16_t)rd16(mp_of(maph) + 20); }

static unsigned map_ntypes(gaddr maph)
{
    gaddr m = mp_of(maph);
    uint16_t n = rd16(m + rd16(m + 24));
    return n == 0xFFFF ? 0 : (unsigned)n + 1;
}

/* Offset (from map start) of type entry i. */
static uint32_t type_off(gaddr maph, unsigned i)
{
    gaddr m = mp_of(maph);
    return rd16(m + 24) + 2u + i * 8u;
}

static uint32_t type_code(gaddr maph, unsigned i) { return rd32(mp_of(maph) + type_off(maph, i)); }
static unsigned type_count(gaddr maph, unsigned i) { return (unsigned)rd16(mp_of(maph) + type_off(maph, i) + 4) + 1; }

/* Offset (from map start) of reference j of type i. */
static uint32_t ref_off(gaddr maph, unsigned i, unsigned j)
{
    gaddr m = mp_of(maph);
    return rd16(m + 24) + (uint32_t)rd16(m + type_off(maph, i) + 6) + j * 12u;
}

static int find_type(gaddr maph, uint32_t type)
{
    unsigned n = map_ntypes(maph);
    for (unsigned i = 0; i < n; i++)
        if (type_code(maph, i) == type)
            return (int)i;
    return -1;
}

/* Find (type, id) in one map; returns ref offset or 0. */
static uint32_t find_ref(gaddr maph, uint32_t type, int16_t id)
{
    int t = find_type(maph, type);
    if (t < 0)
        return 0;
    unsigned n = type_count(maph, (unsigned)t);
    for (unsigned j = 0; j < n; j++) {
        uint32_t r = ref_off(maph, (unsigned)t, j);
        if ((int16_t)rd16(mp_of(maph) + r) == id)
            return r;
    }
    return 0;
}

static bool name_matches(gaddr maph, uint32_t r, gaddr pname)
{
    gaddr m = mp_of(maph);
    uint16_t noff = rd16(m + r + 2);
    if (noff == 0xFFFF)
        return false;
    gaddr n = m + rd16(m + 26) + noff;
    uint8_t len = rd8(n);
    if (len != rd8(pname))
        return false;
    for (unsigned k = 1; k <= len; k++) {
        uint8_t a = rd8(n + k), b = rd8(pname + k);
        if (a >= 'a' && a <= 'z')
            a -= 32;
        if (b >= 'a' && b <= 'z')
            b -= 32;
        if (a != b)
            return false;
    }
    return true;
}

/* The map to start a search from: CurMap, or the top if CurMap is unknown.
 * CurMap 0 is the System file, as a refnum of 0 is everywhere else (Mac OS
 * 8.1's Finder sets it with LMSetCurMap(0) for the System's 'vers' 1). */
static gaddr cur_map(void)
{
    int16_t cur = (int16_t)rd16(LM_CurMap);
    if (cur == 0)
        cur = sys_refnum;
    for (gaddr h = rd32(LM_TopMapHndl); h; h = map_next(h))
        if (map_refnum(h) == cur)
            return h;
    return rd32(LM_TopMapHndl);
}

/* Locate the reference entry holding resource handle h. */
static bool find_handle(gaddr h, gaddr *maph_out, uint32_t *ref_out, uint32_t *type_out)
{
    if (!h)
        return false;
    for (gaddr maph = rd32(LM_TopMapHndl); maph; maph = map_next(maph)) {
        unsigned nt = map_ntypes(maph);
        for (unsigned i = 0; i < nt; i++) {
            unsigned n = type_count(maph, i);
            for (unsigned j = 0; j < n; j++) {
                uint32_t r = ref_off(maph, i, j);
                if (rd32(mp_of(maph) + r + 8) == h) {
                    *maph_out = maph;
                    *ref_out = r;
                    if (type_out)
                        *type_out = type_code(maph, i);
                    return true;
                }
            }
        }
    }
    return false;
}

/* For the debugger (macsbug.c): what GetResInfo would say, ResErr left. */
bool rsrc_info_of(gaddr h, uint32_t *type, int16_t *id, char *name, size_t n, int16_t *refnum)
{
    gaddr maph;
    uint32_t r, t;
    if (!find_handle(h, &maph, &r, &t))
        return false;
    gaddr m = mp_of(maph);
    *type = t;
    *id = (int16_t)rd16(m + r);
    *refnum = map_refnum(maph);
    if (n) {
        name[0] = 0;
        uint16_t noff = rd16(m + r + 2);
        if (noff != 0xFFFF)
            pstr_to_c(m + rd16(m + 26) + noff, name, n);
    }
    return true;
}

/* ---------------------------------------------------------------------- */
/* Loading */

/* Read the data for ref r of map maph into handle h (allocating if 0). */
static gaddr load_ref_direct(gaddr maph, uint32_t r, uint32_t type)
{
    resfile *f = file_for_map(maph);
    gaddr m = mp_of(maph);
    uint8_t attrs = rd8(m + r + 4);
    uint32_t doff = rd32(m + r + 4) & 0x00FFFFFF;
    gaddr h = rd32(m + r + 8);

    if (h && rd32(h)) {
        /* Already loaded: found all the same, so no error is left over
         * from a call before (Apple's Installer 4 quits when ResError
         * after Get1Resource isn't noErr, and a failed Get1NamedResource
         * came just before). */
        set_res_err(noErr);
        return h;
    }
    if (!f) {
        set_res_err(mapReadErr);
        return 0;
    }
    if (!rd8(LM_ResLoad)) {
        if (!h) {
            h = tb_NewEmptyHandle(attrs & RES_SYS_HEAP);
            if (!h)
                return 0;
            wr32(mp_of(maph) + r + 8, h);
            tb_HSetRBit(h);
        }
        set_res_err(noErr);
        return h;
    }

    uint32_t dstart = rd32(m + 0); /* header copy: data offset */
    if ((uint64_t)dstart + doff + 4 > f->len) {
        set_res_err(mapReadErr);
        return 0;
    }
    const uint8_t *src = f->fork + dstart + doff;
    uint32_t len = ((uint32_t)src[0] << 24) | ((uint32_t)src[1] << 16) | ((uint32_t)src[2] << 8) | src[3];
    src += 4;
    if ((uint64_t)dstart + doff + 4 + len > f->len) {
        set_res_err(mapReadErr);
        return 0;
    }
    uint8_t *dec = NULL;
    size_t declen = 0;
    if ((attrs & RES_COMPRESSED) && rsrc_is_compressed(src, len)) {
        char err[128];
        if (!rsrc_decompress(src, len, &dec, &declen, err, sizeof err) &&
            !guest_decompress(src, len, &dec, &declen)) {
            char tc[5];
            log_printf("rsrc: '%s' %d: %s\n", fourcc_str(type, tc), (int16_t)rd16(m + r), err);
            set_res_err(mapReadErr);
            return 0;
        }
        src = dec;
        len = (uint32_t)declen;
    }

    gaddr zone = (attrs & RES_SYS_HEAP) ? rd32(LM_SysZone) : rd32(LM_TheZone);
    if (h) {
        gaddr saved = rd32(LM_TheZone);
        wr32(LM_TheZone, zone);
        tb_ReallocateHandle(h, (int32_t)len);
        wr32(LM_TheZone, saved);
        if (!rd32(h)) {
            char tc[5];
            LOGF(LOG_RSRC, "rsrc: '%s' %d: no room for %u bytes in zone %08X\n", fourcc_str(type, tc), (int16_t)rd16(m + r), len, zone);
            bb_free(dec);
            set_res_err(memFullErr);
            return 0;
        }
    } else {
        h = mm_new_handle_in(zone, len, false);
        if (!h) {
            char tc[5];
            LOGF(LOG_RSRC, "rsrc: '%s' %d: no room for %u bytes in zone %08X\n", fourcc_str(type, tc), (int16_t)rd16(m + r), len, zone);
            bb_free(dec);
            set_res_err(memFullErr);
            return 0;
        }
        wr32(mp_of(maph) + r + 8, h);
    }
    gput(rd32(h), src, len);
    bb_free(dec);
    tb_HSetRBit(h);
    if (attrs & RES_PURGEABLE)
        tb_HPurge(h);
    if (attrs & RES_LOCKED)
        tb_HLock(h);
    if (g_log_mask & LOG_RSRC) {
        char tc[5];
        log_printf("rsrc: loaded '%s' %d (%u bytes) -> %08X\n", fourcc_str(type, tc),
                   (int16_t)rd16(mp_of(maph) + r), len, h);
    }
    set_res_err(noErr);
    return h;
}

/* The Resource Manager loads every resource through OS trap A0FC
 * (ResourceStub): A4 = the map handle, A2 and A3 = the reference entry,
 * the handle back in A0.  Installers and code compressors patch it to
 * expand resources as they load, so a patched stub is called. */
void raw_ResourceStub(cpu68k *c, uint16_t tw)
{
    gaddr maph = c->a[4];
    gaddr ref = c->a[2];
    uint32_t type = 0;
    uint32_t r = maph && rd32(maph) && ref > mp_of(maph) ? ref - mp_of(maph) : 0;
    /* The type, for logging: the type entry whose reference list holds r. */
    for (unsigned i = 0; r && i < map_ntypes(maph); i++)
        if (r >= ref_off(maph, i, 0) && r < ref_off(maph, i, 0) + type_count(maph, i) * 12)
            type = type_code(maph, i);
    c->a[0] = r ? load_ref_direct(maph, r, type) : 0;
}

static gaddr load_ref(gaddr maph, uint32_t r, uint32_t type)
{
    cpu68k *c = g_cpu;
    gaddr stub = rd32(OS_TRAP_TABLE + 0xFC * 4);
    if (!c || native_index_for(stub) >= 0)
        return load_ref_direct(maph, r, type);
    /* Consulted for a resource already loaded too, as the ROM's CheckLoad
     * is (it tests the master pointer itself): a self-expanding program's
     * patch expands the CODE 1 that was preloaded, still packed, before it
     * was installed (AutoDoubler's, in Norton Utilities 3 and Symantec's
     * updaters). */
    uint32_t d[8], a[8];
    memcpy(d, c->d, sizeof d);
    memcpy(a, c->a, sizeof a);
    c->a[4] = maph;
    c->a[3] = c->a[2] = mp_of(maph) + r;
    c->a[0] = stub;
    guest_call_regs(stub);
    gaddr result = c->a[0];
    memcpy(c->d, d, sizeof d);
    memcpy(c->a, a, sizeof a);
    return result;
}

/* ResErrProc: called with the error in D0 whenever ResErr is set to one
 * (not again for errors its own Resource Manager calls make). */
void res_err_proc(int16_t e)
{
    static bool busy;
    gaddr proc = rd32(LM_ResErrProc);
    if (busy || !proc || !g_cpu)
        return;
    busy = true;
    uint32_t d0 = g_cpu->d[0];
    g_cpu->d[0] = (uint32_t)(int32_t)e;
    guest_call(proc);
    g_cpu->d[0] = d0;
    busy = false;
}

/* RomMapInsert: the next call also searches the ROM's resources (here the
 * System file stands in for the ROM, so it always does), loading them as
 * TmpResLoad says; both are cleared after that one call.  TmpResLoad is
 * for the ROM's resources only: one of the program's own is loaded as
 * ResLoad says (MacApp's UseROMMap sets RomMapInsert alone, TmpResLoad
 * left clear, and the GetResource of a CODE segment that came next loaded
 * nothing: FileIndexer relocated an empty segment for ever). */
BB_HOST static int rom_load = -1; /* TmpResLoad during such a call */

static uint8_t rom_map_begin(void)
{
    uint8_t saved = rd8(LM_ResLoad);
    if (rd8(LM_RomMapInsert))
        rom_load = rd8(LM_TmpResLoad);
    return saved;
}

static void rom_map_end(uint8_t saved)
{
    if (!rd8(LM_RomMapInsert))
        return;
    rom_load = -1;
    wr8(LM_ResLoad, saved);
    wr8(LM_RomMapInsert, 0);
    wr8(LM_TmpResLoad, 0);
}

/* A resource found by a call that searches the ROM too: the System file's
 * loaded as TmpResLoad says. */
static gaddr load_found(gaddr maph, uint32_t r, uint32_t type)
{
    if (rom_load < 0 || maph != rd32(LM_SysMapHndl))
        return load_ref(maph, r, type);
    uint8_t saved = rd8(LM_ResLoad);
    wr8(LM_ResLoad, (uint8_t)rom_load);
    gaddr h = load_ref(maph, r, type);
    wr8(LM_ResLoad, saved);
    return h;
}

static gaddr get_res_in(uint32_t type, int16_t id, bool one);

static gaddr get_res(uint32_t type, int16_t id, bool one)
{
    uint8_t saved = rom_map_begin();
    gaddr h = get_res_in(type, id, one);
    rom_map_end(saved);
    return h;
}

static gaddr get_res_in(uint32_t type, int16_t id, bool one)
{
    for (gaddr maph = cur_map(); maph; maph = map_next(maph)) {
        uint32_t r = find_ref(maph, type, id);
        if (r)
            return load_found(maph, r, type);
        if (one)
            break;
    }
    if (g_log_mask & LOG_RSRC) {
        char tc[5];
        log_printf("rsrc: '%s' %d not found\n", fourcc_str(type, tc), id);
    }
    /* Real System 7.1 leaves ResError at noErr for a missing resource
     * (oracle: Tests/Probes/MemRsrc/expected-system71.txt). */
    set_res_err(noErr);
    return 0;
}

gaddr tb_GetResource(int32_t typ, int16_t id) { return get_res((uint32_t)typ, id, false); }
gaddr tb_Get1Resource(int32_t typ, int16_t id) { return get_res((uint32_t)typ, id, true); }
gaddr tb_RGetResource(int32_t typ, int16_t id) { return get_res((uint32_t)typ, id, false); }

static gaddr get_named(uint32_t type, gaddr name, bool one)
{
    for (gaddr maph = cur_map(); maph; maph = map_next(maph)) {
        int t = find_type(maph, type);
        if (t >= 0) {
            unsigned n = type_count(maph, (unsigned)t);
            for (unsigned j = 0; j < n; j++) {
                uint32_t r = ref_off(maph, (unsigned)t, j);
                if (name_matches(maph, r, name))
                    return load_found(maph, r, type);
            }
        }
        if (one)
            break;
    }
    set_res_err(resNotFound);
    return 0;
}

/* RomMapInsert holds for the next call that searches the maps, whichever it
 * is, and is cleared by it, not only by GetResource (MacApp's AddAllRsrc
 * sets it before each GetIndResource, and the last one is left set). */
gaddr tb_GetNamedResource(int32_t typ, gaddr nam)
{
    uint8_t saved = rom_map_begin();
    gaddr h = get_named((uint32_t)typ, nam, false);
    rom_map_end(saved);
    return h;
}

gaddr tb_Get1NamedResource(int32_t typ, gaddr s)
{
    uint8_t saved = rom_map_begin();
    gaddr h = get_named((uint32_t)typ, s, true);
    rom_map_end(saved);
    return h;
}

static int16_t count_res(uint32_t type, bool one)
{
    int n = 0;
    for (gaddr maph = cur_map(); maph; maph = map_next(maph)) {
        int t = find_type(maph, type);
        if (t >= 0)
            n += (int)type_count(maph, (unsigned)t);
        if (one)
            break;
    }
    set_res_err(noErr);
    return (int16_t)n;
}

int16_t tb_CountResources(int32_t typ)
{
    uint8_t saved = rom_map_begin();
    int16_t n = count_res((uint32_t)typ, false);
    rom_map_end(saved);
    return n;
}

int16_t tb_Count1Resources(int32_t typ)
{
    uint8_t saved = rom_map_begin();
    int16_t n = count_res((uint32_t)typ, true);
    rom_map_end(saved);
    return n;
}

static gaddr ind_res(uint32_t type, int16_t index, bool one)
{
    if (index < 1) {
        set_res_err(resNotFound);
        return 0;
    }
    int remaining = index;
    for (gaddr maph = cur_map(); maph; maph = map_next(maph)) {
        int t = find_type(maph, type);
        if (t >= 0) {
            unsigned n = type_count(maph, (unsigned)t);
            if ((unsigned)remaining <= n)
                return load_found(maph, ref_off(maph, (unsigned)t, (unsigned)remaining - 1), type);
            remaining -= (int)n;
        }
        if (one)
            break;
    }
    set_res_err(resNotFound);
    return 0;
}

gaddr tb_GetIndResource(int32_t typ, int16_t indx)
{
    uint8_t saved = rom_map_begin();
    gaddr h = ind_res((uint32_t)typ, indx, false);
    rom_map_end(saved);
    return h;
}

gaddr tb_Get1IndResource(int32_t typ, int16_t i)
{
    uint8_t saved = rom_map_begin();
    gaddr h = ind_res((uint32_t)typ, i, true);
    rom_map_end(saved);
    return h;
}

/* Distinct types, in search order. */
static int16_t types_visit(bool one, int16_t want, uint32_t *found)
{
    uint32_t seen[512];
    int ns = 0;
    for (gaddr maph = cur_map(); maph; maph = map_next(maph)) {
        unsigned nt = map_ntypes(maph);
        for (unsigned i = 0; i < nt; i++) {
            uint32_t t = type_code(maph, i);
            bool dup = false;
            for (int k = 0; k < ns; k++)
                if (seen[k] == t)
                    dup = true;
            if (dup || ns >= 512)
                continue;
            seen[ns++] = t;
            if (ns == want && found) {
                *found = t;
                return (int16_t)ns;
            }
        }
        if (one)
            break;
    }
    return (int16_t)ns;
}

static int16_t count_types(bool one)
{
    uint8_t saved = rom_map_begin();
    set_res_err(noErr);
    int16_t n = types_visit(one, -1, NULL);
    rom_map_end(saved);
    return n;
}

int16_t tb_CountTypes(void) { return count_types(false); }
int16_t tb_Count1Types(void) { return count_types(true); }

static void ind_type(gaddr typ, int16_t indx, bool one)
{
    uint8_t saved = rom_map_begin();
    uint32_t t = 0;
    if (indx >= 1 && types_visit(one, indx, &t) == indx) {
        wr32(typ, t);
        set_res_err(noErr);
    } else {
        wr32(typ, 0);
        set_res_err(resNotFound);
    }
    rom_map_end(saved);
}

void tb_GetIndType(gaddr typ, int16_t indx) { ind_type(typ, indx, false); }
void tb_Get1IndType(gaddr typ, int16_t indx) { ind_type(typ, indx, true); }

void tb_LoadResource(gaddr res)
{
    gaddr maph;
    uint32_t r, type;
    if (!find_handle(res, &maph, &r, &type)) {
        set_res_err(resNotFound);
        return;
    }
    if (rd32(res)) {
        set_res_err(noErr);
        return;
    }
    uint8_t saved = rd8(LM_ResLoad);
    wr8(LM_ResLoad, 1);
    load_ref(maph, r, type);
    wr8(LM_ResLoad, saved);
}

void tb_ReleaseResource(gaddr res)
{
    gaddr maph;
    uint32_t r;
    if (!find_handle(res, &maph, &r, NULL)) {
        set_res_err(resNotFound);
        return;
    }
    /* A changed resource stays, to be written, and ResError still says
     * noErr, as the Resource Manager had it (ResEdit closes an editor,
     * releasing what it edited, before Save; SoundApp checks ResError). */
    if (rd8(mp_of(maph) + r + 4) & RES_CHANGED) {
        set_res_err(noErr);
        return;
    }
    wr32(mp_of(maph) + r + 8, 0);
    tb_HClrRBit(res);
    tb_DisposeHandle(res);
    set_res_err(noErr);
}

void tb_DetachResource(gaddr res)
{
    gaddr maph;
    uint32_t r;
    if (!find_handle(res, &maph, &r, NULL)) {
        set_res_err(resNotFound);
        return;
    }
    if (rd8(mp_of(maph) + r + 4) & RES_CHANGED) { /* kept, and said so */
        set_res_err(resAttrErr);
        return;
    }
    wr32(mp_of(maph) + r + 8, 0);
    tb_HClrRBit(res);
    set_res_err(noErr);
}

void tb_GetResInfo(gaddr res, gaddr id1, gaddr typ, gaddr name)
{
    gaddr maph;
    uint32_t r, type;
    if (!find_handle(res, &maph, &r, &type)) {
        set_res_err(resNotFound);
        return;
    }
    gaddr m = mp_of(maph);
    if (id1)
        wr16(id1, rd16(m + r));
    if (typ)
        wr32(typ, type);
    if (name) {
        uint16_t noff = rd16(m + r + 2);
        if (noff == 0xFFFF) {
            wr8(name, 0);
        } else {
            gaddr n = m + rd16(m + 26) + noff;
            gmemcpy(name, n, (uint32_t)rd8(n) + 1);
        }
    }
    set_res_err(noErr);
}

int16_t tb_GetResAttrs(gaddr res)
{
    gaddr maph;
    uint32_t r;
    if (!find_handle(res, &maph, &r, NULL)) {
        set_res_err(resNotFound);
        return 0;
    }
    set_res_err(noErr);
    return rd8(mp_of(maph) + r + 4);
}

static int32_t size_on_disk(gaddr res, bool decompressed)
{
    gaddr maph;
    uint32_t r;
    if (!find_handle(res, &maph, &r, NULL)) {
        set_res_err(resNotFound);
        return -1;
    }
    resfile *f = file_for_map(maph);
    gaddr m = mp_of(maph);
    uint32_t doff = rd32(m + r + 4) & 0x00FFFFFF;
    uint32_t dstart = rd32(m);
    if (!f || (uint64_t)dstart + doff + 4 > f->len) {
        set_res_err(mapReadErr);
        return -1;
    }
    const uint8_t *src = f->fork + dstart + doff;
    uint32_t len = ((uint32_t)src[0] << 24) | ((uint32_t)src[1] << 16) | ((uint32_t)src[2] << 8) | src[3];
    set_res_err(noErr);
    if (decompressed && (uint64_t)dstart + doff + 4 + len <= f->len)
        return (int32_t)rsrc_decompressed_size(src + 4, len);
    return (int32_t)len;
}

/* SizeResource, as the Resource Manager's: a resource in memory is its
 * handle's size, one purged or not loaded the size it decompresses to from
 * the file.  DeadEnd adds pasted level data with AddResource and walks it
 * byte by byte up to GetResourceSizeOnDisk, which read a length from the
 * file for a resource not yet in it. */
int32_t tb_GetResourceSizeOnDisk(gaddr res)
{
    gaddr maph;
    uint32_t r;
    if (find_handle(res, &maph, &r, NULL) && rd32(res)) {
        set_res_err(noErr);
        return tb_GetHandleSize(res);
    }
    return size_on_disk(res, true);
}

int32_t tb_GetMaxResourceSize(gaddr h)
{
    if (h && rd32(h))
        return tb_GetHandleSize(h);
    return size_on_disk(h, true);
}

int16_t tb_HomeResFile(gaddr res)
{
    gaddr maph;
    uint32_t r;
    if (!find_handle(res, &maph, &r, NULL)) {
        set_res_err(resNotFound);
        return -1;
    }
    set_res_err(noErr);
    return map_refnum(maph);
}

/* RsrcMapEntry(h): the offset of the resource's reference list entry from
 * the start of its map in memory, or 0 with resNotFound (Inside Macintosh
 * IV-16).  Mac OS 8's Finder reads the entry for itself. */
int32_t tb_RsrcMapEntry(gaddr h)
{
    gaddr maph;
    uint32_t r;
    if (!find_handle(h, &maph, &r, NULL)) {
        set_res_err(resNotFound);
        return 0;
    }
    set_res_err(noErr);
    return (int32_t)r;
}

/* GetNextFOND(fondHandle): the font family's next 'FOND' further down the
 * resource chain (the same family ID in a file below the one this came
 * from), or nil; a family's styles can be spread over several font files.
 * Photoshop 6 collects its fonts so, and stops ("a hardware or system
 * error") when the call isn't there. */
gaddr tb_GetNextFOND(gaddr fondHandle)
{
    gaddr maph;
    uint32_t r, type;
    if (!fondHandle || !find_handle(fondHandle, &maph, &r, &type) || type != fourcc("FOND")) {
        set_res_err(resNotFound);
        return 0;
    }
    int16_t id = (int16_t)rd16(mp_of(maph) + r);
    uint8_t saved = rom_map_begin();
    gaddr found = 0;
    for (gaddr m = map_next(maph); m && !found; m = map_next(m)) {
        uint32_t next = find_ref(m, type, id);
        if (next)
            found = load_ref(m, next, type);
    }
    rom_map_end(saved);
    set_res_err(found ? noErr : resNotFound);
    return found;
}

int16_t tb_CurResFile(void) { return (int16_t)rd16(LM_CurMap); }

void tb_UseResFile(int16_t rn)
{
    if (rn == 0)
        rn = sys_refnum;
    if (!file_for(rn)) {
        set_res_err(resFNotFound);
        return;
    }
    wr16(LM_CurMap, (uint16_t)rn);
    set_res_err(noErr);
    idle_wrote(LM_CurMap, 2); /* the same file used again is nothing new */
    idle_wrote(LM_ResErr, 2);
}

void tb_SetResLoad(int8_t load) { wr8(LM_ResLoad, load ? 1 : 0); }
int16_t tb_ResError(void) { return (int16_t)rd16(LM_ResErr); }
void tb_SetResPurge(int8_t install) {}
int16_t tb_InitResources(void) { return sys_refnum; }
void tb_RsrcZoneInit(void) {}

int16_t tb_GetResFileAttrs(int16_t rn)
{
    resfile *f = file_for(rn ? rn : sys_refnum);
    if (!f) {
        set_res_err(resFNotFound);
        return 0;
    }
    set_res_err(noErr);
    return (int16_t)rd16(mp_of(f->maph) + 22);
}

void tb_SetResFileAttrs(int16_t rn, int16_t attrs)
{
    resfile *f = file_for(rn ? rn : sys_refnum);
    if (!f) {
        set_res_err(resFNotFound);
        return;
    }
    wr16(mp_of(f->maph) + 22, (uint16_t)attrs);
    set_res_err(noErr);
}

/* As on the real Mac, a random unused ID (here at least 128): programs
 * call it until one lands in a range of their own (Sword Dream: 10000 up). */
static int16_t unique_id(uint32_t type, bool one)
{
    static uint32_t seed = 12345;
    seed = seed * 1103515245u + 12345u;
    int start = 128 + (int)((seed >> 16) % (32767 - 128));
    for (int k = 0; k < 32767 - 128; k++) {
        int id = 128 + (start - 128 + k) % (32767 - 128);
        bool used = false;
        for (gaddr maph = cur_map(); maph && !used; maph = one ? 0 : map_next(maph))
            used = find_ref(maph, type, (int16_t)id) != 0;
        if (!used)
            return (int16_t)id;
    }
    return -1;
}

int16_t tb_UniqueID(int32_t typ) { return unique_id((uint32_t)typ, false); }
int16_t tb_Unique1ID(int32_t typ) { return unique_id((uint32_t)typ, true); }

/* Toolbox Utilities that are thin wrappers on GetResource. */
gaddr tb_GetString(int16_t i) { return tb_GetResource((int32_t)fourcc("STR "), i); }
gaddr tb_GetPattern(int16_t id) { return tb_GetResource((int32_t)fourcc("PAT "), id); }
gaddr tb_GetCursor(int16_t id) { return tb_GetResource((int32_t)fourcc("CURS"), id); }
gaddr tb_GetPicture(int16_t id) { return tb_GetResource((int32_t)fourcc("PICT"), id); }
gaddr tb_GetIcon(int16_t id) { return tb_GetResource((int32_t)fourcc("ICON"), id); }

/* ---------------------------------------------------------------------- */
/* Opening and closing */

/* An empty map: header + map header + empty type list. */
static const uint8_t empty_fork[] = {
    0, 0, 0, 0x10, 0, 0, 0, 0x10, 0, 0, 0, 0, 0, 0, 0, 0x1E,
    0, 0, 0, 0x10, 0, 0, 0, 0x10, 0, 0, 0, 0, 0, 0, 0, 0x1E,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0x1C, 0, 0x1E, 0xFF, 0xFF,
};

static int16_t open_fork(const char *path, const uint8_t *fork, uint32_t len, bool read_only, gaddr zone)
{
    char err[160];
    rsrc_index idx;
    if (!rsrc_parse(fork, len, &idx, err, sizeof err) || len == 0) {
        if (len)
            log_printf("rsrc: %s: %s\n", path ? path : "(memory)", err);
        set_res_err(mapReadErr);
        return -1;
    }
    rsrc_index_free(&idx);
    int slot = -1;
    for (int i = 0; i < MAX_RESFILES; i++) {
        if (!files[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        set_res_err(memFullErr);
        return -1;
    }
    uint32_t mstart = ((uint32_t)fork[4] << 24) | ((uint32_t)fork[5] << 16) | ((uint32_t)fork[6] << 8) | fork[7];
    uint32_t mlen = ((uint32_t)fork[12] << 24) | ((uint32_t)fork[13] << 16) | ((uint32_t)fork[14] << 8) | fork[15];
    gaddr maph = mm_new_handle_in(zone, mlen, false);
    if (!maph) {
        set_res_err(memFullErr);
        return -1;
    }
    gaddr m = rd32(maph);
    gput(m, fork + mstart, mlen);
    gput(m, fork, 16); /* header copy */
    /* Clear stored handles (they are meaningless on disk). */
    unsigned nt = rd16(m + rd16(m + 24)) == 0xFFFF ? 0 : rd16(m + rd16(m + 24)) + 1u;
    for (unsigned i = 0; i < nt; i++) {
        uint32_t to = rd16(m + 24) + 2u + i * 8u;
        unsigned n = rd16(m + to + 4) + 1u;
        uint32_t rl = rd16(m + 24) + (uint32_t)rd16(m + to + 6);
        for (unsigned j = 0; j < n; j++)
            wr32(m + rl + j * 12 + 8, 0);
    }
    resfile *f = &files[slot];
    f->used = true;
    f->refnum = refnum_for_slot(slot);
    f->path = path ? bb_strdup(path) : NULL;
    f->fork = bb_malloc(len, BB_BYTES);
    memcpy(f->fork, fork, len);
    f->len = len;
    f->maph = maph;
    f->read_only = read_only;
    f->rd_perm = false;
    f->gone = false;
    wr16(m + 20, (uint16_t)f->refnum);
    if (path) {
        fm_fcb_record(f->refnum, path, true, !read_only, len, 0);
        fm_disk_stamp(path, f->disk);
    }
    if (read_only)
        wr16(m + 22, rd16(m + 22) | 0x80); /* mapReadOnly */

    /* Link at the top of the chain and make it current. */
    wr32(m + 16, rd32(LM_TopMapHndl));
    wr32(LM_TopMapHndl, maph);
    wr16(LM_CurMap, (uint16_t)f->refnum);
    /* Preload resources marked preload. */
    for (unsigned i = 0; i < map_ntypes(maph); i++) {
        unsigned n = type_count(maph, i);
        for (unsigned j = 0; j < n; j++) {
            uint32_t r = ref_off(maph, i, j);
            if (rd8(mp_of(maph) + r + 4) & RES_PRELOAD)
                load_ref(maph, r, type_code(maph, i));
        }
    }
    set_res_err(noErr);
    return f->refnum;
}

int16_t rm_open_host_file(const char *path, const uint8_t *fork, uint32_t len, bool read_only)
{
    return open_fork(path, fork, len, read_only, rd32(LM_TheZone));
}

/* A handle the guest is about to free that is a resource map still open.
 * The resource map handles live in the heap like any other, so a program
 * that frees a stale handle can land on one: Disk Librarian keeps a handle
 * in a global, frees it, and frees it again on its way out of printing,
 * after that master pointer had been reused for the printer driver's map.
 * Freeing the block alone would leave the map's "next" field (and the file
 * table) pointing at freed memory, so the resource chain led into garbage
 * and no CODE segment would load.  Closing the file instead keeps the chain
 * and the table consistent; the System file, which never closes, is left
 * alone.  Returns true if h was an open map (the file is now closed). */
bool rm_close_if_map_handle(gaddr h)
{
    if (!h)
        return false;
    for (int i = 0; i < MAX_RESFILES; i++)
        if (files[i].used && files[i].maph == h) {
            if (files[i].refnum != sys_refnum)
                tb_CloseResFile(files[i].refnum);
            return true;
        }
    return false;
}

void rm_set_system(int16_t rn)
{
    sys_refnum = rn;
    wr32(LM_SysMapHndl, rd32(LM_TopMapHndl));
    wr16(LM_SysMap, (uint16_t)rn);
}

int16_t rm_open_empty_system(void)
{
    int16_t rn = open_fork(NULL, empty_fork, sizeof empty_fork, true, rd32(LM_SysZone));
    if (rn >= 0) {
        sys_refnum = rn;
        wr32(LM_SysMapHndl, rd32(LM_TopMapHndl));
        wr16(LM_SysMap, (uint16_t)rn);
    }
    return rn;
}

void tb_CloseResFile(int16_t rn)
{
    if (rn == 0 || rn == sys_refnum) {
        set_res_err(noErr); /* the System file stays open */
        return;
    }
    resfile *f = file_for(rn);
    if (!f) {
        set_res_err(resFNotFound);
        return;
    }
    gaddr maph = f->maph;
    update_file(f);
    /* Dispose loaded resources. */
    for (unsigned i = 0; i < map_ntypes(maph); i++) {
        unsigned n = type_count(maph, i);
        for (unsigned j = 0; j < n; j++) {
            gaddr h = rd32(mp_of(maph) + ref_off(maph, i, j) + 8);
            if (h)
                tb_DisposeHandle(h);
        }
    }
    /* Unlink. */
    gaddr next = map_next(maph);
    if (rd32(LM_TopMapHndl) == maph) {
        wr32(LM_TopMapHndl, next);
    } else {
        for (gaddr h = rd32(LM_TopMapHndl); h; h = map_next(h)) {
            if (map_next(h) == maph) {
                wr32(mp_of(h) + 16, next);
                break;
            }
        }
    }
    if ((int16_t)rd16(LM_CurMap) == rn)
        wr16(LM_CurMap, (uint16_t)(rd32(LM_TopMapHndl) ? map_refnum(rd32(LM_TopMapHndl)) : sys_refnum));
    f->maph = 0; /* forget it before freeing, so the free is not read as a close */
    tb_DisposeHandle(maph);
    fm_fcb_forget(f->refnum);
    bb_free(f->path);
    bb_free(f->fork);
    memset(f, 0, sizeof *f);
    set_res_err(noErr);
}


/* Open a file's resource fork.  Already open, Technote 1120's table (which
 * corrects Inside Macintosh): asked for writing (fsWrPerm, fsRdWrPerm), the
 * Resource Manager returns the existing refnum and makes that map the
 * current one ("partial success"; ChordLab opens its preferences again
 * with fsRdWrPerm and reads them with Get1Resource); asked with fsCurPerm
 * (OpenResFile) or fsRdPerm, it opens a read-only access path with a map
 * of its own on top of the chain, made current ("complete success").
 * Squark opens itself read-only and closes that copy, so the application's
 * own map must stay; Nisus Compact opens its modules again with
 * OpenResFile, keeps that map as its current file and loads segments from
 * the modules opened after it. */
/* Whether path is the System file's place: "System" in the System Folder
 * (by their real paths: the folder may be named through a link). */
static bool is_system_file(const char *path)
{
    const char *slash = strrchr(path, '/');
    if (!slash || strcmp(slash + 1, "System"))
        return false;
    char dir[1024], a[PATH_MAX], b[PATH_MAX];
    snprintf(dir, sizeof dir, "%.*s", (int)(slash - path), path);
    const char *folder = fm_system_folder_host();
    return folder && realpath(dir, a) && realpath(folder, b) && !strcmp(a, b);
}

/* A resource fork that is empty, or holds a map of no types (the stand-in
 * System file's, finder.c). */
static bool fork_has_no_types(const uint8_t *fork, size_t len)
{
    if (len < 16)
        return true;
    uint32_t map = (uint32_t)fork[4] << 24 | (uint32_t)fork[5] << 16 | (uint32_t)fork[6] << 8 | fork[7];
    if ((size_t)map + 28 > len)
        return false;
    uint32_t types = map + ((uint32_t)fork[map + 24] << 8 | fork[map + 25]);
    return (size_t)types + 2 <= len && fork[types] == 0xFF && fork[types + 1] == 0xFF;
}

static int16_t open_path_perm(const char *path, int perm)
{
    bool open_already = false;
    for (int i = 0; i < MAX_RESFILES; i++)
        if (files[i].used && files[i].path && !strcmp(files[i].path, path)) {
            if (perm == 0 || perm == 1) {
                open_already = true;
                break;
            }
            wr16(LM_CurMap, (uint16_t)files[i].refnum);
            set_res_err(noErr);
            return files[i].refnum;
        }
    mac_file mf;
    char err[256];
    as_ensure_file(path);
    bool found = appledouble_read(path, &mf, err, sizeof err);
    if (found && is_system_file(path) && fork_has_no_types(mf.rsrc, mf.rsrc_len)) { /* the stand-in (finder.c): ours */
        mac_file_free(&mf);
        found = false;
    }
    char ext[1024];
    if (!found && print_driver_elsewhere(path, ext, sizeof ext)) /* old printing glue's, in Extensions */
        return open_path_perm(ext, perm);
    if (!found) {
        uint8_t *fork;
        size_t len;
        /* Blue Box's System file, which the host has no copy of (it is
         * made as the machine boots), opened by its place in the System
         * Folder: a map of its own, read only, made from what the System
         * file was made from, as opening a file already open for reading
         * gives.  PowerStrip opens the System file, takes the printer's
         * name from 'STR ' -8192, makes it a C string where it lies and
         * closes the file; given the System file's own copy each time, it
         * went on making C strings of C strings, 80 bytes from an 8-byte
         * block. */
        resfile *sys = file_for(sys_refnum);
        if (sys && !sys->path && sys->fork && sys->len && is_system_file(path)) {
            int16_t rn = open_fork(path, sys->fork, sys->len, true, rd32(LM_TheZone));
            if (rn >= 0)
                file_for(rn)->rd_perm = true;
            return rn;
        }
        if (fm_desktop_file(path, &fork, &len) || /* System 6's, made for the volume */
            fm_library_file(path, &fork, &len) ||  /* a library of the system's that is ours */
            print_driver_file(path, &fork, &len)) { /* the printer's driver, for old printing glue */
            int16_t rn = rm_open_host_file(path, fork, (uint32_t)len, true);
            bb_free(fork);
            return rn;
        }
        set_res_err(fnfErr);
        return -1;
    }
    if (!mf.rsrc_len) { /* an empty fork is eofErr, which callers answer with HCreateResFile */
        mac_file_free(&mf);
        set_res_err(-39);
        return -1;
    }
    char ours[1024];
    if (macintalk_substitute(mf.rsrc, mf.rsrc_len, ours, sizeof ours) && strcmp(ours, path)) {
        mac_file_free(&mf);
        LOGF(LOG_TRAPS, "  %s is Apple's MacinTalk, silent without a compact Mac's sound: ours instead\n", path);
        return open_path_perm(ours, perm);
    }
    int16_t rn = rm_open_host_file(path, mf.rsrc, (uint32_t)mf.rsrc_len, false);
    mac_file_free(&mf);
    if (rn >= 0)
        file_for(rn)->rd_perm = perm == 1 || open_already;
    if (rn < 0 && !rd16(LM_ResErr))
        set_res_err(-39); /* eofErr: no resource fork */
    return rn;
}

static int16_t open_path(const char *path) { return open_path_perm(path, 0); }

/* The poor man's search path: a file named without a folder in the
 * default directory (vRefNum 0, no directory ID) that isn't there is
 * looked for in the System Folder, as HFS did; programs open drivers'
 * files that way, OpenResFile("MacinTalk"). */
static void system_folder_too(int16_t vref, int32_t dirid, gaddr fn, char *path, size_t pathsize)
{
    if (vref || dirid || !fn || !rd8(fn) || fm_host_exists(path))
        return;
    for (int i = 0; i < rd8(fn); i++)
        if (rd8(fn + 1 + (uint32_t)i) == ':')
            return;
    char alt[1024], ext[1024];
    if (!fm_host_path(fm_system_vref(), 0, fn, false, alt, sizeof alt))
        return;
    if (print_driver_elsewhere(alt, ext, sizeof ext)) /* the printer's driver, in Extensions */
        snprintf(path, pathsize, "%s", ext);
    else if (fm_host_exists(alt) || print_driver_path(alt))
        snprintf(path, pathsize, "%s", alt);
}

static int16_t open_named(gaddr fn)
{
    char path[1024];
    if (!fm_host_path(0, 0, fn, false, path, sizeof path)) {
        set_res_err(-35);
        return -1;
    }
    system_folder_too(0, 0, fn, path, sizeof path);
    return open_path(path);
}

int16_t tb_HOpenResFile(int16_t vref, int32_t dirid, gaddr file_name, int8_t perm)
{
    char path[1024];
    if (!fm_host_path(vref, dirid, file_name, true, path, sizeof path)) {
        set_res_err(-35);
        return -1;
    }
    system_folder_too(vref, dirid, file_name, path, sizeof path);
    return open_path_perm(path, perm);
}

int16_t tb_FSpOpenResFile(gaddr spec, int8_t perms)
{
    return tb_HOpenResFile((int16_t)rd16(spec), (int32_t)rd32(spec + 2), spec + 6, perms);
}

int16_t tb_OpenResFile(gaddr fn) { return open_named(fn); }
int16_t tb_OpenRFPerm(gaddr fn, int16_t vref, uint8_t perm)
{
    char path[1024];
    if (!fm_host_path(vref, 0, fn, false, path, sizeof path)) {
        set_res_err(-35);
        return -1;
    }
    system_folder_too(vref, 0, fn, path, sizeof path);
    return open_path_perm(path, perm);
}

void rm_init(void)
{
    for (int i = 0; i < MAX_RESFILES; i++) {
        bb_free(files[i].path);
        bb_free(files[i].fork);
    }
    memset(files, 0, sizeof files);
    sys_refnum = 0;
    wr32(LM_TopMapHndl, 0);
    wr8(LM_ResLoad, 1);
    set_res_err(noErr);
}

/* ---------------------------------------------------------------------- */
/* Writing
 *
 * Structural changes (adding, removing, renaming) rebuild the guest map in
 * place from a host list of references; the map handle and the resources'
 * handles stay the same.  Writing a file rebuilds the whole fork: changed
 * resources from their handles, the rest from the bytes last read or
 * written.  Files opened read-only (the application, fonts) keep their
 * changes in memory. */

#define MAP_CHANGED 0x20
#define MAP_READ_ONLY 0x80

typedef struct {
    uint32_t type;
    int16_t id;
    uint8_t attrs;
    uint32_t doff;
    gaddr h;
    uint8_t name[256]; /* Pascal string; name[0] == 0xFF means none */
} ref_rec;

typedef struct {
    ref_rec *v;
    size_t n, cap;
} ref_list;

static void refs_push(ref_list *l, const ref_rec *r)
{
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 32;
        l->v = bb_realloc(l->v, l->cap * sizeof *l->v, BB_TAG(ref_rec));
    }
    l->v[l->n++] = *r;
}

static void read_refs(gaddr maph, ref_list *out)
{
    memset(out, 0, sizeof *out);
    unsigned nt = map_ntypes(maph);
    for (unsigned i = 0; i < nt; i++) {
        unsigned n = type_count(maph, i);
        for (unsigned j = 0; j < n; j++) {
            gaddr m = mp_of(maph);
            uint32_t r = ref_off(maph, i, j);
            ref_rec rec = { .type = type_code(maph, i),
                            .id = (int16_t)rd16(m + r),
                            .attrs = rd8(m + r + 4),
                            .doff = rd32(m + r + 4) & 0x00FFFFFF,
                            .h = rd32(m + r + 8) };
            uint16_t noff = rd16(m + r + 2);
            if (noff == 0xFFFF)
                rec.name[0] = 0xFF;
            else
                gget(rec.name, m + rd16(m + 26) + noff, (uint32_t)rd8(m + rd16(m + 26) + noff) + 1);
            refs_push(out, &rec);
        }
    }
}

/* Serialize a map: 28-byte header, type list, reference lists, names. */
static uint8_t *build_map(const uint8_t header[16], int16_t refnum, uint16_t attrs, const ref_list *l, uint32_t *len)
{
    uint32_t types[512];
    unsigned per[512] = { 0 }, nt = 0;
    size_t names = 0;
    for (size_t k = 0; k < l->n; k++) {
        unsigned t = 0;
        while (t < nt && types[t] != l->v[k].type)
            t++;
        if (t == nt && nt < 512)
            types[nt++] = l->v[k].type;
        per[t]++;
        if (l->v[k].name[0] != 0xFF)
            names += (size_t)l->v[k].name[0] + 1;
    }
    uint32_t tl = 28, rl = tl + 2 + nt * 8, nl = rl + (uint32_t)l->n * 12;
    *len = nl + (uint32_t)names;
    uint8_t *m = bb_calloc(1, *len, BB_BYTES);
    memcpy(m, header, 16);
    m[20] = (uint8_t)(refnum >> 8), m[21] = (uint8_t)refnum;
    m[22] = (uint8_t)(attrs >> 8), m[23] = (uint8_t)attrs;
    m[24] = (uint8_t)(tl >> 8), m[25] = (uint8_t)tl;
    m[26] = (uint8_t)(nl >> 8), m[27] = (uint8_t)nl;
    uint16_t ntm1 = (uint16_t)(nt - 1);
    m[tl] = (uint8_t)(ntm1 >> 8), m[tl + 1] = (uint8_t)ntm1;
    uint32_t r = rl, np = 0;
    for (unsigned t = 0; t < nt; t++) {
        uint8_t *te = m + tl + 2 + t * 8;
        te[0] = (uint8_t)(types[t] >> 24), te[1] = (uint8_t)(types[t] >> 16);
        te[2] = (uint8_t)(types[t] >> 8), te[3] = (uint8_t)types[t];
        te[4] = (uint8_t)((per[t] - 1) >> 8), te[5] = (uint8_t)(per[t] - 1);
        te[6] = (uint8_t)((r - tl) >> 8), te[7] = (uint8_t)(r - tl);
        for (size_t k = 0; k < l->n; k++) {
            const ref_rec *e = &l->v[k];
            if (e->type != types[t])
                continue;
            uint8_t *p = m + r;
            p[0] = (uint8_t)(e->id >> 8), p[1] = (uint8_t)e->id;
            if (e->name[0] == 0xFF) {
                p[2] = p[3] = 0xFF;
            } else {
                p[2] = (uint8_t)(np >> 8), p[3] = (uint8_t)np;
                memcpy(m + nl + np, e->name, (size_t)e->name[0] + 1);
                np += (uint32_t)e->name[0] + 1;
            }
            p[4] = e->attrs;
            p[5] = (uint8_t)(e->doff >> 16), p[6] = (uint8_t)(e->doff >> 8), p[7] = (uint8_t)e->doff;
            p[8] = (uint8_t)(e->h >> 24), p[9] = (uint8_t)(e->h >> 16);
            p[10] = (uint8_t)(e->h >> 8), p[11] = (uint8_t)e->h;
            r += 12;
        }
    }
    return m;
}

/* Replace the guest map's contents, keeping its header copy and chain link. */
static bool store_refs(gaddr maph, const ref_list *l, uint16_t attrs)
{
    uint8_t header[16];
    gget(header, mp_of(maph), 16);
    gaddr next = map_next(maph);
    uint32_t len;
    uint8_t *m = build_map(header, map_refnum(maph), attrs, l, &len);
    tb_SetHandleSize(maph, (int32_t)len);
    bool ok = (uint32_t)tb_GetHandleSize(maph) == len;
    if (ok) {
        gput(mp_of(maph), m, len);
        wr32(mp_of(maph) + 16, next);
    }
    bb_free(m);
    return ok;
}

static uint16_t map_attrs(gaddr maph) { return rd16(mp_of(maph) + 22); }
static void mark_map_changed(gaddr maph) { wr16(mp_of(maph) + 22, map_attrs(maph) | MAP_CHANGED); }

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24), p[1] = (uint8_t)(v >> 16), p[2] = (uint8_t)(v >> 8), p[3] = (uint8_t)v;
}

/* A whole fork from a reference list; data offsets in l are updated. */
static uint8_t *build_fork(resfile *f, ref_list *l, uint16_t attrs, uint32_t *len_out)
{
    size_t cap = 256 + 1024, len = 256;
    uint8_t *out = bb_calloc(1, cap, BB_BYTES);
    uint32_t old_dstart = f && f->len >= 4 ? rd32(mp_of(f->maph)) : 0;
    for (size_t k = 0; k < l->n; k++) {
        ref_rec *e = &l->v[k];
        const uint8_t *src = NULL;
        uint32_t n = 0;
        uint8_t *tmp = NULL;
        /* A changed resource whose handle the program disposed of
         * (DisposeHandle, not ReleaseResource: Bubblomania) has no size;
         * it keeps what the file had. */
        int32_t hsize = (e->attrs & RES_CHANGED) && e->h && rd32(e->h) ? tb_GetHandleSize(e->h) : -1;
        if (hsize >= 0) {
            n = (uint32_t)hsize;
            src = tmp = bb_malloc(n ? n : 1, BB_BYTES);
            gget(tmp, rd32(e->h), n);
            e->attrs &= (uint8_t)~RES_COMPRESSED;
        } else if (f && f->fork && (uint64_t)old_dstart + e->doff + 4 <= f->len) {
            const uint8_t *p = f->fork + old_dstart + e->doff;
            n = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
            if ((uint64_t)old_dstart + e->doff + 4 + n > f->len)
                n = 0;
            src = p + 4;
        }
        while (len + 4 + n > cap) {
            cap *= 2;
            out = bb_realloc(out, cap, BB_BYTES);
        }
        e->doff = (uint32_t)len - 256;
        put32(out + len, n);
        if (n)
            memcpy(out + len + 4, src, n);
        len += 4 + n;
        e->attrs &= (uint8_t)~RES_CHANGED;
        bb_free(tmp);
    }
    uint32_t dlen = (uint32_t)len - 256;
    uint8_t header[16];
    put32(header, 256);
    put32(header + 4, (uint32_t)len);
    put32(header + 8, dlen);
    uint32_t mlen;
    uint8_t *m = build_map(header, 0, attrs, l, &mlen);
    put32(header + 12, mlen);
    memcpy(m, header, 16);
    out = bb_realloc(out, len + mlen, BB_BYTES);
    memcpy(out, header, 16);
    /* On disk the map's handle fields are zero. */
    uint8_t *disk = out + len;
    memcpy(disk, m, mlen);
    uint32_t tl = 28, nt = (uint32_t)((disk[tl] << 8) | disk[tl + 1]) + 1;
    if (l->n == 0)
        nt = 0;
    for (uint32_t k = 0; k < (uint32_t)l->n; k++)
        memset(disk + tl + 2 + nt * 8 + k * 12 + 8, 0, 4);
    bb_free(m);
    *len_out = (uint32_t)len + mlen;
    return out;
}

/* Store a fork in a host file, keeping its data fork and Finder info. */
static bool write_host_fork(const char *path, const uint8_t *fork, uint32_t len)
{
    mac_file mf;
    char err[256];
    as_ensure_file(path);
    if (!appledouble_read(path, &mf, err, sizeof err))
        memset(&mf, 0, sizeof mf);
    bb_free(mf.rsrc);
    mf.rsrc = bb_malloc(len, BB_BYTES);
    memcpy(mf.rsrc, fork, len);
    mf.rsrc_len = len;
    bool ok = appledouble_write(path, &mf, err, sizeof err);
    if (!ok)
        log_printf("rsrc: %s: %s\n", path, err);
    mac_file_free(&mf);
    if (ok)
        as_file_changed(path); /* to the server, on an AppleShare volume */
    return ok;
}

/* A program copying a resource fork with FSRead and FSWrite through the
 * reference numbers OpenResFile gave (Starry Night Backyard's preferences
 * from its "Factory Defaults"), as a Mac's File Manager let it: the bytes
 * go to the fork and the disk; the map in memory stays as it was, as on a
 * Mac, and is written over them only if a resource is then changed. */
static int16_t replace_fork(resfile *f, uint32_t len, uint32_t pos, const uint8_t *src, uint32_t n)
{
    uint8_t *fork = bb_malloc(len ? len : 1, BB_BYTES);
    if (!fork)
        return memFullErr;
    uint32_t keep = f->len < len ? f->len : len;
    memcpy(fork, f->fork, keep);
    memset(fork + keep, 0, len - keep);
    if (n)
        memcpy(fork + pos, src, n);
    bb_free(f->fork);
    f->fork = fork;
    f->len = len;
    fm_fcb_eof(f->refnum, len);
    return f->path && !write_host_fork(f->path, fork, len) ? ioErr : noErr;
}

static resfile *writable_fork(int16_t rn, int16_t *err)
{
    resfile *f = file_for(rn);
    *err = !f || !f->fork ? rfNumErr : f->read_only || f->rd_perm ? wrPermErr : noErr;
    return *err ? NULL : f;
}

int16_t rm_fork_write(int16_t rn, uint32_t pos, const uint8_t *src, uint32_t n)
{
    int16_t err;
    resfile *f = writable_fork(rn, &err);
    if (!f)
        return err;
    if (pos > 0xFFFFFFF0u - n)
        return dskFulErr;
    uint32_t end = pos + n;
    return replace_fork(f, end > f->len ? end : f->len, pos, src, n);
}

int16_t rm_fork_set_eof(int16_t rn, uint32_t len)
{
    int16_t err;
    resfile *f = writable_fork(rn, &err);
    return f ? replace_fork(f, len, 0, NULL, 0) : err;
}

static int16_t update_file(resfile *f)
{
    gaddr maph = f->maph;
    ref_list l;
    read_refs(maph, &l);
    bool changed = map_attrs(maph) & MAP_CHANGED;
    for (size_t k = 0; k < l.n && !changed; k++)
        changed = l.v[k].attrs & RES_CHANGED;
    if (!changed) {
        bb_free(l.v);
        return noErr;
    }
    uint16_t attrs = map_attrs(maph) & (uint16_t)~(MAP_CHANGED | MAP_READ_ONLY);
    uint32_t len;
    uint8_t *fork = build_fork(f, &l, attrs, &len);
    int16_t err = noErr;
    if (f->gone)
        err = ioErr; /* changed while hibernated: not overwritten */
    else if (f->path && !f->read_only && !write_host_fork(f->path, fork, len))
        err = ioErr;
    if (f->path && !f->gone)
        fm_disk_stamp(f->path, f->disk);
    bb_free(f->fork);
    f->fork = fork;
    f->len = len;
    fm_fcb_eof(f->refnum, len);
    /* The guest map now describes the new fork. */
    gput(mp_of(maph), fork, 16);
    if (!store_refs(maph, &l, attrs | (f->read_only ? MAP_READ_ONLY : 0)))
        err = memFullErr;
    bb_free(l.v);
    return err;
}

void tb_UpdateResFile(int16_t rn)
{
    resfile *f = file_for(rn ? rn : sys_refnum);
    if (!f) {
        set_res_err(resFNotFound);
        return;
    }
    set_res_err(update_file(f));
}

void rm_files_before_hibernate(void)
{
    for (int i = 0; i < MAX_RESFILES; i++)
        if (files[i].used && files[i].path && !files[i].gone)
            fm_disk_stamp(files[i].path, files[i].disk);
}

/* Resumed after hibernating (reattach.c): each resource file opened from
 * the host whose file changed or went meanwhile is gone, never written
 * again (its resources stay as they were read).  Returns how many. */
int rm_files_after_resume(void)
{
    int n = 0;
    for (int i = 0; i < MAX_RESFILES; i++) {
        resfile *f = &files[i];
        if (!f->used || !f->path || f->gone)
            continue;
        int64_t now[4];
        fm_disk_stamp(f->path, now);
        if (memcmp(now, f->disk, sizeof now)) {
            f->gone = true;
            n++;
            LOGF(LOG_IDLE, "resume: %s (resource file) changed while hibernated: not written from now on\n", f->path);
        }
    }
    return n;
}

/* A save point put back in the process that made it: each writable
 * resource file opened from the host that changed since is written back as
 * the save point has it (its map is that copy's).  Returns how many. */
int rm_files_after_savepoint_restore(void)
{
    int n = 0;
    for (int i = 0; i < MAX_RESFILES; i++) {
        resfile *f = &files[i];
        if (!f->used || !f->path || f->gone || f->read_only || !f->fork)
            continue;
        int64_t now[4];
        fm_disk_stamp(f->path, now);
        if (!memcmp(now, f->disk, sizeof now))
            continue;
        if (write_host_fork(f->path, f->fork, f->len))
            fm_disk_stamp(f->path, f->disk);
        n++;
        LOGF(LOG_IDLE, "restore: %s (resource file) changed since the save point: written back as it was\n", f->path);
    }
    return n;
}

/* At ExitToShell, as the Resource Manager did when closing every file. */
void rm_update_all(void)
{
    for (int i = 0; i < MAX_RESFILES; i++)
        if (files[i].used && files[i].path && !files[i].read_only)
            update_file(&files[i]);
}

int16_t rm_write_own_file(int16_t rn)
{
    resfile *f = file_for(rn);
    if (!f || !f->path)
        return rfNumErr;
    if (f->gone)
        return ioErr;
    /* The File Manager's rules see the path with its links resolved (the
     * data fork's file may not be there: its folder's). */
    char real[PATH_MAX + 256], dir[PATH_MAX];
    const char *slash = strrchr(f->path, '/');
    snprintf(real, sizeof real, "%s", f->path);
    if (slash && slash > f->path) {
        snprintf(dir, sizeof dir, "%.*s", (int)(slash - f->path), f->path);
        char rdir[PATH_MAX];
        if (realpath(dir, rdir))
            snprintf(real, sizeof real, "%s%s", rdir, slash);
    }
    if (!fm_writable(real))
        return -44; /* wPrErr */
    /* The host's files for it: the data fork's and its sidecar (either
     * may be all there is). */
    char *sidecar = appledouble_sidecar_path(f->path);
    const char *paths[2] = { f->path, sidecar };
    int16_t err = fnfErr;
    for (int i = 0; i < 2; i++) {
        struct stat st;
        if (!paths[i] || stat(paths[i], &st))
            continue;
        if (err == fnfErr)
            err = noErr;
#ifdef UF_IMMUTABLE
        if (st.st_flags & (UF_IMMUTABLE | SF_IMMUTABLE))
            err = -45; /* fLckdErr */
#else
        if (i == 0 && fork_locked(paths[0])) /* a lock kept in the sidecar */
            err = -45;
#endif
        if (!err && access(paths[i], W_OK))
            err = -54; /* permErr */
    }
    bb_free(sidecar);
    if (err)
        return err;
    bool read_only = f->read_only;
    f->read_only = false;
    err = update_file(f);
    f->read_only = read_only;
    if (read_only)
        wr16(mp_of(f->maph) + 22, rd16(mp_of(f->maph) + 22) | MAP_READ_ONLY);
    return err;
}

static resfile *editable(gaddr res, gaddr *maph, uint32_t *r)
{
    if (!find_handle(res, maph, r, NULL)) {
        set_res_err(resNotFound);
        return NULL;
    }
    return file_for_map(*maph);
}

void tb_ChangedResource(gaddr res)
{
    gaddr maph;
    uint32_t r;
    if (!editable(res, &maph, &r))
        return;
    gaddr a = mp_of(maph) + r + 4;
    if (rd8(a) & RES_PROTECTED) {
        set_res_err(resAttrErr);
        return;
    }
    wr8(a, rd8(a) | RES_CHANGED);
    mark_map_changed(maph);
    tb_HNoPurge(res); /* a purge now would write the resource empty */
    set_res_err(noErr);
}

void tb_WriteResource(gaddr res)
{
    gaddr maph;
    uint32_t r;
    resfile *f = editable(res, &maph, &r);
    if (!f)
        return;
    if (!(rd8(mp_of(maph) + r + 4) & RES_CHANGED)) {
        set_res_err(noErr);
        return;
    }
    set_res_err(update_file(f));
}

void tb_SetResAttrs(gaddr res, int16_t attrs)
{
    gaddr maph;
    uint32_t r;
    if (!editable(res, &maph, &r))
        return;
    wr8(mp_of(maph) + r + 4, (uint8_t)attrs);
    set_res_err(noErr);
}

void tb_SetResInfo(gaddr res, int16_t id, gaddr name)
{
    gaddr maph;
    uint32_t r;
    if (!editable(res, &maph, &r))
        return;
    if (rd8(mp_of(maph) + r + 4) & RES_PROTECTED) {
        set_res_err(resAttrErr);
        return;
    }
    ref_list l;
    read_refs(maph, &l);
    for (size_t k = 0; k < l.n; k++)
        if (l.v[k].h == res) {
            l.v[k].id = id;
            if (name)
                gget(l.v[k].name, name, (uint32_t)rd8(name) + 1);
        }
    set_res_err(store_refs(maph, &l, map_attrs(maph) | MAP_CHANGED) ? noErr : memFullErr);
    bb_free(l.v);
}

void tb_AddResource(gaddr data, int32_t typ, int16_t id, gaddr name)
{
    gaddr maph0;
    uint32_t r0;
    gaddr maph = cur_map();
    if (!data || !maph || find_handle(data, &maph0, &r0, NULL)) {
        set_res_err(addResFailed);
        return;
    }
    ref_list l;
    read_refs(maph, &l);
    ref_rec rec = { .type = (uint32_t)typ, .id = id, .attrs = RES_CHANGED, .h = data };
    rec.name[0] = 0xFF;
    if (name && rd8(name))
        gget(rec.name, name, (uint32_t)rd8(name) + 1);
    /* Keep a type's references together: insert after the last of its type. */
    size_t at = l.n;
    for (size_t k = 0; k < l.n; k++)
        if (l.v[k].type == (uint32_t)typ)
            at = k + 1;
    refs_push(&l, &rec);
    memmove(&l.v[at + 1], &l.v[at], (l.n - 1 - at) * sizeof *l.v);
    l.v[at] = rec;
    if (store_refs(maph, &l, map_attrs(maph) | MAP_CHANGED)) {
        tb_HSetRBit(data);
        /* Kept until written: SoundApp adds its purgeable default PREF to
         * its preferences file, and a purge before the file closed wrote
         * it empty, which SoundApp can't read at the next launch. */
        tb_HNoPurge(data);
        set_res_err(noErr);
    } else {
        set_res_err(addResFailed);
    }
    bb_free(l.v);
}

void tb_RemoveResource(gaddr res)
{
    gaddr maph;
    uint32_t r;
    if (!editable(res, &maph, &r))
        return;
    if (rd8(mp_of(maph) + r + 4) & RES_PROTECTED) {
        set_res_err(rmvResFailed);
        return;
    }
    ref_list l;
    read_refs(maph, &l);
    size_t w = 0;
    for (size_t k = 0; k < l.n; k++)
        if (l.v[k].h != res)
            l.v[w++] = l.v[k];
    l.n = w;
    store_refs(maph, &l, map_attrs(maph) | MAP_CHANGED);
    bb_free(l.v);
    tb_HClrRBit(res);
    set_res_err(noErr);
}

/* As the Resource Manager did, ReadPartialResource reads the file, not the
 * resource's handle, which the program may have changed (PopChar Pro's
 * installer checksums its own resources, CODE 1 among them, which its
 * runtime has relocated in memory).  A resource changed and not yet
 * written comes from memory: the file has nothing, or something older;
 * so does a compressed one, whose bytes in the file are not its data. */
void tb_ReadPartialResource(gaddr res, int32_t offset, gaddr buffer, int32_t count)
{
    gaddr maph;
    uint32_t r;
    if (!find_handle(res, &maph, &r, NULL)) {
        set_res_err(resNotFound);
        return;
    }
    resfile *f = file_for_map(maph);
    gaddr m = mp_of(maph);
    if (f && f->fork && !(rd8(m + r + 4) & (RES_CHANGED | RES_COMPRESSED))) {
        uint32_t doff = rd32(m + r + 4) & 0x00FFFFFF, dstart = rd32(m);
        if ((uint64_t)dstart + doff + 4 > f->len) {
            set_res_err(mapReadErr);
            return;
        }
        const uint8_t *src = f->fork + dstart + doff;
        uint32_t len = ((uint32_t)src[0] << 24) | ((uint32_t)src[1] << 16) | ((uint32_t)src[2] << 8) | src[3];
        if (offset < 0 || count < 0 || (uint64_t)offset + (uint32_t)count > len ||
            (uint64_t)dstart + doff + 4 + len > f->len) {
            set_res_err(-39 /* eofErr */);
            return;
        }
        gput(buffer, src + 4 + offset, (uint32_t)count);
        set_res_err(noErr);
        return;
    }
    tb_LoadResource(res);
    if (rd16(LM_ResErr))
        return;
    if (offset < 0 || count < 0 || offset + count > tb_GetHandleSize(res)) {
        set_res_err(-39 /* eofErr */);
        return;
    }
    gmemcpy(buffer, rd32(res) + (uint32_t)offset, (uint32_t)count);
}

void tb_WritePartialResource(gaddr res, int32_t offset, gaddr buffer, int32_t count)
{
    tb_LoadResource(res);
    if (rd16(LM_ResErr))
        return;
    if (offset < 0 || count < 0) {
        set_res_err(paramErr);
        return;
    }
    if (offset + count > tb_GetHandleSize(res))
        tb_SetHandleSize(res, offset + count);
    /* A locked handle with no room after it stays as it was: the bytes go
     * nowhere rather than over the blocks after it (a2b music install
     * writes 819 bytes through a locked 4-byte resource). */
    if (offset + count > tb_GetHandleSize(res)) {
        set_res_err((int16_t)rd16(LM_MemErr) ? (int16_t)rd16(LM_MemErr) : memFullErr);
        return;
    }
    gmemcpy(rd32(res) + (uint32_t)offset, buffer, (uint32_t)count);
    tb_ChangedResource(res);
    if (!rd16(LM_ResErr))
        tb_WriteResource(res);
}

void tb_SetResourceSize(gaddr res, int32_t size)
{
    tb_LoadResource(res);
    if (rd16(LM_ResErr))
        return;
    tb_SetHandleSize(res, size);
    if (rd16(LM_MemErr)) {
        set_res_err((int16_t)rd16(LM_MemErr));
        return;
    }
    tb_ChangedResource(res);
}

/* Creating: an empty resource fork for a new or fork-less file. */
static void create_res_file(const char *path, uint32_t type, uint32_t creator, bool set_info)
{
    mac_file mf;
    char err[256];
    as_ensure_file(path);
    bool exists = appledouble_read(path, &mf, err, sizeof err);
    if (exists && mf.rsrc_len) {
        mac_file_free(&mf);
        set_res_err(-48 /* dupFNErr */);
        return;
    }
    if (!exists) {
        memset(&mf, 0, sizeof mf);
        mf.data = bb_malloc(1, BB_BYTES);
        put32(mf.finder_info, set_info ? type : 0x3F3F3F3F);
        put32(mf.finder_info + 4, set_info ? creator : 0x3F3F3F3F);
        mf.has_finder_info = true;
    }
    ref_list l = { 0 };
    uint32_t len;
    uint8_t *fork = build_fork(NULL, &l, 0, &len);
    bb_free(mf.rsrc);
    mf.rsrc = fork;
    mf.rsrc_len = len;
    bool ok = appledouble_write(path, &mf, err, sizeof err);
    mac_file_free(&mf);
    set_res_err(ok ? noErr : ioErr);
}

void tb_HCreateResFile(int16_t vrefnum, int32_t parid, gaddr name)
{
    char path[1024];
    if (!fm_host_path(vrefnum, parid, name, true, path, sizeof path)) {
        set_res_err(-120 /* dirNFErr */);
        return;
    }
    create_res_file(path, 0, 0, false);
}

void tb_CreateResFile(gaddr fn) { tb_HCreateResFile(0, 0, fn); }

void tb_FSpCreateResFile(gaddr spec, int32_t creator, int32_t file_type, int16_t script)
{
    char path[1024];
    if (!fm_host_path((int16_t)rd16(spec), (int32_t)rd32(spec + 2), spec + 6, true, path, sizeof path)) {
        set_res_err(-120 /* dirNFErr */);
        return;
    }
    create_res_file(path, (uint32_t)file_type, (uint32_t)creator, true);
}

/* Override maps aren't used here, so scanning them has no effect. */
static bool scan_override;
void tb_SetScanOverride(int8_t scan) { scan_override = scan != 0; }
int8_t tb_GetScanOverride(void) { return scan_override; }

/* GetMap(refNum): an open resource file's map handle (0 for none), and
 * IsThisASystemResourceMap(map): whether it is the System file's. */
gaddr tb_GetMap(int16_t refNum) { return rm_map_handle(refNum); }
int8_t tb_IsThisASystemResourceMap(gaddr map) { return map && map == rd32(LM_SysMapHndl); }

/* Private selectors -2 and -3, which Installer VISE 6.5 calls on each
 * font file it has installed ('FFIL', 'ffil', 'tfil'): -2 with the file's
 * FSSpec and a permission, answering a refnum (and ResError), then, when
 * that worked, -3 with the refnum, answering a Boolean it does not use.
 * By their use they open a font file so that its fonts are the system's
 * at once.  Blue Box reads the Fonts folder as the program starts, so -2
 * answers that the file isn't to be had, and VISE goes on without. */
int16_t tb_ResourceDispatchFE(gaddr spec, int8_t perm)
{
    (void)spec;
    (void)perm;
    set_res_err(-193 /* resFNotFound */);
    return -1;
}

int8_t tb_ResourceDispatchFD(int16_t refnum)
{
    (void)refnum;
    return 0;
}

/* ---------------------------------------------------------------------- */
/* By host path, for the FSRef calls (hfsplus.c) */

int16_t rm_open_path(const char *path, int8_t perm) { return open_path_perm(path, perm); }

void rm_create_path(const char *path, uint32_t type, uint32_t creator) { create_res_file(path, type, creator, true); }

static bool path_under(const char *path, const char *top)
{
    size_t n = strlen(top);
    return !strncmp(path, top, n) && (path[n] == '/' || path[n] == 0);
}

bool rm_open_under(const char *path)
{
    for (int i = 0; i < MAX_RESFILES; i++)
        if (files[i].used && files[i].path && path_under(files[i].path, path))
            return true;
    return false;
}

/* A file renamed or moved while open is written back where it went. */
void rm_paths_moved(const char *from, const char *to)
{
    size_t n = strlen(from);
    for (int i = 0; i < MAX_RESFILES; i++)
        if (files[i].used && files[i].path && path_under(files[i].path, from)) {
            size_t len = strlen(to) + strlen(files[i].path + n) + 1;
            char *np = bb_malloc(len, BB_BYTES);
            if (!np)
                continue;
            snprintf(np, len, "%s%s", to, files[i].path + n);
            bb_free(files[i].path);
            files[i].path = np;
        }
}

/* Whether a host file's resource fork is open, its refnum, and whether its
 * map is in the resource chain (from TopMapHndl). */
bool rm_path_open(const char *path, bool *in_chain, int16_t *refnum)
{
    for (int i = 0; i < MAX_RESFILES; i++) {
        if (!files[i].used || !files[i].path || strcmp(files[i].path, path))
            continue;
        if (refnum)
            *refnum = files[i].refnum;
        if (in_chain) {
            *in_chain = false;
            for (gaddr h = rd32(LM_TopMapHndl); h && !*in_chain; h = map_next(h))
                *in_chain = h == files[i].maph;
        }
        return true;
    }
    return false;
}

/* ---------------------------------------------------------------------- */
/* The resource chain (Resources.h): which open files are searched, and in
 * what order.  Top to bottom: the files opened last, the application's,
 * those opened before it, the System file.  A file out of the chain
 * (opened by FSpOpenOrphanResFile, or detached) is still open. */

enum { kRsrcChainBelowSystemMap = 0, kRsrcChainBelowApplicationMap = 1, kRsrcChainAboveApplicationMap = 2,
       kRsrcChainAboveAllMaps = 4 };

static bool in_chain(gaddr maph)
{
    for (gaddr h = rd32(LM_TopMapHndl); h; h = map_next(h))
        if (h == maph)
            return true;
    return false;
}

/* Take a map out of the chain (it stays open). */
static void unlink_map(gaddr maph)
{
    gaddr next = map_next(maph);
    if (rd32(LM_TopMapHndl) == maph)
        wr32(LM_TopMapHndl, next);
    else
        for (gaddr h = rd32(LM_TopMapHndl); h; h = map_next(h))
            if (map_next(h) == maph) {
                wr32(mp_of(h) + 16, next);
                break;
            }
    wr32(mp_of(maph) + 16, 0);
}

static void link_after(gaddr maph, gaddr prev)
{
    gaddr m = mp_of(maph);
    if (!prev) {
        wr32(m + 16, rd32(LM_TopMapHndl));
        wr32(LM_TopMapHndl, maph);
    } else {
        wr32(m + 16, map_next(prev));
        wr32(mp_of(prev) + 16, maph);
    }
}

int16_t tb_GetTopResourceFile(gaddr refNum)
{
    gaddr top = rd32(LM_TopMapHndl);
    if (refNum)
        wr16(refNum, (uint16_t)(top ? map_refnum(top) : 0));
    set_res_err(noErr);
    return noErr;
}

int16_t tb_GetNextResourceFile(int16_t curRefNum, gaddr nextRefNum)
{
    resfile *f = file_for(curRefNum);
    if (!f || !in_chain(f->maph)) {
        set_res_err(resFNotFound);
        return resFNotFound;
    }
    gaddr next = map_next(f->maph);
    if (nextRefNum)
        wr16(nextRefNum, (uint16_t)(next ? map_refnum(next) : 0));
    set_res_err(noErr);
    return noErr;
}

/* DetachResourceFile: the file stays open, out of the search.  The
 * System file can't leave. */
int16_t tb_DetachResourceFile(int16_t refNum)
{
    resfile *f = file_for(refNum);
    int16_t err = !f ? resFNotFound : refNum == sys_refnum ? rfNumErr : noErr;
    if (!err && in_chain(f->maph)) {
        unlink_map(f->maph);
        if ((int16_t)rd16(LM_CurMap) == refNum) {
            gaddr top = rd32(LM_TopMapHndl);
            wr16(LM_CurMap, (uint16_t)(top ? map_refnum(top) : sys_refnum));
        }
    }
    set_res_err(err);
    return err;
}

/* InsertResourceFile(refNum, where): into the chain (moved there, if it
 * is in it already). */
int16_t tb_InsertResourceFile(int16_t refNum, int16_t where)
{
    resfile *f = file_for(refNum);
    int16_t err = noErr;
    if (!f)
        err = resFNotFound;
    else if (refNum == sys_refnum)
        err = rfNumErr;
    else if (where != kRsrcChainBelowSystemMap && where != kRsrcChainBelowApplicationMap &&
             where != kRsrcChainAboveApplicationMap && where != kRsrcChainAboveAllMaps)
        err = paramErr;
    if (!err) {
        gaddr maph = f->maph;
        resfile *app = file_for((int16_t)rd16(LM_CurApRefNum));
        gaddr appmap = app && in_chain(app->maph) ? app->maph : 0;
        if (in_chain(maph))
            unlink_map(maph);
        gaddr prev = 0;
        if (where == kRsrcChainBelowSystemMap) {
            for (gaddr h = rd32(LM_TopMapHndl); h; h = map_next(h))
                prev = h;
        } else if (where == kRsrcChainBelowApplicationMap) {
            prev = appmap;
            if (!prev)
                for (gaddr h = rd32(LM_TopMapHndl); h; h = map_next(h))
                    prev = h;
        } else if (where == kRsrcChainAboveApplicationMap && appmap) {
            for (gaddr h = rd32(LM_TopMapHndl); h && h != appmap; h = map_next(h))
                prev = h;
        }
        link_after(maph, prev);
    }
    set_res_err(err);
    return err;
}

/* FSpOpenOrphanResFile(spec, permission, refNum): opened, but not in the
 * chain, and not the current file. */
int16_t tb_FSpOpenOrphanResFile(gaddr spec, int8_t permission, gaddr refNum)
{
    int16_t before = (int16_t)rd16(LM_CurMap);
    int16_t rn = tb_FSpOpenResFile(spec, permission);
    if (rn < 0) {
        int16_t e = (int16_t)rd16(LM_ResErr);
        if (refNum)
            wr16(refNum, 0);
        return e ? e : fnfErr;
    }
    resfile *f = file_for(rn);
    if (f && in_chain(f->maph) && rn != sys_refnum)
        unlink_map(f->maph);
    wr16(LM_CurMap, (uint16_t)(file_for(before) ? before : sys_refnum));
    if (refNum)
        wr16(refNum, (uint16_t)rn);
    set_res_err(noErr);
    return noErr;
}

/* A file's data fork as a (read-only) resource file, out of the chain. */
int16_t rm_open_data_fork(const char *path)
{
    mac_file mf;
    char err[256];
    as_ensure_file(path);
    if (!appledouble_read(path, &mf, err, sizeof err))
        return fnfErr;
    int16_t before = (int16_t)rd16(LM_CurMap);
    int16_t rn = mf.data && mf.data_len ? open_fork(NULL, mf.data, (uint32_t)mf.data_len, true, rd32(LM_TheZone)) : -1;
    mac_file_free(&mf);
    if (rn < 0)
        return (int16_t)rd16(LM_ResErr) ? (int16_t)rd16(LM_ResErr) : -39 /* eofErr */;
    resfile *f = file_for(rn);
    if (f && in_chain(f->maph))
        unlink_map(f->maph);
    wr16(LM_CurMap, (uint16_t)(file_for(before) ? before : sys_refnum));
    set_res_err(noErr);
    return rn;
}
