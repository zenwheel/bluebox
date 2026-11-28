/*
 * The Shared Library Manager's class registry and its clients' uses of
 * libraries: TLibraryManager's methods by class ID, the class records a
 * library's code asks for (a parent class's vtable), and a library
 * unloaded when its last use goes.
 *
 * A client's TLibraryManager methods (vtable offsets, the same for 68k and
 * PowerPC code: Apple's 2.0 manager's client vtable, both ISAs' 37 entries
 * laid out alike; the head at 0, the destructor at 4, TDynamic's seven):
 *
 *   $24  NewObject(classID, OSErr*, TMemoryPool*): an object of a class
 *        whose 'libr' says NewObject may make it (flag 2; else -3167),
 *        its size from SetClassExports, room from the pool (the client's
 *        default pool if none), its NewObject constructor (the export
 *        table's +4) run on it; -3120 if no such class
 *   $28  NewObject(classID, parentID, OSErr*, TMemoryPool*): the same if
 *        the class is the parent or derived from it ($34's answer if not)
 *   $2C  0 (Apple's answers nothing either)
 *   $30  GetClassInfo(classID, OSErr*): a TClassInfo (below), 0 and
 *        -3120 if no such class
 *   $34  VerifyClass(classID, parentID): 0 if the class is the parent or
 *        derived from it, -3123 if not, -3120 if either isn't there
 *   $38  CastObject(object, classID, OSErr*): the object if its class is
 *        the class or derived from it, else 0 (-3123; -3124 an object no
 *        class registered here made)
 *   $3C  the start of an object (single inheritance: the object)
 *   $40  LoadClass / LoadFunctionSet(id, forceAll): its library loaded
 *        and kept for the client (one use)
 *   $44  UnloadClass / UnloadFunctionSet(id): one use let go
 *   $48  IsLoaded(id): whether its library is loaded
 *   $4C  GetFunctionPointer(setID, name, OSErr*), $50 the same by the
 *        function's index
 *
 * Apple's has more after $50 (library files, the client's own data
 * slots); those are logged.  The 68k root and the object a library's
 * record holds at $14 are another class (aslm.c), whose +$64 (PowerPC
 * +$3C) a library's class initProc calls with a parent class's ID record:
 * the parent's class record, whose +0 is its vtable (the initProc copies
 * the parent's methods into its own).  A class record (ours, one per
 * class): +0 the vtable, +4 the export table, +$10 the parent's ID
 * record, +$14 the size (a word), +$17 the flags SetClassExports gave;
 * SetClassExports puts it in the vtable's head entry, as Apple's did, so
 * an object's class is found from its vtable.
 *
 * A TClassInfo (GetClassInfo's): a TDynamic with the class's ID at +8,
 * its version at +$58 and oldest at +$5A, its library's ID at +$5C, its
 * size at +$AC, its flags at +$B0 and the number of its parents at +$B4;
 * its methods (vtable offsets from $24) answer GetClassID, GetLibraryID,
 * GetVersion, GetMinVersion, GetSize, IsFunctionSet, IsNewObjectFlagSet,
 * GetParentCount, GetIndexedParentClassID(index) and Next (the next class
 * derived from the one asked for; false at the end), Reset; its
 * destructor (+4) frees it.  That order is ours: Apple's TClassInfo is a
 * class of its support library (slm:supp$clif, a TIterator), whose slots
 * weren't worked out; no program in the archive asks for one.
 *
 * Uses: a client holds a library while it has loaded one of its sets
 * (LoadClass, LoadFunctionSet) or called one of its routines through a
 * stub (bound by the dispatcher for that client); CleanupLibraryManager
 * lets go of all of the client's.  Open Transport's own loads (a 68k Mac's
 * STREAMS modules) keep theirs for the run.  When a library's last use
 * goes and no object of its classes is left (the stubs' instance counts),
 * it is unloaded: the stub records bound to its routines are unbound, a
 * 68k library's entry is called with selector 2 (its static destructors)
 * and its segments, A5 world and record are freed; a PowerPC library's
 * main is called the same way and its fragment stays prepared, as the
 * Code Fragment Manager keeps a closed fragment (loaded again, its main
 * makes its globals and gives its exports anew).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "aslm.h"
#include "ppc_bridge.h"
#include "tb_internal.h"

enum {
    MAX_USES = 512,
    MAX_BOUND = 2048,
    INFO_SIZE = 0x40,
    CI_SIZE = 0xC0, /* a TClassInfo */
    CI_ID = 0x08,
    CI_VERSION = 0x58,
    CI_MINVERSION = 0x5A,
    CI_LIBRARY = 0x5C,
    CI_SIZEFIELD = 0xAC,
    CI_FLAGS = 0xB0,
    CI_NPARENTS = 0xB4,
    CI_BASE = 0xB8,  /* the set it iterates from (our index + 1) */
    CI_AT = 0xBC,    /* where it is in the registry (index + 1) */
    CI_SLOTS = 24,
    GENERIC_SLOTS = 96,
};

