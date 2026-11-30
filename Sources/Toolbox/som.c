/*
 * SOMobjects for Mac OS (the "SOM" library, 2.0.8's interface) and the
 * AbstractCMPlugin class the Contextual Menu Manager's plug-ins derive
 * from ("AbstractCMPlugin").
 *
 * Classes come from Metrowerks' Direct-to-SOM C++: a class's ClassData
 * (exported or not) holds 0, its static class information (sci), the
 * instance data token, three reserved words and a slot for each name in
 * its release order; a name the class introduces has its routine's
 * transition vector there until the class is built, one it overrides 0.
 * The static information, layout version 70, as the compiler wrote it
 * (worked out from the plug-ins in the corpus and checked against the
 * runtime's own code):
 *   +00 70             +04 the ClassData
 *   +08 the overriding routines (vectors), in the order of +50's entries
 *   +0C the ClassData of the parents, then of other ancestors overridden
 *   +34 counts: major, minor, parents (longs), then shorts: the log2 of
 *       the data's alignment, names, two unknown, override groups, names
 *       mapped by +54
 *   +38 the class's name   +3C its instance data's size
 *   +44 a nibble a name, first in the high one: nonzero where it overrides
 *   +48 the introduced methods' signatures (two bytes each)
 *   +4C the names, C strings one after another
 *   +50 override groups: ancestor (an index into +0C), count, then the
 *       ancestor's name indexes, taking +08's routines in turn
 *   +54 (ancestor, its name index, this class's name) for each name of
 *       its own that overrides
 * A constructor overrides SOMObject's somInit (an ancestor of its own at
 * +0C), a destructor somUninit; they are run base first (and destructors
 * derived first) as C++ runs them, each class's own.
 *
 * Calls go through tokens: a method token is a transition vector whose
 * routine (a native of ours) finds the method in the object's table and
 * goes on to it, the TOC word naming the method; the data token gives
 * the object's part for its class.  An object starts with its method
 * table; the table starts with the class object.  Everything a class is
 * is in guest memory or in the class table here (saved statics), so a
 * hibernated program's plug-ins resume.
 */
#include <stdlib.h>
#include <string.h>

#include "ppc.h"
#include "ppc_bridge.h"
#include "som.h"
#include "tb_internal.h"

#define R(n) (c->gpr[3 + (n)])
#define RETURN(v) do { c->gpr[3] = (uint32_t)(v); c->pc = c->lr; return; } while (0)
#define DONE() do { c->pc = c->lr; return; } while (0)

enum {
    SOM_MAX_CLASSES = 64, SOM_MAX_NAMES = 64, SOM_MAX_ANC = 12, SOM_MAX_PARENTS = 4, SOM_MAX_IDS = 128,
    SOM_MAX_CASTS = 8, SOM_MAX_LIBS = 8, SOM_MAX_WATCHERS = 8,
    SCI_VERSION = 70,
    CD_HEAD = 0x18,                 /* ClassData: zero, sci, data token, reserved[3] */
    MTAB_HEAD = 16,                 /* class object, magic, class index, instance size */
    MTAB_MAGIC = 0x534F4D6Du,       /* 'SOMm' */
    COBJ_MAGIC = 0x534F4D63u,       /* 'SOMc': a class object's data */
    ALLOC_MAGIC = 0x534F4D61u,      /* 'SOMa': before an object we allocated, and its references */
    OBJ_HEAD = 8,
};

/* The classes of the runtime, at these places in the table. */
enum { C_OBJECT, C_CLASS, C_CLASSMGR, C_REGLIST, C_CMPLUGIN, C_NATIVE };

/* SOMObject's methods in their release order (somInit first, somFree the
 * sixth: the Contextual Menu Manager frees its plug-ins through it). */
enum { M_somInit, M_somUninit, M_somDuplicateReference, M_somCompareReference, M_somRelease, M_somFree };
/* SOMClass's that the runtime calls. */
enum { M_somNew = 0, M_somGetParents = 24 };
enum { M_get_somRegisteredClasses = 17 }; /* SOMClassMgr's */

typedef struct {
    gaddr cds, sci;
    gaddr object, mtab;
    gaddr name, names; /* C strings in guest memory: its name, its methods' (one after another) */
    gaddr data_token;
    gaddr proc[SOM_MAX_NAMES];  /* what it introduces: the routine (0 abstract) */
    gaddr token[SOM_MAX_NAMES]; /* their method tokens, made when first asked */
    uint16_t ident[SOM_MAX_NAMES]; /* a name it overrides: the method (class << 8 | name) + 1 */
    gaddr init_proc, uninit_proc;  /* its own constructor and destructor */
    uint64_t overrides;            /* the names that override */
    uint32_t size, part, align;    /* an instance's size, its own part's and that part's alignment */
    int32_t major, minor, refs;
    int16_t nnames, nslots;
    int8_t nparents, nanc;
    int8_t parent[SOM_MAX_PARENTS];
    int8_t anc[SOM_MAX_ANC]; /* its ancestors, itself last, as their parts are laid out */
    uint16_t anc_slot[SOM_MAX_ANC], anc_data[SOM_MAX_ANC];
    bool live;
} som_class;

static som_class classes[SOM_MAX_CLASSES];
static int nclasses;
static bool booted;
static gaddr method_code, data_code; /* the natives the tokens run */
static gaddr environment;            /* somGetGlobalEnvironment's */
static gaddr globals;                /* the library's exported variables */
static gaddr manager;                /* SOMClassMgrObject */
static gaddr ids[SOM_MAX_IDS];       /* somIds made, one a string */
static int nids;
static struct {
    gaddr obj, mtab; /* an object cast (somCastObj) and its own table */
} casts[SOM_MAX_CASTS];
static struct {
    char name[64];
    gaddr init; /* somRegisterClassLibrary's */
} libs[SOM_MAX_LIBS];
static gaddr watchers[SOM_MAX_WATCHERS];
static gaddr outchar_default; /* SOMOutCharRoutine as the library set it */

/* The exported variables, at these offsets in globals. */
enum {
    G_MAJOR = 0, G_MINOR = 4, G_TRACE = 8, G_WARN = 12, G_ASSERT = 16, G_OUTCHAR = 20, G_ERROR = 24,
    G_MALLOC = 28, G_CALLOC = 32, G_REALLOC = 36, G_FREE = 40, G_LOAD = 44, G_DELETE = 48, G_INITNAME = 52,
    G_MGR = 56, G_SIZE = 64
};

void som_reset(void)
{
    memset(classes, 0, sizeof classes);
    nclasses = 0;
    booted = false;
    method_code = data_code = environment = globals = manager = outchar_default = 0;
    memset(ids, 0, sizeof ids);
    nids = 0;
    memset(casts, 0, sizeof casts);
    memset(libs, 0, sizeof libs);
    memset(watchers, 0, sizeof watchers);
}

static void boot(void);

static gaddr som_alloc(uint32_t n)
{
    gaddr p = tb_NewPtr((int32_t)n, true, true);
    return p ? p : tb_NewPtr((int32_t)n, false, true);
}

static void cstr(gaddr s, char *out, size_t n)
{
    size_t i = 0;
    for (; s && i + 1 < n && rd8(s + (uint32_t)i); i++)
        out[i] = (char)rd8(s + (uint32_t)i);
    out[i] = 0;
}

static gaddr guest_string(const char *s)
{
    uint32_t n = (uint32_t)strlen(s) + 1;
    gaddr p = som_alloc(n);
    if (p)
        gput(p, s, n);
    return p;
}

static gaddr tvector(gaddr code, uint32_t toc)
{
    gaddr tv = som_alloc(8);
    if (tv) {
        wr32(tv, code);
        wr32(tv + 4, toc);
    }
    return tv;
}

static uint32_t arg(const ppc_cpu *c, int i) { return i < 8 ? c->gpr[3 + i] : rd32(c->gpr[1] + 24 + 4 * (uint32_t)i); }

/* ---- Classes and objects ---- */

static int class_of_cds(gaddr cds)
{
    for (int i = nclasses - 1; i >= 0; i--)
        if (classes[i].live && classes[i].cds == cds)
            return i;
    return -1;
}

static bool is_class_object(gaddr obj)
{
    return obj && rd32(obj + 4) == COBJ_MAGIC && rd32(obj + 8) < (uint32_t)nclasses &&
           classes[rd32(obj + 8)].object == obj;
}

/* The class an object is an instance of: -1 for what isn't one of ours. */
static int class_of(gaddr obj)
{
    if (!obj || obj > 0xFFFFFFF0u)
        return -1;
    gaddr mtab = rd32(obj);
    if (!mtab || mtab > 0xFFFFFFF0u || rd32(mtab + 4) != MTAB_MAGIC)
        return -1;
    uint32_t i = rd32(mtab + 8);
    return i < (uint32_t)nclasses ? (int)i : -1;
}

/* The class a class object stands for, -1 if it is none. */
static int class_index(gaddr cls) { return is_class_object(cls) ? (int)rd32(cls + 8) : -1; }

static int anc_index(const som_class *k, int a)
{
    for (int i = 0; i < k->nanc; i++)
        if (k->anc[i] == a)
            return i;
    return -1;
}

static bool descends(int k, int a) { return k >= 0 && a >= 0 && anc_index(&classes[k], a) >= 0; }

static void name_at(const som_class *k, int n, char *out, size_t size)
{
    gaddr p = k->names;
    for (int i = 0; p && i < n; i++)
        while (rd8(p++))
            ;
    cstr(p, out, size);
}

