/*
 * 68000, 68020, 68030 and 68040 interpreter (user and supervisor mode, no
 * MMU), with the 68881/68882 or the 68040's FPU.
 *
 * The models differ as the chips did: the 68000 has only its own
 * instructions and addressing modes, takes an address error for a word or
 * long at an odd address (with its 7-word frame), has MOVE from SR
 * unprivileged and pushes no format word; the 68020 and 68030 have
 * instruction caches that a program's own stores don't update, so code it
 * changes without flushing runs as it did there; the 68040 has MOVE16 and
 * its own FPU.
 *
 * Special opcodes:
 *   0xAxxx            A-line: handed to the aline hook (the trap dispatcher).
 *   0x71FF nnnn       NATIVE: calls the native hook with index nnnn.  This is
 *                     an invalid MOVEQ encoding, so it never occurs in real code.
 */
#ifndef M68K_H
#define M68K_H

#include <stdbool.h>
#include <stdint.h>

#include "mem.h"

#define CPU_NATIVE_OP 0x71FFu

typedef struct cpu68k cpu68k;

struct cpu68k {
    uint32_t d[8];
    uint32_t a[8];       /* a[7] is the active stack pointer */
    uint32_t pc;
    uint16_t sr;         /* full status register, CCR in the low byte */
    uint32_t usp, isp;   /* inactive stack pointers */
    uint32_t vbr, sfc, dfc, cacr, caar;
    uint32_t addr_mask;  /* 0xFFFFFFFF (32-bit mode) or 0x00FFFFFF */
    int model;           /* 68000, 68020 (the default), 68030 or 68040 */
    int fpu;             /* 0 (none), 68881, 68882 or 68040 (its own) */
    /* Floating point, kept as doubles (53-bit precision). */
    double fp[8];
    uint32_t fpcr, fpsr, fpiar;

    uint32_t op_pc;      /* address of the instruction being executed */
    uint16_t op;         /* its first word */
    int last_vector;     /* the exception taken last (a 68000's frame doesn't say) */
    void *fault;         /* where a 68000 address error unwinds to (cpu_step's) */
    /* The 68020's and 68030's instruction cache: 16 lines of 16 bytes
     * (the 68020's 64 longs are lines of one long), a tag per line and a
     * valid bit per long, filled from what the CPU fetches; NULL when the
     * model has none to model. */
    struct cpu_icache *icache;
    bool strict;         /* a 68000 or a cache: the interpreter's slower paths */
    uint32_t odd_mask;   /* 1 on a 68000: the address bit that faults */
    uint64_t icount;     /* instructions executed */
    uint64_t cycles;     /* a 68000's clock cycles, its bus's and its own (its timing) */
    uint64_t timed;      /* the instructions those are for (the rest of icount is time passed) */
    bool stopped;        /* STOP executed */
    bool halted;         /* emulation must stop; see halt_reason */
    char halt_reason[160];

    /* Hooks. aline: pc already points past the A-line word.  native: pc
     * points past the index word.  Both may change any state. */
    void (*aline)(cpu68k *c, uint16_t op);
    void (*native)(cpu68k *c, uint16_t index);
    /* Called before every instruction when non-NULL (tracing). */
    void (*trace)(cpu68k *c);
    void *user;
};

enum { SR_C = 1, SR_V = 2, SR_Z = 4, SR_N = 8, SR_X = 16, SR_S = 0x2000, SR_T = 0x8000 };

void cpu_init(cpu68k *c);
/* Run until halted or `max` instructions have executed. Returns executed count. */
uint64_t cpu_run(cpu68k *c, uint64_t max);
/* Execute one instruction. */
void cpu_step(cpu68k *c);
/* Execute the instruction at pc without counting it (the JIT's way to run
 * one it doesn't translate). */
void cpu_execute_at(cpu68k *c, uint32_t pc);
void cpu_set_sr(cpu68k *c, uint16_t sr);
/* Take exception `vector` with the given return PC (format 0 frame; the
 * 68000's has no format word). */
void cpu_exception(cpu68k *c, int vector, uint32_t return_pc);
/* Set the model and FPU (after cpu_init): the caches and frames follow. */
void cpu_set_model(cpu68k *c, int model, int fpu);
/* The instruction cache forgets [addr, addr + len) (all of it when len is
 * 0), as FlushInstructionCache, CACR's clear bits and the Toolbox's own
 * stores into code make it. */
void cpu_icache_flush(cpu68k *c, uint32_t addr, uint32_t len);
/* The cache as the JIT's recent fetches left it (n ranges of guest code
 * (address, bytes), oldest first), if it holds any of [lo, hi): then it
 * is filled so, from memory (which the store about to change it hasn't
 * yet), and true. */
