/*
 * The Shared Library Manager's root classes beside the pools and the
 * function set (aslm_root.c): TDynamic and its kin, the semaphore, the
 * match and hash objects, the collections and their iterators, the
 * operations, notifiers and schedulers, for 68k and PowerPC code.
 *
 * Worked out from Apple's 2.0 manager (its 68k root and its PowerPC
 * RootLibrary, whose classes give the manager the same vtables, export
 * tables, sizes and parents): a program or library that makes one, calls
 * it through its stubs or its vtable, or subclasses it (copying its
 * methods from the class's record) finds Apple's slots and Apple's
 * fields.  The fields are at the same offsets for both processors; a 68k
 * object ends on a word (TListIterator 26 bytes, 28 for PowerPC code;
 * THashList 46, 48).  A vtable's head (slot 0) is the class's record,
 * slot 1 the destructor (this, flags: bit 0 the object's room freed with
 * operator delete, the pool at -4 as the glue's), 2-8 TDynamic's: 2
 * IsValid (true), 3-5 0, 6 the object's address in hex into a buffer (the
 * buffer), 7 nothing, 8 true.  An export table: +0 the class's other
 * (non-virtual) methods, +4 the constructor NewObject runs, +8 the
 * destructor (not freeing), +12 on the other constructors, numbered from
 * #3 as the stubs number them.
 *
 *   TSemaphore "!$sema" (8): +4 the saved state, +6 the count (words).
 *       9 Grab, 10 Release, 11 TryGrab (true).  A recursive lock; with
 *       one task at a time it only counts.
 *   TMatchObject "!$mobj" (4): 9 Hash (0), 10 Compare(item) (0 if it is
 *       the object itself, else 1 or -1), 11 Match(item) (Compare == 0).
 *       TProcMatchObject "!$pmob" (20), #3 (key, hashProc, compareProc,
 *       matchProc): the procs take the key (and the item); without one
 *       the key itself is the hash, compared with the item.
 *   THashObject "!$hobj" (4): 9 Hash(item), pure.  TProcHashObject
 *       "!$phob" (8), #3 (proc): proc(item), else the item.
 *   TCollection "!$coll" (20): +4 a seed (changed with the contents),
 *       +8 the count, +$C a TSemaphore.  9 CreateIterator(pool), 10
 *       Add(item), 11 AddUnique(item, match), 12 AddUnique(item) (-3134 if
 *       there already), 13 RemoveAll, 14 DeleteAll(how: 0 operator delete,
 *       1 and 3 the item's virtual destructor), 15 Remove(match) -> item,
 *       16 Remove(item) -> found, 17 Member(match) -> item, 18
 *       Member(item) -> found, 19 At(index), 20 Add(item, seed) (-3135 if
 *       the seed is stale), 21 RemoveAll(delete, how).
 *   TIterator "!$iter" (8): +4 a match object the items must match.  9
 *       Reset, 10 Next -> item (0 at the end), 11 IterationComplete, 12
 *       RemoveCurrent, 13, all pure.
 *   TSimpleList "!$slst" (32): +$14 the first link, +$18 the last, +$1C
 *       the pool its links come from (0: links only, the items' own).
 *       A link: +0 the next, +4 the item.  #3 (pool), #4 (list: its
 *       links taken over).  22 FindLink(item), 23 FindLink(match), 24
 *       RemoveLink(item), 25 RemoveLink(match), 26 FirstLink, 27
 *       LastLink, 28 RemoveFirstLink, 29 RemoveLastLink, 30
 *       AddFirstLink(link), 31 AddLastLink(link), 32 First, 33 Last, 34
 *       RemoveFirst, 35 RemoveLast, 36 AddFirst(item), 37 AddLast(item),
 *       38 FindLink(item, match, &previous); without a pool the calls that
 *       need a link answer -3126.  TPriorityList "!$plst" (32): links of
 *       12 bytes, +8 the priority (lowest first, -1 the end); 39
 *       Add(item, priority), 40 AddLinkByPriority(link).
 *   TListIterator "!$litr" (26/28): +8 the list, +$C the previous link,
 *       +$10 the current, +$14 the list's seed, +$18 done (byte); 13
 *       CurrentLink, 14 NextLink.
 *   THashList "!$hsls" (46/48): +$14 its hash object (0: an item is its
 *       own hash), +$18 its pool, +$1C the buckets and +$20 how many, +$24
 *       and +$28 a second table (Apple's while it grows), +$2C a flag.  A
 *       bucket holds an item, or a chain of links (+0 next, +4 item) with
 *       bit 0 set.  #3 empty, #4 (hash object, size, pool); method #0
 *       Init(hash object, pool, size).  22 Grow(size) (OSErr), 23
 *       GetStatistics(record: empty buckets, single, chains, longest,
 *       average), 24 Find(item, match, &link) (the item; with &link it is
 *       taken out and its link given back), 25 IsPrime(n), 26
 *       NextPrime(n) (odd, at least 13).  A new list has 103 buckets.
 *   THashListIterator "!$hsit" (36): #3 (list, match); +8 the list,
 *       +$C the seed, +$10/$14 the table it walks, +$1C the bucket; 13
 *       SetNextTable(table).
 *   TOperation "!$oper" (28): +4 its proc (called with the operation),
 *       +8 its parameter, +$C a link (+$10 itself, +$14 its priority,
 *       $7FFFFFFF), +$18 its client.  #3 (parameter), #4 (parameter), #5
 *       (proc, parameter).  9 Cancel (the proc forgotten), 10 Process.
 *   TNotifier "!$noti" (8): +4 its client; 9 Notify(err, code, data),
 *       pure.  TProcNotifier "!$pnot" (16), #3 (proc, context: the
 *       notifier if 0): proc(context, err, code, data) as its client.
 *       TMethodNotifier "!$mnot" (20), #3 (object, method): +$E a vtable
 *       slot (-1: the method's address at +$10).
 *   TScheduler "!$sked" (8): 9 Cancel(operation) -> found, 10
 *       Cancel(match) -> operation, 11 the next operation (taken out), 12
 *       IsEmpty, 13 Schedule(operation), 14 Execute, 15
 *       SetImmediate(bool), pure.  TPriorityScheduler "!$prsk" (44): +8
 *       a TPriorityList of the operations' links, +$28 busy, +$2A flags
 *       (bit 0 immediate: an operation scheduled runs at once unless one
 *       is running; negative once destroyed); #3 (immediate).  Execute
 *       runs what is queued, each as its scheduler's client (else its
 *       own).  TSerialScheduler "!$srsk": first in, first out.
 *       TTaskScheduler "!$task" (80): +$2C its own operation (its
 *       priority set by 16 SetPriority); its operations run at task time
 *       (SystemTask, aslm_task_time); method #0 Init(priority), #3
 *       (priority, immediate).
 *
 * The others the root exported (TMemoryPool's kin and TGrowOperation,
 * TArbitrator, TToken and TRequestToken, and the manager's own: library
 * files, libraries, the class catalog) have vtables of Apple's length,
 * their parents' methods where those are ours and the rest logged.
 */
#include <stdio.h>
#include <string.h>

#include "aslm.h"
#include "ppc_bridge.h"
#include "tb_internal.h"

enum {
    ERR_DUPLICATE = -3134,
    ERR_SEED = -3135,
    MAX_ARGS = 8,
    MAX_TASKS = 32,
};

/* The classes. */
enum {
    C_DYNA, C_SDYN, C_SCDY, C_SEMA, C_MOBJ, C_PMOB, C_HOBJ, C_PHOB, C_COLL, C_ITER, C_SLST, C_LITR, C_PLST, C_HSLS,
    C_HSIT, C_OPER, C_NOTI, C_PNOT, C_MNOT, C_SKED, C_PRSK, C_SRSK, C_TASK,
    /* logged ones */
    C_POOL, C_CHKP, C_GWOP, C_ARBT, C_TOKN, C_RQTK, C_LMGR, C_LFMG, C_LFIL, C_FPRV, C_FILE, C_LIBR, C_CLSS, C_CCAT,
    C_MLFM,
    C_COUNT
};

typedef struct {
    const char *id, *parent, *name;
    int16_t size68, sizeppc; /* negative: NewObject may not make one */
    uint8_t slots;           /* vtable slots 1..slots */
    uint8_t ctors;           /* the constructors after #1 (#3 on) */
    uint8_t methods;         /* the non-virtual methods */
} rclass;