/* A method as a class's name n reaches it: (introducing class << 8 | its
 * name), its own for one it introduces. */
static uint32_t method_of(int k, int n)
{
    const som_class *c = &classes[k];
    if (n < c->nnames && (c->overrides >> n & 1) && c->ident[n])
        return (uint32_t)c->ident[n] - 1;
    return (uint32_t)k << 8 | (uint32_t)n;
}

/* The routine an instance of class k runs for a method, 0 if none. */
static gaddr routine(int k, uint32_t m)
{
    if (k < 0 || k >= nclasses)
        return 0;
    const som_class *c = &classes[k];
    int a = anc_index(c, (int)(m >> 8));
    if (a < 0 || (m & 0xFF) >= (uint32_t)classes[m >> 8].nnames)
        return 0;
    return rd32(c->mtab + MTAB_HEAD + 4 * ((uint32_t)c->anc_slot[a] + (m & 0xFF)));
}

/* The method a token stands for, ~0 for none. */
static uint32_t token_method(gaddr tok)
{
    if (!tok || rd32(tok) != method_code)
        return ~0u;
    return rd32(tok + 4);
}

static gaddr method_token(uint32_t m)
{
    int k = (int)(m >> 8), n = (int)(m & 0xFF);
    if (k >= nclasses || n >= SOM_MAX_NAMES)
        return 0;
    if (!classes[k].token[n])
        classes[k].token[n] = tvector(method_code, m);
    return classes[k].token[n];
}

/* A method by name among what class k responds to: ~0 for none.  The
 * class's own names first, then its ancestors' (the nearest first). */
static uint32_t method_named(int k, const char *name)
{
    if (k < 0)
        return ~0u;
    const som_class *c = &classes[k];
    for (int i = c->nanc - 1; i >= 0; i--) {
        const som_class *a = &classes[c->anc[i]];
        char n[128];
        for (int j = 0; j < a->nnames; j++) {
            name_at(a, j, n, sizeof n);
            if (!strcmp(n, name))
                return method_of(c->anc[i], j);
        }
    }
    return ~0u;
}

static void make_class_object(int k)
{
    som_class *c = &classes[k];
    const som_class *meta = &classes[C_CLASS];
    gaddr obj = som_alloc(meta->size > 12 ? meta->size : 12);
    if (!obj)
        return;
    wr32(obj, meta->mtab);
    wr32(obj + 4, COBJ_MAGIC);
    wr32(obj + 8, (uint32_t)k);
    c->object = obj;
    wr32(c->mtab, obj);
}

/* Lay the class out: its ancestors (the parents' in order, then itself),
 * the method table's sections and the instance's parts. */
static bool lay_out(int k)
{
    som_class *c = &classes[k];
    c->nanc = 0;
    for (int p = 0; p < c->nparents; p++) {
        const som_class *pc = &classes[c->parent[p]];
        for (int i = 0; i < pc->nanc; i++)
            if (anc_index(c, pc->anc[i]) < 0) {
                if (c->nanc >= SOM_MAX_ANC - 1)
                    return false;
                c->anc[c->nanc++] = pc->anc[i];
            }
    }
    c->anc[c->nanc++] = (int8_t)k;
    uint32_t slot = 0, data = 4;
    for (int i = 0; i < c->nanc; i++) {
        const som_class *a = &classes[c->anc[i]];
        c->anc_slot[i] = (uint16_t)slot;
        slot += (uint32_t)a->nnames;
        uint32_t al = a->align > 4 ? a->align : 4;
        data = (data + al - 1) & ~(al - 1);
        c->anc_data[i] = (uint16_t)data;
        data += a->part;
    }
    c->nslots = (int16_t)slot;
    c->size = (data + 3) & ~3u;
    c->mtab = som_alloc(MTAB_HEAD + 4 * (slot ? slot : 1));
    if (!c->mtab)
        return false;
    wr32(c->mtab + 4, MTAB_MAGIC);
    wr32(c->mtab + 8, (uint32_t)k);
    wr32(c->mtab + 12, c->size);
    /* The ancestors' sections as the first parent with each has it (one
     * that overrode its methods before one that didn't). */
    for (int i = 0; i < c->nanc - 1; i++) {
        int a = c->anc[i];
        for (int n = 0; n < classes[a].nnames; n++) {
            gaddr r = 0;
            for (int p = 0; p < c->nparents; p++) {
                gaddr pr = routine(c->parent[p], (uint32_t)a << 8 | (uint32_t)n);
                if (pr && (!r || r == classes[a].proc[n]))
                    r = pr;
            }
            wr32(c->mtab + MTAB_HEAD + 4 * (c->anc_slot[i] + (uint32_t)n), r);
        }
    }
    int self = c->nanc - 1;
    for (int n = 0; n < c->nnames; n++)
        if (!(c->overrides >> n & 1))
            wr32(c->mtab + MTAB_HEAD + 4 * (c->anc_slot[self] + (uint32_t)n), c->proc[n]);
    return true;
}

static void set_routine(int k, uint32_t m, gaddr proc)
{
    som_class *c = &classes[k];
    int a = anc_index(c, (int)(m >> 8));
    if (a < 0 || (m & 0xFF) >= (uint32_t)classes[m >> 8].nnames)
        return;
    wr32(c->mtab + MTAB_HEAD + 4 * ((uint32_t)c->anc_slot[a] + (m & 0xFF)), proc);
}

/* Its ClassData filled: the data token and every name's method token. */
static void fill_class_data(int k)
{
    som_class *c = &classes[k];
    if (!c->data_token)
        c->data_token = tvector(data_code, (uint32_t)k);
    wr32(c->cds + 8, c->data_token);
    for (int n = 0; n < c->nnames; n++) {
        bool over = c->overrides >> n & 1;
        if (over && !c->ident[n])
            continue; /* a constructor's: called only by the runtime */
        wr32(c->cds + CD_HEAD + 4 * (uint32_t)n, method_token(method_of(k, n)));
    }
}

static int new_class_slot(void)
{
    if (nclasses >= SOM_MAX_CLASSES)
        return -1;
    int k = nclasses++;
    memset(&classes[k], 0, sizeof classes[k]);
    return k;
}

static int build_class(gaddr cds, int depth);

/* A Direct-to-SOM class from its static information. */
static int build_sci(gaddr cds, int depth)
{
    gaddr sci = rd32(cds + 4);
    if (!sci || rd32(sci) != SCI_VERSION) {
        LOGF(LOG_UNIMPL, "SOM: class data %08X has static information of layout %u, not 70\n", cds,
             sci ? rd32(sci) : 0);
        return -1;
    }
    gaddr counts = rd32(sci + 0x34), ancestors = rd32(sci + 0x0C);
    uint32_t nparents = rd32(counts + 8);
    uint16_t align = rd16(counts + 12), nnames = rd16(counts + 14), ngroups = rd16(counts + 20),
             nmapped = rd16(counts + 22);
    if (!nparents || nparents > SOM_MAX_PARENTS || nnames > SOM_MAX_NAMES || !ancestors) {
        LOGF(LOG_UNIMPL, "SOM: class data %08X: %u parents, %u names: not taken\n", cds, nparents, nnames);
        return -1;
    }
    int8_t parents[SOM_MAX_PARENTS];
    for (uint32_t p = 0; p < nparents; p++) {
        int pk = build_class(rd32(ancestors + 4 * p), depth + 1);
        if (pk < 0)
            return -1;
        parents[p] = (int8_t)pk;
    }
    int k = new_class_slot();
    if (k < 0)
        return -1;
    som_class *c = &classes[k];
    c->cds = cds;
    c->sci = sci;
    c->name = rd32(sci + 0x38);
    c->names = rd32(sci + 0x4C);
    c->nnames = (int16_t)nnames;
    c->nparents = (int8_t)nparents;
    memcpy(c->parent, parents, nparents);
    c->major = (int32_t)rd32(counts);
    c->minor = (int32_t)rd32(counts + 4);
    c->part = rd32(sci + 0x3C);
    c->align = align < 4 ? 1u << align : 8;
    gaddr flags = rd32(sci + 0x44);
    for (int n = 0; n < nnames; n++) {
        uint8_t b = flags ? rd8(flags + (uint32_t)n / 2) : 0;
        if ((n & 1 ? b : b >> 4) & 0xF)
            c->overrides |= 1ull << n;
        else
            c->proc[n] = rd32(cds + CD_HEAD + 4 * (uint32_t)n);
    }
    c->live = true;
    if (!lay_out(k)) {
        c->live = false;
        return -1;
    }
    /* The overrides: each group's ancestor and its names, the routines
     * taken in turn. */
    gaddr g = rd32(sci + 0x50), procs = rd32(sci + 0x08);
    uint32_t next = 0;
    for (int i = 0; g && i < ngroups; i++) {
        uint16_t an = rd16(g), cnt = rd16(g + 2);
        int t = build_class(rd32(ancestors + 4 * an), depth + 1);
        for (int j = 0; j < cnt; j++) {
            uint16_t n = rd16(g + 4 + 2 * (uint32_t)j);
            gaddr proc = procs ? rd32(procs + 4 * next) : 0;
            next++;
            if (t < 0 || !descends(k, t) || n >= classes[t].nnames)
                continue;
            uint32_t m = method_of(t, n);
            set_routine(k, m, proc);
            if (m == ((uint32_t)C_OBJECT << 8 | M_somInit))
                c->init_proc = proc;
            else if (m == ((uint32_t)C_OBJECT << 8 | M_somUninit))
                c->uninit_proc = proc;
        }
        g += 4 + 2 * (uint32_t)cnt;
    }
    /* Which method each of its own overriding names is. */
    gaddr map = rd32(sci + 0x54);
    for (int i = 0; map && i < nmapped; i++) {
        uint16_t an = rd16(map + 6 * (uint32_t)i), n = rd16(map + 6 * (uint32_t)i + 2),
                 own = rd16(map + 6 * (uint32_t)i + 4);
        int t = class_of_cds(rd32(ancestors + 4 * an));
        if (t >= 0 && n < classes[t].nnames && own < nnames)
            c->ident[own] = (uint16_t)(method_of(t, n) + 1);
    }
    make_class_object(k);
    fill_class_data(k);
    char name[64];
    cstr(c->name, name, sizeof name);
    LOGF(LOG_SEG, "SOM: class %s built (class data %08X, %u bytes, %d methods of its own)\n", name, cds, c->size,
         c->nnames);
    return k;
}