/* What SetClassExports gave for each set, beside aslm_sets (whose layout
 * is a saved static's): the class's size (negative: NewObject can't make
 * it), flags, and its class record. */
static int32_t class_size[ASLM_MAX_SETS];
static uint32_t class_flags[ASLM_MAX_SETS];
static gaddr class_rec[ASLM_MAX_SETS];

/* A client's uses of a library. */
static struct {
    gaddr client;
    int16_t lib;
    int16_t count;
} uses[MAX_USES];
static int nuses;
/* Stub records bound to a library's routines. */
static struct {
    gaddr rec;
    int16_t lib;
} bound[MAX_BOUND];
static int nbound;
/* Libraries kept for the run (Open Transport's loads). */
static bool pinned[ASLM_MAX_LIBS];

/* The root classes' records (as parents), and a record for a root class
 * that isn't ours, whose vtable's every entry is logged. */
static gaddr root_rec68[4], root_rec_ppc[4];
static gaddr generic_vt68, generic_vt_ppc;
static gaddr ci_vt68, ci_vt_ppc;
static gaddr ci_stub68[CI_SLOTS], ci_tv[CI_SLOTS];
static gaddr generic_stub68[GENERIC_SLOTS], generic_tv[GENERIC_SLOTS];

static const char *const root_classes[4] = { "!$dyna", "!$stdp", "!$plnt", "!$fset" };

void aslm_class_reset(void)
{
    memset(class_size, 0, sizeof class_size);
    memset(class_flags, 0, sizeof class_flags);
    memset(class_rec, 0, sizeof class_rec);
    memset(uses, 0, sizeof uses);
    memset(bound, 0, sizeof bound);
    memset(pinned, 0, sizeof pinned);
    nuses = nbound = 0;
    memset(root_rec68, 0, sizeof root_rec68);
    memset(root_rec_ppc, 0, sizeof root_rec_ppc);
    generic_vt68 = generic_vt_ppc = ci_vt68 = ci_vt_ppc = 0;
    memset(ci_stub68, 0, sizeof ci_stub68);
    memset(ci_tv, 0, sizeof ci_tv);
    memset(generic_stub68, 0, sizeof generic_stub68);
    memset(generic_tv, 0, sizeof generic_tv);
}

/* ---- The registry ---- */

int aslm_find_set_isa(const char *id, bool ppc)
{
    aslm_scan();
    for (int i = 0; i < aslm_nsets; i++)
        if (aslm_sets[i].ppc == ppc && !strcmp(aslm_sets[i].id, id))
            return i;
    return -1;
}

static int root_class(const char *id)
{
    for (int k = 0; k < 4; k++)
        if (!strcmp(root_classes[k], id))
            return k;
    return -1;
}

static bool root_id(const char *id) { return id[0] == '!' && id[1] == '$' && strcmp(id, "!$fset"); }

/* The parents of a class: its 'libr''s, or a root class's (TDynamic's;
 * the root's others, collections and schedulers, are taken as TDynamic's
 * children too). */
static int parents_of(const char *id, bool ppc, const char *out[ASLM_MAX_PARENTS])
{
    if (root_id(id)) {
        if (!strcmp(id, "!$dyna"))
            return 0;
        out[0] = "!$dyna";
        return 1;
    }
    int si = aslm_find_set_isa(id, ppc);
    if (si < 0)
        return 0;
    for (int i = 0; i < aslm_sets[si].nparents; i++)
        out[i] = aslm_sets[si].parents[i];
    return aslm_sets[si].nparents;
}

static bool known_class(const char *id, bool ppc) { return root_id(id) || aslm_find_set_isa(id, ppc) >= 0; }

static bool derived(const char *id, const char *parent, bool ppc, int depth)
{
    if (!strcmp(id, parent))
        return true;
    if (depth > 16)
        return false;
    const char *p[ASLM_MAX_PARENTS];
    int n = parents_of(id, ppc, p);
    for (int i = 0; i < n; i++)
        if (derived(p[i], parent, ppc, depth + 1))
            return true;
    return false;
}

