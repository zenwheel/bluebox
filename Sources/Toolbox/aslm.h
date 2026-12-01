/*
 * The Apple Shared Library Manager (aslm.c, the 68k side and the
 * libraries; aslm_ppc.c, the PowerPC side; aslm_root.c, the root's own
 * classes and functions).
 */
#ifndef ASLM_H
#define ASLM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "mem.h"

enum {
    /* MacLinkPlus 9.0's 68k translators: 83 files of more than 100
     * libraries (the DataViz Translation Mgr. alone has a dozen). */
    ASLM_MAX_LIBS = 256,
    ASLM_MAX_SETS = 1536,
    ASLM_MAX_SEGS = 32,
    ASLM_MAX_PARENTS = 4,
    ASLM_ID_LEN = 80,
    ASLM_VT_SLOTS = 96,
};

/* The global's fields (aslm.c's header comment). */
enum {
    ASLM_GLOBAL_SIZE = 0xD8,
    ASLM_G_CLIENT = 0x0C,   /* the client being called for (0: the program) */
    ASLM_G_ROOT = 0x10,     /* the root TLibraryManager */
    ASLM_G_COUNT = 0x3C,    /* the PowerPC glue's count */
    ASLM_G_LOADER = 0x64,   /* LoadLibraryManager's 68k routine */
};
/* A stub's kind, and the global's place of its dispatcher: a class's
 * destructor, a constructor (its place in the export table), a virtual
 * method (its vtable slot), a function set's function (from 1), a class's
 * other method (its place in the export table's +0 list, from 0). */
enum { ASLM_K_DTOR, ASLM_K_CTOR, ASLM_K_VIRTUAL, ASLM_K_FUNCTION, ASLM_K_METHOD, ASLM_KINDS };
static const uint32_t aslm_dispatch_at[ASLM_KINDS] = { 0x78, 0x7C, 0x80, 0x88, 0x84 };

/* An ID record (a TClassID or TFunctionSetID as the glue lays it out). */
enum { ASLM_IDREC_VERSION = 12, ASLM_IDREC_MIN = 14, ASLM_IDREC_ID = 16 };

/* A TLibraryManager of ours: the vtable at 0, the client's default pool
 * at 4 and $C (the glue's operator new reads $C, GetCurrentClient's
 * callers 4), its data array at $18, its exception frames at $20, its
 * InitLibraryManager calls at $30, whether in system mode at $34. */
enum {
    ASLM_MGR_SIZE = 0x40,
    ASLM_MGR_POOL = 0x0C,
    ASLM_MGR_POOL2 = 0x04,
    ASLM_MGR_DATA = 0x18, /* the client's data array (SetClientData), as Apple's */
    ASLM_MGR_FRAMES = 0x20,
    ASLM_MGR_USERS = 0x30,
    ASLM_MGR_MODE = 0x34, /* in system mode */
};

/* A library's record (what its entry 1 gets): the manager at $14. */
enum { ASLM_LIBREC_SIZE = 0x40, ASLM_LIBREC_MGR = 0x14, ASLM_LIBREC_A5 = 0x20 };

/* A set's flags in its 'libr'. */
enum { ASLM_NEWOBJECT = 0x2, ASLM_FUNCTION_SET = 0x4, ASLM_CLASS = 0x100 };

/* The cookie a set's initProc gets, to give back with its table. */
#define ASLM_COOKIE(si) ((uint32_t)(si) + 1)
#define ASLM_COOKIE_SET(c) ((int)(c) - 1)

/* Errors (LibraryManager.h's): the class or function set not there, a
 * class not derived from the one asked for, an object no registered
 * class made, no memory for it, the manager not loaded (the glue's own),
 * a class NewObject may not make (Apple's 2.0 manager's answer). */
enum {
    ASLM_ERR_NOT_FOUND = -3120,
    ASLM_ERR_NOT_RELATED = -3123,
    ASLM_ERR_NOT_OBJECT = -3124,
    ASLM_ERR_NO_MEMORY = -3126,
    ASLM_ERR_NOT_LOADED = -3132,
    ASLM_ERR_NOT_NEWOBJECT = -3167,
};

