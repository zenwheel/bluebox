/*
 * PowerPC interpreter: 32-bit user mode (the 601/603/604/G3 instruction set
 * application programs use: integer, branch, condition register, load and
 * store, floating point, and the G4's AltiVec vector unit, ppc_vec.c),
 * big-endian, on the guest memory of mem.h.
 *
 * Special opcode:
 *   0x04000000 | n    NATIVE: primary opcode 1, unused by the architecture;
 *                     calls the native hook with index n (26 bits).  The
 *                     hook returns with pc set where execution continues
 *                     (a stub standing for a function sets pc = lr).
 */
#ifndef PPC_H
#define PPC_H

#include <stdbool.h>
#include <stdint.h>

#include "mem.h"

#define PPC_NATIVE_OP 0x04000000u

typedef struct ppc_cpu ppc_cpu;

struct ppc_cpu {
    uint32_t gpr[32];
    uint64_t fpr[32];         /* bit patterns (fctiw, stfiwx and moves keep them exact) */
    uint32_t cr, lr, ctr, xer, fpscr;
    uint32_t pc;
    uint32_t op_pc;           /* address of the instruction being executed */
    uint32_t prev_pc;         /* and of the one before it */
    uint32_t op;              /* the instruction */
    uint64_t icount;          /* instructions executed */
    uint32_t reserve_addr;    /* lwarx / stwcx. */
    bool reserved;
    bool halted;              /* execution must stop; see halt_reason */
    char halt_reason[160];
    uint64_t tb;              /* time base */

    /* native: pc already points past the NATIVE word. */
    void (*native)(ppc_cpu *c, uint32_t index);
    /* sc (system call): pc points past it. */
    void (*syscall)(ppc_cpu *c);
    /* Called before every instruction when non-NULL (tracing). */
    void (*trace)(ppc_cpu *c);
    /* Called after an illegal instruction halted the run, to say more. */
    void (*illegal)(ppc_cpu *c);
    void *user;
    uint32_t mq; /* the 601's MQ register, for the POWER multiply and divide */
    bool stop;   /* ppc_run returns before the next instruction (a drain's safe point) */
    /* AltiVec (ppc_vec.c): the 32 vector registers, each its 16 bytes in
     * the guest's order (element 0 first, big-endian within an element),
     * VSCR (PPC_VSCR_NJ, PPC_VSCR_SAT) and VRSAVE (SPR 256).  All zero in
     * a snapshot saved before they existed. */
    uint8_t vr[32][16];
    uint32_t vscr, vrsave;
};

/* XER bits */
enum { PPC_XER_SO = 0x80000000u, PPC_XER_OV = 0x40000000u, PPC_XER_CA = 0x20000000u };
/* VSCR bits: non-Java mode (denormals read and made as zero), saturation */
enum { PPC_VSCR_NJ = 0x00010000u, PPC_VSCR_SAT = 0x00000001u };

/* The processor: a G4 (an MPC7400, with AltiVec) when true, else a G3 (an
 * MPC750), on which the vector instructions are illegal.  The machine sets
 * it before a program starts; a snapshot keeps the one it ran on. */
extern bool ppc_altivec;
/* The processor version register and the MSR a program reads, for it. */
uint32_t ppc_pvr(void);
uint32_t ppc_msr(void);

void ppc_init(ppc_cpu *c);
/* Run until halted or `max` instructions have executed; returns the count. */
uint64_t ppc_run(ppc_cpu *c, uint64_t max);
void ppc_step(ppc_cpu *c);
/* Execute instruction `op` as if fetched (pc already past it), without
 * counting it: the JIT's way to run an instruction it doesn't translate. */