int16_t aslm_verify_class(const char *id, const char *parent, bool ppc)
{
    if (!known_class(id, ppc) || !known_class(parent, ppc))
        return ASLM_ERR_NOT_FOUND;
    return derived(id, parent, ppc, 0) ? 0 : ASLM_ERR_NOT_RELATED;
}

/* ---- Class records ---- */

static void put_rec(gaddr rec, gaddr vtable, gaddr table, gaddr parent, int32_t size, uint32_t flags)
{
    wr32(rec, vtable);
    wr32(rec + 4, table);
    wr32(rec + 0x10, parent);
    wr16(rec + 0x14, (uint16_t)(size < 0 ? -size : size));
    wr8(rec + 0x16, (uint8_t)(size > 0 ? 0x20 : 0));
    wr8(rec + 0x17, (uint8_t)flags);
}

/* SetClassExports's part here: what NewObject needs, and the class's
 * record in its vtable's head entry. */
void aslm_class_exports(int si, gaddr vtable, gaddr table, gaddr parent, int32_t size, uint32_t flags)
{
    if (si < 0 || si >= aslm_nsets)
        return;
    class_size[si] = size;
    class_flags[si] = flags;
    if (!class_rec[si])
        class_rec[si] = tb_NewPtr(INFO_SIZE, true, true);
    if (class_rec[si])
        put_rec(class_rec[si], vtable, table, parent, size, flags);
    if (vtable && class_rec[si])
        wr32(vtable, class_rec[si]);
    /* the library's own ID record for the class leads to its instance
     * count, as its stubs' do */
    gaddr k = aslm_class_counter(si);
    if (k && aslm_sets[si].rec && !rd32(aslm_sets[si].rec))
        wr32(aslm_sets[si].rec, k);
}

static void generic68(cpu68k *c, uint16_t tw);
static void generic_ppc(ppc_cpu *c);

/* A vtable whose every entry is logged (a root class we don't have). */
static gaddr generic_vtable(bool ppc)
{
    gaddr *vt = ppc ? &generic_vt_ppc : &generic_vt68;
    if (*vt)
        return *vt;
    *vt = tb_NewPtr(4 * GENERIC_SLOTS, true, true);
    for (int i = 1; *vt && i < GENERIC_SLOTS; i++) {
        gaddr r;
        if (ppc) {
            if (!generic_tv[i]) {
                gaddr one = cfm_native_tvector(generic_ppc, "ASLM root class (not ours)");
                generic_tv[i] = tb_NewPtr(8, true, true);
                if (!one || !generic_tv[i])
                    break;
                wr32(generic_tv[i], rd32(one));
                wr32(generic_tv[i] + 4, (uint32_t)i);
            }
            r = generic_tv[i];
        } else {
            char nm[48];
            snprintf(nm, sizeof nm, "ASLM root class slot %d", i);
            if (!generic_stub68[i])
                generic_stub68[i] = native_register(generic68, nm, 0);
            r = generic_stub68[i];
        }
        wr32(*vt + 4 * (uint32_t)i, r);
    }
    return *vt;
}

/* A root class's record for a library's subclass of it: TDynamic's,
 * TStandardPool's and TPoolNotifier's vtables are ours, a root class we
 * don't have gets one whose entries are logged. */
static gaddr root_record(const char *id, bool ppc)
{
    int k = root_class(id);
    gaddr *recs = ppc ? root_rec_ppc : root_rec68;
    int slot = k < 0 ? 3 : k;
    if (recs[slot])
        return recs[slot];
    gaddr rec = tb_NewPtr(INFO_SIZE, true, true);
    if (!rec)
        return 0;
    gaddr vt = 0;
    if (k == 0 || k == 1 || k == 2) {
        vt = aslm_root_vtable(id, ppc);
    } else {
        vt = generic_vtable(ppc);
        LOGF(LOG_UNIMPL, "aslm: the root class %s isn't ours: a subclass's methods from it are logged\n", id);
    }
    put_rec(rec, vt, 0, 0, k == 1 ? 0x40 : 4, 0);
    recs[slot] = rec;
    return rec;
}

/* A class's record for a library's code (the library side's +$64; PowerPC
 * +$3C): the ID record's class, loaded if load, 0 if not there. */
gaddr aslm_class_record(gaddr idrec, bool load, bool ppc)
{
    char id[ASLM_ID_LEN];
    aslm_cstr(idrec + ASLM_IDREC_ID, id, sizeof id);
    int si = aslm_find_set_isa(id, ppc);
    if (si < 0) {
        if (id[0] == '!' && id[1] == '$')
            return root_record(id, ppc);
        LOGF(LOG_UNIMPL, "aslm: class %s asked for by a library, which no library exports\n", id);
        return 0;
    }
    if (load && !aslm_set_ready(si))
        return 0;
    return class_rec[si];
}