typedef struct {
    char id[ASLM_ID_LEN]; /* "OTLib$Proxy,0.4" */
    char path[1024];      /* its file */
    int16_t rid;          /* its 'libr' */
    uint32_t code_type;   /* its code's resource type */
    uint16_t version, flags;
    uint32_t heap;
    bool ppc;             /* a 'Libr': a PowerPC fragment */
    bool loaded, failed;
    gaddr world, a5, record, entry, exports;
    uint32_t below, above;
    gaddr seg[ASLM_MAX_SEGS];
    uint32_t seglen[ASLM_MAX_SEGS];
    int nseg;
    int conn;             /* a PowerPC library's connection (cfm.c) */
} aslm_lib;

typedef struct {
    char id[ASLM_ID_LEN];
    uint32_t flags;
    uint16_t version, min_version;
    int lib;              /* the library that exports it */
    bool ppc;
    char parents[ASLM_MAX_PARENTS][ASLM_ID_LEN];
    int nparents;
    gaddr init_proc;      /* the library's routine that gives the export table */
    gaddr rec;            /* the library's ID record for it */
    gaddr exports;        /* its table: names (or 0), then the routines */
    uint32_t nexports;
    gaddr counter;        /* a class's instance count block */
    gaddr vtable;         /* a class's vtable (its virtual methods) */
    gaddr methods;        /* its other exported methods, and how many */
    uint32_t nmethods;
} aslm_set;

extern aslm_lib aslm_libs[ASLM_MAX_LIBS];
extern int aslm_nlibs;
extern aslm_set aslm_sets[ASLM_MAX_SETS];
extern int aslm_nsets;
extern int aslm_loading;  /* the library whose exports are being given */
extern int aslm_clients;  /* InitLibraryManager's callers not cleaned up */

/* aslm.c */
void aslm_scan(void);
void aslm_register_file(const char *path);
int16_t aslm_register_path(const char *path, bool add);
bool aslm_id_matches(const aslm_set *S, const char *id);
void aslm_register_libr(const char *path, const uint8_t *r, size_t len, int16_t rid, bool ppc);
int aslm_find_set(const char *id);
bool aslm_load_lib(int li);
bool aslm_set_ready(int si);
gaddr aslm_set_routine(int si, int index);
gaddr aslm_set_routine_named(int si, const char *name);
gaddr aslm_new_export_list(uint32_t count);
void aslm_add_export(gaddr init_proc, gaddr idrec);
void aslm_set_exports(uint32_t cookie, gaddr table);
void aslm_set_class_exports(uint32_t cookie, gaddr vtable, gaddr table, gaddr parent, int32_t size, uint32_t flags);
void aslm_free_lib68(aslm_lib *L);
gaddr aslm_class_routine(int si, int kind, int index);
gaddr aslm_class_counter(int si);
gaddr aslm_resolve68(const char *id, uint16_t version, int kind, int index, int *set_out);
/* A 68k stub's call to the dispatcher of a kind (0-3, as aslm_dispatch_at). */
struct cpu68k;
void aslm_dispatch68(struct cpu68k *c, int kind);
gaddr aslm_root68(void);
/* What a 68k library's record holds at $14: the object its code gives its exports to. */
gaddr aslm_library_side68(void);
gaddr aslm_global68(void);
uint32_t aslm_call68(gaddr code, int n, const uint32_t *args);
void aslm_cstr(gaddr p, char *out, size_t outsize);

/* aslm_root.c: the root's function set ("!$fset") and classes (TDynamic
 * "!$dyna", TStandardPool "!$stdp", TPoolNotifier "!$plnt"), for each
 * ISA: a routine (68k code, or a PowerPC transition vector), 0 if not ours. */