static int build_class(gaddr cds, int depth)
{
    boot();
    if (!cds)
        return -1;
    int k = class_of_cds(cds);
    if (k >= 0 || depth > 16)
        return k;
    return build_sci(cds, depth);
}

/* Its ClassData as the compiler left it, so the class can be built again
 * (somKillClassByTT, its library unloaded and loaded again). */
static void unbuild_class(int k)
{
    som_class *c = &classes[k];
    if (k < C_NATIVE || !c->live)
        return;
    wr32(c->cds + 8, 0);
    for (int n = 0; n < c->nnames; n++)
        wr32(c->cds + CD_HEAD + 4 * (uint32_t)n, c->proc[n]);
    c->live = false;
}

static gaddr object_alloc(uint32_t size)
{
    gaddr p = tb_NewPtr((int32_t)(size + OBJ_HEAD), false, true);
    if (!p)
        p = tb_NewPtr((int32_t)(size + OBJ_HEAD), true, true);
    if (!p)
        return 0;
    wr32(p, ALLOC_MAGIC);
    return p + OBJ_HEAD;
}

static bool allocated(gaddr obj) { return obj >= OBJ_HEAD && rd32(obj - OBJ_HEAD) == ALLOC_MAGIC; }

/* The constructors, base first, then the object's somInit if a class
 * replaced it otherwise. */
static void construct(gaddr obj, int k)
{
    const som_class *c = &classes[k];
    for (int i = 0; i < c->nanc; i++) {
        gaddr p = classes[c->anc[i]].init_proc;
        if (p)
            ppc_call(p, (uint32_t[]){ obj }, 1);
    }
}

static void destruct(gaddr obj, int k)
{
    const som_class *c = &classes[k];
    for (int i = c->nanc - 1; i >= 0; i--) {
        gaddr p = classes[c->anc[i]].uninit_proc;
        if (p)
            ppc_call(p, (uint32_t[]){ obj, 0 }, 2);
    }
}

/* An instance in memory given (or made), its table set, constructed if
 * asked. */
static gaddr new_object(int k, gaddr mem, bool init, bool zero)
{
    if (k < 0 || k == C_CLASS)
        return 0;
    const som_class *c = &classes[k];
    gaddr obj = mem ? mem : object_alloc(c->size);
    if (!obj)
        return 0;
    if (mem && zero)
        gmemset(mem, 0, c->size);
    wr32(obj, c->mtab);
    if (init)
        construct(obj, k);
    return obj;
}

static void free_object(gaddr obj)
{
    int k = class_of(obj);
    if (k < 0 || is_class_object(obj))
        return;
    for (int i = 0; i < SOM_MAX_CASTS; i++)
        if (casts[i].obj == obj)
            casts[i].obj = 0;
    destruct(obj, k);
    wr32(obj, 0);
    if (allocated(obj)) {
        wr32(obj - OBJ_HEAD, 0);
        tb_DisposePtr(obj - OBJ_HEAD);
    }
}

static void release(gaddr obj)
{
    int ck = class_index(obj);
    if (ck >= 0) {
        if (classes[ck].refs > 0)
            classes[ck].refs--;
        return;
    }
    if (allocated(obj) && rd32(obj - 4)) {
        wr32(obj - 4, rd32(obj - 4) - 1);
        return;
    }
    free_object(obj);
}

/* A class by name: the one built last (the plug-ins of a package may
 * share a name, each instantiated as it loads), else the library named
 * after it loaded (the SOM class manager's convention, and a library
 * registered by somRegisterClassLibrary run). */
static int class_named(const char *name, bool load)
{
    boot();
    for (int pass = 0; pass < 2; pass++) {
        for (int i = nclasses - 1; i >= 0; i--) {
            char n[64];
            cstr(classes[i].name, n, sizeof n);
            if (classes[i].live && !strcmp(n, name))
                return i;
        }
        if (!load || pass)
            break;
        bool ran = false;
        for (int i = 0; i < SOM_MAX_LIBS; i++)
            if (libs[i].init && !strcmp(libs[i].name, name)) {
                ppc_call(libs[i].init, (uint32_t[]){ 0, 0 }, 2);
                ran = true;
            }
        char err[256];
        if (!ran && cfm_library_load(name, err, sizeof err) < 0)
            LOGF(LOG_UNIMPL, "SOM: class %s: %s\n", name, err);
    }
    return -1;
}

static bool version_ok(int k, int32_t major, int32_t minor)
{
    const som_class *c = &classes[k];
    return (!major || c->major == major) && (!minor || c->minor >= minor);
}

static gaddr class_ref(int k)
{
    if (k < 0)
        return 0;
    classes[k].refs++;
    return classes[k].object;
}

/* ---- somIds and the environment ---- */

static gaddr id_for(const char *s)
{
    for (int i = 0; i < nids; i++) {
        char n[256];
        cstr(rd32(ids[i]), n, sizeof n);
        if (!strcmp(n, s))
            return ids[i];
    }
    uint32_t len = (uint32_t)strlen(s) + 1;
    gaddr id = som_alloc(4 + len);
    if (!id)
        return 0;
    wr32(id, id + 4);
    gput(id + 4, s, len);
    if (nids < SOM_MAX_IDS)
        ids[nids++] = id;
    return id;
}

static void id_string(gaddr id, char *out, size_t n)
{
    out[0] = 0;
    if (id)
        cstr(rd32(id), out, n);
}

gaddr som_environment(void)
{
    boot();
    return environment;
}

/* ---- The library's routines ---- */

static void s_somNewObjectInstance(ppc_cpu *c)
{
    int k = build_class(R(0), 0);
    RETURN(k >= 0 && version_ok(k, (int32_t)R(1), (int32_t)R(2)) ? new_object(k, 0, true, true) : 0);
}

static void s_somNewObjectByName(ppc_cpu *c)
{
    char name[256];
    cstr(R(0), name, sizeof name);
    int k = class_named(name, true);
    RETURN(k >= 0 && version_ok(k, (int32_t)R(1), (int32_t)R(2)) ? new_object(k, 0, true, true) : 0);
}

static void s_somNewObjectById(ppc_cpu *c)
{
    char name[256];
    id_string(R(0), name, sizeof name);
    int k = class_named(name, true);
    RETURN(k >= 0 && version_ok(k, (int32_t)R(1), (int32_t)R(2)) ? new_object(k, 0, true, true) : 0);
}

/* somGetStaticClassReference(classData, major, minor) */
static void s_somGetStaticClassReference(ppc_cpu *c)
{
    int k = build_class(R(0), 0);
    RETURN(k >= 0 && version_ok(k, (int32_t)R(1), (int32_t)R(2)) ? class_ref(k) : 0);
}

/* somGetDynamicClassReference(classId, major, minor, file) */
static void s_somGetDynamicClassReference(ppc_cpu *c)
{
    char name[256];
    id_string(R(0), name, sizeof name);
    int k = class_named(name, true);
    RETURN(k >= 0 && version_ok(k, (int32_t)R(1), (int32_t)R(2)) ? class_ref(k) : 0);
}

static void s_somReleaseObjectReference(ppc_cpu *c)
{
    release(R(0));
    DONE();
}

static void s_somNewClassByTT(ppc_cpu *c)
{
    int k = build_class(R(0), 0);
    RETURN(k >= 0 ? classes[k].object : 0);
}

static void s_somKillClassByTT(ppc_cpu *c)
{
    int k = class_of_cds(R(0));
    if (k >= 0)
        unbuild_class(k);
    DONE();
}

/* somRegisterClassLibrary(libraryName, initRoutine) */
static void s_somRegisterClassLibrary(ppc_cpu *c)
{
    for (int i = 0; i < SOM_MAX_LIBS; i++)
        if (!libs[i].init) {
            cstr(R(0), libs[i].name, sizeof libs[i].name);
            libs[i].init = R(1);
            break;
        }
    DONE();
}

/* somGetInstSizeAndStaticClassRef(classData, major, minor, &class): an
 * automatic object's size; the class referenced until
 * somInitInstanceAndFreeClassReference(class, memory) makes it there. */
static void s_somGetInstSizeAndStaticClassRef(ppc_cpu *c)
{
    int k = build_class(R(0), 0);
    if (k < 0 || !version_ok(k, (int32_t)R(1), (int32_t)R(2))) {
        if (R(3))
            wr32(R(3), 0);
        RETURN(0);
    }
    if (R(3))
        wr32(R(3), class_ref(k));
    RETURN(classes[k].size);
}