/* ---- Uses and unloading ---- */

static void add_use(gaddr client, int lib)
{
    for (int i = 0; i < nuses; i++)
        if (uses[i].client == client && uses[i].lib == lib) {
            uses[i].count++;
            return;
        }
    if (nuses < MAX_USES) {
        uses[nuses].client = client;
        uses[nuses].lib = (int16_t)lib;
        uses[nuses].count = 1;
        nuses++;
    }
}

static int lib_uses(int lib)
{
    int n = 0;
    for (int i = 0; i < nuses; i++)
        if (uses[i].lib == lib)
            n += uses[i].count;
    return n;
}

static bool has_instances(int lib)
{
    for (int i = 0; i < aslm_nsets; i++)
        if (aslm_sets[i].lib == lib && aslm_sets[i].counter && rd32(aslm_sets[i].counter + 8))
            return true;
    return false;
}

void aslm_pin_lib(int lib)
{
    if (lib >= 0 && lib < ASLM_MAX_LIBS)
        pinned[lib] = true;
}

/* The library unloaded if nothing holds it. */
static void maybe_unload(int lib)
{
    if (lib < 0 || lib >= aslm_nlibs || !aslm_libs[lib].loaded || pinned[lib] || lib_uses(lib) > 0)
        return;
    if (has_instances(lib)) {
        LOGF(LOG_SEG, "aslm: %s stays: objects of its classes are left\n", aslm_libs[lib].id);
        return;
    }
    aslm_unload_lib(lib);
}

void aslm_unload_lib(int lib)
{
    aslm_lib *L = &aslm_libs[lib];
    if (!L->loaded)
        return;
    /* Its routines' stubs bound again when next called. */
    int kept = 0;
    for (int i = 0; i < nbound; i++) {
        if (bound[i].lib == lib)
            wr32(bound[i].rec, 0);
        else
            bound[kept++] = bound[i];
    }
    nbound = kept;
    for (int i = 0; i < aslm_nsets; i++) {
        aslm_set *S = &aslm_sets[i];
        if (S->lib != lib)
            continue;
        S->exports = S->vtable = S->methods = S->init_proc = S->rec = 0;
        S->nexports = S->nmethods = 0;
    }
    LOGF(LOG_SEG, "aslm: %s unloaded: its last client let it go\n", L->id);
    uint32_t a[3] = { 2, 0, 0 };
    if (L->ppc) {
        if (L->entry)
            ppc_call(L->entry, a, 3);
        L->loaded = false; /* its fragment stays prepared */
        return;
    }
    if (L->entry)
        aslm_call68(L->entry, 3, a);
    aslm_free_lib68(L);
    L->loaded = false;
}

/* A stub record bound for a client (the dispatchers'): the client holds
 * the routine's library from then until it cleans up. */
void aslm_note_bound(gaddr rec, int si, gaddr client)
{
    if (si < 0 || si >= aslm_nsets)
        return;
    int lib = aslm_sets[si].lib;
    if (lib < 0)
        return;
    bool seen = false;
    for (int i = 0; i < nbound && !seen; i++)
        seen = bound[i].rec == rec;
    if (!seen && nbound < MAX_BOUND) {
        bound[nbound].rec = rec;
        bound[nbound].lib = (int16_t)lib;
        nbound++;
    }
    for (int i = 0; i < nuses; i++)
        if (uses[i].client == client && uses[i].lib == lib)
            return;
    add_use(client, lib);
}

/* LoadClass / LoadFunctionSet for a client. */
int16_t aslm_client_load(gaddr client, const char *id, bool ppc)
{
    if (aslm_root_has(id) || (!ppc && ot_68k_has_set(id)))
        return 0;
    int si = aslm_find_set_isa(id, ppc);
    if (si < 0)
        return ASLM_ERR_NOT_FOUND;
    if (!aslm_set_ready(si))
        return ASLM_ERR_NOT_FOUND;
    add_use(client, aslm_sets[si].lib);
    return 0;
}

/* UnloadClass / UnloadFunctionSet: one of the client's uses let go. */
int16_t aslm_client_unload(gaddr client, const char *id, bool ppc)
{
    if (aslm_root_has(id) || (!ppc && ot_68k_has_set(id)))
        return 0;
    int si = aslm_find_set_isa(id, ppc);
    if (si < 0)
        return ASLM_ERR_NOT_FOUND;
    int lib = aslm_sets[si].lib;
    for (int i = 0; i < nuses; i++)
        if (uses[i].client == client && uses[i].lib == lib) {
            if (--uses[i].count <= 0)
                uses[i] = uses[--nuses];
            maybe_unload(lib);
            return 0;
        }
    return 0;
}

