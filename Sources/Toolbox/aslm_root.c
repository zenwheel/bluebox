/*
 * The Shared Library Manager's own exports, for 68k and PowerPC callers:
 * the root function set "!$fset" and the root classes programs use.
 *
 * The root function set's indices (the glue's stub records name them;
 * the same in both ISAs, from ASLM 2.0's PowerPC root, whose table of
 * them this follows):
 *
 *   12  NewPoolMemory(size, poolSize, ZoneType, MemoryType): the room a
 *       TStandardPool takes, from a heap of the zone type (its operator
 *       new)
 *   19  PushException(TException *), 20 PopException(TException *),
 *   21  Fail(OSErr, char *message): ASLM's exceptions.  A TException:
 *       +0 the frame below it, +8 the registers its TRY saved (setjmp's:
 *       PowerPC r0-r31 and the return address at +$80; 68k D2-D7, A1 the
 *       place to go on, A2-A4, A6, A7), +$8C the message, +$90 the
 *       client, +$94 the error.  Fail unwinds to the top frame, its TRY
 *       going on with 1 (r3, D0); with no frame it returns.
 *   23  RegisterLibraryFile(TFileSpec *), 24 UnregisterLibraryFile(
 *       TFileSpec *, force): a library file or a folder of them made
 *       known, or forgotten (aslm.c); 0, or fnfErr
 *   29  GetCurrentClient(): the client's record (our TLibraryManager:
 *       its default pool at +4 and +$C, its frames at +$20)
 *   30  SetCurrentClient(client): the one before it (the glue's
 *       EnterCodeResource keeps it, and its LeaveCodeResource gives it
 *       back to the root's TLibraryManager +$94 with the A5 to go back to)
 *   35  a TFileSpec made at this from (vRefNum, dirID, name): ours holds
 *       an FSSpec (70 bytes; the glue's room for it is 72)
 *   49  GetCurrentA5(), 50 SetCurrentA5(a5): the 68k A5 (a PowerPC
 *       client's exit patch puts CurrentA5 back)
 *
 * The others answer 0 and are logged.  The root classes (a method's
 * index is its PowerPC vtable slot; a class's destructor stub's index 0,
 * its constructors' the indices after):
 *
 *   TStandardPool "!$stdp": #1 its constructor (on the room
 *       NewPoolMemory gave).  A pool's vtable: 1 its destructor (this,
 *       flags: 1 the pool's own room freed too), 2-8 TDynamic's, 9
 *       Allocate(size), 10 Reallocate(block, size), 11 Free(block), 12
 *       GetBlockSize(block); each block's pool at -4 (the glue's operator
 *       delete finds it there, its low 4 bits masked off), the pool's
 *       blocks kept in a list so its destructor frees them.
 *   TPoolNotifier "!$plnt": #3 its constructor (pool, size), #9 Notify
 *       and #10 GrowBy, the defaults a subclass inherits.
 *
 * TDynamic and the others ASLM's root exported (the collections,
 * iterators, operations, notifiers and schedulers) are aslm_coll.c's;
 * aslm_root_export finds a stub's routine by its kind in either file.
 * A vtable's slots are at the same offsets for both processors (Apple's
 * 68k manager calls a pool's Allocate at +$24, slot 9, as PowerPC code
 * does): the head entry at 0 (the class's record), the destructor at 4.
 */
#include <stdio.h>
#include <string.h>

#include "aslm.h"
#include "filemgr_internal.h"
#include "ppc_bridge.h"
#include "tb_internal.h"

enum {
    kFsetNewPoolMemory = 12,
    kFsetPushException = 19,
    kFsetPopException = 20,
    kFsetFail = 21,
    kFsetRegisterLibraryFile = 23,
    kFsetUnregisterLibraryFile = 24,
    kFsetGetCurrentClient = 29,
    kFsetSetCurrentClient = 30,
    kFsetMakeFileSpec = 35,
    kFsetGetCurrentA5 = 49,
    kFsetSetCurrentA5 = 50,
};