bool cpu_icache_recall(cpu68k *c, const uint32_t (*fetched)[2], int n, uint32_t lo, uint32_t hi);
/* A 68000's cycles are counted (accurate timing, machine.c), for any
 * model: the strict interpreter runs it then, the JIT keeping no cycles.
 * Set with cpu_set_cycles_counted. */
extern bool cpu_cycles_counted;
void cpu_set_cycles_counted(cpu68k *c, bool on);
void cpu_halt(cpu68k *c, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

/* The 68k emulator of a PowerPC Mac took some of coprocessor 7's line-F
 * words ($FExx) as its own instructions: reading the time base, the
 * nanokernel's VM calls ($FE0A).  When set, line F calls this with the
 * word (pc past it); it returns false to leave the word an F-line
 * exception. */
extern bool (*cpu_emulator_op)(cpu68k *c, uint16_t op);

/* Stack helpers for native code. */
static inline void cpu_push16(cpu68k *c, uint16_t v) { c->a[7] -= 2; wr16(c->a[7] & c->addr_mask, v); }
static inline void cpu_push32(cpu68k *c, uint32_t v) { c->a[7] -= 4; wr32(c->a[7] & c->addr_mask, v); }
static inline uint16_t cpu_pop16(cpu68k *c) { uint16_t v = rd16(c->a[7] & c->addr_mask); c->a[7] += 2; return v; }
static inline uint32_t cpu_pop32(cpu68k *c) { uint32_t v = rd32(c->a[7] & c->addr_mask); c->a[7] += 4; return v; }

/* The JIT (m68k_jit.c): off by default.  When on, cpu_run translates the
 * blocks it meets into host code and runs them, the interpreter taking the
 * instructions it doesn't translate.  Only on arm64 hosts for now. */
extern bool cpu_jit_enabled;
bool cpu_jit_available(void);
/* Turn it on or off; `cache_dir`, when not NULL, keeps translations
 * between runs in a file there named `cache_name`. */
void cpu_jit_enable(bool on, const char *cache_dir, const char *cache_name);
uint64_t cpu_jit_run(cpu68k *c, uint64_t max);
/* One instruction through the JIT, as a block of its own (tests). */
void cpu_jit_step1(cpu68k *c);
void cpu_jit_flush(void);
typedef struct cpu_jit_stats {
    uint64_t blocks, translated, from_cache, invalidated, flushes, chained, interpreted, jitted;
    uint64_t translate_ns;
    uint64_t cache_moved, cache_fixed; /* from the cache at another address; kept for one address only */
} cpu_jit_stats;
void cpu_jit_get_stats(cpu_jit_stats *s);
/* Ahead-of-time translation (bluebox pretranslate): the block at pc made
 * as the dispatcher would make it for c's processor (so kept in the
 * translation cache), or found.  Returns the bytes of guest code it covers
 * (0: nothing) and its instructions (0: the interpreter runs what is at pc). */
uint32_t cpu_jit_pretranslate(cpu68k *c, uint32_t pc, uint32_t *ninsn);
/* The translation cache file's blocks and bytes (0 without one). */
void cpu_jit_cache_counts(uint64_t *records, uint64_t *bytes);
/* x86-64: the processor features the JIT's lowering may use, the host's
 * less those `off` names (as ppc_jit_x64_features: "bmi2", "movbe",
 * "lahf", "fma", "sse4" ...; NULL: BLUEBOX_JIT_X64_OFF's), every
 * translation dropped; returns jit_x64_level's bits, or -1 on other
 * hosts.  For the tests, which try each. */
int cpu_jit_x64_features(const char *off);
/* Differential test: random blocks of the instructions the JIT translates,
 * run by the interpreter and by the JIT from the same state, registers and
 * a scratch area of memory (at `scratch`, 512 KB) compared.  Returns the
 * number of mismatches; describes the first in `why`. */
int cpu_jit_selftest(uint32_t seed, int blocks, uint32_t code_at, uint32_t scratch, char *why, int whylen);
/* The same for a processor model (68000, 68020, 68030 or 68040), with CACR
 * as given (a 68020's or 68030's cache on or off). */
int cpu_jit_selftest_model(uint32_t seed, int blocks, uint32_t code_at, uint32_t scratch, int model, uint32_t cacr,
                           char *why, int whylen);

/* Disassemble one instruction at addr into buf; returns its length in bytes. */
int cpu_disasm(uint32_t addr, char *buf, int bufsize);
/* The same, an A-line word shown by the name aline_name gives it ("_GetResource"). */
int cpu_disasm_named(uint32_t addr, char *buf, int bufsize, const char *(*aline_name)(uint16_t op));

#endif