/* A client cleaned up: its uses go, and the libraries nothing else holds. */
void aslm_client_gone(gaddr client)
{
    int libs[MAX_USES], n = 0;
    for (int i = 0; i < nuses;) {
        if (uses[i].client == client) {
            libs[n++] = uses[i].lib;
            uses[i] = uses[--nuses];
        } else {
            i++;
        }
    }
    for (int i = 0; i < n; i++)
        maybe_unload(libs[i]);
}

bool aslm_is_loaded(const char *id, bool ppc)
{
    if (aslm_root_has(id) || (!ppc && ot_68k_has_set(id)))
        return true;
    int si = aslm_find_set_isa(id, ppc);
    return si >= 0 && aslm_sets[si].lib >= 0 && aslm_libs[aslm_sets[si].lib].loaded;
}

/* ---- Objects ---- */

static void set_err(gaddr err, int16_t e)
{
    if (err)
        wr16(err, (uint16_t)e);
}

/* NewObject(classID, OSErr*, pool) for a client. */
gaddr aslm_new_object(gaddr client, const char *id, gaddr err, gaddr pool, bool ppc)
{
    set_err(err, 0);
    if (!strcmp(id, "!$stdp")) { /* a TStandardPool, as NewPoolMemory and its constructor make one */
        gaddr p = aslm_new_standard_pool(ppc);
        set_err(err, p ? 0 : ASLM_ERR_NO_MEMORY);
        return p;
    }
    int si = aslm_find_set_isa(id, ppc);
    if (si < 0) {
        LOGF(LOG_UNIMPL, "aslm: NewObject(\"%s\"): no library exports it\n", id);
        set_err(err, root_class(id) >= 0 ? ASLM_ERR_NOT_NEWOBJECT : ASLM_ERR_NOT_FOUND);
        return 0;
    }
    aslm_set *S = &aslm_sets[si];
    if (S->flags & ASLM_FUNCTION_SET) {
        set_err(err, ASLM_ERR_NOT_FOUND);
        return 0;
    }
    if (!(S->flags & ASLM_NEWOBJECT)) {
        LOGF(LOG_UNIMPL, "aslm: NewObject(\"%s\"): its library doesn't let NewObject make it\n", id);
        set_err(err, ASLM_ERR_NOT_NEWOBJECT);
        return 0;
    }
    if (!aslm_set_ready(si) || !S->exports) {
        set_err(err, ASLM_ERR_NOT_FOUND);
        return 0;
    }
    gaddr ctor = rd32(S->exports + 4);
    if (class_size[si] <= 0 || !ctor) {
        LOGF(LOG_UNIMPL, "aslm: NewObject(\"%s\"): it gave no size or NewObject constructor\n", id);
        set_err(err, ASLM_ERR_NOT_NEWOBJECT);
        return 0;
    }
    if (!pool)
        pool = aslm_client_pool(client, ppc);
    gaddr obj = pool ? aslm_pool_allocate(pool, (uint32_t)class_size[si], ppc) : 0;
    if (!obj) {
        set_err(err, ASLM_ERR_NO_MEMORY);
        return 0;
    }
    add_use(client, S->lib);
    gaddr k = aslm_class_counter(si);
    if (k)
        wr32(k + 8, rd32(k + 8) + 1);
    uint32_t a[7] = { obj, 0, 0, 0, 0, 0, 0 };
    if (ppc)
        ppc_call(ctor, a, 1);
    else
        aslm_call68(ctor, 7, a);
    LOGF(LOG_TRAPS, "aslm: NewObject(\"%s\") -> %08X (%d bytes)\n", id, obj, class_size[si]);
    return obj;
}

/* The class whose vtable an object has: one a library registered, or -1. */
static int class_of(gaddr obj)
{
    if (!obj)
        return -1;
    gaddr vt = rd32(obj);
    if (!vt)
        return -1;
    gaddr head = rd32(vt);
    for (int i = 0; i < aslm_nsets; i++)
        if (class_rec[i] && (aslm_sets[i].vtable == vt || class_rec[i] == head))
            return i;
    return -1;
}

static const char *root_class_of(gaddr obj, bool ppc)
{
    if (!obj)
        return NULL;
    gaddr vt = rd32(obj);
    if (vt && vt == aslm_root_vtable("!$stdp", ppc))
        return "!$stdp";
    if (vt && vt == aslm_root_vtable("!$plnt", ppc))
        return "!$plnt";
    return NULL;
}