static const rclass classes[C_COUNT] = {
    [C_DYNA] = { "!$dyna", NULL, "TDynamic", -4, -4, 8, 0, 0 },
    [C_SDYN] = { "!$sdyn", NULL, "TSimpleDynamic", -4, -4, 8, 0, 1 },
    [C_SCDY] = { "!$scdy", NULL, "TStaticDynamic", -4, -4, 8, 0, 1 },
    [C_SEMA] = { "!$sema", "!$dyna", "TSemaphore", -8, -8, 11, 0, 0 },
    [C_MOBJ] = { "!$mobj", "!$dyna", "TMatchObject", -4, -4, 11, 0, 0 },
    [C_PMOB] = { "!$pmob", "!$mobj", "TProcMatchObject", -20, -20, 11, 1, 0 },
    [C_HOBJ] = { "!$hobj", "!$dyna", "THashObject", -4, -4, 9, 0, 0 },
    [C_PHOB] = { "!$phob", "!$hobj", "TProcHashObject", -8, -8, 9, 1, 0 },
    [C_COLL] = { "!$coll", "!$dyna", "TCollection", -20, -20, 21, 0, 0 },
    [C_ITER] = { "!$iter", "!$dyna", "TIterator", -8, -8, 13, 0, 0 },
    [C_SLST] = { "!$slst", "!$coll", "TSimpleList", 32, 32, 38, 2, 0 },
    [C_LITR] = { "!$litr", "!$iter", "TListIterator", -26, -28, 14, 1, 0 },
    [C_PLST] = { "!$plst", "!$slst", "TPriorityList", 32, 32, 40, 2, 0 },
    [C_HSLS] = { "!$hsls", "!$coll", "THashList", 46, 48, 26, 2, 1 },
    [C_HSIT] = { "!$hsit", "!$iter", "THashListIterator", -36, -36, 13, 1, 0 },
    [C_OPER] = { "!$oper", "!$dyna", "TOperation", -28, -28, 10, 3, 0 },
    [C_NOTI] = { "!$noti", "!$dyna", "TNotifier", -8, -8, 9, 0, 0 },
    [C_PNOT] = { "!$pnot", "!$noti", "TProcNotifier", -16, -16, 9, 1, 0 },
    [C_MNOT] = { "!$mnot", "!$noti", "TMethodNotifier", -20, -20, 9, 1, 0 },
    [C_SKED] = { "!$sked", "!$dyna", "TScheduler", -8, -8, 15, 0, 0 },
    [C_PRSK] = { "!$prsk", "!$sked", "TPriorityScheduler", 44, 44, 15, 1, 0 },
    [C_SRSK] = { "!$srsk", "!$prsk", "TSerialScheduler", 44, 44, 15, 1, 0 },
    [C_TASK] = { "!$task", "!$prsk", "TTaskScheduler", 80, 80, 16, 1, 1 },
    [C_POOL] = { "!$pool", "!$dyna", "TMemoryPool", -52, -52, 21, 0, 0 },
    [C_CHKP] = { "!$chkp", "!$pool", "TChunkyPool", -64, -64, 20, 1, 0 },
    [C_GWOP] = { "!$gwop", "!$oper", "TGrowOperation", -36, -36, 10, 0, 0 },
    [C_ARBT] = { "!$arbt", "!$hobj", "TArbitrator", -8, -8, 22, 1, 0 },
    [C_TOKN] = { "!$tokn", "!$mobj", "TToken", -32, -32, 18, 1, 0 },
    [C_RQTK] = { "!$rqtk", "!$tokn", "TRequestToken", -40, -40, 22, 0, 0 },
    [C_LMGR] = { "!$lmgr", "!$dyna", "TLibraryManager", -44, -40, 36, 1, 0 },
    [C_LFMG] = { "!$lfmg", "!$dyna", "TLibraryFileManager", -20, -20, 33, 1, 0 },
    [C_LFIL] = { "!$lfil", "!$dyna", "TLibraryFile", -4, -4, 21, 0, 0 },
    [C_FPRV] = { "!$fprv", "!$lfil", "TFileProvider", -36, -36, 26, 1, 0 },
    [C_FILE] = { "!$file", "!$fprv", "TFile", -44, -44, 26, 1, 0 },
    [C_LIBR] = { "!$libr", "!$dyna", "TLibrary", -56, -56, 21, 1, 0 },
    [C_CLSS] = { "!$clss", "!$dyna", "TClass", -36, -36, 18, 1, 0 },
    [C_CCAT] = { "!$ccat", "!$dyna", "TClassCatalog", -50, -50, 48, 0, 0 },
    [C_MLFM] = { "!$mlfm", "!$lfmg", "TMacLibraryFileManager", -28, -28, 32, 1, 0 },
};

/* Fields. */
enum {
    COLL_SEED = 0x04, COLL_COUNT = 0x08, COLL_SEM = 0x0C,
    SEM_SAVED = 0x04, SEM_COUNT = 0x06,
    LIST_FIRST = 0x14, LIST_LAST = 0x18, LIST_POOL = 0x1C,
    LINK_NEXT = 0, LINK_ITEM = 4, LINK_PRIORITY = 8,
    ITER_MATCH = 0x04,
    LI_LIST = 0x08, LI_PREV = 0x0C, LI_CUR = 0x10, LI_SEED = 0x14, LI_DONE = 0x18,
    HL_HASH = 0x14, HL_POOL = 0x18, HL_TABLE = 0x1C, HL_SIZE = 0x20, HL_TABLE2 = 0x24, HL_SIZE2 = 0x28, HL_FLAG = 0x2C,
    HI_LIST = 0x08, HI_SEED = 0x0C, HI_TABLE = 0x10, HI_TSIZE = 0x14, HI_TAKEN = 0x18, HI_BUCKET = 0x1C,
    HI_WHICH = 0x20, HI_FRESH = 0x22, HI_DONE = 0x23,
    PMOB_KEY = 0x04, PMOB_HASH = 0x08, PMOB_COMPARE = 0x0C, PMOB_MATCH = 0x10,
    PHOB_PROC = 0x04,
    OP_PROC = 0x04, OP_PARAM = 0x08, OP_LINK = 0x0C, OP_SELF = 0x10, OP_PRIORITY = 0x14, OP_CLIENT = 0x18,
    NOTI_CLIENT = 0x04, PNOT_PROC = 0x08, PNOT_CONTEXT = 0x0C,
    MNOT_OBJECT = 0x08, MNOT_SLOT = 0x0E, MNOT_METHOD = 0x10,
    SKED_CLIENT = 0x04, PS_LIST = 0x08, PS_BUSY = 0x28, PS_FLAGS = 0x2A,
    TS_OP = 0x2C, TS_PRIORITY = 0x40,
};
#define HL_BUCKETS 103

/* ---- The natives: one 68k one and one PowerPC one for all ---- */

/* A routine's code (15 bits): class, kind (ASLM_K_*), index. */
#define CODE(c, k, i) ((uint32_t)(c) << 9 | (uint32_t)(k) << 6 | (uint32_t)(i))
#define CODE_CLASS(x) ((int)((x) >> 9 & 0x3F))
#define CODE_KIND(x) ((int)((x) >> 6 & 7))
#define CODE_INDEX(x) ((int)((x) & 0x3F))
/* The 68k native's trap word holds the code; bit 11 set so the trap
 * dispatcher passes it as it is. */
static uint16_t tw_of(uint32_t code) { return (uint16_t)(0x0800 | (code & 0x7FF) | (code & 0x7800) << 1); }
static uint32_t code_of_tw(uint16_t tw) { return (uint32_t)(tw & 0x7FF) | (uint32_t)(tw >> 1 & 0x7800); }

static gaddr vt68[C_COUNT], vtppc[C_COUNT], rec68[C_COUNT], recppc[C_COUNT];
static gaddr tv_code; /* the one PowerPC native's code word */
static int depth;     /* calls of ours under way (operations run inside) */

/* Operations' task schedulers waiting for task time. */
static gaddr tasks[MAX_TASKS];
static bool task_ppc[MAX_TASKS];
static int ntasks;

static uint32_t invoke(int c, int kind, int index, uint32_t *a, bool ppc);
static void native68(cpu68k *c, uint16_t tw);
static void native_ppc(ppc_cpu *c);

static gaddr routine68(uint32_t code) { return native_stub_for(native68, "ASLM root class", tw_of(code)); }

static gaddr routine_ppc(uint32_t code)
{
    if (!tv_code) {
        gaddr one = cfm_native_tvector(native_ppc, "ASLM root class");
        if (!one)
            return 0;
        tv_code = rd32(one);
    }
    gaddr tv = tb_NewPtr(8, true, true);
    if (tv) {
        wr32(tv, tv_code);
        wr32(tv + 4, code);
    }
    return tv;
}

/* The routines handed out for PowerPC code, kept so each is made once. */
enum { MAX_TVS = 1024 };
static struct {
    uint32_t code;
    gaddr tv;
} tvs[MAX_TVS];
static int ntvs;

static gaddr routine(uint32_t code, bool ppc)
{
    if (!ppc)
        return routine68(code);
    for (int i = 0; i < ntvs; i++)
        if (tvs[i].code == code)
            return tvs[i].tv;
    gaddr tv = routine_ppc(code);
    if (tv && ntvs < MAX_TVS) {
        tvs[ntvs].code = code;
        tvs[ntvs].tv = tv;
        ntvs++;
    }
    return tv;
}

/* Whether a routine is one of ours, and its code. */
static bool ours(gaddr fn, bool ppc, uint32_t *code)
{
    if (!fn)
        return false;
    if (ppc) {
        if (!tv_code || rd32(fn) != tv_code)
            return false;
        *code = rd32(fn + 4);
        return true;
    }
    native_fn f;
    const char *name;
    uint16_t tw;
    if (!native_stub_info(fn, &f, &name, &tw) || f != native68)
        return false;
    *code = code_of_tw(tw);
    return true;
}

static void native68(cpu68k *c, uint16_t tw)
{
    uint32_t code = code_of_tw(tw), sp = c->a[7];
    uint32_t a[MAX_ARGS];
    for (int i = 0; i < MAX_ARGS; i++)
        a[i] = rd32(sp + 4 + 4 * (uint32_t)i);
    uint32_t r = invoke(CODE_CLASS(code), CODE_KIND(code), CODE_INDEX(code), a, false);
    c->d[0] = r;
    c->pc = rd32(sp);
    c->a[7] = sp + 4;
}