/* A TException's fields. */
enum { EX_NEXT = 0, EX_REGS = 8, EX_MESSAGE = 0x8C, EX_CLIENT = 0x90, EX_ERROR = 0x94 };

/* A TStandardPool of ours: the vtable, then (as programs set them) the
 * size it grows by at $C, its limit at $10, its notifier at $24; its
 * blocks' count at $30 and the first of them at $34. */
enum {
    POOL_SIZE = 0x40,
    POOL_GROW = 0x0C,
    POOL_LIMIT = 0x10,
    POOL_NOTIFIER = 0x24,
    POOL_BLOCKS = 0x30,
    POOL_FIRST = 0x34,
};
/* A block's header, 16 bytes before it: the next and previous of the
 * pool's, the size, the pool. */
enum { BLK_NEXT = 0, BLK_PREV = 4, BLK_SIZE = 8, BLK_POOL = 12, BLK_HEADER = 16 };
/* A TPoolNotifier: its pool at 4, the size to grow by at 8. */
enum { NOTIFIER_POOL = 4, NOTIFIER_SIZE = 8 };
enum { POOL_SLOTS = 32 };

typedef enum { ROOT_FSET, ROOT_DYNA, ROOT_STDP, ROOT_PLNT, ROOT_POOLVT, ROOT_KINDS } root_kind;
/* The last is a pool's vtable's entries, not a set's. */
static const char *const root_ids[ROOT_KINDS] = { "!$fset", "!$dyna", "!$stdp", "!$plnt", "(TStandardPool's vtable)" };
enum { ROOT_INDICES = 64 };

/* The client calls are made for (GetCurrentClient's). */
static gaddr current_client;

void aslm_set_current_client(gaddr lm) { current_client = lm; }
gaddr aslm_current_client(void) { return current_client; }

bool aslm_root_has(const char *id)
{
    for (int k = 0; k < ROOT_POOLVT; k++)
        if (!strcmp(root_ids[k], id))
            return true;
    return aslm_rootc_has(id);
}

static gaddr client_or_root(void) { return current_client ? current_client : aslm_root68(); }

/* ---- Pools ---- */

static gaddr pool_vt68, pool_vt_ppc;

/* The room for a pool, from the heap for a ZoneType (ASLM's: 1 current,
 * 2 system, 3 temporary, 4 application, 5 any): the system heap for the
 * system's and any's (it grows), the application's for the rest; the
 * other if that one is full. */
static gaddr new_pool_memory(uint32_t size, uint32_t pool_size, uint32_t zone)
{
    bool sys = zone == 2 || zone == 5;
    uint32_t n = size < POOL_SIZE ? POOL_SIZE : size;
    gaddr p = tb_NewPtr((int32_t)n, sys, true);
    if (!p)
        p = tb_NewPtr((int32_t)n, !sys, true);
    LOGF(LOG_TRAPS, "aslm: NewPoolMemory(%u, %u, zone %u) -> %08X\n", size, pool_size, zone, p);
    return p;
}

static void pool_init(gaddr pool, bool ppc)
{
    wr32(pool, ppc ? pool_vt_ppc : pool_vt68);
    wr32(pool + POOL_GROW, 0x10000);
    wr32(pool + POOL_LIMIT, 0xFFFFFFFFu);
    wr32(pool + POOL_NOTIFIER, 0);
    wr32(pool + POOL_BLOCKS, 0);
    wr32(pool + POOL_FIRST, 0);
}

static gaddr pool_allocate(gaddr pool, uint32_t size)
{
    gaddr h = tb_NewPtr((int32_t)(size + BLK_HEADER), false, true);
    if (!h)
        h = tb_NewPtr((int32_t)(size + BLK_HEADER), true, true);
    if (!h)
        return 0;
    gaddr first = rd32(pool + POOL_FIRST);
    wr32(h + BLK_NEXT, first);
    wr32(h + BLK_PREV, 0);
    if (first)
        wr32(first + BLK_PREV, h);
    wr32(pool + POOL_FIRST, h);
    wr32(h + BLK_SIZE, size);
    wr32(h + BLK_POOL, pool);
    wr32(pool + POOL_BLOCKS, rd32(pool + POOL_BLOCKS) + 1);
    return h + BLK_HEADER;
}