/* CastObject(object, classID, OSErr*). */
gaddr aslm_cast_object(gaddr obj, const char *id, gaddr err, bool ppc)
{
    set_err(err, 0);
    int si = class_of(obj);
    const char *cls = si >= 0 ? aslm_sets[si].id : root_class_of(obj, ppc);
    if (!cls) {
        set_err(err, ASLM_ERR_NOT_OBJECT);
        return 0;
    }
    int16_t e = aslm_verify_class(cls, id, ppc);
    set_err(err, e);
    return e ? 0 : obj;
}

/* ---- TClassInfo ---- */

/* The registry's next class from at, derived from the base (index + 1),
 * 0 at the end. */
static int next_derived(int base, int at, bool ppc)
{
    for (int i = at; i < aslm_nsets; i++)
        if (aslm_sets[i].ppc == ppc && !(aslm_sets[i].flags & ASLM_FUNCTION_SET) &&
            derived(aslm_sets[i].id, aslm_sets[base].id, ppc, 0))
            return i + 1;
    return 0;
}

static void ci_fill(gaddr ci, int si)
{
    const aslm_set *S = &aslm_sets[si];
    for (int i = 0; i < ASLM_ID_LEN && i < CI_VERSION - CI_ID; i++)
        wr8(ci + CI_ID + (uint32_t)i, (uint8_t)S->id[i]);
    wr16(ci + CI_VERSION, S->version);
    wr16(ci + CI_MINVERSION, S->min_version);
    const char *lib = S->lib >= 0 ? aslm_libs[S->lib].id : "";
    for (uint32_t i = 0; i < CI_SIZEFIELD - CI_LIBRARY; i++) {
        wr8(ci + CI_LIBRARY + i, (uint8_t)lib[i]);
        if (!lib[i])
            break;
    }
    wr32(ci + CI_SIZEFIELD, (uint32_t)(class_size[si] < 0 ? -class_size[si] : class_size[si]));
    wr32(ci + CI_FLAGS, S->flags);
    wr32(ci + CI_NPARENTS, (uint32_t)S->nparents);
    wr32(ci + CI_AT, (uint32_t)si + 1);
}

/* A TClassInfo's methods: slot (from its vtable's +$24 on: 9 the first). */
static uint32_t ci_call(int slot, gaddr ci, uint32_t a1, bool ppc)
{
    int at = (int)rd32(ci + CI_AT) - 1, base = (int)rd32(ci + CI_BASE) - 1;
    bool ok = at >= 0 && at < aslm_nsets;
    switch (slot) {
    case 1: /* the destructor (this, flags: 1 its room freed) */
        if (a1 & 1)
            tb_DisposePtr(ci);
        return 0;
    case 9: /* GetClassID */
        return ci + CI_ID;
    case 10: /* GetLibraryID */
        return ci + CI_LIBRARY;
    case 11: /* GetVersion */
        return rd16(ci + CI_VERSION);
    case 12: /* GetMinVersion */
        return rd16(ci + CI_MINVERSION);
    case 13: /* GetSize */
        return rd32(ci + CI_SIZEFIELD);
    case 14: /* IsFunctionSet */
        return (rd32(ci + CI_FLAGS) & ASLM_FUNCTION_SET) ? 1 : 0;
    case 15: /* IsNewObjectFlagSet */
        return (rd32(ci + CI_FLAGS) & ASLM_NEWOBJECT) ? 1 : 0;
    case 16: /* GetParentCount */
        return rd32(ci + CI_NPARENTS);
    case 17: /* GetIndexedParentClassID(index), 0 past the last */
        if (!ok || a1 >= (uint32_t)aslm_sets[at].nparents)
            return 0;
        {
            /* the parent's ID kept after the class's own fields */
            gaddr p = ci + CI_SIZE;
            const char *s = aslm_sets[at].parents[a1];
            for (uint32_t i = 0; i < ASLM_ID_LEN; i++) {
                wr8(p + i, (uint8_t)s[i]);
                if (!s[i])
                    break;
            }
            return p;
        }
    case 18: { /* Next: the next class derived from the base, false at the end */
        if (base < 0)
            return 0;
        int n = next_derived(base, at + 1, ppc);
        if (!n)
            return 0;
        ci_fill(ci, n - 1);
        return 1;
    }
    case 19: /* Reset: back to the class asked for */
        if (base >= 0)
            ci_fill(ci, base);
        return 0;
    default:
        LOGF(LOG_UNIMPL, "aslm: TClassInfo's vtable slot %d not supported%s\n", slot, ppc ? " (PowerPC)" : "");
        return 0;
    }
}