static void native_ppc(ppc_cpu *c)
{
    uint32_t code = c->gpr[2];
    uint32_t a[MAX_ARGS];
    for (int i = 0; i < MAX_ARGS; i++)
        a[i] = c->gpr[3 + i];
    uint32_t r = invoke(CODE_CLASS(code), CODE_KIND(code), CODE_INDEX(code), a, true);
    c->gpr[3] = r;
    c->pc = c->lr;
}

/* ---- Calls out: a routine of ours natively, else the guest's ---- */

static uint32_t call(gaddr fn, uint32_t *a, int n, bool ppc)
{
    uint32_t code;
    if (!fn)
        return 0;
    if (ours(fn, ppc, &code)) {
        uint32_t b[MAX_ARGS] = { 0 };
        for (int i = 0; i < n && i < MAX_ARGS; i++)
            b[i] = a[i];
        return invoke(CODE_CLASS(code), CODE_KIND(code), CODE_INDEX(code), b, ppc);
    }
    return ppc ? ppc_call(fn, a, n) : aslm_call68(fn, n, a);
}

/* A virtual method of an object, through its own vtable. */
static uint32_t vcall(gaddr obj, int slot, bool ppc, int n, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t a4)
{
    if (!obj || !rd32(obj))
        return 0;
    uint32_t a[5] = { obj, a1, a2, a3, a4 };
    return call(rd32(rd32(obj) + 4 * (uint32_t)slot), a, n + 1, ppc);
}
#define V0(o, s) vcall(o, s, ppc, 0, 0, 0, 0, 0)
#define V1(o, s, x) vcall(o, s, ppc, 1, x, 0, 0, 0)
#define V2(o, s, x, y) vcall(o, s, ppc, 2, x, y, 0, 0)
#define V3(o, s, x, y, z) vcall(o, s, ppc, 3, x, y, z, 0)
#define V4(o, s, x, y, z, w) vcall(o, s, ppc, 4, x, y, z, w)

/* A program's proc (a 68k routine or a transition vector). */
static uint32_t pcall(gaddr proc, bool ppc, int n, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t a4)
{
    uint32_t a[4] = { a1, a2, a3, a4 };
    return call(proc, a, n, ppc);
}

/* ---- Memory: operator new and delete as the glue's ---- */

static gaddr new_room(uint32_t size, gaddr pool, bool ppc)
{
    if (!pool)
        pool = aslm_client_pool(0, ppc);
    return pool ? aslm_pool_allocate(pool, size, ppc) : 0;
}

static void delete_room(gaddr p, bool ppc)
{
    if (!p)
        return;
    gaddr pool = rd32(p - 4) & ~0xFu;
    if (pool && rd32(pool))
        V1(pool, 11, p); /* its Free */
}

/* ---- Vtables and records ---- */

static int class_index(const char *id)
{
    for (int i = 0; i < C_COUNT; i++)
        if (!strcmp(classes[i].id, id))
            return i;
    return -1;
}

static int parent_of(int c)
{
    const char *p = classes[c].parent;
    return p ? class_index(p) : -1;
}

static gaddr vtable_of(int c, bool ppc);

/* The record of a class (aslm_class.c's layout: +0 its vtable, +4 its
 * export table, +$14 its size, +$17 its flags), in its vtable's head. */
static gaddr record_of(int c, bool ppc)
{
    gaddr *r = ppc ? &recppc[c] : &rec68[c];
    if (!*r) {
        *r = tb_NewPtr(0x40, true, true);
        if (!*r)
            return 0;
        int16_t size = ppc ? classes[c].sizeppc : classes[c].size68;
        wr16(*r + 0x14, (uint16_t)(size < 0 ? -size : size));
        wr8(*r + 0x16, size > 0 ? 0x20 : 0);
        wr8(*r + 0x17, 2);
        wr32(*r, vtable_of(c, ppc));
    }
    return *r;
}

static gaddr vtable_of(int c, bool ppc)
{
    gaddr *vt = ppc ? &vtppc[c] : &vt68[c];
    if (*vt)
        return *vt;
    *vt = tb_NewPtr(4 * ((uint32_t)classes[c].slots + 2), true, true);
    if (!*vt)
        return 0;
    for (int s = 1; s <= classes[c].slots; s++)
        wr32(*vt + 4 * (uint32_t)s, routine(CODE(c, ASLM_K_VIRTUAL, s), ppc));
    wr32(*vt, record_of(c, ppc));
    return *vt;
}

static bool is_a(int c, int base)
{
    for (int k = c; k >= 0; k = parent_of(k))
        if (k == base)
            return true;
    return false;
}

/* ---- TDynamic ---- */

/* TDynamic's virtual methods 2-8 (aslm_root.c's pools take them too). */
uint32_t aslm_dynamic_method(int slot, const uint32_t *a, bool ppc)
{
    (void)ppc;
    switch (slot) {
    case 2: /* IsValid */
    case 8:
        return 1;
    case 6: { /* the object's address in hex, in the buffer */
        char s[12];
        snprintf(s, sizeof s, "%X", a[0]);
        if (a[1])
            gput(a[1], s, (uint32_t)strlen(s) + 1);
        return a[1];
    }
    default:
        return 0;
    }
}

/* ---- TSemaphore ---- */

static void grab(gaddr s)
{
    uint16_t n = rd16(s + SEM_COUNT);
    if (!n)
        wr16(s + SEM_SAVED, 0);
    wr16(s + SEM_COUNT, (uint16_t)(n + 1));
}

static void release(gaddr s)
{
    uint16_t n = rd16(s + SEM_COUNT);
    if (n)
        wr16(s + SEM_COUNT, (uint16_t)(n - 1));
}

static void sema_init(gaddr s, bool ppc)
{
    wr32(s, vtable_of(C_SEMA, ppc));
    wr16(s + SEM_SAVED, 0);
    wr16(s + SEM_COUNT, 0);
}

/* ---- Collections ---- */

static void changed(gaddr coll, int dcount)
{
    wr32(coll + COLL_SEED, rd32(coll + COLL_SEED) + 1);
    wr32(coll + COLL_COUNT, rd32(coll + COLL_COUNT) + (uint32_t)dcount);
}

static void coll_init(gaddr coll, bool ppc)
{
    wr32(coll + COLL_SEED, 0);
    wr32(coll + COLL_COUNT, 0);
    sema_init(coll + COLL_SEM, ppc);
}

/* An item deleted as DeleteAll's how says. */
static void delete_item(gaddr item, uint32_t how, bool ppc)
{
    if (!item)
        return;
    if (how == 0)
        delete_room(item, ppc);
    else if (how == 1 || how == 3)
        V1(item, 1, 1);
}

static bool matches(gaddr match, gaddr item, bool ppc) { return match && (V1(match, 11, item) & 0xFF) != 0; }

/* TSimpleList's links. */
static void free_link(gaddr list, gaddr link, bool ppc)
{
    if (link && rd32(list + LIST_POOL)) {
        wr32(link + LINK_NEXT, 0);
        wr32(link + LINK_ITEM, 0);
        delete_room(link, ppc);
    }
}

static void add_first_link(gaddr list, gaddr link)
{
    gaddr first = rd32(list + LIST_FIRST);
    wr32(link + LINK_NEXT, first);
    if (!first)
        wr32(list + LIST_LAST, link);
    wr32(list + LIST_FIRST, link);
    changed(list, 1);
}

static void add_last_link(gaddr list, gaddr link)
{
    wr32(link + LINK_NEXT, 0);
    gaddr last = rd32(list + LIST_LAST);
    if (last)
        wr32(last + LINK_NEXT, link);
    else
        wr32(list + LIST_FIRST, link);
    wr32(list + LIST_LAST, link);
    changed(list, 1);
}

static void unlink(gaddr list, gaddr link, gaddr prev)
{
    gaddr next = rd32(link + LINK_NEXT);
    if (prev)
        wr32(prev + LINK_NEXT, next);
    else
        wr32(list + LIST_FIRST, next);
    if (!next)
        wr32(list + LIST_LAST, prev);
    wr32(link + LINK_NEXT, 0);
    changed(list, -1);
}

/* FindLink(item, match, &previous): the link of the item, or of the
 * first the match matches. */
static gaddr find_link(gaddr list, gaddr item, gaddr match, gaddr prev_out, bool ppc)
{
    for (int tries = 0; tries < 4; tries++) {
        uint32_t seed = rd32(list + COLL_SEED);
        gaddr prev = 0;
        bool stale = false;
        for (gaddr l = rd32(list + LIST_FIRST); l; prev = l, l = rd32(l + LINK_NEXT)) {
            gaddr it = rd32(l + LINK_ITEM);
            bool found = it == item && (item || !match);
            if (!found && match)
                found = matches(match, it, ppc);
            if (rd32(list + COLL_SEED) != seed) { /* the match changed the list */
                stale = true;
                break;
            }
            if (found) {
                if (prev_out)
                    wr32(prev_out, prev);
                return l;
            }
        }
        if (!stale)
            break;
    }
    return 0;
}

static gaddr remove_link_of(gaddr list, gaddr item, gaddr match, bool ppc)
{
    gaddr prevbox = tb_NewPtr(4, false, true);
    if (!prevbox)
        return 0;
    gaddr link = V3(list, 38, item, match, prevbox);
    if (link)
        unlink(list, link, rd32(prevbox));
    tb_DisposePtr(prevbox);
    return link;
}