static void s_somInitInstanceAndFreeClassReference(ppc_cpu *c)
{
    int k = class_index(R(0));
    if (k >= 0 && R(1))
        new_object(k, R(1), true, true);
    if (k >= 0)
        release(R(0));
    DONE();
}

/* somDestructAutoObject(object): destroyed, its memory its owner's. */
static void s_somDestructAutoObject(ppc_cpu *c)
{
    int k = class_of(R(0));
    if (k >= 0 && !is_class_object(R(0)))
        destruct(R(0), k);
    DONE();
}

static void s_somGetClassManagerReference(ppc_cpu *c)
{
    boot();
    RETURN(manager);
}

/* somResolve(object, token), somClassResolve(class, token): the routine. */
static void s_somResolve(ppc_cpu *c) { RETURN(routine(class_of(R(0)), token_method(R(1)))); }
static void s_somClassResolve(ppc_cpu *c) { RETURN(routine(class_index(R(0)), token_method(R(1)))); }

/* somParentNumResolve(parentTables, parentNum, token): parentTables an
 * object's tables of its parents (a class object's, here). */
static void s_somParentNumResolve(ppc_cpu *c)
{
    int k = class_of(R(0));
    if (k < 0)
        k = class_index(R(0));
    uint32_t p = R(1);
    gaddr r = 0;
    if (k >= 0 && p < (uint32_t)classes[k].nparents)
        r = routine(classes[k].parent[p], token_method(R(2)));
    RETURN(r);
}

/* somResolveByName(object, methodName), somResolveById(object, id) */
static void s_somResolveByName(ppc_cpu *c)
{
    char name[128];
    cstr(R(1), name, sizeof name);
    int k = class_of(R(0));
    RETURN(routine(k, method_named(k, name)));
}

static void s_somResolveById(ppc_cpu *c)
{
    char name[128];
    id_string(R(1), name, sizeof name);
    int k = class_of(R(0));
    RETURN(routine(k, method_named(k, name)));
}

/* somDataResolve(object, dataToken): the object's part for that class. */
static gaddr data_part(gaddr obj, gaddr tok)
{
    if (!tok || rd32(tok) != data_code)
        return 0;
    int k = class_of(obj), a = (int)rd32(tok + 4);
    int i = k >= 0 ? anc_index(&classes[k], a) : -1;
    return i >= 0 ? obj + classes[k].anc_data[i] : 0;
}

static void s_somDataResolve(ppc_cpu *c) { RETURN(data_part(R(0), R(1))); }

/* somDataResolveChk: the same, an error said for an object that isn't. */
static void s_somDataResolveChk(ppc_cpu *c)
{
    gaddr p = data_part(R(0), R(1));
    if (!p)
        LOGF(LOG_UNIMPL, "SOM: somDataResolveChk: %08X is no object with that class's data\n", R(0));
    RETURN(p);
}

static void s_somIsObj(ppc_cpu *c) { RETURN(class_of(R(0)) >= 0); }

/* somTestCls(object, class, file, line), somTestClsTT(object, classData,
 * file, line): the object if it is one of the class's. */
static void s_somTestCls(ppc_cpu *c)
{
    int k = class_of(R(0)), a = class_index(R(1));
    if (k < 0 || (a >= 0 && !descends(k, a))) {
        char file[128];
        cstr(R(2), file, sizeof file);
        LOGF(LOG_UNIMPL, "SOM: somTestCls: %08X is not of that class (%s, line %d)\n", R(0), file, (int)R(3));
    }
    RETURN(R(0));
}

static void s_somTestClsTT(ppc_cpu *c)
{
    int k = class_of(R(0)), a = class_of_cds(R(1));
    if (k < 0 || (a >= 0 && !descends(k, a)))
        LOGF(LOG_UNIMPL, "SOM: somTestClsTT: %08X is not of that class\n", R(0));
    RETURN(R(0));
}

/* somTest(condition, severity, file, line, message), somAssert(condition,
 * errorCode, file, line, message) */
static void s_somTest(ppc_cpu *c)
{
    if (!R(0)) {
        char msg[256], file[128];
        cstr(R(4), msg, sizeof msg);
        cstr(R(2), file, sizeof file);
        LOGF(LOG_UNIMPL, "SOM: test failed: %s (%s, line %d)\n", msg, file, (int)R(3));
    }
    DONE();
}

static void s_somCheckArgs(ppc_cpu *c) { DONE(); }

static void say(const char *s)
{
    gaddr out = globals ? rd32(globals + G_OUTCHAR) : 0;
    /* A program's own output routine gets the characters. */
    if (out && out != outchar_default) {
        for (; *s; s++)
            ppc_call(out, (uint32_t[]){ (uint8_t)*s }, 1);
        return;
    }
    LOGF(LOG_TRAPS, "SOM: %s", s);
}

/* somPrintf(format, ...), somVprintf(format, va), somLPrintf(level,
 * format, ...): to SOMOutCharRoutine; the count. */
static void s_somPrintf(ppc_cpu *c)
{
    size_t len = 0;
    char *s = stdclib_format(c, R(0), 1, 0, &len);
    if (s)
        say(s);
    bb_free(s);
    RETURN(len);
}

static void s_somVprintf(ppc_cpu *c)
{
    size_t len = 0;
    char *s = stdclib_format(c, R(0), 0, R(1), &len);
    if (s)
        say(s);
    bb_free(s);
    RETURN(len);
}

static void s_somLPrintf(ppc_cpu *c)
{
    size_t len = 0;
    char *s = stdclib_format(c, R(1), 2, 0, &len);
    if (s)
        say(s);
    bb_free(s);
    RETURN(len);
}

static void s_somPrefixLevel(ppc_cpu *c)
{
    for (int32_t i = 0; i < (int32_t)R(0) && i < 32; i++)
        say("  ");
    DONE();
}

/* somSetOutChar(routine) */
static void s_somSetOutChar(ppc_cpu *c)
{
    boot();
    wr32(globals + G_OUTCHAR, R(0) ? R(0) : outchar_default);
    DONE();
}

static void s_somGetGlobalEnvironment(ppc_cpu *c) { RETURN(som_environment()); }

static void s_somEnvironmentNew(ppc_cpu *c)
{
    gaddr ev = som_alloc(16);
    RETURN(ev);
}

static void s_somEnvironmentEnd(ppc_cpu *c) { DONE(); }

/* The Environment: _major, the exception's name and its parameters. */
static void s_somExceptionId(ppc_cpu *c) { RETURN(R(0) ? rd32(R(0) + 4) : 0); }
static void s_somExceptionValue(ppc_cpu *c) { RETURN(R(0) ? rd32(R(0) + 8) : 0); }

static void s_somExceptionFree(ppc_cpu *c)
{
    if (R(0)) {
        wr32(R(0), 0);
        wr32(R(0) + 4, 0);
        wr32(R(0) + 8, 0);
    }
    DONE();
}

/* somSetException(ev, major, exceptionName, params) */
static void s_somSetException(ppc_cpu *c)
{
    if (R(0)) {
        wr32(R(0), R(1));
        wr32(R(0) + 4, R(2));
        wr32(R(0) + 8, R(3));
    }
    DONE();
}

static void s_somIdFromString(ppc_cpu *c)
{
    char s[256];
    cstr(R(0), s, sizeof s);
    RETURN(id_for(s));
}

static void s_somStringFromId(ppc_cpu *c) { RETURN(R(0) ? rd32(R(0)) : 0); }

/* somMakeStringFromId(id): a string of the caller's own. */
static void s_somMakeStringFromId(ppc_cpu *c)
{
    char s[256];
    id_string(R(0), s, sizeof s);
    RETURN(guest_string(s));
}

static void s_somCheckId(ppc_cpu *c)
{
    char s[256];
    id_string(R(0), s, sizeof s);
    RETURN(R(0) ? id_for(s) : 0);
}

static void s_somCompareIds(ppc_cpu *c)
{
    char a[256], b[256];
    id_string(R(0), a, sizeof a);
    id_string(R(1), b, sizeof b);
    RETURN(R(0) && R(1) && !strcmp(a, b));
}

static void s_somRegisterId(ppc_cpu *c)
{
    char s[256];
    id_string(R(0), s, sizeof s);
    bool had = false;
    for (int i = 0; i < nids && !had; i++) {
        char n[256];
        cstr(rd32(ids[i]), n, sizeof n);
        had = !strcmp(n, s);
    }
    if (!had)
        id_for(s);
    RETURN(!had);
}

/* somUniqueKey(id): the same number for ids of the same string. */
static void s_somUniqueKey(ppc_cpu *c)
{
    char s[256];
    id_string(R(0), s, sizeof s);
    uint32_t h = 2166136261u;
    for (const char *p = s; *p; p++)
        h = (h ^ (uint8_t)*p) * 16777619u;
    RETURN(h);
}

static void s_somTotalRegIds(ppc_cpu *c) { RETURN(nids); }
static void s_nothing(ppc_cpu *c) { DONE(); }
static void s_zero(ppc_cpu *c) { RETURN(0); }

/* somApply(object, &result, methodDescriptor, va): the method the
 * descriptor ("name:signature") names, with the arguments va holds after
 * the object. */
static bool apply(gaddr obj, gaddr result, uint32_t m, gaddr va, int k)
{
    gaddr r = routine(k, m);
    if (!r)
        return false;
    uint32_t args[10] = { obj };
    for (int i = 1; i < 10; i++)
        args[i] = va ? rd32(va + 4 * (uint32_t)(i - 1)) : 0;
    uint32_t v = ppc_call(r, args, 10);
    if (result)
        wr32(result, v);
    return true;
}

