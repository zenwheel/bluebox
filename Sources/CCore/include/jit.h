/*
 * What the JITs share: host memory for translated code (writable or
 * executable, never both at once), and the persistent translation cache.
 *
 * Executable memory: on macOS one MAP_JIT region, switched between writing
 * and running per thread (pthread_jit_write_protect_np); elsewhere an
 * ordinary mapping whose pages written are switched with mprotect (only
 * those: switching the whole region costs a real processor a walk of its
 * page tables, and makes Rosetta, running an x86-64 Linux in a container
 * on a Mac, translate all of it again).  Writes are bracketed by
 * jit_code_write_begin and jit_code_write_end, which also makes the
 * instruction cache see them.
 *
 * The translation cache keeps blocks on disk between runs, found by what
 * they were translated from rather than where: a record holds a hash of
 * its guest code (the key), those bytes themselves, its length in guest
 * instructions, the host code, and where in the host code the block's own
 * address went (the pc stored at exits, branch targets, return addresses:
 * each a movz/movk pair, rewritten for the address the block is found at).
 * So a block is used wherever its code is loaded this time (a fragment or
 * code resource in another place, the application moved), but only when
 * the guest bytes there are the same, and those its translation looked at
 * beyond itself hash the same too.  Which host words hold the address is
 * found by comparing two translations of the same code at different
 * addresses: a record is first kept unchecked, for its own address only,
 * and when its code is found elsewhere the translation made there is
 * compared with it (jit_remember); ahead-of-time translation makes the
 * second one at once, as if the block were elsewhere.  A block whose code
 * changes otherwise with its address is kept for that address only.  A
 * file is only read by the translator build that wrote it.
 */
#ifndef CCORE_JIT_H
#define CCORE_JIT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ------------------------------------------------------------------ */
/* Executable memory */

typedef struct jit_code {
    uint8_t *base;
    size_t size;
    size_t used;
} jit_code;

bool jit_code_init(jit_code *j, size_t size);
/* Room for n bytes (aligned to 4), or NULL when full. */
void *jit_code_alloc(jit_code *j, size_t n);
/* About to write [p, p+n); done: back to executable, instruction cache
 * flushed. */
void jit_code_write_begin(jit_code *j, void *p, size_t n);
void jit_code_write_end(jit_code *j, void *p, size_t n);

/* ------------------------------------------------------------------ */
/* Hashing */

static inline uint64_t jit_hash(const void *data, size_t n, uint64_t seed)
{
    const uint8_t *p = data;
    uint64_t h = 0xcbf29ce484222325ull ^ seed;
    for (size_t i = 0; i < n; i++)
        h = (h ^ p[i]) * 0x100000001b3ull;
    return h ^ (h >> 29);
}

/* ------------------------------------------------------------------ */
/* The persistent translation cache */

typedef struct jit_cache_rec {
    uint64_t key;       /* hash of the guest code (jit_code_key) */
    uint32_t pc;        /* the guest address it was translated at */
    uint32_t ninsn;     /* guest instructions */
    uint32_t guest_len; /* bytes of guest code */
    uint32_t flags;     /* JIT_REC_FIXED */
    uint32_t body_len;  /* bytes of body */
    const uint8_t *guest; /* the guest code it was translated from */
    const uint8_t *body;  /* host code and its trailer (jit.c) */
} jit_cache_rec;

/* A translation whose code depends on its address other than through the
 * relocations recorded: used only at that address.  Unchecked: not yet
 * compared with a translation of the same code elsewhere, so used only at
 * its address until it is (jit.c). */
enum { JIT_REC_FIXED = 1, JIT_REC_UNCHECKED = 2 };

typedef struct jit_cache jit_cache;

/* Open (and read) dir/name, creating dir as needed.  `build` identifies the
 * translator: records written by another build are ignored.  NULL when the
 * cache can't be used (the JIT then translates everything itself). */
