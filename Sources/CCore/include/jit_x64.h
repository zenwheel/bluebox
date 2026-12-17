/*
 * The JITs' x86-64 back end (jit_x64.c).
 *
 * The translators emit arm64 on every host (jit_a64.h, a64.h): on an
 * x86-64 host that code is their intermediate form, and the block engine
 * lowers each block to x86-64 as it installs it (jit_install).  So the 68k
 * and PowerPC translators, the persistent cache (which keeps the arm64
 * form, relocated as on arm64 before it is lowered) and the block engine
 * are the same on both hosts; only the lowering, the engine's entry, exit
 * and helper-call routines, and the patching of exits and dropped blocks
 * are the x86-64 host's own.
 *
 * Registers: each arm64 register the translators name (x0-x30, d0-d31)
 * has a home: an x86-64 register for the busiest, the guest's own place
 * in the CPU structure for a pinned guest register that has no host
 * register (so the structure is always exact for those), or a slot in the
 * context (jit_ctx's x64_r, x64_f).  The engine's own:
 *   r15  x21, the jit_ctx (and the slots)
 *   r14  x19, the guest CPU structure
 *   r13  x20, the guest memory arena
 *   rbx, rbp, r12, rsi, rdi, r8-r10   the busiest others (jit_engine's
 *        x64_hot: the translators' scratch registers, mostly)
 *   rax, rcx, rdx, r11, xmm14, xmm15   the lowering's scratch
 *   xmm0-xmm13   d0-d5 and d16-d23
 * all per the System V ABI (callee-saved registers for what must survive a
 * call: the arm64 callee-saved x19-x28 go only to rbx, rbp, r12-r15, or
 * memory).  Windows (not built) would want its own argument registers
 * (rcx, rdx, r8, r9) and shadow space in the call routine, and rsi, rdi
 * and xmm6-xmm15 kept by the entry routine, as they are callee-saved there.
 *
 * Flags: arm64's N Z C V are kept in x86's SF ZF CF OF, with C inverted
 * (CF is a borrow, as x86's subtract leaves it), so every arm64 condition
 * is one x86 condition.  The lowering knows which flags each instruction's
 * successors read (a pass over the block); where they are read later, an
 * instruction that doesn't set flags on arm64 but whose x86 form does puts
 * them aside first (ctx.x64_saved), and csets, csels and branches read
 * them from there; they go back into EFLAGS (popfq, slow) only for an add
 * with carry, a call, or a jump to code that reads them.
 *
 * Code memory: an ordinary mapping (MAP_JIT on macOS, though an Intel Mac
 * needs no switching between writing and running), no instruction cache
 * flush.  Exits are chained, and dropped blocks sent to their dead path,
 * by writing a jmp rel32 over the first five bytes of the exit or entry.
 */
#ifndef CCORE_JIT_X64_H
#define CCORE_JIT_X64_H

#include <stdbool.h>
#include <stdint.h>

#include "jit.h"

#if defined(__x86_64__)

/* The homes and the routines (enter, exit, sync) of an engine; false if
 * the code buffer has no room. */
bool jit_x64_init(jit_engine *e);
/* Lower a block's arm64 code (n words; dead_at the word its dead path
 * starts at) to x86-64 in a buffer of the lowering's own: its length and
 * the dead path's offset, or NULL if it has something the lowering doesn't
 * know (the block is then left to the interpreter). */
const uint8_t *jit_x64_lower(jit_engine *e, const uint32_t *code, uint32_t n, uint32_t dead_at, uint32_t *len,
                             uint32_t *dead_off);
/* Write a jmp rel32 to `to` over the five bytes at `at`. */
void jit_x64_jump(void *at, const void *to);
/* A routine translated code calls (blr) that keeps every register but x0
 * and the flags: it calls helper h through ctx.sync with x0 and x1 (swapped
 * first if swap01), the result in x0.  NULL if there is no room. */
void *jit_x64_keeping_call(jit_engine *e, int h, bool swap01);
/* Why the last block wasn't lowered (for BLUEBOX_JIT_X64_DEBUG), and
 * whether that was a vector instruction (jit_x64_vec.h). */
extern const char *g_jit_x64_why;
extern bool g_jit_x64_why_vec;
/* The processor features the lowering uses: the host's, less those `off`
 * names ("fma", "avx2", "sse4", "ssse3", "bmi2", "movbe", "lahf", as
 * BLUEBOX_JIT_X64_OFF has them; NULL: that variable's), so the tests can
 * try each level on one machine; and which it uses now.  SSE2 is always
 * there.  "vec" turns the vector lowering off (the interpreter then runs
 * AltiVec inside the blocks), to measure what it gains.  BMI2's shifts
 * and rotates (shlx, shrx, sarx, rorx) leave the flags alone, so code
 * between a compare and the branch on it needn't put the flags aside;
 * movbe loads and stores the guest's big-endian words in one instruction;
 * lahf and sahf put the flags back faster than popfq. */
enum {
    JIT_X64_SSSE3 = 1,
    JIT_X64_SSE41 = 2,
    JIT_X64_FMA = 4,
    JIT_X64_AVX2 = 8,
    JIT_X64_BMI2 = 16,
    JIT_X64_MOVBE = 32,
    JIT_X64_LAHF = 64
};
void jit_x64_features(const char *off);
int jit_x64_level(void);

#endif

#endif