static bool pool_owns(gaddr pool, gaddr block)
{
    return block > BLK_HEADER && (rd32(block - 4) & ~0xFu) == (pool & ~0xFu) && pool;
}

static void pool_free(gaddr pool, gaddr block)
{
    if (!pool_owns(pool, block))
        return;
    gaddr h = block - BLK_HEADER, next = rd32(h + BLK_NEXT), prev = rd32(h + BLK_PREV);
    if (prev)
        wr32(prev + BLK_NEXT, next);
    else
        wr32(pool + POOL_FIRST, next);
    if (next)
        wr32(next + BLK_PREV, prev);
    wr32(h + BLK_POOL, 0);
    tb_DisposePtr(h);
    if (rd32(pool + POOL_BLOCKS))
        wr32(pool + POOL_BLOCKS, rd32(pool + POOL_BLOCKS) - 1);
}

static uint32_t pool_block_size(gaddr pool, gaddr block) { return pool_owns(pool, block) ? rd32(block - 8) : 0; }

static gaddr pool_reallocate(gaddr pool, gaddr block, uint32_t size)
{
    if (!block)
        return pool_allocate(pool, size);
    gaddr n = pool_allocate(pool, size);
    if (!n)
        return 0;
    uint32_t old = pool_block_size(pool, block);
    gmemcpy(n, block, old < size ? old : size);
    pool_free(pool, block);
    return n;
}

/* The pool's destructor: its blocks go; with flags bit 0 its own room
 * too (operator delete's part). */
static void pool_destroy(gaddr pool, uint32_t flags)
{
    if (!pool)
        return;
    for (gaddr h = rd32(pool + POOL_FIRST); h;) {
        gaddr next = rd32(h + BLK_NEXT);
        wr32(h + BLK_POOL, 0);
        tb_DisposePtr(h);
        h = next;
    }
    wr32(pool + POOL_FIRST, 0);
    wr32(pool + POOL_BLOCKS, 0);
    if (flags & 1)
        tb_DisposePtr(pool);
}

/* ---- Exceptions ---- */

static void push_exception(gaddr client, gaddr frame)
{
    if (!client || !frame)
        return;
    wr32(frame + EX_NEXT, rd32(client + ASLM_MGR_FRAMES));
    wr32(frame + 4, 0);
    wr16(frame + EX_ERROR, 0);
    wr32(frame + EX_CLIENT, client);
    wr32(client + ASLM_MGR_FRAMES, frame);
}

static gaddr pop_exception(gaddr client, gaddr frame)
{
    if (!client)
        return 0;
    gaddr top = rd32(client + ASLM_MGR_FRAMES);
    if (top && (!frame || frame == top))
        wr32(client + ASLM_MGR_FRAMES, rd32(top + EX_NEXT));
    return top;
}

/* Fail's part before the jump: the top frame popped and told the error;
 * 0 if there is none. */
static gaddr fail_frame(int16_t err, gaddr message)
{
    gaddr f = pop_exception(client_or_root(), 0);
    if (!f) {
        char msg[128];
        aslm_cstr(message, msg, sizeof msg);
        LOGF(LOG_UNIMPL, "aslm: Fail(%d%s%s) with no TRY to catch it\n", err, msg[0] ? ", " : "", msg);
        return 0;
    }
    wr16(f + EX_ERROR, (uint16_t)err);
    wr32(f + EX_MESSAGE, message);
    return f;
}

/* ---- The calls, whichever processor makes them ---- */

/* a: the arguments (this first for a method).  Fail is the natives'
 * own, it jumps. */