jit_cache *jit_cache_open(const char *dir, const char *name, uint64_t build);
/* The records with this key, newest first: the one after `prev` (NULL:
 * the first), or NULL. */
const jit_cache_rec *jit_cache_next(jit_cache *c, uint64_t key, const jit_cache_rec *prev);
/* Add a record (appended to the file at once; its guest and body copied). */
void jit_cache_add(jit_cache *c, const jit_cache_rec *r);
/* Records read and added, bytes in the file. */
void jit_cache_counts(const jit_cache *c, uint64_t *records, uint64_t *bytes);
void jit_cache_close(jit_cache *c);

/* ------------------------------------------------------------------ */
/* The block engine both translators use (arm64 and x86-64 hosts; on
 * x86-64 the arm64 code below is lowered as each block is installed,
 * jit_x64.h)
 *
 * An engine holds one translator's blocks: their host code in a buffer of
 * its own, a table from guest address to block, the code map regions each
 * was translated from (so stores there drop them), the table translated
 * code looks indirect branches up in, and the persistent cache.
 *
 * Translated code runs with:
 *   x19  the guest CPU structure      x20  the guest memory arena
 *   x21  the engine's jit_ctx         x22  the instruction budget left
 *   x23  the code map
 * entered through jit_enter, and leaves by branching to ctx.exit with x1
 * the exit stub to chain (or 0).  A block starts with the budget check
 * (subs x22, x22, #n; b.lt over) and has a dead path (pc stored, exit)
 * that kill() points its entry at.
 *
 * Pinned registers: the translator names guest state that lives in host
 * registers for the whole of a run, across blocks and the chained and
 * looked-up jumps between them (jit_pin: a 32-bit guest register in a w
 * register; eight bytes of the CPU structure in an x register, two 32-bit
 * guest registers packed low and high, for registers written less often
 * (a write to half of one waits for the other); or a double in a d
 * register).  jit_enter loads them all; ctx.exit stores
 * them all, so the dispatcher, the interpreter and anything after a run
 * see the structure exact; and every helper call goes through ctx.sync,
 * which stores them before the call and loads them after (a helper may
 * read or change the structure: ppc_execute, cpu_execute_at, the store
 * watch, the devices).  Between those points the structure's copy is
 * stale and translated code uses the host registers only. */

enum { JIT_FAST_BITS = 14, JIT_MAX_HELPERS = 16, JIT_MAX_DEPS = 2, JIT_MAX_PINS = 40 };

enum { JIT_PIN_X, JIT_PIN_D, JIT_PIN_W };
typedef struct jit_pin {
    uint8_t host;            /* register number */
    uint8_t kind;            /* JIT_PIN_X, _D (8 bytes) or _W (4) */
    uint16_t off;            /* where it is in the CPU structure (aligned) */
} jit_pin;

/* Guest code a translation depends on besides its own (what a 68k block
 * found its successors read, say): stores there drop the block too. */
typedef struct jit_dep {
    uint32_t lo, len;
} jit_dep;

typedef struct jit_fast {
    uint32_t pc;
    uint32_t pad;
    uint32_t *entry;
} jit_fast;