static void ci_native68(cpu68k *c, int slot)
{
    uint32_t sp = c->a[7];
    uint32_t r = ci_call(slot, rd32(sp + 4), rd32(sp + 8), false);
    c->d[0] = r;
    c->pc = rd32(sp);
    c->a[7] = sp + 4;
}

/* Each slot a native of its own, so a call that doesn't run its stub
 * (Mixed Mode's) is known. */
#define CI_SLOT(n) \
    static void ci_##n(cpu68k *c, uint16_t tw) \
    { \
        (void)tw; \
        ci_native68(c, n); \
    }
CI_SLOT(1)
CI_SLOT(9)
CI_SLOT(10)
CI_SLOT(11)
CI_SLOT(12)
CI_SLOT(13)
CI_SLOT(14)
CI_SLOT(15)
CI_SLOT(16)
CI_SLOT(17)
CI_SLOT(18)
CI_SLOT(19)
static void ci_other(cpu68k *c, uint16_t tw)
{
    (void)tw;
    ci_native68(c, -1);
}
static native_fn ci_fn(int i)
{
    static const native_fn fns[CI_SLOTS] = { [1] = ci_1,   [9] = ci_9,   [10] = ci_10, [11] = ci_11,
                                             [12] = ci_12, [13] = ci_13, [14] = ci_14, [15] = ci_15,
                                             [16] = ci_16, [17] = ci_17, [18] = ci_18, [19] = ci_19 };
    return fns[i] ? fns[i] : ci_other;
}

static void ci_native_ppc(ppc_cpu *c)
{
    int slot = c->gpr[2] < CI_SLOTS ? (int)c->gpr[2] : -1;
    c->gpr[3] = ci_call(slot, c->gpr[3], c->gpr[4], true);
    c->pc = c->lr;
}

static gaddr ci_vtable(bool ppc)
{
    gaddr *vt = ppc ? &ci_vt_ppc : &ci_vt68;
    if (*vt)
        return *vt;
    *vt = tb_NewPtr(4 * CI_SLOTS, true, true);
    gaddr dyna = aslm_root_vtable("!$dyna", ppc);
    for (int i = 1; *vt && i < CI_SLOTS; i++) {
        gaddr r = 0;
        if (i >= 2 && i <= 8 && dyna) {
            r = rd32(dyna + 4 * (uint32_t)i); /* TDynamic's */
        } else if (ppc) {
            gaddr one = cfm_native_tvector(ci_native_ppc, "ASLM TClassInfo");
            ci_tv[i] = tb_NewPtr(8, true, true);
            if (one && ci_tv[i]) {
                wr32(ci_tv[i], rd32(one));
                wr32(ci_tv[i] + 4, (uint32_t)i);
            }
            r = ci_tv[i];
        } else {
            char nm[40];
            snprintf(nm, sizeof nm, "ASLM TClassInfo slot %d", i);
            ci_stub68[i] = native_register(ci_fn(i), nm, 0);
            r = ci_stub68[i];
        }
        wr32(*vt + 4 * (uint32_t)i, r);
    }
    return *vt;
}

/* GetClassInfo(classID, OSErr*): a TClassInfo at the class, iterating
 * over the classes derived from it. */
gaddr aslm_get_class_info(const char *id, gaddr err, bool ppc)
{
    set_err(err, 0);
    int si = aslm_find_set_isa(id, ppc);
    if (si < 0) {
        set_err(err, ASLM_ERR_NOT_FOUND);
        return 0;
    }
    gaddr vt = ci_vtable(ppc);
    gaddr ci = vt ? tb_NewPtr(CI_SIZE + ASLM_ID_LEN, false, true) : 0;
    if (!ci) {
        set_err(err, ASLM_ERR_NO_MEMORY);
        return 0;
    }
    wr32(ci, vt);
    wr32(ci + CI_BASE, (uint32_t)si + 1);
    ci_fill(ci, si);
    return ci;
}

/* ---- Logged slots of a root class that isn't ours ---- */

static void generic68(cpu68k *c, uint16_t tw)
{
    (void)tw;
    int slot = -1;
    for (int i = 0; i < GENERIC_SLOTS && slot < 0; i++)
        if (generic_stub68[i] && generic_stub68[i] == c->op_pc)
            slot = i;
    uint32_t sp = c->a[7];
    LOGF(LOG_UNIMPL, "aslm: a root class's vtable slot %d (not ours) called on %08X (from %08X)\n", slot, rd32(sp + 4),
         rd32(sp));
    c->d[0] = 0;
    c->pc = rd32(sp);
    c->a[7] = sp + 4;
}