static uint32_t root_call(root_kind kind, int index, const uint32_t *a, bool ppc, uint32_t a5)
{
    switch (kind) {
    case ROOT_FSET:
        switch (index) {
        case kFsetNewPoolMemory:
            return new_pool_memory(a[0], a[1], a[2]);
        case kFsetPushException:
            push_exception(client_or_root(), a[0]);
            return 0;
        case kFsetPopException:
            return pop_exception(client_or_root(), a[0]);
        case kFsetGetCurrentClient:
            return client_or_root();
        case kFsetSetCurrentClient: {
            gaddr was = current_client;
            current_client = a[0];
            return was;
        }
        case kFsetMakeFileSpec:
            if (a[0]) {
                wr16(a[0] + FSSpec_vRefNum_off, (uint16_t)a[1]);
                wr32(a[0] + FSSpec_parID_off, a[2]);
                uint8_t n = a[3] ? rd8(a[3]) : 0;
                for (uint32_t i = 0; i < 64; i++)
                    wr8(a[0] + FSSpec_name_off + i, i <= n && i < 64 ? rd8(a[3] + i) : 0);
            }
            return a[0];
        case kFsetRegisterLibraryFile:
        case kFsetUnregisterLibraryFile: {
            char path[1024];
            if (!a[0] || fm_resolve((int16_t)rd16(a[0] + FSSpec_vRefNum_off), (int32_t)rd32(a[0] + FSSpec_parID_off),
                                    a[0] + FSSpec_name_off, path, sizeof path))
                return (uint32_t)(int32_t)-43; /* fnfErr */
            return (uint32_t)(int32_t)aslm_register_path(path, index == kFsetRegisterLibraryFile);
        }
        case kFsetGetCurrentA5:
            return a5;
        default:
            LOGF(LOG_UNIMPL, "aslm: the root function set's #%d not supported%s\n", index, ppc ? " (PowerPC)" : "");
            return 0;
        }
    case ROOT_STDP:
        if (index == 0) { /* ~TStandardPool, from a subclass's destructor */
            pool_destroy(a[0], 0);
            return 0;
        }
        if (index == 1) { /* TStandardPool() */
            pool_init(a[0], ppc);
            return a[0];
        }
        return root_call(ROOT_POOLVT, index, a, ppc, a5);
    case ROOT_POOLVT:
        switch (index) {
        case 1:
            pool_destroy(a[0], a[1]);
            return 0;
        case 9:
            return pool_allocate(a[0], a[1]);
        case 10:
            return pool_reallocate(a[0], a[1], a[2]);
        case 11:
            pool_free(a[0], a[1]);
            return 0;
        case 12:
            return pool_block_size(a[0], a[1]);
        default:
            if (index >= 2 && index <= 8)
                return root_call(ROOT_DYNA, index, a, ppc, a5);
            LOGF(LOG_UNIMPL, "aslm: TStandardPool's vtable slot %d not supported%s\n", index, ppc ? " (PowerPC)" : "");
            return 0;
        }
    case ROOT_PLNT:
        if (index >= 1 && index <= 3) { /* TPoolNotifier(pool, size) */
            wr32(a[0] + NOTIFIER_POOL, index == 3 ? a[1] : 0);
            wr32(a[0] + NOTIFIER_SIZE, index == 3 ? a[2] : 0);
            return a[0];
        }
        if (index == 0 || index == 9 || index == 10) /* the destructor, Notify, GrowBy: nothing to do */
            return 0;
        if (index >= 2 && index <= 8)
            return root_call(ROOT_DYNA, index, a, ppc, a5);
        LOGF(LOG_UNIMPL, "aslm: TPoolNotifier #%d not supported%s\n", index, ppc ? " (PowerPC)" : "");
        return 0;
    case ROOT_DYNA: /* TDynamic's virtual methods, as the pools have them */
        if (index == 1)
            return a[0];
        return aslm_dynamic_method(index, a, ppc);
    default:
        return 0;
    }
}

/* ---- 68k ---- */

static gaddr stubs68[ROOT_KINDS][ROOT_INDICES];

static void return_c(cpu68k *c, uint32_t result)
{
    c->d[0] = result;
    uint32_t sp = c->a[7];
    c->pc = rd32(sp);
    c->a[7] = sp + 4;
}