static uint32_t new_link(gaddr list, gaddr item, uint32_t size, uint32_t priority, gaddr *out, bool ppc)
{
    gaddr pool = rd32(list + LIST_POOL);
    if (!pool)
        return (uint32_t)(int32_t)ASLM_ERR_NO_MEMORY;
    gaddr l = new_room(size, pool, ppc);
    if (!l)
        return (uint32_t)(int32_t)ASLM_ERR_NO_MEMORY;
    wr32(l + LINK_NEXT, 0);
    wr32(l + LINK_ITEM, item);
    if (size > 8)
        wr32(l + LINK_PRIORITY, priority);
    *out = l;
    return 0;
}

static void list_init(gaddr list, int c, gaddr pool, bool ppc)
{
    wr32(list, vtable_of(c, ppc));
    coll_init(list, ppc);
    wr32(list + LIST_FIRST, 0);
    wr32(list + LIST_LAST, 0);
    wr32(list + LIST_POOL, pool);
}

/* The list's links taken over from another (its copy constructor). */
static void list_take(gaddr list, gaddr from)
{
    wr32(list + LIST_FIRST, rd32(from + LIST_FIRST));
    wr32(list + LIST_LAST, rd32(from + LIST_LAST));
    wr32(list + LIST_POOL, rd32(from + LIST_POOL));
    wr32(list + COLL_COUNT, rd32(from + COLL_COUNT));
    wr32(from + LIST_FIRST, 0);
    wr32(from + LIST_LAST, 0);
    wr32(from + COLL_COUNT, 0);
    wr32(from + COLL_SEED, rd32(from + COLL_SEED) + 1);
}

static void add_by_priority(gaddr list, gaddr link)
{
    uint32_t p = rd32(link + LINK_PRIORITY);
    gaddr first = rd32(list + LIST_FIRST), last = rd32(list + LIST_LAST);
    if (!first || p < rd32(first + LINK_PRIORITY)) {
        add_first_link(list, link);
        return;
    }
    if (p >= rd32(last + LINK_PRIORITY)) {
        add_last_link(list, link);
        return;
    }
    gaddr prev = first, l = rd32(first + LINK_NEXT);
    while (l && p >= rd32(l + LINK_PRIORITY)) {
        prev = l;
        l = rd32(l + LINK_NEXT);
    }
    wr32(link + LINK_NEXT, l);
    wr32(prev + LINK_NEXT, link);
    changed(list, 1);
}

/* TCollection's methods on the others (its own ones). */
static uint32_t coll_method(gaddr self, int slot, const uint32_t *a, bool ppc, bool *done)
{
    *done = true;
    switch (slot) {
    case 10:
    case 11:
    case 12: { /* Add(item), AddUnique(item, match), AddUnique(item) */
        if (slot == 11 && V1(self, 17, a[2]))
            return (uint32_t)(int32_t)ERR_DUPLICATE;
        if (slot == 12 && (V1(self, 18, a[1]) & 0xFF))
            return (uint32_t)(int32_t)ERR_DUPLICATE;
        uint32_t r;
        int tries = 0;
        do
            r = V2(self, 20, a[1], rd32(self + COLL_SEED));
        while ((int16_t)r == ERR_SEED && ++tries < 8);
        return r;
    }
    case 13: /* RemoveAll */
        return V2(self, 21, 0, 1);
    case 14: /* DeleteAll(how) */
        return V2(self, 21, 1, a[1]);
    case 19: { /* At(index): through an iterator */
        gaddr it = V1(self, 9, 0);
        if (!it)
            return 0;
        gaddr item = V0(it, 10);
        for (uint32_t n = a[1]; item && n > 0; n--)
            item = V0(it, 10);
        V1(it, 1, 1);
        return item;
    }
    default:
        *done = false;
        return 0;
    }
}

/* ---- THashList ---- */

static uint32_t hash_of(gaddr hl, gaddr item, gaddr match, bool ppc)
{
    if (match)
        return V0(match, 9);
    gaddr h = rd32(hl + HL_HASH);
    return h ? V1(h, 9, item) : item;
}

/* A bucket's entries: n of them, the i-th. */
static uint32_t bucket_len(gaddr b)
{
    if (!b)
        return 0;
    if (!(b & 1))
        return 1;
    uint32_t n = 0;
    for (gaddr l = b - 1; l && n < 0x100000; l = rd32(l + LINK_NEXT))
        n++;
    return n;
}

static gaddr bucket_at(gaddr b, uint32_t i)
{
    if (!(b & 1))
        return i == 0 ? b : 0;
    gaddr l = b - 1;
    while (l && i--)
        l = rd32(l + LINK_NEXT);
    return l ? rd32(l + LINK_ITEM) : 0;
}

static bool hl_init(gaddr hl, gaddr hash, gaddr pool, uint32_t size, bool ppc)
{
    wr32(hl + HL_SIZE, 0);
    wr32(hl + HL_TABLE, 0);
    wr32(hl + HL_TABLE2, 0);
    wr32(hl + HL_SIZE2, 0);
    wr8(hl + HL_FLAG, 0);
    wr32(hl + HL_HASH, hash);
    if (!pool)
        pool = aslm_client_pool(0, ppc);
    wr32(hl + HL_POOL, pool);
    uint32_t n = V1(hl, 26, size);
    if (n < size)
        return false;
    gaddr t = new_room(4 * n, pool, ppc);
    if (!t)
        return false;
    gmemset(t, 0, 4 * n);
    wr32(hl + HL_TABLE, t);
    wr32(hl + HL_SIZE, n);
    return true;
}

/* An entry put in a table (the item's link from the pool if the bucket
 * isn't empty). */
static uint32_t hl_put(gaddr hl, gaddr table, uint32_t size, gaddr item, bool ppc)
{
    uint32_t i = hash_of(hl, item, 0, ppc) % size;
    gaddr b = rd32(table + 4 * i), pool = rd32(hl + HL_POOL);
    if (!b) {
        wr32(table + 4 * i, item);
        return 0;
    }
    gaddr l = new_room(8, pool, ppc);
    if (!l)
        return (uint32_t)(int32_t)ASLM_ERR_NO_MEMORY;
    if (!(b & 1)) { /* a single item becomes a chain */
        gaddr l2 = new_room(8, pool, ppc);
        if (!l2) {
            delete_room(l, ppc);
            return (uint32_t)(int32_t)ASLM_ERR_NO_MEMORY;
        }
        wr32(l2 + LINK_NEXT, 0);
        wr32(l2 + LINK_ITEM, b);
        wr32(l + LINK_NEXT, l2);
    } else {
        wr32(l + LINK_NEXT, b - 1);
    }
    wr32(l + LINK_ITEM, item);
    wr32(table + 4 * i, l + 1);
    return 0;
}

/* Find(item, match, &link): the item (with &link taken out, its link
 * given back for the caller to free, or 0). */
static gaddr hl_find(gaddr hl, gaddr item, gaddr match, gaddr link_out, bool ppc)
{
    uint32_t h = hash_of(hl, item, match, ppc);
    for (int t = 0; t < 2; t++) {
        gaddr table = rd32(hl + (t ? HL_TABLE2 : HL_TABLE));
        uint32_t size = rd32(hl + (t ? HL_SIZE2 : HL_SIZE));
        if (!table || !size)
            continue;
        gaddr slot = table + 4 * (h % size), b = rd32(slot);
        if (!b)
            continue;
        if (!(b & 1)) {
            if (b == item || (match && matches(match, b, ppc))) {
                if (link_out) {
                    wr32(slot, 0);
                    wr32(link_out, 0);
                    changed(hl, -1);
                }
                return b;
            }
            continue;
        }
        gaddr prev = 0;
        for (gaddr l = b - 1; l; prev = l, l = rd32(l + LINK_NEXT)) {
            gaddr it = rd32(l + LINK_ITEM);
            if (it != item && !(match && matches(match, it, ppc)))
                continue;
            if (link_out) {
                gaddr next = rd32(l + LINK_NEXT);
                if (prev)
                    wr32(prev + LINK_NEXT, next);
                else
                    wr32(slot, next ? next + 1 : 0);
                /* a chain of one is a single item again */
                gaddr nb = rd32(slot);
                if ((nb & 1) && !rd32(nb - 1 + LINK_NEXT)) {
                    gaddr only = nb - 1;
                    wr32(slot, rd32(only + LINK_ITEM));
                    wr32(only + LINK_NEXT, 0);
                    wr32(only + LINK_ITEM, 0);
                    delete_room(only, ppc);
                }
                wr32(l + LINK_NEXT, 0);
                wr32(link_out, l);
                changed(hl, -1);
            }
            return it;
        }
    }
    return 0;
}