typedef struct jit_ctx {
    void *exit;              /* the exit routine */
    void *sync;              /* calls x16 with the pinned registers stored, then loads them */
    uint8_t *mem;            /* g_mem */
    uint8_t *map;            /* g_code_map */
    const uint8_t *hw;       /* g_hw_map (the 68k's device windows) */
    uint32_t watch_lo, watch_len;
    uint32_t *last_stub;     /* the exit stub that left last, or NULL */
    jit_fast *fast;          /* indirect-branch table */
    uint32_t keep[4];        /* values kept across a helper call */
    uint32_t killed;         /* a block was dropped since entry (a store
                                into code: the running block may be stale) */
    /* The budget as it stands at the instruction calling a helper (the
     * block's later instructions added back), so the helper can tell the
     * instruction count to the clock: a device or the interpreter asked
     * mid-block sees the time the interpreter would have. */
    int64_t budget_at;
    /* The blocks a 68020 or 68030 entered last, (pc, bytes) each, the
     * instruction cache's recent fetches (m68k_jit.c). */
    uint32_t ring_at;
    uint32_t ring[2 * 32];
    void *helper[JIT_MAX_HELPERS]; /* the translator's */
#if defined(__x86_64__)
    /* The x86-64 back end's (jit_x64.h): the homes of the arm64 registers
     * no host register or pinned place holds (the vector ones 16 bytes,
     * aligned for SSE's memory operands), the xmm registers a vector
     * instruction's lowering borrows, kept meanwhile, the flags images
     * msr loads, and the flags put aside while instructions that change
     * x86's run. */
    uint64_t x64_r[32];
    _Alignas(16) uint64_t x64_f[32][2];
    _Alignas(16) uint64_t x64_vkeep[8][2];
    _Alignas(16) uint64_t x64_vk[2][2]; /* pshufb's byte reversals in halfwords, words */
    uint64_t x64_nzcv[16];
    uint64_t x64_saved;
    uint16_t x64_ahf[16]; /* sahf's flags (and V) for each NZCV */
#endif
} jit_ctx;

typedef struct jit_block jit_block;
typedef struct jit_region_link {
    uint32_t region;
    jit_block *b;
    struct jit_region_link *next;
} jit_region_link;

struct jit_block {
    uint32_t pc;
    uint32_t ninsn;          /* 0: a marker, the interpreter runs what is here */
    uint32_t len;            /* bytes of guest code */
    uint32_t *entry;
    uint32_t *dead;
    bool live;
    jit_block *next;
    jit_dep deps[JIT_MAX_DEPS];
    int ndeps;
    jit_region_link links[3 * (1 + JIT_MAX_DEPS)];
    int nlinks;
};

typedef struct jit_engine {
    int map_bit;             /* CODE_PPC or CODE_68K */
    int align_shift;         /* guest instructions are 1 << this aligned */
    bool ready;
    jit_code code;
    size_t code_start;
    uint64_t (*enter)(void *cpu, jit_ctx *x, int64_t budget, uint32_t *entry);
    jit_ctx ctx;
    jit_fast fast[1 << JIT_FAST_BITS];
    jit_block *pcs[1 << 16];
    jit_region_link *regions[1 << 16];
    jit_block **pool;
    size_t npool, cappool;
    uint64_t generation;     /* flushes so far */
    jit_cache *cache;
    char cache_dir[1024], cache_name[256];
    bool cache_tried;
    uint64_t build;          /* the translator's identity, for the cache */
    uint64_t invalidated, flushes, chained;
    /* The address bus's mask (a 68k's 24-bit mode; 0: all 32 bits).
     * Blocks are found by the processor's pc, flags and all, but the code
     * they hold is where the bus puts it, and stores there kill them. */
    uint32_t addr_mask;
    /* Guest state kept in host registers (set before jit_engine_init). */
    jit_pin pins[JIT_MAX_PINS];
    int npins;
    /* The cache's second translation of a block (jit_remember): the
     * translator's own translate, run with `shadow` set, whose result
     * jit_install keeps here rather than installing. */
    jit_block *(*translate)(uint32_t pc);
    bool shadow, shadow_got;
    uint32_t *shadow_code;
    uint32_t shadow_cap, shadow_nwords, shadow_dead_at, shadow_ninsn, shadow_len;
    jit_dep shadow_deps[JIT_MAX_DEPS];
    int shadow_ndeps;
    /* Find relocations as a block is stored (ahead-of-time translation),
     * rather than when it is first found elsewhere. */
    bool relocate_now;
    /* An unchecked record of the same code elsewhere, found by the last
     * jit_from_cache at pending_pc: compared with the translation made. */
    const jit_cache_rec *pending;
    uint32_t pending_pc;
    uint64_t cache_moved;    /* blocks from the cache found at another address */
    uint64_t cache_fixed;    /* translations kept for their address only */
#if defined(__x86_64__)
    /* The x86-64 back end's (jit_x64.h): the arm64 registers to give host
     * registers, busiest first (set before jit_engine_init; none: x0, x1,
     * x2, x9, x10), each register's home, and blocks left to the
     * interpreter because the lowering didn't know something in them. */
    uint8_t x64_nhot;
    uint8_t x64_hot[8];
    struct jit_x64_home {
        int8_t reg;          /* an x86 register, or -1: memory */
        int8_t base;         /* memory: the x86 register it is relative to */
        uint8_t size;        /* memory: 4 (a pinned guest word) or 8 */
        int32_t disp;
    } x64_gp[32], x64_fp[32];
    uint64_t x64_unlowered;
#endif
} jit_engine;