static uint32_t arg68(cpu68k *c, int i) { return rd32(c->a[7] + 4 + 4 * (uint32_t)i); }

/* A stub's export: its kind and index in its trap word (bit 11 set so the
 * trap dispatcher passes it as it is), so it is known however it is
 * reached (a jump, or Mixed Mode from native code). */
static uint16_t tw_of(root_kind k, int index) { return (uint16_t)(0x0800 | (unsigned)k << 6 | (unsigned)index); }

static bool which68(uint16_t tw, root_kind *kind, int *index)
{
    if (!(tw & 0x0800) || ((tw >> 6) & 0x1F) >= ROOT_KINDS)
        return false;
    *kind = (root_kind)((tw >> 6) & 0x1F);
    *index = tw & 0x3F;
    return true;
}

static void root68(cpu68k *c, uint16_t tw)
{
    root_kind kind;
    int index;
    if (!which68(tw, &kind, &index)) {
        return_c(c, 0);
        return;
    }
    if (kind == ROOT_FSET && index == kFsetFail) {
        gaddr f = fail_frame((int16_t)arg68(c, 0), arg68(c, 1));
        if (!f) {
            return_c(c, 0);
            return;
        }
        /* longjmp to the TRY: its registers as the glue's inline setjmp
         * saves them (D2-D7, A1 where to go on, A2-A4, A6, A7) */
        gaddr regs = f + EX_REGS;
        for (int i = 0; i < 6; i++)
            c->d[2 + i] = rd32(regs + 4 * (uint32_t)i);
        gaddr resume = rd32(regs + 24);
        for (int i = 0; i < 3; i++)
            c->a[2 + i] = rd32(regs + 28 + 4 * (uint32_t)i);
        c->a[6] = rd32(regs + 40);
        c->a[7] = rd32(regs + 44);
        c->d[0] = 1;
        c->pc = resume;
        return;
    }
    if (kind == ROOT_FSET && index == kFsetSetCurrentA5) {
        uint32_t was = c->a[5];
        c->a[5] = arg68(c, 0);
        return_c(c, was);
        return;
    }
    uint32_t a[8];
    for (int i = 0; i < 8; i++)
        a[i] = arg68(c, i);
    return_c(c, root_call(kind, index, a, false, c->a[5]));
}

static gaddr stub68(root_kind k, int index)
{
    if (!stubs68[k][index])
        stubs68[k][index] = native_stub_for(root68, "ASLM root", tw_of(k, index));
    return stubs68[k][index];
}

/* The old numbering (a constructor #1, a TDynamic's methods by slot):
 * TDynamic is aslm_coll.c's. */
static gaddr dyna_legacy(int index, bool ppc)
{
    return aslm_rootc_routine("!$dyna", index == 1 ? ASLM_K_CTOR : index ? ASLM_K_VIRTUAL : ASLM_K_DTOR, index, ppc);
}

gaddr aslm_root_routine68(const char *id, int index)
{
    if (index < 0 || index >= ROOT_INDICES)
        return 0;
    if (!strcmp(id, "!$dyna"))
        return dyna_legacy(index, false);
    for (int k = 0; k < ROOT_POOLVT; k++)
        if (!strcmp(root_ids[k], id)) {
            if (!pool_vt68) {
                pool_vt68 = tb_NewPtr(4 * POOL_SLOTS, true, true);
                for (int s = 1; s < POOL_SLOTS && pool_vt68; s++)
                    wr32(pool_vt68 + 4 * (uint32_t)s, stub68(ROOT_POOLVT, s));
            }
            return stub68((root_kind)k, index);
        }
    return 0;
}

/* ---- PowerPC ---- */

static gaddr tv_ppc[ROOT_KINDS][ROOT_INDICES];

#define RET(v) do { c->gpr[3] = (uint32_t)(v); c->pc = c->lr; } while (0)