gaddr aslm_root_routine68(const char *id, int index);
gaddr aslm_root_routine_ppc(const char *id, int index);
bool aslm_root_has(const char *id);
void aslm_root_reset(void);
/* The client calls are made for: the last to call InitLibraryManager. */
void aslm_set_current_client(gaddr lm);
gaddr aslm_current_client(void);

/* aslm_root.c, for the class registry: a root class's vtable ("!$dyna",
 * "!$stdp", "!$plnt"), a new TStandardPool, a client's default pool, room
 * from a pool (ours or a program's). */
gaddr aslm_root_vtable(const char *id, bool ppc);
gaddr aslm_new_standard_pool(bool ppc);
gaddr aslm_client_pool(gaddr client, bool ppc);
gaddr aslm_pool_allocate(gaddr pool, uint32_t size, bool ppc);

/* aslm_coll.c: the root's other classes (collections, iterators,
 * operations, notifiers, schedulers and the rest, by ID "!$...").
 * aslm_root_export is either file's routine for a stub of a kind. */
gaddr aslm_root_export(const char *id, int kind, int index, bool ppc);
gaddr aslm_root_export_old(const char *id, int kind, int index, bool ppc);
bool aslm_rootc_has(const char *id);
const char *aslm_rootc_parent(const char *id);
int32_t aslm_rootc_size(const char *id, bool ppc);
gaddr aslm_rootc_vtable(const char *id, bool ppc);
gaddr aslm_rootc_record(const char *id, bool ppc);
const char *aslm_rootc_class_of(gaddr obj, bool ppc);
gaddr aslm_rootc_routine(const char *id, int kind, int index, bool ppc);
gaddr aslm_rootc_new(const char *id, gaddr pool, bool ppc);
bool aslm_rootc_derived(const char *id, const char *base);
void aslm_rootc_reset(void);
uint32_t aslm_dynamic_method(int slot, const uint32_t *a, bool ppc);

/* aslm_class.c: TLibraryManager's methods by class ID, class records,
 * clients' uses of libraries and unloading. */
void aslm_class_reset(void);
uint32_t aslm_class_flags(int si);
int aslm_find_set_isa(const char *id, bool ppc);
void aslm_class_exports(int si, gaddr vtable, gaddr table, gaddr parent, int32_t size, uint32_t flags);
gaddr aslm_class_record(gaddr idrec, bool load, bool ppc);
bool aslm_client_method(int slot, const uint32_t *a, bool ppc, uint32_t *result);
gaddr aslm_new_object(gaddr client, const char *id, gaddr err, gaddr pool, bool ppc);
gaddr aslm_cast_object(gaddr obj, const char *id, gaddr err, bool ppc);
gaddr aslm_get_class_info(const char *id, gaddr err, bool ppc);
int16_t aslm_verify_class(const char *id, const char *parent, bool ppc);
int16_t aslm_client_load(gaddr client, const char *id, bool ppc);
int16_t aslm_client_unload(gaddr client, const char *id, bool ppc);
bool aslm_is_loaded(const char *id, bool ppc);
void aslm_note_bound(gaddr rec, int si, gaddr client);
void aslm_client_gone(gaddr client);
void aslm_pin_lib(int lib);
void aslm_unload_lib(int lib);
bool aslm_is_class_info(gaddr ci);

/* aslm_ppc.c */
bool aslm_load_lib_ppc(int li);
gaddr aslm_resolve_ppc(const char *id, uint16_t version, int kind, int index, int *set_out);
gaddr aslm_ppc_global(void);
gaddr aslm_ppc_global_var(void); /* SLMGlobal's __gSLMGlobal */
void aslm_ppc_reset(void);

bool aslm_load_set68(const char *id);
/* Whether an address is in a 68k library's code (its routines are 68k
 * whatever the program is). */
bool aslm_is_code68(gaddr a);

/* Open Transport's 68k sets (ot_68k.c): a function's routine, and
 * whether a set is one of them. */
gaddr ot_68k_routine(const char *id, int index);
bool ot_68k_has_set(const char *id);

#endif