/* RemoveAll(delete, how). */
static void hl_remove_all(gaddr hl, bool del, uint32_t how, bool ppc)
{
    for (int t = 0; t < 2; t++) {
        gaddr table = rd32(hl + (t ? HL_TABLE2 : HL_TABLE));
        uint32_t size = rd32(hl + (t ? HL_SIZE2 : HL_SIZE));
        for (uint32_t i = 0; table && i < size; i++) {
            gaddr b = rd32(table + 4 * i);
            wr32(table + 4 * i, 0);
            if (!b)
                continue;
            if (!(b & 1)) {
                if (del)
                    delete_item(b, how, ppc);
                continue;
            }
            for (gaddr l = b - 1; l;) {
                gaddr next = rd32(l + LINK_NEXT), it = rd32(l + LINK_ITEM);
                wr32(l + LINK_NEXT, 0);
                wr32(l + LINK_ITEM, 0);
                delete_room(l, ppc);
                if (del)
                    delete_item(it, how, ppc);
                l = next;
            }
        }
    }
    if (rd32(hl + HL_TABLE2))
        delete_room(rd32(hl + HL_TABLE2), ppc);
    wr32(hl + HL_TABLE2, 0);
    wr32(hl + HL_SIZE2, 0);
    wr32(hl + COLL_COUNT, 0);
    wr32(hl + COLL_SEED, rd32(hl + COLL_SEED) + 1);
}

static bool is_prime(uint32_t n)
{
    if (n < 2)
        return false;
    if (n < 4)
        return true;
    if (!(n & 1))
        return false;
    for (uint32_t d = 3; d <= n / d; d += 2)
        if (n % d == 0)
            return false;
    return true;
}

/* Grow(size): every entry in a table of the next prime size. */
static uint32_t hl_grow(gaddr hl, uint32_t size, bool ppc)
{
    uint32_t n = V1(hl, 26, size);
    gaddr pool = rd32(hl + HL_POOL), t = new_room(4 * n, pool, ppc);
    if (!t)
        return (uint32_t)(int32_t)ASLM_ERR_NO_MEMORY;
    gmemset(t, 0, 4 * n);
    for (int k = 0; k < 2; k++) {
        gaddr table = rd32(hl + (k ? HL_TABLE2 : HL_TABLE));
        uint32_t tsize = rd32(hl + (k ? HL_SIZE2 : HL_SIZE));
        for (uint32_t i = 0; table && i < tsize; i++) {
            gaddr b = rd32(table + 4 * i);
            if (!b)
                continue;
            if (!(b & 1)) {
                hl_put(hl, t, n, b, ppc);
                continue;
            }
            for (gaddr l = b - 1; l;) {
                gaddr next = rd32(l + LINK_NEXT);
                hl_put(hl, t, n, rd32(l + LINK_ITEM), ppc);
                delete_room(l, ppc);
                l = next;
            }
        }
        if (table)
            delete_room(table, ppc);
    }
    wr32(hl + HL_TABLE, t);
    wr32(hl + HL_SIZE, n);
    wr32(hl + HL_TABLE2, 0);
    wr32(hl + HL_SIZE2, 0);
    wr32(hl + COLL_SEED, rd32(hl + COLL_SEED) + 1);
    return 0;
}

/* GetStatistics: empty buckets, those of one item, chains, the longest,
 * the average chain. */
static void hl_statistics(gaddr hl, gaddr st)
{
    if (!st)
        return;
    uint32_t empty = 0, single = 0, chains = 0, longest = 0, total = 0;
    gaddr table = rd32(hl + HL_TABLE);
    for (uint32_t i = 0; table && i < rd32(hl + HL_SIZE); i++) {
        gaddr b = rd32(table + 4 * i);
        uint32_t n = bucket_len(b);
        if (!n)
            empty++;
        else if (!(b & 1))
            single++;
        else {
            chains++;
            total += n;
            if (n > longest)
                longest = n;
        }
    }
    wr32(st, empty);
    wr32(st + 4, single);
    wr32(st + 8, chains);
    wr32(st + 12, longest);
    wr32(st + 16, chains ? total / chains : 0);
}

/* THashListIterator: SetNextTable(which), false past the last. */
static bool hi_set_table(gaddr it, int which, bool ppc)
{
    gaddr hl = rd32(it + HI_LIST);
    wr16(it + HI_WHICH, (uint16_t)which);
    if (which > 1) {
        wr32(it + HI_TABLE, 0);
        return false;
    }
    wr32(it + HI_TABLE, rd32(hl + (which ? HL_TABLE2 : HL_TABLE)));
    wr32(it + HI_TSIZE, rd32(hl + (which ? HL_SIZE2 : HL_SIZE)));
    gaddr match = rd32(it + ITER_MATCH);
    uint32_t size = rd32(it + HI_TSIZE);
    wr32(it + HI_BUCKET, match && size ? V0(match, 9) % size : 0);
    wr32(it + HI_TAKEN, 0);
    wr8(it + HI_FRESH, 1);
    return true;
}

static void hi_reset(gaddr it, bool ppc)
{
    wr32(it + HI_SEED, rd32(rd32(it + HI_LIST) + COLL_SEED));
    wr32(it + HI_TABLE, 0);
    hi_set_table(it, 0, ppc);
    wr8(it + HI_DONE, 0);
}

static gaddr hi_next(gaddr it, bool ppc)
{
    gaddr hl = rd32(it + HI_LIST), match = rd32(it + ITER_MATCH);
    if (rd8(it + HI_DONE) || rd32(hl + COLL_SEED) != rd32(it + HI_SEED))
        return 0;
    for (;;) {
        gaddr table = rd32(it + HI_TABLE);
        uint32_t size = rd32(it + HI_TSIZE), bi = rd32(it + HI_BUCKET);
        if (!table || bi >= size) {
            if (!hi_set_table(it, (int16_t)rd16(it + HI_WHICH) + 1, ppc)) {
                wr8(it + HI_DONE, 1);
                return 0;
            }
            continue;
        }
        gaddr b = rd32(table + 4 * bi);
        uint32_t k = rd32(it + HI_TAKEN);
        wr8(it + HI_FRESH, 0);
        if (k >= bucket_len(b)) {
            /* a match object's items are in its bucket alone */
            wr32(it + HI_BUCKET, match ? size : bi + 1);
            wr32(it + HI_TAKEN, 0);
            continue;
        }
        gaddr item = bucket_at(b, k);
        wr32(it + HI_TAKEN, k + 1);
        if (!match)
            return item;
        uint32_t seed = rd32(hl + COLL_SEED);
        bool ok = matches(match, item, ppc);
        if (rd32(hl + COLL_SEED) != seed)
            return 0;
        if (ok)
            return item;
    }
}

static uint32_t hi_remove_current(gaddr it, bool ppc)
{
    gaddr hl = rd32(it + HI_LIST), table = rd32(it + HI_TABLE);
    uint32_t k = rd32(it + HI_TAKEN), bi = rd32(it + HI_BUCKET);
    if (rd32(hl + COLL_SEED) != rd32(it + HI_SEED) || !table || !k || bi >= rd32(it + HI_TSIZE))
        return 0;
    gaddr item = bucket_at(rd32(table + 4 * bi), k - 1);
    if (!item)
        return 0;
    gaddr box = tb_NewPtr(4, false, true);
    if (!box)
        return 0;
    gaddr got = hl_find(hl, item, 0, box, ppc);
    gaddr link = rd32(box);
    tb_DisposePtr(box);
    if (!got)
        return 0;
    if (link)
        delete_room(link, ppc);
    wr32(it + HI_TAKEN, k - 1);
    wr32(it + HI_SEED, rd32(hl + COLL_SEED));
    return 1;
}

/* ---- TListIterator ---- */

static gaddr li_next_link(gaddr it)
{
    gaddr list = rd32(it + LI_LIST), prev = rd32(it + LI_PREV), cur = rd32(it + LI_CUR);
    if (!prev && !cur) {
        wr32(it + LI_SEED, rd32(list + COLL_SEED));
        wr8(it + LI_DONE, 0);
        cur = rd32(list + LIST_FIRST);
        wr32(it + LI_CUR, cur);
        if (!cur)
            wr8(it + LI_DONE, 1);
        return cur;
    }
    if (!cur)
        return 0;
    if (rd32(list + COLL_SEED) != rd32(it + LI_SEED)) {
        wr32(it + LI_PREV, 0);
        wr32(it + LI_CUR, 0);
        return 0;
    }
    wr32(it + LI_PREV, cur);
    cur = rd32(cur + LINK_NEXT);
    wr32(it + LI_CUR, cur);
    if (!cur)
        wr8(it + LI_DONE, 1);
    return cur;
}

static gaddr li_next(gaddr it, bool ppc)
{
    for (int guard = 0; guard < 0x100000; guard++) {
        gaddr link = V0(it, 14);
        if (!link)
            return 0;
        gaddr item = rd32(link + LINK_ITEM), match = rd32(it + ITER_MATCH);
        if (!match)
            return item;
        gaddr list = rd32(it + LI_LIST);
        bool ok = matches(match, item, ppc);
        if (rd32(list + COLL_SEED) != rd32(it + LI_SEED))
            return 0;
        if (ok)
            return item;
    }
    return 0;
}

static uint32_t li_remove_current(gaddr it, bool ppc)
{
    gaddr list = rd32(it + LI_LIST), prev = rd32(it + LI_PREV), cur = rd32(it + LI_CUR);
    if (rd32(list + COLL_SEED) != rd32(it + LI_SEED) || !cur)
        return 0;
    unlink(list, cur, prev);
    wr32(it + LI_CUR, prev);
    if (!prev) /* the first: the next NextLink starts again */
        wr32(it + LI_CUR, 0);
    wr32(it + LI_SEED, rd32(list + COLL_SEED));
    free_link(list, cur, ppc);
    return 1;
}

/* ---- Operations and schedulers ---- */