static void call_ppc(ppc_cpu *c, root_kind kind, int index)
{
    if (kind == ROOT_FSET && index == kFsetFail) {
        gaddr f = fail_frame((int16_t)c->gpr[3], c->gpr[4]);
        if (!f) {
            RET(0);
            return;
        }
        /* longjmp to the TRY's setjmp: r0-r31 as it saved them, its
         * return address at $80; it returns 1 */
        gaddr j = f + EX_REGS;
        for (int i = 0; i < 32; i++)
            c->gpr[i] = rd32(j + 4 * (uint32_t)i);
        c->lr = rd32(j + 0x80);
        RET(1);
        return;
    }
    if (kind == ROOT_FSET && index == kFsetSetCurrentA5) {
        uint32_t was = g_cpu->a[5];
        g_cpu->a[5] = c->gpr[3];
        RET(was);
        return;
    }
    uint32_t a[8];
    for (int i = 0; i < 8; i++)
        a[i] = c->gpr[3 + i];
    RET(root_call(kind, index, a, true, g_cpu->a[5]));
}

/* One native for them all, the export found from the TOC its transition
 * vector loaded (or the vector itself, in r12). */
static void root_ppc(ppc_cpu *c)
{
    uint32_t n = c->gpr[2];
    if (n < ROOT_KINDS * ROOT_INDICES && tv_ppc[n / ROOT_INDICES][n % ROOT_INDICES]) {
        call_ppc(c, (root_kind)(n / ROOT_INDICES), (int)(n % ROOT_INDICES));
        return;
    }
    for (int k = 0; k < ROOT_KINDS; k++)
        for (int i = 0; i < ROOT_INDICES; i++)
            if (tv_ppc[k][i] && tv_ppc[k][i] == c->gpr[12]) {
                call_ppc(c, (root_kind)k, i);
                return;
            }
    RET(0);
}

/* A transition vector of our own for each export: the code word is the
 * one native's, the TOC word the export's number. */
static gaddr tv_of(root_kind k, int index)
{
    if (!tv_ppc[k][index]) {
        gaddr one = cfm_native_tvector(root_ppc, "ASLM root");
        gaddr tv = tb_NewPtr(8, true, true);
        if (!one || !tv)
            return 0;
        wr32(tv, rd32(one));
        wr32(tv + 4, (uint32_t)(k * ROOT_INDICES + index));
        tv_ppc[k][index] = tv;
    }
    return tv_ppc[k][index];
}

gaddr aslm_root_routine_ppc(const char *id, int index)
{
    if (index < 0 || index >= ROOT_INDICES)
        return 0;
    if (!strcmp(id, "!$dyna"))
        return dyna_legacy(index, true);
    for (int k = 0; k < ROOT_POOLVT; k++)
        if (!strcmp(root_ids[k], id)) {
            if (!pool_vt_ppc) {
                pool_vt_ppc = tb_NewPtr(4 * POOL_SLOTS, true, true);
                for (int s = 1; s < POOL_SLOTS && pool_vt_ppc; s++)
                    wr32(pool_vt_ppc + 4 * (uint32_t)s, tv_of(ROOT_POOLVT, s));
            }
            return tv_of((root_kind)k, index);
        }
    return 0;
}

/* ---- Vtables and pools for the class registry (aslm_class.c) ---- */

static gaddr plnt_vt68, plnt_vt_ppc;

static gaddr routine(root_kind k, int index, bool ppc) { return ppc ? tv_of(k, index) : stub68(k, index); }

/* A root class's vtable: TStandardPool's, TPoolNotifier's (Notify 9,
 * GrowBy 10), TDynamic's (aslm_coll.c's). */
gaddr aslm_root_vtable(const char *id, bool ppc)
{
    if (!strcmp(id, "!$stdp")) {
        if (!(ppc ? pool_vt_ppc : pool_vt68))
            ppc ? aslm_root_routine_ppc(id, 0) : aslm_root_routine68(id, 0);
        return ppc ? pool_vt_ppc : pool_vt68;
    }
    if (!strcmp(id, "!$dyna"))
        return aslm_rootc_vtable(id, ppc);
    if (strcmp(id, "!$plnt"))
        return 0;
    gaddr *vt = ppc ? &plnt_vt_ppc : &plnt_vt68;
    if (*vt)
        return *vt;
    *vt = tb_NewPtr(4 * POOL_SLOTS, true, true);
    for (int s = 1; *vt && s < 11; s++) {
        root_kind k = s >= 2 && s <= 8 ? ROOT_DYNA : ROOT_PLNT;
        wr32(*vt + 4 * (uint32_t)s, routine(k, s == 1 ? 0 : s, ppc));
    }
    return *vt;
}