static void s_somApply(ppc_cpu *c)
{
    char d[128];
    id_string(R(2), d, sizeof d);
    char *colon = strchr(d, ':');
    if (colon)
        *colon = 0;
    int k = class_of(R(0));
    RETURN(apply(R(0), R(1), method_named(k, d), R(3), k));
}

static void s_SOMGetClassDebugInfo(ppc_cpu *c) { RETURN(0); }

/* _somGetRdStub(object, id): a redispatch stub, which our tokens don't
 * need: the method itself. */
static void s_somGetRdStub(ppc_cpu *c)
{
    char name[128];
    id_string(R(1), name, sizeof name);
    int k = class_of(R(0));
    RETURN(routine(k, method_named(k, name)));
}

/* The memory routines the library's variables point to. */
static void s_malloc(ppc_cpu *c) { RETURN(tb_NewPtr((int32_t)R(0), false, false)); }
static void s_calloc(ppc_cpu *c) { RETURN(tb_NewPtr((int32_t)(R(0) * R(1)), false, true)); }

static void s_free(ppc_cpu *c)
{
    if (R(0))
        tb_DisposePtr(R(0));
    DONE();
}

static void s_realloc(ppc_cpu *c)
{
    gaddr p = R(0), q = tb_NewPtr((int32_t)R(1), false, false);
    if (q && p) {
        uint32_t old = (uint32_t)tb_GetPtrSize(p);
        gmemcpy(q, p, old < R(1) ? old : R(1));
        tb_DisposePtr(p);
    }
    RETURN(q);
}

static void s_outchar(ppc_cpu *c)
{
    char s[2] = { (char)R(0), 0 };
    LOGF(LOG_TRAPS, "%s", s);
    RETURN(1);
}

/* SOMError(code, file, line) */
static void s_error(ppc_cpu *c)
{
    char file[128];
    cstr(R(1), file, sizeof file);
    LOGF(LOG_UNIMPL, "SOM: error %d (%s, line %d)\n", (int)R(0), file, (int)R(2));
    DONE();
}

/* SOMLoadModule(className, fileName, functionName, major, minor, &modHandle) */
static void s_loadmodule(ppc_cpu *c)
{
    char name[256], err[256];
    cstr(R(1) && rd8(R(1)) ? R(1) : R(0), name, sizeof name);
    int conn = cfm_library_load(name, err, sizeof err);
    if (R(5))
        wr32(R(5), conn >= 0 ? (uint32_t)conn + 1 : 0);
    RETURN(conn >= 0 ? 0 : 1); /* nonzero: not loaded */
}

static void s_initfuncname(ppc_cpu *c) { RETURN(guest_string("SOMInitModule")); }

/* ---- The tokens' routines ---- */

/* A method token called: on to the routine the object's class has for
 * it, with the arguments as they came.  A method returning a structure
 * has the object second, after the structure's address. */
static void som_method_thunk(ppc_cpu *c)
{
    gaddr tok = c->gpr[12];
    uint32_t m = tok && rd32(tok) == method_code ? rd32(tok + 4) : c->gpr[2];
    bool second = m == ((uint32_t)C_CLASS << 8 | M_somGetParents) ||
                  m == ((uint32_t)C_CLASSMGR << 8 | M_get_somRegisteredClasses);
    gaddr obj = second ? c->gpr[4] : c->gpr[3];
    gaddr r = routine(class_of(obj), m);
    if (!r) {
        int k = (int)(m >> 8);
        char cname[64] = "?", mname[64] = "?";
        if (k < nclasses) {
            cstr(classes[k].name, cname, sizeof cname);
            name_at(&classes[k], (int)(m & 0xFF), mname, sizeof mname);
        }
        LOGF(LOG_UNIMPL, "SOM: %s::%s called on %08X, which has no such method\n", cname, mname, obj);
        RETURN(0);
    }
    c->gpr[12] = r;
    c->gpr[2] = rd32(r + 4);
    c->pc = rd32(r);
}

static void som_data_thunk(ppc_cpu *c)
{
    gaddr tok = c->gpr[12];
    uint32_t k = tok && rd32(tok) == data_code ? rd32(tok + 4) : c->gpr[2];
    gaddr obj = c->gpr[3];
    int ok = class_of(obj), i = ok >= 0 ? anc_index(&classes[ok], (int)k) : -1;
    RETURN(i >= 0 ? obj + classes[ok].anc_data[i] : 0);
}

/* ---- SOMObject ---- */

#define SELF R(0)

static void o_somInit(ppc_cpu *c) { DONE(); }

static void o_somDuplicateReference(ppc_cpu *c)
{
    int ck = class_index(SELF);
    if (ck >= 0)
        classes[ck].refs++;
    else if (allocated(SELF))
        wr32(SELF - 4, rd32(SELF - 4) + 1);
    RETURN(SELF);
}

static void o_somCompareReference(ppc_cpu *c) { RETURN(SELF == R(1)); }

static void o_somRelease(ppc_cpu *c)
{
    release(SELF);
    DONE();
}

static void o_somFree(ppc_cpu *c)
{
    free_object(SELF);
    DONE();
}

static void o_somCanDelete(ppc_cpu *c) { RETURN(!is_class_object(SELF)); }

static void o_somGetClass(ppc_cpu *c)
{
    int k = class_of(SELF);
    RETURN(k >= 0 ? classes[k].object : 0);
}

static void o_somGetClassName(ppc_cpu *c)
{
    int k = class_of(SELF);
    RETURN(k >= 0 ? classes[k].name : 0);
}

static void o_somGetSize(ppc_cpu *c)
{
    int k = class_of(SELF);
    RETURN(k >= 0 ? classes[k].size : 0);
}

static void o_somIsA(ppc_cpu *c) { RETURN(descends(class_of(SELF), class_index(R(1)))); }

static void o_somIsInstanceOf(ppc_cpu *c)
{
    int k = class_of(SELF);
    RETURN(k >= 0 && k == class_index(R(1)));
}

static void o_somRespondsTo(ppc_cpu *c)
{
    char name[128];
    id_string(R(1), name, sizeof name);
    int k = class_of(SELF);
    RETURN(routine(k, method_named(k, name)) != 0);
}

/* somDispatch(self, &result, methodId, va) */
static void o_somDispatch(ppc_cpu *c)
{
    char name[128];
    id_string(R(2), name, sizeof name);
    int k = class_of(SELF);
    RETURN(apply(SELF, R(1), method_named(k, name), R(3), k));
}

/* somClassDispatch(self, class, &result, methodId, va): as class has it. */
static void o_somClassDispatch(ppc_cpu *c)
{
    char name[128];
    id_string(R(3), name, sizeof name);
    int k = class_index(R(1));
    RETURN(apply(SELF, R(2), method_named(k, name), R(4), k));
}

/* va_SOMObject_somDispatch(self, &result, methodId, ...) */
static void o_va_somDispatch(ppc_cpu *c)
{
    char name[128];
    id_string(R(2), name, sizeof name);
    int k = class_of(SELF);
    gaddr r = routine(k, method_named(k, name));
    if (!r)
        RETURN(0);
    uint32_t args[8] = { SELF };
    for (int i = 1; i < 8; i++)
        args[i] = arg(c, i + 2);
    uint32_t v = ppc_call(r, args, 8);
    if (R(1))
        wr32(R(1), v);
    RETURN(1);
}

static void o_va_somClassDispatch(ppc_cpu *c)
{
    char name[128];
    id_string(R(3), name, sizeof name);
    int k = class_index(R(1));
    gaddr r = routine(k, method_named(k, name));
    if (!r)
        RETURN(0);
    uint32_t args[8] = { SELF };
    for (int i = 1; i < 8; i++)
        args[i] = arg(c, i + 3);
    uint32_t v = ppc_call(r, args, 8);
    if (R(2))
        wr32(R(2), v);
    RETURN(1);
}

/* somCastObj(self, ancestor): the object behaves as an instance of an
 * ancestor of its class until somResetObj. */
static void o_somCastObj(ppc_cpu *c)
{
    int k = class_of(SELF), a = class_index(R(1));
    if (k < 0 || !descends(k, a))
        RETURN(0);
    int slot = -1;
    for (int i = 0; i < SOM_MAX_CASTS; i++)
        if (casts[i].obj == SELF || (slot < 0 && !casts[i].obj))
            slot = i;
    if (slot < 0)
        RETURN(0);
    if (casts[slot].obj != SELF) {
        casts[slot].obj = SELF;
        casts[slot].mtab = rd32(SELF);
    }
    wr32(SELF, classes[a].mtab);
    RETURN(1);
}

static void o_somResetObj(ppc_cpu *c)
{
    for (int i = 0; i < SOM_MAX_CASTS; i++)
        if (casts[i].obj == SELF) {
            wr32(SELF, casts[i].mtab);
            casts[i].obj = 0;
            RETURN(1);
        }
    RETURN(class_of(SELF) >= 0);
}

static void o_somPrintSelf(ppc_cpu *c)
{
    int k = class_of(SELF);
    char name[64] = "?", line[128];
    if (k >= 0)
        cstr(classes[k].name, name, sizeof name);
    snprintf(line, sizeof line, "{An instance of class %s at address %08X}\n", name, SELF);
    say(line);
    RETURN(SELF);
}

static void o_somDumpSelf(ppc_cpu *c)
{
    o_somPrintSelf(c);
    c->gpr[3] = 0;
}