static void op_init(gaddr op, gaddr proc, gaddr param, bool ppc)
{
    wr32(op, vtable_of(C_OPER, ppc));
    wr32(op + OP_PROC, proc);
    wr32(op + OP_PARAM, param);
    wr32(op + OP_LINK, 0);
    wr32(op + OP_SELF, op);
    wr32(op + OP_PRIORITY, 0x7FFFFFFF);
    wr32(op + OP_CLIENT, aslm_current_client());
}

/* An operation run as the scheduler's client, else its own. */
static void run_op(gaddr sched, gaddr op, bool ppc)
{
    gaddr was = aslm_current_client();
    gaddr client = rd32(sched + SKED_CLIENT);
    if (!client)
        client = rd32(op + OP_CLIENT);
    if (client)
        aslm_set_current_client(client);
    V0(op, 10);
    aslm_set_current_client(was);
}

static bool destroyed(gaddr s) { return (int16_t)rd16(s + PS_FLAGS) < 0; }

static gaddr ps_take_first(gaddr s)
{
    gaddr list = s + PS_LIST, link = rd32(list + LIST_FIRST);
    if (!link)
        return 0;
    unlink(list, link, 0);
    return rd32(link + LINK_ITEM);
}

static void ps_execute(gaddr s, bool ppc)
{
    if (destroyed(s) || rd16(s + PS_BUSY))
        return;
    wr16(s + PS_BUSY, 1);
    for (int guard = 0; guard < 0x10000; guard++) {
        gaddr op = (rd16(s + PS_FLAGS) & 1) ? V0(s, 11) : ps_take_first(s);
        if (!op)
            break;
        run_op(s, op, ppc);
        if (destroyed(s))
            return;
    }
    wr16(s + PS_BUSY, 0);
}

static void task_wanted(gaddr s, bool ppc)
{
    for (int i = 0; i < ntasks; i++)
        if (tasks[i] == s)
            return;
    if (ntasks < MAX_TASKS) {
        tasks[ntasks] = s;
        task_ppc[ntasks] = ppc;
        ntasks++;
    }
}

static void task_gone(gaddr s)
{
    for (int i = 0; i < ntasks; i++)
        if (tasks[i] == s) {
            tasks[i] = tasks[--ntasks];
            return;
        }
}

static void ps_schedule(gaddr s, gaddr op, bool ppc, bool task)
{
    if (destroyed(s) || !op)
        return;
    wr32(op + OP_SELF, op);
    if (!task && (rd16(s + PS_FLAGS) & 1) && !rd16(s + PS_BUSY)) {
        wr16(s + PS_BUSY, 1);
        run_op(s, op, ppc);
        if (destroyed(s))
            return;
        wr16(s + PS_BUSY, 0);
        if (rd32(s + PS_LIST + COLL_COUNT))
            V0(s, 14);
        return;
    }
    V1(s + PS_LIST, 40, op + OP_LINK);
    if (task)
        task_wanted(s, ppc);
    else if ((rd16(s + PS_FLAGS) & 1) && !rd16(s + PS_BUSY))
        V0(s, 14);
}

static void ps_init(gaddr s, int c, bool immediate, bool ppc)
{
    wr32(s + SKED_CLIENT, 0);
    list_init(s + PS_LIST, C_PLST, 0, ppc);
    wr32(s, vtable_of(c, ppc));
    wr16(s + PS_BUSY, 0);
    wr16(s + PS_FLAGS, immediate ? 1 : 0);
}

/* What SystemTask runs: the task schedulers' operations. */
void aslm_task_time(void)
{
    if (!ntasks || depth)
        return;
    gaddr s = tasks[0];
    bool ppc = task_ppc[0];
    task_gone(s);
    if (ppc && !cfm_ppc_cpu())
        return;
    depth++;
    V0(s, 14);
    depth--;
}

/* ---- The classes' own methods ---- */

/* A class's routine (kind, index) run; false if it has none (the parent's
 * then, for a virtual method). */