/* A TStandardPool made as NewPoolMemory and its constructor make one. */
gaddr aslm_new_standard_pool(bool ppc)
{
    gaddr p = new_pool_memory(POOL_SIZE, 0x10000, 4);
    if (p) {
        aslm_root_vtable("!$stdp", ppc);
        pool_init(p, ppc);
    }
    return p;
}

/* A client's default pool (its +4 and +$C), made when first needed. */
gaddr aslm_client_pool(gaddr client, bool ppc)
{
    if (!client)
        client = client_or_root();
    if (!client)
        return 0;
    gaddr p = rd32(client + ASLM_MGR_POOL);
    if (!p) {
        p = aslm_new_standard_pool(ppc);
        wr32(client + ASLM_MGR_POOL, p);
        wr32(client + ASLM_MGR_POOL2, p);
    }
    return p;
}

/* Room from a pool: ours natively, a program's own through its Allocate
 * (slot 9). */
gaddr aslm_pool_allocate(gaddr pool, uint32_t size, bool ppc)
{
    gaddr vt = rd32(pool);
    if (vt && (vt == pool_vt68 || vt == pool_vt_ppc))
        return pool_allocate(pool, size);
    gaddr fn = vt ? rd32(vt + 9 * 4) : 0;
    if (!fn)
        return 0;
    uint32_t a[2] = { pool, size };
    return ppc ? ppc_call(fn, a, 2) : aslm_call68(fn, 2, a);
}

/* The function set's and the pools' routines for a stub of a kind: a
 * function by its index; TStandardPool's and TPoolNotifier's destructor,
 * constructors (#1, TPoolNotifier's #3) and virtual methods by slot. */
gaddr aslm_root_export_old(const char *id, int kind, int index, bool ppc)
{
    bool fset = !strcmp(id, "!$fset"), stdp = !strcmp(id, "!$stdp"), plnt = !strcmp(id, "!$plnt");
    if ((!fset && !stdp && !plnt) || index < 0 || index >= ROOT_INDICES)
        return 0;
    if (fset)
        return kind == ASLM_K_FUNCTION ? (ppc ? aslm_root_routine_ppc(id, index) : aslm_root_routine68(id, index)) : 0;
    aslm_root_vtable(id, ppc);
    switch (kind) {
    case ASLM_K_DTOR:
        return routine(stdp ? ROOT_STDP : ROOT_PLNT, 0, ppc);
    case ASLM_K_CTOR:
        if (stdp)
            return index == 1 ? routine(ROOT_STDP, 1, ppc) : 0;
        return index >= 1 && index <= 3 ? routine(ROOT_PLNT, index, ppc) : 0;
    case ASLM_K_VIRTUAL: {
        gaddr vt = aslm_root_vtable(id, ppc);
        return vt && index >= 1 && index < (stdp ? POOL_SLOTS : 11) ? rd32(vt + 4 * (uint32_t)index) : 0;
    }
    default:
        return 0;
    }
}

gaddr aslm_root_export(const char *id, int kind, int index, bool ppc)
{
    gaddr r = aslm_root_export_old(id, kind, index, ppc);
    return r ? r : aslm_rootc_routine(id, kind, index, ppc);
}

void aslm_root_reset(void)
{
    memset(stubs68, 0, sizeof stubs68);
    memset(tv_ppc, 0, sizeof tv_ppc);
    pool_vt68 = pool_vt_ppc = 0;
    plnt_vt68 = plnt_vt_ppc = 0;
    current_client = 0;
}