/* ---- SOMClass: the target class is the class object's ---- */

#define TARGET class_index(SELF)

static void k_somNew(ppc_cpu *c) { RETURN(new_object(TARGET, 0, true, true)); }
static void k_somNewNoInit(ppc_cpu *c) { RETURN(new_object(TARGET, 0, false, true)); }
static void k_somRenew(ppc_cpu *c) { RETURN(new_object(TARGET, R(1), true, true)); }
static void k_somRenewNoInit(ppc_cpu *c) { RETURN(new_object(TARGET, R(1), false, true)); }
static void k_somRenewNoZero(ppc_cpu *c) { RETURN(new_object(TARGET, R(1), true, false)); }
static void k_somRenewNoInitNoZero(ppc_cpu *c) { RETURN(new_object(TARGET, R(1), false, false)); }

static void k_somGetName(ppc_cpu *c)
{
    int k = TARGET;
    RETURN(k >= 0 ? classes[k].name : 0);
}

static void k_somDescendedFrom(ppc_cpu *c) { RETURN(descends(TARGET, class_index(R(1)))); }

/* somCheckVersion(self, major, minor) */
static void k_somCheckVersion(ppc_cpu *c)
{
    int k = TARGET;
    RETURN(k >= 0 && version_ok(k, (int32_t)R(1), (int32_t)R(2)));
}

static uint32_t method_of_id(int k, gaddr id)
{
    char name[128];
    id_string(id, name, sizeof name);
    return method_named(k, name);
}

/* somFindMethod(self, methodId, &method): true for a static method. */
static void k_somFindMethod(ppc_cpu *c)
{
    int k = TARGET;
    gaddr r = routine(k, method_of_id(k, R(1)));
    if (R(2))
        wr32(R(2), r);
    RETURN(r != 0);
}

static void k_somFindMethodOk(ppc_cpu *c)
{
    int k = TARGET;
    gaddr r = routine(k, method_of_id(k, R(1)));
    if (!r) {
        char name[128];
        id_string(R(1), name, sizeof name);
        LOGF(LOG_UNIMPL, "SOM: somFindMethodOk: no method %s\n", name);
    }
    if (R(2))
        wr32(R(2), r);
    RETURN(r != 0);
}

static void k_somSupportsMethod(ppc_cpu *c)
{
    int k = TARGET;
    RETURN(routine(k, method_of_id(k, R(1))) != 0);
}

static void k_somGetNumMethods(ppc_cpu *c)
{
    int k = TARGET;
    RETURN(k >= 0 ? classes[k].nslots : 0);
}

static void k_somGetInstanceSize(ppc_cpu *c)
{
    int k = TARGET;
    RETURN(k >= 0 ? classes[k].size : 0);
}

static void k_somGetInstancePartSize(ppc_cpu *c)
{
    int k = TARGET;
    RETURN(k >= 0 ? classes[k].part : 0);
}

/* The class's method table entries in order: the nth's method. */
static uint32_t nth_method(int k, uint32_t n)
{
    if (k < 0)
        return ~0u;
    const som_class *c = &classes[k];
    for (int i = 0; i < c->nanc; i++) {
        const som_class *a = &classes[c->anc[i]];
        if (n < (uint32_t)a->nnames)
            return method_of(c->anc[i], (int)n);
        n -= (uint32_t)a->nnames;
    }
    return ~0u;
}

static void k_somGetMethodIndex(ppc_cpu *c)
{
    int k = TARGET;
    uint32_t m = method_of_id(k, R(1));
    if (k < 0 || m == ~0u)
        RETURN(-1);
    int a = anc_index(&classes[k], (int)(m >> 8));
    RETURN(a >= 0 ? classes[k].anc_slot[a] + (m & 0xFF) : (uint32_t)-1);
}

/* somAddDynamicMethod(self, methodId, descriptor, method, applyStub):
 * not kept (no program in the corpus adds one). */
static void k_somAddDynamicMethod(ppc_cpu *c)
{
    char name[128];
    id_string(R(1), name, sizeof name);
    LOGF(LOG_UNIMPL, "SOM: somAddDynamicMethod %s: dynamic methods are not kept\n", name);
    DONE();
}

static void k_somFindSMethod(ppc_cpu *c)
{
    int k = TARGET;
    RETURN(routine(k, method_of_id(k, R(1))));
}

static void method_name_of(uint32_t m, char *out, size_t n)
{
    out[0] = 0;
    if (m != ~0u && (int)(m >> 8) < nclasses)
        name_at(&classes[m >> 8], (int)(m & 0xFF), out, n);
}

/* somGetMethodDescriptor(self, methodId): an id of "Class::method". */
static void k_somGetMethodDescriptor(ppc_cpu *c)
{
    int k = TARGET;
    uint32_t m = method_of_id(k, R(1));
    if (m == ~0u)
        RETURN(0);
    char cname[64], mname[128], d[200];
    cstr(classes[m >> 8].name, cname, sizeof cname);
    method_name_of(m, mname, sizeof mname);
    snprintf(d, sizeof d, "%s::%s", cname, mname);
    RETURN(id_for(d));
}

/* somGetNthMethodInfo(self, n, &descriptor): the nth method's id. */
static void k_somGetNthMethodInfo(ppc_cpu *c)
{
    uint32_t m = nth_method(TARGET, R(1));
    if (m == ~0u)
        RETURN(0);
    char mname[128];
    method_name_of(m, mname, sizeof mname);
    if (R(2))
        wr32(R(2), id_for(mname));
    RETURN(id_for(mname));
}

static void k_somGetInstanceToken(ppc_cpu *c)
{
    int k = TARGET;
    RETURN(k >= 0 ? classes[k].data_token : 0);
}

/* somMethodData: id, type, descriptor, method token, the routine, the
 * apply stub. */
static bool fill_method_data(int k, uint32_t m, gaddr md)
{
    if (m == ~0u || !md)
        return false;
    char mname[128];
    method_name_of(m, mname, sizeof mname);
    gmemset(md, 0, 24);
    wr32(md, id_for(mname));
    wr32(md + 12, method_token(m));
    wr32(md + 16, routine(k, m));
    return true;
}

static void k_somGetMethodData(ppc_cpu *c)
{
    int k = TARGET;
    RETURN(fill_method_data(k, method_of_id(k, R(1)), R(2)));
}

static void k_somGetNthMethodData(ppc_cpu *c)
{
    int k = TARGET;
    RETURN(fill_method_data(k, nth_method(k, R(1)), R(2)));
}

static void k_somGetMethodToken(ppc_cpu *c)
{
    int k = TARGET;
    uint32_t m = method_of_id(k, R(1));
    RETURN(m == ~0u ? 0 : method_token(m));
}

/* A sequence of class objects (_maximum, _length, _buffer) at seq. */
static void class_sequence(gaddr seq, const int *list, int n)
{
    if (!seq)
        return;
    gaddr buf = n ? som_alloc(4 * (uint32_t)n) : 0;
    for (int i = 0; buf && i < n; i++)
        wr32(buf + 4 * (uint32_t)i, classes[list[i]].object);
    wr32(seq, buf ? (uint32_t)n : 0);
    wr32(seq + 4, buf ? (uint32_t)n : 0);
    wr32(seq + 8, buf);
}

/* somGetParents(&sequence, self) */
static void k_somGetParents(ppc_cpu *c)
{
    int k = class_index(R(1));
    int list[SOM_MAX_PARENTS], n = 0;
    for (int i = 0; k >= 0 && i < classes[k].nparents; i++)
        list[n++] = classes[k].parent[i];
    class_sequence(R(0), list, n);
    RETURN(R(0));
}

/* somGetVersionNumbers(self, &major, &minor) */
static void k_somGetVersionNumbers(ppc_cpu *c)
{
    int k = TARGET;
    if (R(1))
        wr32(R(1), k >= 0 ? (uint32_t)classes[k].major : 0);
    if (R(2))
        wr32(R(2), k >= 0 ? (uint32_t)classes[k].minor : 0);
    DONE();
}

static void k_somAllocate(ppc_cpu *c) { RETURN(tb_NewPtr((int32_t)R(1), false, true)); }

static void k_somDeallocate(ppc_cpu *c)
{
    if (R(1))
        tb_DisposePtr(R(1));
    DONE();
}

static void k_somMakeDynamicClassReference(ppc_cpu *c)
{
    int k = TARGET;
    RETURN(class_ref(k));
}

/* ---- SOMClassMgr ---- */

static int class_of_id(gaddr id)
{
    char name[128];
    id_string(id, name, sizeof name);
    return class_named(name, false);
}

/* somFindClass(self, classId, major, minor): loaded if need be. */
static void m_somFindClass(ppc_cpu *c)
{
    char name[128];
    id_string(R(1), name, sizeof name);
    int k = class_named(name, true);
    RETURN(k >= 0 && version_ok(k, (int32_t)R(2), (int32_t)R(3)) ? classes[k].object : 0);
}

/* somFindClsInFile(self, classId, major, minor, file) */
static void m_somFindClsInFile(ppc_cpu *c)
{
    char name[128], file[256], err[256];
    id_string(R(1), name, sizeof name);
    int k = class_named(name, false);
    if (k < 0 && R(4)) {
        cstr(R(4), file, sizeof file);
        if (cfm_library_load(file, err, sizeof err) >= 0)
            k = class_named(name, false);
    }
    if (k < 0)
        k = class_named(name, true);
    RETURN(k >= 0 && version_ok(k, (int32_t)R(2), (int32_t)R(3)) ? classes[k].object : 0);
}