static void generic_ppc(ppc_cpu *c)
{
    LOGF(LOG_UNIMPL, "aslm: a root class's vtable slot %u (not ours) called on %08X (PowerPC, from %08X)\n", c->gpr[2],
         c->gpr[3], c->lr);
    c->gpr[3] = 0;
    c->pc = c->lr;
}

/* ---- The client's methods, whichever processor calls ---- */

/* a: this then the arguments; true if the slot is one of these. */
bool aslm_client_method(int slot, const uint32_t *a, bool ppc, uint32_t *result)
{
    char id[ASLM_ID_LEN], parent[ASLM_ID_LEN];
    gaddr self = a[0];
    uint32_t r = 0;
    switch (slot) {
    case 0x24: /* NewObject(classID, err, pool) */
        aslm_cstr(a[1], id, sizeof id);
        r = aslm_new_object(self, id, a[2], a[3], ppc);
        break;
    case 0x28: { /* NewObject(classID, parentID, err, pool) */
        aslm_cstr(a[1], id, sizeof id);
        aslm_cstr(a[2], parent, sizeof parent);
        int16_t e = aslm_verify_class(id, parent, ppc);
        if (e)
            set_err(a[3], e);
        else
            r = aslm_new_object(self, id, a[3], a[4], ppc);
        break;
    }
    case 0x2C:
        break;
    case 0x30: /* GetClassInfo(classID, err) */
        aslm_cstr(a[1], id, sizeof id);
        r = aslm_get_class_info(id, a[2], ppc);
        break;
    case 0x34: /* VerifyClass(classID, parentID) */
        aslm_cstr(a[1], id, sizeof id);
        aslm_cstr(a[2], parent, sizeof parent);
        r = (uint32_t)(int32_t)aslm_verify_class(id, parent, ppc);
        break;
    case 0x38: /* CastObject(object, classID, err) */
        aslm_cstr(a[2], id, sizeof id);
        r = aslm_cast_object(a[1], id, a[3], ppc);
        break;
    case 0x3C: /* the object's start */
        r = a[1];
        break;
    case 0x40: /* LoadClass / LoadFunctionSet(id, forceAll) */
        aslm_cstr(a[1], id, sizeof id);
        r = (uint32_t)(int32_t)aslm_client_load(self, id, ppc);
        LOGF(r ? LOG_UNIMPL : LOG_TRAPS, "aslm: LoadFunctionSet(\"%s\") -> %d%s\n", id, (int32_t)r, ppc ? " (PowerPC)" : "");
        break;
    case 0x44: /* UnloadClass / UnloadFunctionSet(id) */
        aslm_cstr(a[1], id, sizeof id);
        r = (uint32_t)(int32_t)aslm_client_unload(self, id, ppc);
        break;
    case 0x48: /* IsLoaded(id) */
        aslm_cstr(a[1], id, sizeof id);
        r = aslm_is_loaded(id, ppc);
        break;
    case 0x4C:   /* GetFunctionPointer(setID, name, err) */
    case 0x50: { /* GetFunctionPointer(setID, index, err) */
        aslm_cstr(a[1], id, sizeof id);
        int si = aslm_find_set_isa(id, ppc);
        if (slot == 0x4C) {
            char name[256];
            aslm_cstr(a[2], name, sizeof name);
            r = si >= 0 ? aslm_set_routine_named(si, name) : 0;
            LOGF(r ? LOG_TRAPS : LOG_UNIMPL, "aslm: GetFunctionPointer(\"%s\", \"%s\") -> %08X\n", id, name, r);
        } else {
            r = si >= 0 && (aslm_sets[si].flags & ASLM_FUNCTION_SET) ? aslm_set_routine(si, (int)a[2]) : 0;
            if (!r && !ppc)
                r = aslm_root_routine68(id, (int)a[2]);
            else if (!r)
                r = aslm_root_routine_ppc(id, (int)a[2]);
        }
        if (r && si >= 0)
            add_use(self, aslm_sets[si].lib);
        set_err(a[3], r ? 0 : ASLM_ERR_NOT_FOUND);
        break;
    }
    default:
        return false;
    }
    *result = r;
    return true;
}

/* Whether an address is a TClassInfo's (for the tests). */
bool aslm_is_class_info(gaddr ci) { return ci && (rd32(ci) == ci_vt68 || rd32(ci) == ci_vt_ppc) && rd32(ci); }