/* Translated code stores each guest instruction's address (op_pc) before
 * a store it makes, so the store watch can name it (heapwatch.c); the
 * persistent cache is not used meanwhile.  Read as blocks are translated. */
extern bool g_jit_store_pcs;

/* Set up an engine (once; false if there is no executable memory). */
bool jit_engine_init(jit_engine *e, int map_bit, int align_shift, size_t code_size);
jit_block *jit_lookup(jit_engine *e, uint32_t pc);
/* A block from host code (copied into the engine's buffer, flushing it
 * when full): ninsn guest instructions in len bytes at pc; dead_at the
 * word offset of its dead path; deps the other guest code it relies on. */
jit_block *jit_install(jit_engine *e, uint32_t pc, uint32_t ninsn, uint32_t len, const uint32_t *code,
                       uint32_t nwords, uint32_t dead_at, const jit_dep *deps, int ndeps);
/* A marker: nothing translated at pc (len bytes looked at). */
jit_block *jit_marker(jit_engine *e, uint32_t pc, uint32_t len);
/* Whether the code at pc has been written over again and again since it
 * was translated (code that changes itself as it runs): left to the
 * interpreter, a marker in its place. */
bool jit_churning(const jit_engine *e, uint32_t pc);
void jit_churn_watch(bool on);
/* Whether pc is inside a translated block, past its start (where a run's
 * slice began, say: no other run would start a block there). */
bool jit_inside(jit_engine *e, uint32_t pc);
void jit_flush(jit_engine *e);
/* Point the exit stub that just left (if any) at n's entry. */
void jit_chain(jit_engine *e, jit_block *n, uint64_t generation);
/* Run translated code from entry; returns the budget left. */
static inline uint64_t jit_enter(jit_engine *e, void *cpu, int64_t budget, uint32_t *entry)
{
    return e->enter(cpu, &e->ctx, budget, entry);
}
/* Persistent cache: where (dir NULL: none); the block of len bytes at pc
 * from it, if a record has those same guest bytes, what its translation
 * looked at beyond them still hashes the same, and it can be put at pc
 * (seed mixed in: what else the translation was made for). */
void jit_engine_cache(jit_engine *e, const char *dir, const char *name);
jit_block *jit_from_cache(jit_engine *e, uint32_t pc, uint32_t len, uint64_t seed);
/* Record a translation in the cache: its code, its dead path's offset and
 * its dependencies, with the relocations found by comparing it with the
 * same code's record from elsewhere (or with a second translation, when
 * relocate_now); otherwise unchecked. */
void jit_remember(jit_engine *e, uint32_t pc, uint32_t ninsn, uint32_t len, uint64_t seed, const uint32_t *code,
                  uint32_t nwords, uint32_t dead_at, const jit_dep *deps, int ndeps);
/* Records in the engine's cache file and its size (0 without one). */
void jit_engine_cache_counts(jit_engine *e, uint64_t *records, uint64_t *bytes);

#endif