static void m_somClassFromId(ppc_cpu *c)
{
    int k = class_of_id(R(1));
    RETURN(k >= 0 ? classes[k].object : 0);
}

/* somRegisterClass(self, class): ours are registered as they are built;
 * one of a program's own making is taken as it is. */
static void m_somRegisterClass(ppc_cpu *c) { DONE(); }

/* somUnregisterClass(self, class) */
static void m_somUnregisterClass(ppc_cpu *c)
{
    int k = class_index(R(1));
    if (k >= C_NATIVE)
        unbuild_class(k);
    RETURN(k >= 0 ? 0 : -1);
}

/* somRegisterClassLibrary(self, libraryName, initRoutine) */
static void m_somRegisterClassLibrary(ppc_cpu *c)
{
    c->gpr[3] = c->gpr[4];
    c->gpr[4] = c->gpr[5];
    s_somRegisterClassLibrary(c);
}

/* somJoinAffinityGroup(self, newClass, affinityClass) */
static void m_somJoinAffinityGroup(ppc_cpu *c) { RETURN(class_index(R(1)) >= 0); }

/* somLocateClassFile(self, classId, major, minor): the library named
 * after the class. */
static void m_somLocateClassFile(ppc_cpu *c)
{
    char name[128];
    id_string(R(1), name, sizeof name);
    RETURN(guest_string(name));
}

/* somLoadClassFile(self, classId, major, minor, file) */
static void m_somLoadClassFile(ppc_cpu *c) { m_somFindClsInFile(c); }

static void m_somUnloadClassFile(ppc_cpu *c)
{
    int k = class_index(R(1));
    if (k >= C_NATIVE)
        unbuild_class(k);
    RETURN(0);
}

static void m_somGetInitFunction(ppc_cpu *c) { RETURN(guest_string("SOMInitModule")); }

/* somSubstituteClass(self, oldName, newName): not done (no caller). */
static void m_somSubstituteClass(ppc_cpu *c) { RETURN(-1); }

static void m_get_somRegisteredClasses(ppc_cpu *c)
{
    int list[SOM_MAX_CLASSES], n = 0;
    for (int i = 0; i < nclasses; i++)
        if (classes[i].live)
            list[n++] = i;
    class_sequence(R(0), list, n);
    RETURN(R(0));
}

/* somGetRelatedClasses(self, class): its descendants, a sequence of the
 * caller's own. */
static void m_somGetRelatedClasses(ppc_cpu *c)
{
    int a = class_index(R(1)), list[SOM_MAX_CLASSES], n = 0;
    for (int i = 0; i < nclasses; i++)
        if (classes[i].live && i != a && descends(i, a))
            list[n++] = i;
    gaddr seq = som_alloc(12);
    class_sequence(seq, list, n);
    RETURN(seq);
}

/* somRegisterClassWatcher(self, watcher, ...) and the rest: kept and told
 * nothing (classes don't come and go behind a program's back here). */
static void m_somRegisterClassWatcher(ppc_cpu *c)
{
    for (int i = 0; i < SOM_MAX_WATCHERS; i++)
        if (!watchers[i]) {
            watchers[i] = R(1);
            break;
        }
    RETURN(0);
}

static void m_somUnregisterClassWatcher(ppc_cpu *c)
{
    for (int i = 0; i < SOM_MAX_WATCHERS; i++)
        if (watchers[i] == R(1))
            watchers[i] = 0;
    RETURN(0);
}

/* ---- SOMRegisteredClassList ---- */

/* somNumRegisteredClasses(self, ev) */
static void r_somNumRegisteredClasses(ppc_cpu *c)
{
    int n = 0;
    for (int i = 0; i < nclasses; i++)
        n += classes[i].live;
    RETURN(n);
}

/* somNewIndexedClassReference(self, ev, index) */
static void r_somNewIndexedClassReference(ppc_cpu *c)
{
    int n = (int)R(2);
    for (int i = 0; i < nclasses; i++)
        if (classes[i].live && !n--)
            RETURN(class_ref(i));
    RETURN(0);
}

/* ---- AbstractCMPlugin: a plug-in that adds nothing and does nothing ---- */

static void p_noErr(ppc_cpu *c) { RETURN(0); }

/* ExamineContext(self, ev, context, timeout, commands, &needMoreTime) */
static void p_ExamineContext(ppc_cpu *c)
{
    if (R(5))
        wr8(R(5), 0);
    RETURN(0);
}

/* ---- The runtime's classes ---- */

typedef struct {
    const char *name;
    void (*fn)(ppc_cpu *);
} method_def;

static const method_def object_methods[] = {
    { "somInit", o_somInit }, { "somUninit", o_somInit }, { "somDuplicateReference", o_somDuplicateReference },
    { "somCompareReference", o_somCompareReference }, { "somRelease", o_somRelease }, { "somFree", o_somFree },
    { "somCanDelete", o_somCanDelete }, { "somGetClass", o_somGetClass }, { "somGetClassName", o_somGetClassName },
    { "somGetSize", o_somGetSize }, { "somIsA", o_somIsA }, { "somRespondsTo", o_somRespondsTo },
    { "somIsInstanceOf", o_somIsInstanceOf }, { "somDispatch", o_somDispatch },
    { "somClassDispatch", o_somClassDispatch }, { "somCastObj", o_somCastObj }, { "somResetObj", o_somResetObj },
    { "somDumpSelf", o_somDumpSelf }, { "somPrintSelf", o_somPrintSelf }, { "somDumpSelfInt", o_somDumpSelf },
};

static const method_def class_methods[] = {
    { "somNew", k_somNew }, { "somRenew", k_somRenew }, { "somClassReady", s_nothing },
    { "somGetName", k_somGetName }, { "somDescendedFrom", k_somDescendedFrom },
    { "somCheckVersion", k_somCheckVersion }, { "somFindMethod", k_somFindMethod },
    { "somFindMethodOk", k_somFindMethodOk }, { "somSupportsMethod", k_somSupportsMethod },
    { "somGetNumMethods", k_somGetNumMethods }, { "somGetInstanceSize", k_somGetInstanceSize },
    { "somGetInstancePartSize", k_somGetInstancePartSize }, { "somGetMethodIndex", k_somGetMethodIndex },
    { "somGetNumStaticMethods", k_somGetNumMethods }, { "somAddDynamicMethod", k_somAddDynamicMethod },
    { "somFindSMethod", k_somFindSMethod }, { "somFindSMethodOk", k_somFindSMethod },
    { "somGetMethodDescriptor", k_somGetMethodDescriptor }, { "somGetNthMethodInfo", k_somGetNthMethodInfo },
    { "somNewNoInit", k_somNewNoInit }, { "somRenewNoInit", k_somRenewNoInit },
    { "somGetInstanceToken", k_somGetInstanceToken }, { "somGetMethodData", k_somGetMethodData },
    { "somGetMethodToken", k_somGetMethodToken }, { "somGetParents", k_somGetParents },
    { "somGetVersionNumbers", k_somGetVersionNumbers }, { "somLookupMethod", k_somFindSMethod },
    { "somRenewNoZero", k_somRenewNoZero }, { "somRenewNoInitNoZero", k_somRenewNoInitNoZero },
    { "somAllocate", k_somAllocate }, { "somDeallocate", k_somDeallocate },
    { "somGetNthMethodData", k_somGetNthMethodData },
    { "somMakeDynamicClassReference", k_somMakeDynamicClassReference },
};

static const method_def manager_methods[] = {
    { "somFindClsInFile", m_somFindClsInFile }, { "somFindClass", m_somFindClass },
    { "somClassFromId", m_somClassFromId }, { "somRegisterClass", m_somRegisterClass },
    { "somRegisterClassLibrary", m_somRegisterClassLibrary }, { "somUnregisterClass", m_somUnregisterClass },
    { "somBeginPersistentClasses", s_nothing }, { "somEndPersistentClasses", s_nothing },
    { "somJoinAffinityGroup", m_somJoinAffinityGroup }, { "somLocateClassFile", m_somLocateClassFile },
    { "somLoadClassFile", m_somLoadClassFile }, { "somUnloadClassFile", m_somUnloadClassFile },
    { "somGetInitFunction", m_somGetInitFunction }, { "somMergeInto", s_nothing },
    { "somSubstituteClass", m_somSubstituteClass }, { "_get_somInterfaceRepository", s_zero },
    { "_set_somInterfaceRepository", s_nothing }, { "_get_somRegisteredClasses", m_get_somRegisteredClasses },
    { "somGetRelatedClasses", m_somGetRelatedClasses }, { "somRegisterClassWatcher", m_somRegisterClassWatcher },
    { "somUnregisterClassWatcher", m_somUnregisterClassWatcher }, { "somNotifyClassWatchers", s_zero },
};

static const method_def reglist_methods[] = {
    { "somNewIndexedClassReference", r_somNewIndexedClassReference },
    { "somNumRegisteredClasses", r_somNumRegisteredClasses },
};

static const method_def cmplugin_methods[] = {
    { "Initialize", p_noErr }, { "ExamineContext", p_ExamineContext },
    { "HandleSelection", p_noErr }, { "PostMenuCleanup", p_noErr },
};