void ppc_execute(ppc_cpu *c, uint32_t op);
void ppc_halt(ppc_cpu *c, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

/* The JIT (ppc_jit.c): off by default.  When on, ppc_run translates the
 * blocks it meets into host code and runs them, the interpreter taking the
 * instructions it doesn't translate.  On arm64 and x86-64 hosts. */
extern bool ppc_jit_enabled;
bool ppc_jit_available(void);
/* Turn the JIT on or off; `cache_dir`, when not NULL, keeps translations
 * between runs in a file there named after `cache_name`. */
void ppc_jit_enable(bool on, const char *cache_dir, const char *cache_name);
uint64_t ppc_jit_run(ppc_cpu *c, uint64_t max);
/* Drop every translation (the code changed in a way stores didn't show). */
void ppc_jit_flush(void);
typedef struct ppc_jit_stats {
    uint64_t blocks, translated, from_cache, invalidated, flushes, chained, interpreted, jitted;
    uint64_t translate_ns;
    uint64_t cache_moved, cache_fixed; /* from the cache at another address; kept for one address only */
    /* x86-64: blocks the lowering left to the interpreter, and blocks made
     * again with their vector instructions interpreted (jit_x64.h) */
    uint64_t unlowered, vec_interpreted;
} ppc_jit_stats;
void ppc_jit_get_stats(ppc_jit_stats *s);
/* x86-64: the processor features the JIT's lowering may use, the host's
 * less those `off` names ("fma", "avx2", "sse4", "ssse3", "bmi2", "movbe",
 * "lahf", "vec"; NULL: BLUEBOX_JIT_X64_OFF's), every translation dropped;
 * returns jit_x64_level's bits (1 SSSE3, 2 SSE4.1, 4 FMA3, 8 AVX2, 16
 * BMI2, 32 MOVBE, 64 LAHF), or -1 on other hosts.  For the tests, which
 * try each. */
int ppc_jit_x64_features(const char *off);
/* The most vector registers a translated block keeps in host registers
 * (n < 0: as many as it can; 0: none, each instruction then loading and
 * storing them in the ppc_cpu), every translation dropped; returns the
 * last setting.  For the tests and for measuring. */
int ppc_jit_vector_registers(int n);
/* Ahead-of-time translation (bluebox pretranslate): the block at pc made
 * as the dispatcher would make it (so kept in the translation cache), or
 * found.  Returns the bytes of guest code it covers (0: nothing there to
 * translate) and its instructions (0: the interpreter runs what is at pc). */
uint32_t ppc_jit_pretranslate(uint32_t pc, uint32_t *ninsn);
/* The translation cache file's blocks and bytes (0 without one). */
void ppc_jit_cache_counts(uint64_t *records, uint64_t *bytes);
/* Differential test: random blocks of the instructions the JIT translates,
 * run by the interpreter and by the JIT from the same state, registers and
 * a scratch area of memory (at `scratch`, 64 KB) compared.  Returns the
 * number of mismatches; describes the first in `why`. */
int ppc_jit_selftest(uint32_t seed, int blocks, uint32_t code_at, uint32_t scratch, char *why, int whylen);
/* The same with mostly vector instructions (on a G4), the vector registers
 * (often edge cases: NaNs, denormals, saturation's limits) and VSCR among
 * what is compared. */
int ppc_jit_selftest_vec(uint32_t seed, int blocks, uint32_t code_at, uint32_t scratch, char *why, int whylen);

/* The vector unit (ppc_vec.c), for ppc_execute: an opcode 4 instruction,
 * and the AltiVec ones of opcode 31 (vector loads and stores, data stream
 * touches).  False when op is none of them (or the processor is a G3). */
bool ppc_vec_op4(ppc_cpu *c, uint32_t op);
bool ppc_vec_op31(ppc_cpu *c, uint32_t op);
/* Vector instructions run since the process started (for the run's report). */
extern uint64_t ppc_vec_count;
/* Whether op is an AltiVec instruction (opcode 4, or one of opcode 31's). */
bool ppc_vec_insn(uint32_t op);

/* Disassemble instruction word op, found at addr (for branch targets), into buf. */
void ppc_disasm(uint32_t addr, uint32_t op, char *buf, int bufsize);

#include <string.h>
static inline double ppc_fpr(const ppc_cpu *c, int n)
{
    double d;
    memcpy(&d, &c->fpr[n], 8);
    return d;
}
static inline void ppc_set_fpr(ppc_cpu *c, int n, double d) { memcpy(&c->fpr[n], &d, 8); }

/* Condition register field n (0 to 7), as 4 bits LT GT EQ SO. */
static inline uint32_t ppc_cr_field(const ppc_cpu *c, int n) { return (c->cr >> (28 - 4 * n)) & 0xF; }

#endif