static bool own(int c, int kind, int idx, uint32_t *a, bool ppc, uint32_t *r)
{
    gaddr self = a[0];
    bool done = true;
    *r = 0;
    if (kind == ASLM_K_DTOR) {
        switch (c) {
        case C_PRSK:
        case C_SRSK:
        case C_TASK:
            wr16(self + PS_FLAGS, 0xFFFF);
            task_gone(self);
            break;
        case C_OPER:
            wr32(self + OP_LINK, 0);
            wr32(self + OP_SELF, 0);
            break;
        case C_HSLS:
            if (rd32(self + HL_TABLE))
                delete_room(rd32(self + HL_TABLE), ppc);
            if (rd32(self + HL_TABLE2))
                delete_room(rd32(self + HL_TABLE2), ppc);
            wr32(self + HL_TABLE, 0);
            wr32(self + HL_TABLE2, 0);
            break;
        default:
            break;
        }
        return true;
    }
    if (kind == ASLM_K_METHOD) {
        switch (c) {
        case C_SDYN:
        case C_SCDY: /* its trace, to the debugging library: nothing */
            return true;
        case C_HSLS: /* Init(hash object, pool, size) */
            hl_init(self, a[1], a[2], a[3], ppc);
            return true;
        case C_TASK: /* Init(priority) */
            wr32(self + TS_PRIORITY, a[1]);
            return true;
        default:
            return false;
        }
    }
    if (kind == ASLM_K_CTOR) {
        if (idx == 1 && classes[c].size68 < 0 && classes[c].sizeppc < 0 &&
            (c == C_LITR || c == C_HSIT || c == C_PMOB || c == C_PHOB || c == C_PNOT || c == C_MNOT)) {
            /* Apple's answers -3167: no NewObject constructor */
            LOGF(LOG_UNIMPL, "aslm: %s has no NewObject constructor\n", classes[c].name);
            return true;
        }
        *r = self;
        switch (c) {
        case C_DYNA:
        case C_SDYN:
        case C_SCDY:
        case C_MOBJ:
        case C_HOBJ:
            wr32(self, vtable_of(c, ppc));
            return true;
        case C_SEMA:
            sema_init(self, ppc);
            return true;
        case C_PMOB:
            wr32(self, vtable_of(c, ppc));
            wr32(self + PMOB_KEY, a[1]);
            wr32(self + PMOB_HASH, a[2]);
            wr32(self + PMOB_COMPARE, a[3]);
            wr32(self + PMOB_MATCH, a[4]);
            return true;
        case C_PHOB:
            wr32(self, vtable_of(c, ppc));
            wr32(self + PHOB_PROC, a[1]);
            return true;
        case C_COLL:
            wr32(self, vtable_of(c, ppc));
            coll_init(self, ppc);
            return true;
        case C_ITER:
            wr32(self, vtable_of(c, ppc));
            wr32(self + ITER_MATCH, 0);
            return true;
        case C_SLST:
        case C_PLST:
            list_init(self, c, idx == 3 ? a[1] : 0, ppc);
            if (idx == 4 && a[1])
                list_take(self, a[1]);
            return true;
        case C_LITR:
            wr32(self, vtable_of(c, ppc));
            wr32(self + ITER_MATCH, 0);
            wr32(self + LI_LIST, a[1]);
            wr32(self + LI_PREV, 0);
            wr32(self + LI_CUR, 0);
            wr32(self + LI_SEED, 0);
            wr8(self + LI_DONE, 0);
            return true;
        case C_HSLS:
            wr32(self, vtable_of(c, ppc));
            coll_init(self, ppc);
            if (idx == 1)
                hl_init(self, 0, 0, HL_BUCKETS, ppc);
            else if (idx == 4)
                hl_init(self, a[1], a[3], a[2], ppc);
            else
                for (uint32_t off = HL_HASH; off <= HL_SIZE2; off += 4)
                    wr32(self + off, 0);
            if (idx != 1 && idx != 4)
                wr8(self + HL_FLAG, 0);
            return true;
        case C_HSIT:
            wr32(self, vtable_of(c, ppc));
            wr32(self + HI_LIST, a[1]);
            wr32(self + ITER_MATCH, a[2]);
            hi_reset(self, ppc);
            return true;
        case C_OPER:
            op_init(self, idx == 5 ? a[1] : 0, idx == 5 ? a[2] : idx >= 3 ? a[1] : 0, ppc);
            return true;
        case C_NOTI:
        case C_PNOT:
        case C_MNOT:
            wr32(self, vtable_of(c, ppc));
            wr32(self + NOTI_CLIENT, aslm_current_client());
            if (c == C_PNOT) {
                wr32(self + PNOT_PROC, a[1]);
                wr32(self + PNOT_CONTEXT, a[2] ? a[2] : self);
            } else if (c == C_MNOT) {
                wr32(self + MNOT_OBJECT, a[1]);
                wr16(self + MNOT_SLOT - 2, 0);
                wr16(self + MNOT_SLOT, 0xFFFF);
                wr32(self + MNOT_METHOD, a[2]);
            }
            return true;
        case C_SKED:
            wr32(self, vtable_of(c, ppc));
            wr32(self + SKED_CLIENT, 0);
            return true;
        case C_PRSK:
        case C_SRSK:
            ps_init(self, c, idx == 3 && (a[1] & 0xFF), ppc);
            return true;
        case C_TASK:
            ps_init(self, c, idx == 3 && (a[2] & 0xFF), ppc);
            op_init(self + TS_OP, 0, self, ppc);
            wr32(self + TS_PRIORITY, idx == 3 ? a[1] : 0x7FFFFFFF);
            wr32(self, vtable_of(c, ppc));
            return true;
        default:
            wr32(self, vtable_of(c, ppc));
            LOGF(LOG_UNIMPL, "aslm: %s's constructor #%d (not ours) on %08X%s\n", classes[c].name, idx, self,
                 ppc ? " (PowerPC)" : "");
            return true;
        }
    }
    /* Virtual methods. */
    switch (c) {
    case C_SEMA:
        switch (idx) {
        case 9:
        case 11:
            grab(self);
            *r = 1;
            return true;
        case 10:
            release(self);
            return true;
        }
        break;
    case C_MOBJ:
        switch (idx) {
        case 9:
            return true;
        case 10:
            *r = self == a[1] ? 0 : (int32_t)(self - a[1]) > 0 ? 1 : 0xFFFFFFFFu;
            return true;
        case 11:
            *r = (int16_t)V1(self, 10, a[1]) == 0;
            return true;
        }
        break;
    case C_PMOB: {
        gaddr key = rd32(self + PMOB_KEY);
        switch (idx) {
        case 9:
            *r = rd32(self + PMOB_HASH) ? pcall(rd32(self + PMOB_HASH), ppc, 1, key, 0, 0, 0) : key;
            return true;
        case 10:
            if (rd32(self + PMOB_COMPARE))
                *r = (uint32_t)(int32_t)(int16_t)pcall(rd32(self + PMOB_COMPARE), ppc, 2, key, a[1], 0, 0);
            else
                *r = key == a[1] ? 0 : (int32_t)(key - a[1]) > 0 ? 1 : 0xFFFFFFFFu;
            return true;
        case 11:
            if (rd32(self + PMOB_MATCH))
                *r = pcall(rd32(self + PMOB_MATCH), ppc, 2, key, a[1], 0, 0) & 0xFF;
            else
                *r = (int16_t)V1(self, 10, a[1]) == 0;
            return true;
        }
        break;
    }
    case C_PHOB:
        if (idx == 9) {
            *r = rd32(self + PHOB_PROC) ? pcall(rd32(self + PHOB_PROC), ppc, 1, a[1], 0, 0, 0) : a[1];
            return true;
        }
        break;
    case C_COLL:
        *r = coll_method(self, idx, a, ppc, &done);
        return done;
    case C_SLST:
    case C_PLST: {
        bool prio = c == C_PLST;
        gaddr link = 0;
        switch (idx) {
        case 9: { /* CreateIterator(pool) */
            gaddr it = new_room(ppc ? 28 : 26, a[1], ppc);
            if (it) {
                uint32_t b[2] = { it, self };
                invoke(C_LITR, ASLM_K_CTOR, 3, b, ppc);
            }
            *r = it;
            return true;
        }
        case 15: /* Remove(match) -> item */
        case 16: /* Remove(item) -> found */
            link = V1(self, idx == 15 ? 25 : 24, a[1]);
            if (link) {
                gaddr item = rd32(link + LINK_ITEM);
                free_link(self, link, ppc);
                *r = idx == 15 ? item : 1;
            }
            return true;
        case 17: /* Member(match) -> item */
            link = V3(self, 38, 0, a[1], 0);
            *r = link ? rd32(link + LINK_ITEM) : 0;
            return true;
        case 18: /* Member(item) */
            *r = V3(self, 38, a[1], 0, 0) != 0;
            return true;
        case 20: /* Add(item, seed) */
            if (a[2] != rd32(self + COLL_SEED)) {
                *r = (uint32_t)(int32_t)ERR_SEED;
                return true;
            }
            *r = new_link(self, a[1], prio ? 12 : 8, 0xFFFFFFFFu, &link, ppc);
            if (!*r)
                add_last_link(self, link);
            return true;
        case 21: { /* RemoveAll(delete, how) */
            bool del = (a[1] & 0xFF) != 0;
            if (del || rd32(self + LIST_POOL)) {
                while ((link = V0(self, 28)) != 0) {
                    gaddr item = rd32(link + LINK_ITEM);
                    free_link(self, link, ppc);
                    if (del)
                        delete_item(item, a[2], ppc);
                }
            } else {
                wr32(self + LIST_FIRST, 0);
                wr32(self + LIST_LAST, 0);
                wr32(self + COLL_COUNT, 0);
                wr32(self + COLL_SEED, rd32(self + COLL_SEED) + 1);
            }
            return true;
        }
        case 22: /* FindLink(item) */
            *r = V3(self, 38, a[1], 0, 0);
            return true;
        case 23: /* FindLink(match) */
            *r = V3(self, 38, 0, a[1], 0);
            return true;
        case 24: /* RemoveLink(item) */
            *r = remove_link_of(self, a[1], 0, ppc);
            return true;
        case 25: /* RemoveLink(match) */
            *r = remove_link_of(self, 0, a[1], ppc);
            return true;
        case 26:
            *r = rd32(self + LIST_FIRST);
            return true;
        case 27:
            *r = rd32(self + LIST_LAST);
            return true;
        case 28: /* RemoveFirstLink */
            link = rd32(self + LIST_FIRST);
            if (link)
                unlink(self, link, 0);
            *r = link;
            return true;
        case 29: { /* RemoveLastLink */
            gaddr prev = 0;
            link = rd32(self + LIST_FIRST);
            while (link && rd32(link + LINK_NEXT)) {
                prev = link;
                link = rd32(link + LINK_NEXT);
            }
            if (link)
                unlink(self, link, prev);
            *r = link;
            return true;
        }
        case 30: /* AddFirstLink(link) */
            if (a[1]) {
                if (prio)
                    wr32(a[1] + LINK_PRIORITY, 0);
                add_first_link(self, a[1]);
            }
            return true;
        case 31: /* AddLastLink(link) */
            if (a[1]) {
                if (prio)
                    wr32(a[1] + LINK_PRIORITY, 0xFFFFFFFFu);
                add_last_link(self, a[1]);
            }
            return true;
        case 32:
        case 33:
            link = rd32(self + (idx == 32 ? LIST_FIRST : LIST_LAST));
            *r = link ? rd32(link + LINK_ITEM) : 0;
            return true;
        case 34:
        case 35: /* RemoveFirst, RemoveLast */
            link = V0(self, idx == 34 ? 28 : 29);
            if (link) {
                *r = rd32(link + LINK_ITEM);
                free_link(self, link, ppc);
            }
            return true;
        case 36:
        case 37: /* AddFirst(item), AddLast(item) */
            *r = new_link(self, a[1], prio ? 12 : 8, idx == 36 ? 0 : 0xFFFFFFFFu, &link, ppc);
            if (!*r) {
                if (idx == 36)
                    add_first_link(self, link);
                else
                    add_last_link(self, link);
            }
            return true;
        case 38: /* FindLink(item, match, &previous) */
            *r = find_link(self, a[1], a[2], a[3], ppc);
            return true;
        case 39: /* TPriorityList: Add(item, priority) */
            if (!prio)
                break;
            *r = new_link(self, a[1], 12, a[2], &link, ppc);
            if (!*r)
                V1(self, 40, link);
            return true;
        case 40: /* AddLinkByPriority(link) */
            if (!prio)
                break;
            if (a[1])
                add_by_priority(self, a[1]);
            return true;
        }
        break;
    }
    case C_LITR:
        switch (idx) {
        case 9: /* Reset */
            wr32(self + LI_PREV, 0);
            wr32(self + LI_CUR, 0);
            wr8(self + LI_DONE, 0);
            return true;
        case 10:
            *r = li_next(self, ppc);
            return true;
        case 11:
            *r = rd8(self + LI_DONE);
            return true;
        case 12:
            *r = li_remove_current(self, ppc);
            return true;
        case 13:
            *r = rd32(self + LI_CUR);
            return true;
        case 14:
            *r = li_next_link(self);
            return true;
        }
        break;
    case C_HSLS:
        switch (idx) {
        case 2: /* IsValid: it has its buckets */
            *r = rd32(self + HL_TABLE) != 0;
            return true;
        case 9: { /* CreateIterator(pool) */
            gaddr it = new_room(36, a[1], ppc);
            if (it) {
                uint32_t b[3] = { it, self, 0 };
                invoke(C_HSIT, ASLM_K_CTOR, 3, b, ppc);
            }
            *r = it;
            return true;
        }
        case 15:
        case 16:
        case 17:
        case 18: {
            gaddr item = idx == 16 || idx == 18 ? a[1] : 0, match = idx == 15 || idx == 17 ? a[1] : 0;
            gaddr box = idx <= 16 ? tb_NewPtr(4, false, true) : 0;
            gaddr got = V3(self, 24, item, match, box);
            if (box) {
                if (rd32(box))
                    delete_room(rd32(box), ppc);
                tb_DisposePtr(box);
            }
            *r = idx == 15 || idx == 17 ? got : got != 0;
            return true;
        }
        case 20: /* Add(item, seed) */
            if (!rd32(self + HL_SIZE)) {
                *r = (uint32_t)(int32_t)ASLM_ERR_NO_MEMORY;
            } else if (a[2] != rd32(self + COLL_SEED)) {
                *r = (uint32_t)(int32_t)ERR_SEED;
            } else {
                *r = hl_put(self, rd32(self + HL_TABLE), rd32(self + HL_SIZE), a[1], ppc);
                if (!*r)
                    changed(self, 1);
            }
            return true;
        case 21:
            hl_remove_all(self, (a[1] & 0xFF) != 0, a[2], ppc);
            return true;
        case 22:
            *r = hl_grow(self, a[1], ppc);
            return true;
        case 23:
            hl_statistics(self, a[1]);
            return true;
        case 24:
            *r = hl_find(self, a[1], a[2], a[3], ppc);
            return true;
        case 25:
            *r = is_prime(a[1]);
            return true;
        case 26: { /* NextPrime(n) */
            uint32_t n = a[1] < 13 ? 13 : a[1] | 1;
            while (n < 0x7FFFFFFF && !(V1(self, 25, n) & 0xFF))
                n += 2;
            *r = n > 0x7FFFFFFF ? 0x7FFFFFFF : n;
            return true;
        }
        }
        break;
    case C_HSIT:
        switch (idx) {
        case 9:
            hi_reset(self, ppc);
            return true;
        case 10:
            *r = hi_next(self, ppc);
            return true;
        case 11:
            *r = rd8(self + HI_DONE);
            return true;
        case 12:
            *r = hi_remove_current(self, ppc);
            return true;
        case 13:
            *r = hi_set_table(self, (int)a[1], ppc);
            return true;
        }
        break;
    case C_OPER:
        switch (idx) {
        case 9: /* Cancel: its proc forgotten */
            wr32(self + OP_PROC, 0);
            return true;
        case 10: /* Process */
            if (rd32(self + OP_PROC))
                pcall(rd32(self + OP_PROC), ppc, 1, self, 0, 0, 0);
            return true;
        }
        break;
    case C_PNOT:
    case C_MNOT:
        if (idx == 9) { /* Notify(err, code, data) as its client */
            gaddr was = aslm_current_client();
            if (rd32(self + NOTI_CLIENT))
                aslm_set_current_client(rd32(self + NOTI_CLIENT));
            if (c == C_PNOT)
                pcall(rd32(self + PNOT_PROC), ppc, 4, rd32(self + PNOT_CONTEXT), a[1], (uint32_t)(int16_t)a[2], a[3]);
            else if ((int16_t)rd16(self + MNOT_SLOT) == -1)
                pcall(rd32(self + MNOT_METHOD), ppc, 4, rd32(self + MNOT_OBJECT), a[1], (uint32_t)(int16_t)a[2], a[3]);
            else
                V3(rd32(self + MNOT_OBJECT), (int16_t)rd16(self + MNOT_SLOT), a[1], (uint32_t)(int16_t)a[2], a[3]);
            aslm_set_current_client(was);
            return true;
        }
        break;
    case C_PRSK:
    case C_SRSK:
    case C_TASK:
        switch (idx) {
        case 2: /* IsValid: not destroyed */
            *r = !destroyed(self);
            return true;
        case 9: /* Cancel(operation) -> found */
            *r = V1(self + PS_LIST, 16, a[1]) & 0xFF;
            return true;
        case 10: /* Cancel(match) -> operation */
            *r = V1(self + PS_LIST, 15, a[1]);
            return true;
        case 11: /* the next operation, taken out */
            *r = V0(self + PS_LIST, 34);
            return true;
        case 12: /* IsEmpty */
            *r = rd32(self + PS_LIST + COLL_COUNT) == 0;
            return true;
        case 13: /* Schedule(operation) */
            if (c == C_SRSK && a[1])
                wr32(a[1] + OP_PRIORITY, 0x7FFFFFFF);
            ps_schedule(self, a[1], ppc, c == C_TASK);
            return true;
        case 14: /* Execute */
            ps_execute(self, ppc);
            if (c == C_TASK && rd32(self + PS_LIST + COLL_COUNT) && !destroyed(self))
                task_wanted(self, ppc);
            return true;
        case 15: /* SetImmediate(bool) */
            wr16(self + PS_FLAGS, (uint16_t)((rd16(self + PS_FLAGS) & ~1u) | ((a[1] & 0xFF) ? 1 : 0)));
            return true;
        case 16: /* TTaskScheduler: SetPriority */
            if (c != C_TASK)
                break;
            wr32(self + TS_PRIORITY, a[1]);
            return true;
        }
        break;
    default:
        break;
    }
    return false;
}