static int native_class(const char *name, int parent, const method_def *m, int n, uint32_t part)
{
    int k = new_class_slot();
    som_class *c = &classes[k];
    uint32_t len = 0;
    for (int i = 0; i < n; i++)
        len += (uint32_t)strlen(m[i].name) + 1;
    c->names = som_alloc(len ? len : 1);
    uint32_t at = 0;
    char full[96];
    for (int i = 0; i < n; i++) {
        uint32_t l = (uint32_t)strlen(m[i].name) + 1;
        gput(c->names + at, m[i].name, l);
        at += l;
        snprintf(full, sizeof full, "%s::%s", name, m[i].name);
        c->proc[i] = cfm_native_tvector(m[i].fn, full);
    }
    c->name = guest_string(name);
    c->nnames = (int16_t)n;
    c->part = part;
    c->align = 4;
    c->major = 1;
    if (parent >= 0) {
        c->nparents = 1;
        c->parent[0] = (int8_t)parent;
    }
    c->cds = som_alloc(CD_HEAD + 4 * (uint32_t)n + 0x40);
    c->live = true;
    lay_out(k);
    return k;
}

static void boot(void)
{
    if (booted)
        return;
    booted = true;
    method_code = rd32(cfm_native_tvector(som_method_thunk, "SOM method"));
    data_code = rd32(cfm_native_tvector(som_data_thunk, "SOM data"));
    native_class("SOMObject", -1, object_methods, sizeof object_methods / sizeof object_methods[0], 0);
    native_class("SOMClass", C_OBJECT, class_methods, sizeof class_methods / sizeof class_methods[0], 8);
    native_class("SOMClassMgr", C_OBJECT, manager_methods, sizeof manager_methods / sizeof manager_methods[0], 0);
    native_class("SOMRegisteredClassList", C_OBJECT, reglist_methods,
                 sizeof reglist_methods / sizeof reglist_methods[0], 0);
    native_class("AbstractCMPlugin", C_OBJECT, cmplugin_methods,
                 sizeof cmplugin_methods / sizeof cmplugin_methods[0], 1);
    for (int k = 0; k < C_NATIVE; k++) {
        make_class_object(k);
        fill_class_data(k);
    }
    environment = som_alloc(16);
    manager = new_object(C_CLASSMGR, 0, false, true);
    globals = som_alloc(G_SIZE);
    if (!globals)
        return;
    wr32(globals + G_MAJOR, 2);
    wr32(globals + G_MINOR, 0);
    outchar_default = cfm_native_tvector(s_outchar, "SOMOutCharRoutine");
    wr32(globals + G_OUTCHAR, outchar_default);
    wr32(globals + G_ERROR, cfm_native_tvector(s_error, "SOMError"));
    wr32(globals + G_MALLOC, cfm_native_tvector(s_malloc, "SOMMalloc"));
    wr32(globals + G_CALLOC, cfm_native_tvector(s_calloc, "SOMCalloc"));
    wr32(globals + G_REALLOC, cfm_native_tvector(s_realloc, "SOMRealloc"));
    wr32(globals + G_FREE, cfm_native_tvector(s_free, "SOMFree"));
    wr32(globals + G_LOAD, cfm_native_tvector(s_loadmodule, "SOMLoadModule"));
    wr32(globals + G_DELETE, cfm_native_tvector(s_zero, "SOMDeleteModule"));
    wr32(globals + G_INITNAME, cfm_native_tvector(s_initfuncname, "SOMClassInitFuncName"));
    wr32(globals + G_MGR, manager);
}

/* ---- For the Contextual Menu Manager (cmplugins.c) ---- */

gaddr som_new_object_named(const char *name)
{
    int k = class_named(name, true);
    return k >= C_NATIVE ? new_object(k, 0, true, true) : 0;
}

bool som_is_a_cm_plugin(gaddr obj) { return descends(class_of(obj), C_CMPLUGIN); }

gaddr som_cm_plugin_routine(gaddr obj, int method)
{
    return method >= 0 && method < 4 ? routine(class_of(obj), (uint32_t)C_CMPLUGIN << 8 | (uint32_t)method) : 0;
}

void som_free_object(gaddr obj) { free_object(obj); }

/* ---- Exports ---- */

static const ppc_export som_exports[] = {
    { "somNewObjectInstance", s_somNewObjectInstance }, { "somNewObjectByName", s_somNewObjectByName },
    { "somNewObjectById", s_somNewObjectById }, { "somGetStaticClassReference", s_somGetStaticClassReference },
    { "somGetDynamicClassReference", s_somGetDynamicClassReference },
    { "somReleaseObjectReference", s_somReleaseObjectReference }, { "somNewClassByTT", s_somNewClassByTT },
    { "somKillClassByTT", s_somKillClassByTT }, { "somRegisterClassLibrary", s_somRegisterClassLibrary },
    { "somGetInstSizeAndStaticClassRef", s_somGetInstSizeAndStaticClassRef },
    { "somInitInstanceAndFreeClassReference", s_somInitInstanceAndFreeClassReference },
    { "somDestructAutoObject", s_somDestructAutoObject },
    { "somGetClassManagerReference", s_somGetClassManagerReference }, { "somResolve", s_somResolve },
    { "somClassResolve", s_somClassResolve }, { "somParentNumResolve", s_somParentNumResolve },
    { "somResolveByName", s_somResolveByName }, { "somResolveById", s_somResolveById },
    { "somDataResolve", s_somDataResolve }, { "somDataResolveChk", s_somDataResolveChk },
    { "somIsObj", s_somIsObj }, { "somTestCls", s_somTestCls }, { "somTestClsTT", s_somTestClsTT },
    { "somTest", s_somTest }, { "somAssert", s_somTest }, { "somCheckArgs", s_somCheckArgs },
    { "somPrintf", s_somPrintf }, { "somVprintf", s_somVprintf }, { "somLPrintf", s_somLPrintf },
    { "somPrefixLevel", s_somPrefixLevel }, { "somSetOutChar", s_somSetOutChar },
    { "somGetGlobalEnvironment", s_somGetGlobalEnvironment }, { "somEnvironmentNew", s_somEnvironmentNew },
    { "somEnvironmentEnd", s_somEnvironmentEnd }, { "somExceptionId", s_somExceptionId },
    { "somExceptionValue", s_somExceptionValue }, { "somExceptionFree", s_somExceptionFree },
    { "somSetException", s_somSetException }, { "somIdFromString", s_somIdFromString },
    { "somStringFromId", s_somStringFromId }, { "somMakeStringFromId", s_somMakeStringFromId },
    { "somCheckId", s_somCheckId }, { "somCompareIds", s_somCompareIds }, { "somRegisterId", s_somRegisterId },
    { "somUniqueKey", s_somUniqueKey }, { "somTotalRegIds", s_somTotalRegIds },
    { "somSetExpectedIds", s_nothing }, { "somBeginPersistentIds", s_nothing },
    { "somEndPersistentIds", s_nothing }, { "somFreeKernelId", s_nothing },
    { "somConvertAndFreeKernelId", s_somStringFromId }, { "somApply", s_somApply },
    { "SOMGetClassDebugInfo", s_SOMGetClassDebugInfo }, { "_somGetRdStub", s_somGetRdStub },
    { "va_SOMObject_somDispatch", o_va_somDispatch }, { "va_SOMObject_somClassDispatch", o_va_somClassDispatch },
};

void (*som_export_fn(const char *name))(ppc_cpu *)
{
    if (!(name[0] == 's' && name[1] == 'o' && name[2] == 'm') && strncmp(name, "SOM", 3) && name[0] != '_' &&
        name[0] != 'v')
        return NULL;
    for (unsigned i = 0; i < sizeof som_exports / sizeof som_exports[0]; i++)
        if (!strcmp(som_exports[i].name, name))
            return som_exports[i].fn;
    return NULL;
}

static const struct {
    const char *name;
    int cls;    /* a class's ClassData, or */
    int global; /* one of the variables */
} som_data[] = {
    { "SOMObjectClassData", C_OBJECT, -1 }, { "SOMClassClassData", C_CLASS, -1 },
    { "SOMClassMgrClassData", C_CLASSMGR, -1 }, { "SOMRegisteredClassListClassData", C_REGLIST, -1 },
    { "AbstractCMPluginClassData", C_CMPLUGIN, -1 },
    { "SOM_MajorVersion", -1, G_MAJOR }, { "SOM_MinorVersion", -1, G_MINOR },
    { "SOM_TraceLevel", -1, G_TRACE }, { "SOM_WarnLevel", -1, G_WARN }, { "SOM_AssertLevel", -1, G_ASSERT },
    { "SOMOutCharRoutine", -1, G_OUTCHAR }, { "SOMError", -1, G_ERROR }, { "SOMMalloc", -1, G_MALLOC },
    { "SOMCalloc", -1, G_CALLOC }, { "SOMRealloc", -1, G_REALLOC }, { "SOMFree", -1, G_FREE },
    { "SOMLoadModule", -1, G_LOAD }, { "SOMDeleteModule", -1, G_DELETE },
    { "SOMClassInitFuncName", -1, G_INITNAME }, { "SOMClassMgrObject", -1, G_MGR },
};

bool som_data_known(const char *name)
{
    for (unsigned i = 0; i < sizeof som_data / sizeof som_data[0]; i++)
        if (!strcmp(som_data[i].name, name))
            return true;
    return false;
}

gaddr som_data_export(const char *name)
{
    for (unsigned i = 0; i < sizeof som_data / sizeof som_data[0]; i++)
        if (!strcmp(som_data[i].name, name)) {
            boot();
            if (som_data[i].cls >= 0)
                return classes[som_data[i].cls].cds;
            return globals ? globals + (uint32_t)som_data[i].global : 0;
        }
    return 0;
}