/* The destructor chain from a class up, its own part first. */
static void destroy(int c, uint32_t *a, bool ppc)
{
    uint32_t r;
    for (int k = c; k >= 0; k = parent_of(k))
        own(k, ASLM_K_DTOR, 0, a, ppc, &r);
}

static uint32_t invoke(int c, int kind, int idx, uint32_t *a, bool ppc)
{
    if (c < 0 || c >= C_COUNT)
        return 0;
    depth++;
    uint32_t r = 0;
    if (kind == ASLM_K_VIRTUAL && idx == 1) { /* the destructor (this, flags) */
        if (a[0]) {
            destroy(c, a, ppc);
            if (a[1] & 1)
                delete_room(a[0], ppc);
        }
        depth--;
        return 0;
    }
    if (kind == ASLM_K_DTOR) {
        destroy(c, a, ppc);
        depth--;
        return 0;
    }
    if (kind == ASLM_K_CTOR || kind == ASLM_K_METHOD) {
        if (!own(c, kind, idx, a, ppc, &r))
            LOGF(LOG_UNIMPL, "aslm: %s's method #%d not supported%s\n", classes[c].name, idx, ppc ? " (PowerPC)" : "");
        depth--;
        return r;
    }
    for (int k = c; k >= 0; k = parent_of(k))
        if (own(k, kind, idx, a, ppc, &r)) {
            depth--;
            return r;
        }
    if (idx >= 2 && idx <= 8) {
        r = aslm_dynamic_method(idx, a, ppc);
    } else {
        int k = c;
        while (parent_of(k) >= 0 && classes[parent_of(k)].slots >= idx)
            k = parent_of(k);
        LOGF(LOG_UNIMPL, "aslm: %s's vtable slot %d (%s's) not supported on %08X%s\n", classes[c].name, idx,
             classes[k].name, a[0], ppc ? " (PowerPC)" : "");
    }
    depth--;
    return r;
}

/* ---- What the manager asks ---- */

bool aslm_rootc_has(const char *id) { return class_index(id) >= 0; }

const char *aslm_rootc_parent(const char *id)
{
    int c = class_index(id);
    return c >= 0 ? classes[c].parent : NULL;
}

int32_t aslm_rootc_size(const char *id, bool ppc)
{
    int c = class_index(id);
    return c < 0 ? 0 : ppc ? classes[c].sizeppc : classes[c].size68;
}

gaddr aslm_rootc_vtable(const char *id, bool ppc)
{
    int c = class_index(id);
    return c >= 0 ? vtable_of(c, ppc) : 0;
}

gaddr aslm_rootc_record(const char *id, bool ppc)
{
    int c = class_index(id);
    return c >= 0 ? record_of(c, ppc) : 0;
}

/* The class whose vtable an object of ours has, or NULL. */
const char *aslm_rootc_class_of(gaddr obj, bool ppc)
{
    gaddr vt = obj ? rd32(obj) : 0;
    for (int c = 0; vt && c < C_COUNT; c++)
        if (vt == (ppc ? vtppc[c] : vt68[c]))
            return classes[c].id;
    return NULL;
}

/* A class's routine for a stub of a kind, 0 if it has none. */
gaddr aslm_rootc_routine(const char *id, int kind, int index, bool ppc)
{
    int c = class_index(id);
    if (c < 0 || index < 0 || index > 63)
        return 0;
    switch (kind) {
    case ASLM_K_VIRTUAL:
        if (index < 1 || index > classes[c].slots)
            return 0;
        return rd32(vtable_of(c, ppc) + 4 * (uint32_t)index);
    case ASLM_K_CTOR:
        if (index != 1 && (index < 3 || index > 2 + classes[c].ctors))
            return index == 2 ? routine(CODE(c, ASLM_K_DTOR, 0), ppc) : 0;
        return routine(CODE(c, ASLM_K_CTOR, index), ppc);
    case ASLM_K_DTOR:
        return routine(CODE(c, ASLM_K_DTOR, 0), ppc);
    case ASLM_K_METHOD:
        return index < classes[c].methods ? routine(CODE(c, ASLM_K_METHOD, index), ppc) : 0;
    default:
        return 0;
    }
}

/* NewObject for a root class: room from the pool, its NewObject
 * constructor run; 0 if it may not be made. */
gaddr aslm_rootc_new(const char *id, gaddr pool, bool ppc)
{
    int c = class_index(id);
    int32_t size = c < 0 ? 0 : ppc ? classes[c].sizeppc : classes[c].size68;
    if (size <= 0)
        return 0;
    gaddr obj = new_room((uint32_t)size, pool, ppc);
    if (obj) {
        uint32_t a[MAX_ARGS] = { obj };
        invoke(c, ASLM_K_CTOR, 1, a, ppc);
    }
    return obj;
}

/* Whether one root class is another or derived from it. */
bool aslm_rootc_derived(const char *id, const char *base)
{
    int c = class_index(id), b = class_index(base);
    return c >= 0 && b >= 0 && is_a(c, b);
}

void aslm_rootc_reset(void)
{
    memset(vt68, 0, sizeof vt68);
    memset(vtppc, 0, sizeof vtppc);
    memset(rec68, 0, sizeof rec68);
    memset(recppc, 0, sizeof recppc);
    memset(tvs, 0, sizeof tvs);
    memset(tasks, 0, sizeof tasks);
    memset(task_ppc, 0, sizeof task_ppc);
    ntvs = ntasks = depth = 0;
    tv_code = 0;
}
