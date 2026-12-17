/*
 * PowerPC JIT: basic blocks of guest code translated to arm64.  See ppc.h.
 *
 * A block is straight-line code from an address up to and including its
 * first branch (or 64 instructions, or an instruction left to the
 * interpreter: sc, the NATIVE opcode, traps, the time base, anything
 * illegal).  The common integer, compare, rotate, load, store (lmw and
 * stmw too), branch, floating-point and condition register instructions,
 * and on a G4 AltiVec's (ppc_jit_vec.h), become host code; the rest of the user instruction set (string loads
 * and stores, lwarx/stwcx., dcbz, divw, the OE forms, other SPRs) is run
 * inside the block by calling the interpreter's ppc_execute for that one
 * instruction.
 *
 * Guest registers: most stay in host registers for the whole of a run,
 * across blocks and the jumps between them (pinned, jit.h): r0-r11 and
 * r28-r31, CR, LR, CTR and XER, f0-f15 and f24-f31.  They are loaded when
 * the dispatcher enters translated code and stored when it leaves, and
 * around every helper call (ppc_execute, the store watch's), so the
 * ppc_cpu is exact whenever anything but translated code looks at it.
 * The rest of the state stays in the ppc_cpu.  Host registers:
 *   x19  the ppc_cpu
 *   x20  the guest memory arena (g_mem)
 *   x21  the JIT context (helpers, the exit, the screen watch, lookups)
 *   x22  the instruction budget left (signed)
 *   x23  the code map (mem.h)
 *   x3-x8, x13-x15, x24-x28, v8-v15, v16-v31  pinned guest registers
 *   x0-x2, x9-x12, x16, x17, v0-v7  the translator's
 * Translated code holds no absolute host addresses (helpers are called
 * through the context, branches inside a block are relative), so a block
 * can be copied anywhere: that is what the persistent cache stores.
 *
 * Instruction count: a block subtracts its length from the budget on
 * entry and leaves at once if the budget doesn't cover it, so the
 * dispatcher can add exactly what ran to icount and tb; the interpreter
 * takes the last few instructions of a slice.  mftb and mfspr of the time
 * base end blocks, so they see the same tb as under the interpreter.
 *
 * Condition register: compares and record forms set the CR field in the
 * ppc_cpu, unless a later instruction in the block sets the same field
 * before anything reads it; a conditional branch testing a field the host
 * flags still describe branches on the flags directly.
 *
 * Exits: a block ends in exit stubs, one per known successor.  A stub
 * stores the guest pc (and op_pc and prev_pc) and returns to the
 * dispatcher, which then patches the stub's first instruction into a
 * direct branch to the successor's translation (chaining).  Indirect
 * branches (blr, bctr) look the target up in a direct-mapped table inline
 * and go straight there when it has a translation.  A chained exit sets
 * no op_pc: when a run stops at the next block's budget check, op_pc and
 * prev_pc still name an earlier block's instructions (nothing reads them
 * there; the interpreter sets them before anything that does).
 *
 * Memory: loads and stores go to the same arena the interpreter uses.  A
 * store checks the screen watch range and the code map inline; when
 * either is hit it goes through a helper that does what the interpreter
 * does (watch_store, then wrN, whose code-map check drops translations of
 * the code written).  Any store into translated code, from guest code or
 * the Toolbox, so drops the blocks of that 256-byte region: their entry is
 * patched into an exit, and the dispatcher translates the new code when
 * it is next reached.  icbi drops the blocks of its cache line as well.
 */
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "bbclock.h"
#include "jit.h"
#include "ppc.h"

BB_HOST bool ppc_jit_enabled;

#if !(defined(__aarch64__) || defined(__arm64__) || defined(__x86_64__))

bool ppc_jit_available(void) { return false; }
void ppc_jit_enable(bool on, const char *cache_dir, const char *cache_name) { ppc_jit_enabled = false; }
uint64_t ppc_jit_run(ppc_cpu *c, uint64_t max)
{
    uint64_t start = c->icount;
    while (!c->halted && !c->stop && c->icount - start < max)
        ppc_step(c);
    return c->icount - start;
}
void ppc_jit_flush(void) {}
void ppc_jit_get_stats(ppc_jit_stats *s) { memset(s, 0, sizeof *s); }
uint32_t ppc_jit_pretranslate(uint32_t pc, uint32_t *ninsn)
{
    *ninsn = 0;
    return 0;
}
void ppc_jit_cache_counts(uint64_t *records, uint64_t *bytes) { *records = *bytes = 0; }
int ppc_jit_selftest(uint32_t seed, int blocks, uint32_t code_at, uint32_t scratch, char *why, int whylen)
{
    snprintf(why, (size_t)whylen, "no JIT on this host");
    return -1;
}
int ppc_jit_selftest_vec(uint32_t seed, int blocks, uint32_t code_at, uint32_t scratch, char *why, int whylen)
{
    return ppc_jit_selftest(seed, blocks, code_at, scratch, why, whylen);
}
int ppc_jit_x64_features(const char *off)
{
    (void)off;
    return -1;
}
int ppc_jit_vector_registers(int n)
{
    (void)n;
    return -1;
}

#else

#include "jit_a64.h"
#if defined(__x86_64__)
#include "jit_x64.h"
#endif

enum { HC = JR_CPU, HB = JR_BUDGET };
enum { MAX_INSN = 64, CODE_SIZE = 64 << 20 };
/* Bumped whenever translated code changes shape (the cache's build). */
#define TRANSLATOR_VERSION 10

/* The translator's helpers in the engine's context. */
enum { H_EXECUTE, H_ST8, H_ST16, H_ST32, H_ICBI };

BB_HOST static jit_engine E;
BB_HOST static uint32_t *scratch; /* translation buffer */
BB_HOST static ppc_jit_stats st;

/* ------------------------------------------------------------------ */
/* Helpers translated code calls */

static void st8(uint32_t a, uint32_t v)
{
    watch_store(a, 1);
    wr8(a, (uint8_t)v);
}
static void st16(uint32_t a, uint32_t v)
{
    watch_store(a, 2);
    wr16(a, (uint16_t)v);
}
static void st32(uint32_t a, uint32_t v)
{
    watch_store(a, 4);
    wr32(a, v);
}
static void do_icbi(uint32_t a)
{
    a &= ~31u;
    if (g_code_map)
        mem_code_range(a, 32);
}

void ppc_jit_flush(void)
{
    if (E.ready)
        jit_flush(&E);
}

/* ------------------------------------------------------------------ */
/* Emitting */

#define GPR(n) ((uint32_t)offsetof(ppc_cpu, gpr) + 4u * (uint32_t)(n))
#define FPR(n) ((uint32_t)offsetof(ppc_cpu, fpr) + 8u * (uint32_t)(n))
#define FIELD(f) ((uint32_t)offsetof(ppc_cpu, f))

/* AltiVec registers a block keeps in host q registers (ppc_jit_vec.h). */
typedef struct vcache {
    int8_t host[32];             /* each vector register's host register, or -1 */
    uint8_t form[32];            /* the orders its host copy is in: bit s, elements
                                    of 8 << s bits in the host's (bit 0: the guest's) */
    bool dirty[32];              /* the ppc_cpu's copy is stale */
    int8_t guest[32];            /* each host register's vector register, or -1 */
    uint16_t last[32];           /* the instruction that used a host register last */
    uint32_t borrowed;           /* host registers whose pinned double is in the ppc_cpu */
    uint32_t busy;               /* those the instruction being translated reads */
    bool xv;                     /* x12 holds &cpu->vr */
} vcache;

typedef struct tctx {
    a64_buf b;
    uint32_t pc, ninsn;
    uint32_t last_pc;            /* of the instruction being translated */
    int flags_crf;               /* CR field the host flags hold, or -1 */
    bool flags_signed;
    bool flags_float;            /* ... from an fcmp (unordered: SO) */
    bool keeps_flags;            /* the instruction just emitted left them */
    int sets_flags;              /* ... or set them for this field */
    uint8_t cr_dead[MAX_INSN];   /* fields written that nothing reads */
    bool fprf_dead[MAX_INSN];    /* FPSCR's FPRF set where nothing reads it */
    int at;                      /* index of the instruction */
    bool stored;                 /* the instruction may have stored */
    bool vec;                    /* vector instructions translated */
    vcache vc;
    uint32_t vc_pool;            /* the host registers the block may keep them in */
    int vc_nreq;                 /* the registers the instruction reads */
    int8_t vc_req[4];
    /* What each instruction does with the vector registers, from a first
     * translation of the block whose code is thrown away (vc_plan): up to
     * six notes each, a register and the orders it is read in, or
     * VU_WRITE.  The orders to keep registers in are chosen from it. */
    bool vu_known, vu_dry, vu_full;
    uint8_t vc_accept;           /* the orders the instruction's next reads take (0: their own) */
    uint8_t vu_n[MAX_INSN];
    int8_t vu_r[MAX_INSN][6];
    uint8_t vu_m[MAX_INSN][6];
    /* A block that branches back to its own start keeps registers there
     * from one round to the next (ppc_jit_vec.h): the host registers they
     * stay in, and what is where at its head. */
    bool loop;
    uint32_t vc_resident;
    vcache vc_head;
    uint32_t loop_head;
} tctx;

/* Pinned state (jit.h): guest registers that stay in host registers for
 * a whole run, across blocks.  r0-r7, written most, each in a w register
 * of its own; r8-r11 and r28-r31 in pairs, CR with LR and CTR with XER,
 * each pair in one x register with its first word in the low half (an
 * 8-byte load or store moves both); f0-f15 in v16-v31 and f24-f31 in
 * v8-v15.  The rest of the ppc_cpu is used in place.  The translator's
 * own registers are x0-x2, x9-x12, x16 and x17 (x30 between calls) and
 * v0-v7; a block with vector instructions also borrows the q registers of
 * pinned doubles it doesn't use for the vector registers (ppc_jit_vec.h). */
static const jit_pin gp_pins[] = {
    { 3, JIT_PIN_W, GPR(0) },  { 4, JIT_PIN_W, GPR(1) },   { 5, JIT_PIN_W, GPR(2) },   { 6, JIT_PIN_W, GPR(3) },
    { 7, JIT_PIN_W, GPR(4) },  { 8, JIT_PIN_W, GPR(5) },   { 13, JIT_PIN_W, GPR(6) },  { 14, JIT_PIN_W, GPR(7) },
    { 15, JIT_PIN_X, GPR(8) }, { 24, JIT_PIN_X, GPR(10) }, { 25, JIT_PIN_X, GPR(28) }, { 26, JIT_PIN_X, GPR(30) },
    { 27, JIT_PIN_X, FIELD(cr) }, { 28, JIT_PIN_X, FIELD(ctr) },
};
_Static_assert(offsetof(ppc_cpu, lr) == offsetof(ppc_cpu, cr) + 4 && offsetof(ppc_cpu, cr) % 8 == 0 &&
                   offsetof(ppc_cpu, xer) == offsetof(ppc_cpu, ctr) + 4 && offsetof(ppc_cpu, gpr) % 8 == 0,
               "pinned pairs");
enum { NGP_PINS = sizeof gp_pins / sizeof gp_pins[0] };
_Static_assert(NGP_PINS + 24 <= JIT_MAX_PINS, "pins");

/* The host register holding the word at off of the ppc_cpu, or -1; *sh
 * is where in it: -1 the whole w register, 0 or 32 a half of an x. */
static int pinned_word(uint32_t off, int *sh)
{
    for (int i = 0; i < NGP_PINS; i++) {
        uint32_t size = gp_pins[i].kind == JIT_PIN_W ? 4 : 8;
        if (off - gp_pins[i].off < size) {
            *sh = gp_pins[i].kind == JIT_PIN_W ? -1 : (off & 4) ? 32 : 0;
            return gp_pins[i].host;
        }
    }
    return -1;
}
/* The d register holding FPR f, or -1. */
static int pinned_fpr(int f) { return f < 16 ? 16 + f : f >= 24 ? 8 + (f - 24) : -1; }

/* A word of the ppc_cpu to or from w. */
static void ldf(tctx *t, int w, uint32_t off)
{
    int sh = 0, h = pinned_word(off, &sh);
    if (h < 0)
        a64_ldst(&t->b, A64_LDRW, w, HC, off);
    else if (sh == 32)
        a64_ubfm(&t->b, true, w, h, 32, 63);
    else
        a64_mov(&t->b, false, w, h);
}
static void stf(tctx *t, int w, uint32_t off)
{
    int sh = 0, h = pinned_word(off, &sh);
    if (h < 0)
        a64_ldst(&t->b, A64_STRW, w, HC, off);
    else if (sh < 0)
        a64_mov(&t->b, false, h, w);
    else
        a64_bfi64(&t->b, h, w, sh, 32);
}
/* Bits [lsb, lsb+width) of a word of the ppc_cpu: into w (zero-extended),
 * or set from w's low bits (tmp a register to use when it isn't pinned). */
static void bits_from(tctx *t, int w, uint32_t off, int lsb, int width)
{
    int sh = 0, h = pinned_word(off, &sh);
    if (h < 0) {
        a64_ldst(&t->b, A64_LDRW, w, HC, off);
        a64_ubfx(&t->b, w, w, lsb, width);
    } else {
        lsb += sh > 0 ? sh : 0;
        a64_ubfm(&t->b, true, w, h, lsb, lsb + width - 1);
    }
}
static void bits_into(tctx *t, int w, uint32_t off, int lsb, int width, int tmp)
{
    int sh = 0, h = pinned_word(off, &sh);
    if (h < 0) {
        a64_ldst(&t->b, A64_LDRW, tmp, HC, off);
        a64_bfi(&t->b, tmp, w, lsb, width);
        a64_ldst(&t->b, A64_STRW, tmp, HC, off);
    } else if (sh < 0) {
        a64_bfi(&t->b, h, w, lsb, width);
    } else {
        a64_bfi64(&t->b, h, w, lsb + sh, width);
    }
}
static void ldg(tctx *t, int w, int r) { ldf(t, w, GPR(r)); }
static void stg(tctx *t, int w, int r) { stf(t, w, GPR(r)); }

/* FPRs: as doubles in d registers, or their bits: all 64 in an x
 * register, or the low or high word in a w register. */
static void ldd(tctx *t, int dreg, int f)
{
    int h = pinned_fpr(f);
    if (h >= 0)
        a64_fop1(&t->b, A64_FMOV, true, dreg, h);
    else
        a64_fldst(&t->b, A64_LDRD, dreg, HC, FPR(f));
}
static void std_(tctx *t, int dreg, int f)
{
    int h = pinned_fpr(f);
    if (h >= 0)
        a64_fop1(&t->b, A64_FMOV, true, h, dreg);
    else
        a64_fldst(&t->b, A64_STRD, dreg, HC, FPR(f));
}
static void ld_fbits(tctx *t, int x, int f)
{
    int h = pinned_fpr(f);
    if (h >= 0)
        a64_fmov_to_gp(&t->b, true, x, h);
    else
        a64_ldst(&t->b, A64_LDRX, x, HC, FPR(f));
}
static void st_fbits(tctx *t, int x, int f)
{
    int h = pinned_fpr(f);
    if (h >= 0)
        a64_fmov_from_gp(&t->b, true, h, x);
    else
        a64_ldst(&t->b, A64_STRX, x, HC, FPR(f));
}
static void ld_fword(tctx *t, int w, int f, bool hi)
{
    int h = pinned_fpr(f);
    if (h < 0) {
        a64_ldst(&t->b, A64_LDRW, w, HC, FPR(f) + (hi ? 4 : 0));
    } else if (hi) {
        a64_fmov_to_gp(&t->b, true, w, h);
        a64_ubfm(&t->b, true, w, w, 32, 63);
    } else {
        a64_fmov_to_gp(&t->b, false, w, h);
    }
}
/* rA, or 0 for register 0 where the instruction says so. */
static void ldg0(tctx *t, int w, int r)
{
    if (r)
        ldg(t, w, r);
    else
        a64_movz(&t->b, false, w, 0, 0);
}


/* w = w + imm (any 32-bit immediate; w9 is free to use). */
static void add_imm(tctx *t, int wd, int wn, int32_t imm)
{
    if (imm >= 0 && imm < 4096)
        a64_addsub_imm(&t->b, A64_ADDI, false, wd, wn, (uint32_t)imm);
    else if (imm < 0 && imm > -4096)
        a64_addsub_imm(&t->b, A64_SUBI, false, wd, wn, (uint32_t)-imm);
    else {
        a64_mov32(&t->b, 9, (uint32_t)imm);
        a64_add(&t->b, wd, wn, 9);
    }
}

/* The LT GT EQ bits of CR field bf from the host flags (a compare just
 * made), with SO from XER.  Uses w9-w11. */
static void cr_from_flags(tctx *t, int bf, bool is_signed)
{
    t->sets_flags = bf;
    t->flags_signed = is_signed;
    t->flags_float = false;
    if (t->cr_dead[t->at] & (1 << bf))
        return;
    a64_buf *b = &t->b;
    a64_cset(b, 9, is_signed ? A64_LT : A64_LO);
    a64_cset(b, 10, is_signed ? A64_GT : A64_HI);
    a64_logic(b, A64_ORR, false, 9, 10, 9, 0, 1);  /* lt<<1 | gt */
    a64_cset(b, 10, A64_EQ);
    a64_logic(b, A64_ORR, false, 9, 10, 9, 0, 1);  /* lt<<2 | gt<<1 | eq */
    bits_from(t, 10, FIELD(xer), 31, 1);
    a64_logic(b, A64_ORR, false, 9, 10, 9, 0, 1);  /* ... | so */
    bits_into(t, 9, FIELD(cr), 28 - 4 * bf, 4, 11);
}

/* CR0 from a result in w0. */
static void record(tctx *t)
{
    a64_cmp_imm(&t->b, 0, 0);
    cr_from_flags(t, 0, true);
}

/* XER[CA] from the host carry flag. */
static void ca_from_flags(tctx *t)
{
    a64_cset(&t->b, 10, A64_HS);
    bits_into(t, 10, FIELD(xer), 29, 1, 9);
}
/* The host carry flag from XER[CA]. */
static void flags_from_ca(tctx *t)
{
    bits_from(t, 9, FIELD(xer), 29, 1);
    a64_cmp_imm(&t->b, 9, 1);
}

static void load(tctx *t, int size, bool algebraic, bool reversed) { jit_load(&t->b, size, algebraic, reversed); }

/* The vector registers held in host registers (ppc_jit_vec.h): all put
 * back (vc_flush); or, on a path of their own around a helper call, put
 * back before it and taken again after it (vc_spill, vc_refill). */
static void vc_flush(tctx *t);
static void vc_spill(void *t);
static void vc_refill(void *t);

/* Guest stores: address in w1, value in w2 (in guest order: byte-reversed
 * stores reverse it first). */
static void store(tctx *t, int size, bool reversed)
{
    a64_buf *b = &t->b;
    if (g_jit_store_pcs) { /* which instruction stored, for the heap watch */
        a64_mov32(b, 9, t->last_pc);
        stf(t, 9, FIELD(op_pc));
    }
    if (reversed) {
        if (size == 4)
            a64_rev(b, 2, 2);
        else if (size == 2) {
            a64_rev16(b, 2, 2);
            a64_ubfx(b, 2, 2, 0, 16);
        }
    }
    jit_store_ex(b, size, true, H_ST8, vc_spill, vc_refill, t);
    t->vc.xv = false;
    t->stored = true;
}

/* Run one instruction through the interpreter (the vector registers
 * already in the ppc_cpu). */
static void execute_call(tctx *t, uint32_t op)
{
    if (g_jit_store_pcs) {
        a64_mov32(&t->b, 9, t->last_pc);
        stf(t, 9, FIELD(op_pc));
    }
    a64_mov(&t->b, true, 0, HC);
    a64_mov32(&t->b, 1, op);
    jit_call(&t->b, H_EXECUTE);
    t->vc.xv = false;
}
static void execute(tctx *t, uint32_t op)
{
    if (t->loop) { /* (a loop's registers stay where they are) */
        vc_spill(t);
        execute_call(t, op);
        vc_refill(t);
        return;
    }
    vc_flush(t);
    execute_call(t, op);
}

static void exit_plain(tctx *t) { jit_exit_plain(&t->b); }

/* op_pc and prev_pc as the interpreter leaves them after the block. */
static void exit_pcs(tctx *t)
{
    a64_buf *b = &t->b;
    if (t->ninsn >= 2) {
        a64_mov32(b, 0, t->last_pc - 4);
    } else {
        ldf(t, 0, FIELD(op_pc));
    }
    stf(t, 0, FIELD(prev_pc));
    a64_mov32(b, 0, t->last_pc);
    stf(t, 0, FIELD(op_pc));
}

/* A chainable exit to a known guest address.  Its first instruction is
 * the one patched into a branch to the successor. */
static void exit_to(tctx *t, uint32_t target)
{
    a64_buf *b = &t->b;
    jit_exit_chainable_head(b);
    a64_mov32(b, 0, target);
    stf(t, 0, FIELD(pc));
    exit_pcs(t);
    jit_exit_chainable_tail(b);
}

/* An exit to the address in w12: straight to its translation when the
 * table knows it, else back to the dispatcher. */
static void exit_indirect(tctx *t)
{
    stf(t, 12, FIELD(pc));
    exit_pcs(t);
    jit_fast_lookup(&t->b, 12, 2);
    exit_plain(t);
}

/* ------------------------------------------------------------------ */
/* Decoding */

#define OPCD(op) ((op) >> 26)
#define RD(op) (((op) >> 21) & 31)
#define RA(op) (((op) >> 16) & 31)
#define RB(op) (((op) >> 11) & 31)
#define RC_(op) (((op) >> 6) & 31)
#define XO10(op) (((op) >> 1) & 0x3FF)
#define XO9(op) (((op) >> 1) & 0x1FF)
#define XO5(op) (((op) >> 1) & 31)
#define RCBIT(op) ((op) & 1)
#define OEBIT(op) (((op) >> 10) & 1)
#define SIMM(op) ((int32_t)(int16_t)((op) & 0xFFFF))
#define UIMM(op) ((op) & 0xFFFF)

enum kind { K_STOP, K_NATIVE, K_EXEC, K_BRANCH };
/* AltiVec is translated to NEON (ppc_jit_vec.h); on x86-64 that is lowered
 * to SSE with the rest (jit_x64_vec.h), and a block the lowering can't take
 * is made again with its vector instructions run by the interpreter inside
 * it (translate). */
#if defined(__x86_64__)
BB_HOST static enum kind vec_kind = K_NATIVE;
#define VEC_KIND vec_kind
#else
#define VEC_KIND K_NATIVE
#endif

static bool arith_xo9(uint32_t x)
{
    switch (x) {
    case 266: case 10: case 138: case 234: case 202: case 40: case 8: case 136:
    case 232: case 200: case 104: case 235: case 75: case 11: case 491: case 459:
        return true;
    default:
        return false;
    }
}

static bool fp_a_form(uint32_t x5)
{
    switch (x5) {
    case 18: case 20: case 21: case 22: case 23: case 24: case 25: case 26: case 28: case 29: case 30: case 31:
        return true;
    default:
        return false;
    }
}

static enum kind classify(uint32_t op)
{
    switch (OPCD(op)) {
    case 7: case 8: case 10: case 11: case 12: case 13: case 14: case 15:
    case 20: case 21: case 23: case 24: case 25: case 26: case 27: case 28: case 29:
    case 32: case 33: case 34: case 35: case 36: case 37: case 38: case 39:
    case 40: case 41: case 42: case 43: case 44: case 45: case 46: case 47:
    case 48: case 49: case 50: case 51: case 52: case 53: case 54: case 55:
        return K_NATIVE;
    case 16: case 18:
        return K_BRANCH;
    case 4: /* AltiVec (ppc_jit_vec.h), on a G4 */
        return ppc_altivec && ppc_vec_insn(op) ? VEC_KIND : K_STOP;
    case 19:
        switch (XO10(op)) {
        case 16: case 528: return K_BRANCH;
        case 150: return K_NATIVE; /* isync */
        case 0: case 33: case 129: case 193: case 225: case 257: case 289: case 417: case 449:
            return K_NATIVE; /* mcrf, condition register logic */
        default: return K_STOP;
        }
    case 31: {
        if (arith_xo9(XO9(op)))
            return OEBIT(op) || XO9(op) == 491 ? K_EXEC : K_NATIVE;
        switch (XO10(op)) {
        case 0: case 32: case 19: case 144:
        case 23: case 55: case 87: case 119: case 279: case 311: case 343: case 375:
        case 151: case 183: case 215: case 247: case 407: case 439:
        case 534: case 790: case 662: case 918:
        case 28: case 60: case 444: case 412: case 316: case 476: case 124: case 284:
        case 954: case 922: case 26: case 24: case 536: case 792: case 824:
        case 54: case 86: case 246: case 278: case 470: case 982: case 758:
        case 598: case 854: case 306: case 370: case 566: case 146: case 210: case 242:
            return K_NATIVE;
        case 339: case 467: {
            uint32_t spr = ((op >> 16) & 31) | (((op >> 11) & 31) << 5);
            if (spr == 268 || spr == 269)
                return K_STOP; /* the time base: counted per instruction */
            return (spr == 1 || spr == 8 || spr == 9) ? K_NATIVE : K_EXEC;
        }
        case 535: case 567: case 599: case 631: case 663: case 695: case 727: case 759: case 983:
            return K_NATIVE; /* floating-point loads and stores */
        case 6: case 38: case 7: case 39: case 71: case 103: case 359: case 135: case 167: case 199:
        case 231: case 487: case 342: case 374: case 822:
            return ppc_altivec ? VEC_KIND : K_STOP; /* AltiVec's loads, stores and stream touches */
        case 83: /* mfmsr: the processor's (ppc_msr), which a cached translation can't know */
        case 512: case 595: case 659: case 20: case 150: case 533: case 597: case 661: case 725: case 1014:
            return K_EXEC;
        default:
            return K_STOP; /* tw, mftb, and anything illegal */
        }
    }
    case 59:
        return fp_a_form(XO5(op)) ? K_NATIVE : K_STOP;
    case 63:
        if (fp_a_form(XO5(op)))
            return K_NATIVE;
        switch (XO10(op)) {
        case 0: case 32: case 12: case 14: case 15: case 38: case 70: case 40: case 72: case 136: case 264:
        case 64: case 134: case 583: case 711:
            return K_NATIVE;
        default:
            return K_STOP;
        }
    default:
        return K_STOP; /* sc, twi, NATIVE, illegal */
    }
}

/* Whether an instruction left to the interpreter may store. */
static bool exec_stores(uint32_t op)
{
    switch (OPCD(op)) {
    case 47: case 52: case 53: case 54: case 55:
        return true;
    case 31:
        switch (XO10(op)) {
        case 150: case 661: case 725: case 663: case 695: case 727: case 759: case 983: case 1014:
        case 135: case 167: case 199: case 231: case 487: /* AltiVec's (interpreted on x86-64) */
            return true;
        default:
            return false;
        }
    default:
        return false;
    }
}

/* Whether a translated instruction sets CR0 from its result. */
static bool records(uint32_t op)
{
    switch (OPCD(op)) {
    case 13: case 28: case 29:
        return true;
    case 20: case 21: case 23:
        return RCBIT(op);
    case 31:
        if (!RCBIT(op))
            return false;
        if (arith_xo9(XO9(op)))
            return true;
        switch (XO10(op)) {
        case 28: case 60: case 444: case 412: case 316: case 476: case 124: case 284:
        case 954: case 922: case 26: case 24: case 536: case 792: case 824:
            return true;
        default:
            return false;
        }
    default:
        return false;
    }
}

/* CR fields an instruction reads and wholly writes (a bit per field, 0x80
 * for field 0). */
static void cr_use(uint32_t op, enum kind k, uint8_t *reads, uint8_t *writes)
{
    *reads = 0;
    *writes = 0;
    if (k == K_EXEC) {
        *reads = 0xFF;
        return;
    }
    int o = (int)OPCD(op);
    if (k == K_BRANCH) {
        bool cond = o == 18 ? false : !(RD(op) & 16);
        if (cond)
            *reads = (uint8_t)(0x80 >> (RA(op) >> 2));
        return;
    }
    if (o == 10 || o == 11 || (o == 31 && (XO10(op) == 0 || XO10(op) == 32))) {
        *writes = (uint8_t)(0x80 >> (RD(op) >> 2));
        return;
    }
    if (o == 59 || o == 63) {
        if (o == 63 && !fp_a_form(XO5(op)) && (XO10(op) == 0 || XO10(op) == 32 || XO10(op) == 64)) {
            *writes = (uint8_t)(0x80 >> (RD(op) >> 2)); /* fcmpu, fcmpo, mcrfs */
            return;
        }
        if (RCBIT(op))
            *writes = 0x40; /* CR1 from the FPSCR */
        return;
    }
    if (o == 19) {
        if (XO10(op) == 0) { /* mcrf */
            *reads = (uint8_t)(0x80 >> (RA(op) >> 2));
            *writes = (uint8_t)(0x80 >> (RD(op) >> 2));
        } else if (XO10(op) != 150) { /* a bit of a field: the rest kept */
            *reads = (uint8_t)(0x80 >> (RA(op) >> 2) | 0x80 >> (RB(op) >> 2) | 0x80 >> (RD(op) >> 2));
        }
        return;
    }
    if (o == 4) { /* a vector compare's Rc form: CR6 */
        if (!(op & 0x20) && (op & 0x400) && (op & 0xF) == 6)
            *writes = 0x02;
        return;
    }
    if (o == 31 && XO10(op) == 19) { /* mfcr */
        *reads = 0xFF;
        return;
    }
    if (o == 31 && XO10(op) == 144) { /* mtcrf: fields it sets are written */
        uint32_t fxm = (op >> 12) & 0xFF;
        *writes = (uint8_t)fxm;
        return;
    }
    if (records(op))
        *writes = 0x80;
}

/* Whether an instruction reads or wholly sets the FPSCR's FPRF (the
 * result flags each arithmetic instruction sets). */
static void fprf_use(uint32_t op, enum kind k, bool *reads, bool *writes)
{
    *reads = k == K_EXEC;
    *writes = false;
    if (k != K_NATIVE)
        return;
    if (OPCD(op) == 59 || OPCD(op) == 63) {
        if (fp_a_form(XO5(op)))
            *writes = XO5(op) != 23; /* fsel sets none */
        else if (OPCD(op) == 63)
            switch (XO10(op)) {
            case 12: *writes = true; break; /* frsp */
            case 64: case 583: *reads = true; break; /* mcrfs, mffs */
            default: break;
            }
    }
}

/* Whether an instruction may store into guest memory (and so leave the
 * block early if the store dropped translated code). */
static bool may_store(uint32_t op, enum kind k)
{
    if (k == K_EXEC)
        return exec_stores(op);
    if (k != K_NATIVE)
        return false;
    switch (OPCD(op)) {
    case 36: case 37: case 38: case 39: case 44: case 45: case 47: case 52: case 53: case 54: case 55:
        return true;
    case 31:
        switch (XO10(op)) {
        case 151: case 183: case 215: case 247: case 407: case 439: case 662: case 918:
        case 663: case 695: case 727: case 759: case 983:
        case 135: case 167: case 199: case 231: case 487: /* stvebx ... stvxl */
            return true;
        default:
            return false;
        }
    default:
        return false;
    }
}

#include "ppc_jit_vec.h"

/* ------------------------------------------------------------------ */
/* Translation of one instruction */

static uint32_t rot_mask(int mb, int me)
{
    uint32_t m1 = 0xFFFFFFFFu >> mb, m2 = 0xFFFFFFFFu << (31 - me);
    return mb <= me ? m1 & m2 : m1 | m2;
}

/* w0 = rotl(w1, sh) & mask(mb, me) */
static void rotate_mask(tctx *t, int sh, int mb, int me)
{
    a64_buf *b = &t->b;
    uint32_t m = rot_mask(mb, me);
    if (mb <= me) {
        int width = me - mb + 1, dst = 31 - me;
        int src = ((dst - sh) % 32 + 32) % 32;
        if (src + width <= 32) {
            if (dst == 0) {
                a64_ubfx(b, 0, 1, src, width);
                return;
            }
            if (src == 0) {
                a64_ubfm(b, false, 0, 1, (32 - dst) & 31, width - 1);
                return;
            }
        }
    }
    a64_ror(b, 0, 1, (32 - sh) & 31);
    if (m != 0xFFFFFFFFu) {
        a64_mov32(b, 9, m);
        a64_log(b, A64_AND, 0, 0, 9);
    }
}

static void cond_branch(tctx *t, uint32_t op, uint32_t *not_taken)
{
    /* The CTR test (decremented first) and the CR test, each branching to
     * the not-taken path; the not-taken branches are collected. */
    a64_buf *b = &t->b;
    int bo = RD(op), bi = RA(op);
    int n = 0;
    if (!(bo & 4)) {
        ldf(t, 9, FIELD(ctr));
        a64_addsub_imm(b, A64_SUBI, false, 9, 9, 1);
        stf(t, 9, FIELD(ctr));
        not_taken[n++] = a64_here(b);
        a64_cbz(b, (bo & 2) != 0, 9, 0); /* bo&2: taken when ctr == 0 */
    }
    if (!(bo & 16)) {
        bool want = (bo >> 3) & 1;
        int field = bi >> 2, bit = bi & 3;
        if (t->flags_crf == field && (bit != 3 || t->flags_float)) {
            int c = t->flags_float ? (bit == 0 ? A64_MI : bit == 1 ? A64_GT : bit == 2 ? A64_EQ : A64_VS)
                  : bit == 0 ? (t->flags_signed ? A64_LT : A64_LO)
                  : bit == 1 ? (t->flags_signed ? A64_GT : A64_HI)
                             : A64_EQ;
            not_taken[n++] = a64_here(b);
            a64_bcond(b, want ? a64_invert(c) : c, 0);
        } else {
            int sh = 0, h = pinned_word(FIELD(cr), &sh), bit = 31 - bi;
            if (h >= 0) {
                bit += sh > 0 ? sh : 0;
            } else {
                ldf(t, 10, FIELD(cr));
                h = 10;
            }
            not_taken[n++] = a64_here(b);
            a64_tbz(b, !want, h, bit, 0);
        }
    }
    not_taken[n] = UINT32_MAX;
}

/* ------------------------------------------------------------------ */
/* Floating point, as the interpreter does it: host doubles in the host's
 * default rounding (the interpreter ignores the FPSCR's rounding mode and
 * enables no exceptions, so neither changes a result here), single
 * results rounded from the double one, FPRF classifying each result. */


/* FPRF from the double in d0 (unless nothing reads it).  Uses w9-w12,
 * w16 and w17. */
static void set_fprf(tctx *t)
{
    if (t->fprf_dead[t->at])
        return;
    a64_buf *b = &t->b;
    a64_fmov_to_gp(b, true, 9, 0);
    a64_ubfm(b, true, 10, 9, 63, 62);              /* x10: the bits less the sign */
    a64_ubfm(b, true, 16, 9, 63, 63);              /* w16: the sign */
    a64_movz(b, false, 12, 0x04, 0);               /* normal: 4, 8 negative */
    a64_movz(b, true, 11, 0x0020, 3);
    a64_addsub(b, A64_SUBS, true, A64_ZR, 10, 11, 0, 0);
    a64_movz(b, false, 17, 0x14, 0);               /* exponent 0: denormal, 0x14 or 0x18 */
    a64_csel(b, 12, 17, 12, A64_LO);
    a64_movz(b, true, 11, 0xFFE0, 3);
    a64_addsub(b, A64_SUBS, true, A64_ZR, 10, 11, 0, 0);
    a64_movz(b, false, 17, 0x05, 0);               /* infinity: 5 or 9 */
    a64_csel(b, 12, 17, 12, A64_HS);
    a64_addsub(b, A64_ADD, false, 12, 12, 16, 0, 2);
    a64_movz(b, false, 17, 0x11, 0);               /* NaN: 0x11 */
    a64_csel(b, 12, 17, 12, A64_HI);
    a64_movz(b, false, 17, 0x02, 0);               /* zero: 2 or 0x12 */
    a64_logic(b, A64_ORR, false, 17, 17, 16, 0, 4);
    a64_addsub_imm(b, A64_SUBSI, true, A64_ZR, 10, 0);
    a64_csel(b, 12, 17, 12, A64_EQ);
    ldf(t, 9, FIELD(fpscr));
    a64_bfi(b, 9, 12, 12, 5);
    stf(t, 9, FIELD(fpscr));
}

/* A record form's CR1: the FPSCR's top four bits. */
static void fp_record(tctx *t, uint32_t op)
{
    if (!RCBIT(op) || (t->cr_dead[t->at] & (1 << 1)))
        return;
    a64_buf *b = &t->b;
    ldf(t, 9, FIELD(fpscr));
    a64_lsr(b, 9, 9, 28);
    bits_into(t, 9, FIELD(cr), 24, 4, 11);
}

/* fpscr |= bits (w9, w10). */
static void fpscr_or(tctx *t, uint32_t bits)
{
    ldf(t, 9, FIELD(fpscr));
    a64_mov32(&t->b, 10, bits);
    a64_log(&t->b, A64_ORR, 9, 9, 10);
    stf(t, 9, FIELD(fpscr));
}

/* An A-form instruction of opcode 59 (single) or 63 (double). */
static void fp_arith(tctx *t, uint32_t op, bool is_single)
{
    a64_buf *b = &t->b;
    int x = (int)XO5(op);
    if (x != 22 && x != 24 && x != 26)
        ldd(t, 1, RA(op));
    if (x != 25)
        ldd(t, 2, RB(op));
    if (x == 23 || x == 25 || x >= 28)
        ldd(t, 3, RC_(op));
    switch (x) {
    case 18: a64_fop(b, A64_FDIV, true, 0, 1, 2); break;
    case 20: a64_fop(b, A64_FSUB, true, 0, 1, 2); break;
    case 21: a64_fop(b, A64_FADD, true, 0, 1, 2); break;
    case 22: a64_fop1(b, A64_FSQRT, true, 0, 2); break;
    case 23: /* fsel: a >= 0 (a NaN takes b); no rounding, no FPRF */
        a64_fcmp(b, true, 1, -1);
        a64_fcsel(b, true, 0, 3, 2, A64_GE);
        std_(t, 0, RD(op));
        fp_record(t, op);
        return;
    case 24: /* fres */
        a64_fmov_one(b, 4);
        a64_fop(b, A64_FDIV, true, 0, 4, 2);
        is_single = true;
        break;
    case 25: a64_fop(b, A64_FMUL, true, 0, 1, 3); break;
    case 26: /* frsqrte */
        a64_fop1(b, A64_FSQRT, true, 4, 2);
        a64_fmov_one(b, 5);
        a64_fop(b, A64_FDIV, true, 0, 5, 4);
        break;
    case 28: case 30: /* fmsub, fnmsub: a*c - b, fused */
        a64_fop1(b, A64_FNEG, true, 4, 2);
        a64_fma(b, A64_FMADD, true, 0, 1, 3, 4);
        break;
    default: /* 29, 31: fmadd, fnmadd */
        a64_fma(b, A64_FMADD, true, 0, 1, 3, 2);
        break;
    }
    if (x == 30 || x == 31) { /* negated, a NaN keeping its sign */
        a64_fcmp(b, true, 0, 0);
        a64_fop1(b, A64_FNEG, true, 4, 0);
        a64_fcsel(b, true, 0, 4, 0, A64_VC);
    }
    if (is_single) {
        a64_fcvt_sd(b, 0, 0);
        a64_fcvt_ds(b, 0, 0);
    }
    std_(t, 0, RD(op));
    set_fprf(t);
    fp_record(t, op);
}

/* fctiw, fctiwz: to a 32-bit integer by the FPSCR's rounding mode or
 * toward zero, saturating (VXCVI) and noting inexact results (XX). */
static void fp_to_int(tctx *t, uint32_t op, bool toward_zero)
{
    a64_buf *b = &t->b;
    uint32_t done[4];
    int nd = 0;
    ldd(t, 0, RB(op));
    a64_fcmp(b, true, 0, 0);
    uint32_t ordered = a64_here(b);
    a64_bcond(b, A64_VC, 0);
    fpscr_or(t, 0x80000100u); /* a NaN: FX, VXCVI */
    a64_mov32(b, 0, 0x80000000u);
    done[nd++] = a64_here(b);
    a64_b(b, 0);
    a64_patch_here(b, ordered);
    if (toward_zero) {
        a64_fop1(b, A64_FRINTZ, true, 1, 0);
    } else {
        static const uint32_t rint[4] = { A64_FRINTI, A64_FRINTZ, A64_FRINTP, A64_FRINTM };
        uint32_t rounded[3];
        ldf(t, 9, FIELD(fpscr));
        a64_ubfx(b, 9, 9, 0, 2);
        for (int m = 0; m < 3; m++) {
            a64_cmp_imm(b, 9, (uint32_t)m);
            uint32_t next = a64_here(b);
            a64_bcond(b, A64_NE, 0);
            a64_fop1(b, rint[m], true, 1, 0);
            rounded[m] = a64_here(b);
            a64_b(b, 0);
            a64_patch_here(b, next);
        }
        a64_fop1(b, rint[3], true, 1, 0);
        for (int m = 0; m < 3; m++)
            a64_patch_here(b, rounded[m]);
    }
    a64_movz(b, true, 10, 0x41DF, 3); /* 2147483647.0 */
    a64_movk(b, true, 10, 0xFFFF, 2);
    a64_movk(b, true, 10, 0xFFC0, 1);
    a64_fmov_from_gp(b, true, 2, 10);
    a64_fcmp(b, true, 1, 2);
    uint32_t not_big = a64_here(b);
    a64_bcond(b, A64_LE, 0);
    fpscr_or(t, 0x80000100u);
    a64_mov32(b, 0, 0x7FFFFFFFu);
    done[nd++] = a64_here(b);
    a64_b(b, 0);
    a64_patch_here(b, not_big);
    a64_movz(b, true, 10, 0xC1E0, 3); /* -2147483648.0 */
    a64_fmov_from_gp(b, true, 2, 10);
    a64_fcmp(b, true, 1, 2);
    uint32_t not_small = a64_here(b);
    a64_bcond(b, A64_GE, 0);
    fpscr_or(t, 0x80000100u);
    a64_mov32(b, 0, 0x80000000u);
    done[nd++] = a64_here(b);
    a64_b(b, 0);
    a64_patch_here(b, not_small);
    a64_fcmp(b, true, 1, 0);
    uint32_t exact = a64_here(b);
    a64_bcond(b, A64_EQ, 0);
    fpscr_or(t, 0x02000000u); /* XX */
    a64_patch_here(b, exact);
    a64_fcvtzs(b, 0, 1);
    for (int i = 0; i < nd; i++)
        a64_patch_here(b, done[i]);
    a64_mov(b, false, 0, 0); /* the upper half: 0xFFF80000 */
    a64_movz(b, true, 9, 0xFFF8, 3);
    a64_logic(b, A64_ORR, true, 0, 0, 9, 0, 0);
    st_fbits(t, 0, (int)RD(op));
    fp_record(t, op);
}

/* fcmpu, fcmpo: CR field bf and FPCC, and the host flags for a branch. */
static void fp_compare(tctx *t, uint32_t op)
{
    a64_buf *b = &t->b;
    int bf = (int)RD(op) >> 2;
    ldd(t, 1, RA(op));
    ldd(t, 2, RB(op));
    a64_fcmp(b, true, 1, 2);
    a64_cset(b, 9, A64_MI);
    a64_cset(b, 10, A64_GT);
    a64_logic(b, A64_ORR, false, 9, 10, 9, 0, 1);
    a64_cset(b, 10, A64_EQ);
    a64_logic(b, A64_ORR, false, 9, 10, 9, 0, 1);
    a64_cset(b, 10, A64_VS);
    a64_logic(b, A64_ORR, false, 9, 10, 9, 0, 1);
    if (!(t->cr_dead[t->at] & (1 << bf)))
        bits_into(t, 9, FIELD(cr), 28 - 4 * bf, 4, 11);
    if (!t->fprf_dead[t->at]) {
        ldf(t, 11, FIELD(fpscr));
        a64_bfi(b, 11, 9, 12, 4);
        stf(t, 11, FIELD(fpscr));
    }
    t->sets_flags = bf;
    t->flags_float = true;
}

/* Opcode 63's X-form instructions. */
static bool fp_x(tctx *t, uint32_t op)
{
    a64_buf *b = &t->b;
    int d = (int)RD(op), rb = (int)RB(op);
    switch (XO10(op)) {
    case 0: case 32: /* fcmpu, fcmpo */
        fp_compare(t, op);
        return true;
    case 12: /* frsp */
        ldd(t, 2, rb);
        a64_fcvt_sd(b, 0, 2);
        a64_fcvt_ds(b, 0, 0);
        std_(t, 0, d);
        set_fprf(t);
        fp_record(t, op);
        return true;
    case 14: case 15: /* fctiw, fctiwz */
        fp_to_int(t, op, XO10(op) == 15);
        return true;
    case 38: case 70: { /* mtfsb1, mtfsb0 */
        ldf(t, 9, FIELD(fpscr));
        a64_mov32(b, 10, 0x80000000u >> d);
        a64_log(b, XO10(op) == 38 ? A64_ORR : A64_BIC, 9, 9, 10);
        stf(t, 9, FIELD(fpscr));
        break;
    }
    case 40: case 72: case 136: case 264: /* fneg, fmr, fnabs, fabs: the bits */
        ld_fbits(t, 0, rb);
        if (XO10(op) != 72) {
            a64_movz(b, true, 9, 0x8000, 3);
            a64_logic(b, XO10(op) == 40 ? A64_EOR : XO10(op) == 136 ? A64_ORR : A64_BIC, true, 0, 0, 9, 0, 0);
        }
        st_fbits(t, 0, d);
        if (!RCBIT(op))
            t->keeps_flags = true;
        break;
    case 64: { /* mcrfs: the exception bits copied are cleared */
        int bf = d >> 2, bfa = (int)RA(op) >> 2;
        ldf(t, 9, FIELD(fpscr));
        a64_ubfx(b, 10, 9, 28 - 4 * bfa, 4);
        if (!(t->cr_dead[t->at] & (1 << bf)))
            bits_into(t, 10, FIELD(cr), 28 - 4 * bf, 4, 11);
        if (bfa < 4) {
            a64_movz(b, false, 11, bfa == 0 ? 0x9 : 0xF, 0);
            a64_log(b, A64_AND, 10, 10, 11);
            a64_logic(b, A64_BIC, false, 9, 9, 10, 0, 28 - 4 * bfa);
            stf(t, 9, FIELD(fpscr));
        }
        return true;
    }
    case 134: { /* mtfsfi */
        int bf = d >> 2;
        ldf(t, 9, FIELD(fpscr));
        a64_movz(b, false, 10, (uint16_t)((op >> 12) & 0xF), 0);
        a64_bfi(b, 9, 10, 28 - 4 * bf, 4);
        stf(t, 9, FIELD(fpscr));
        break;
    }
    case 583: /* mffs */
        ldf(t, 0, FIELD(fpscr));
        a64_movz(b, true, 9, 0xFFF8, 3);
        a64_logic(b, A64_ORR, true, 0, 0, 9, 0, 0);
        st_fbits(t, 0, d);
        break;
    case 711: { /* mtfsf */
        uint32_t fm = (op >> 17) & 0xFF, mask = 0;
        for (int i = 0; i < 8; i++)
            if (fm & (0x80 >> i))
                mask |= 0xF0000000u >> (4 * i);
        ldf(t, 9, FIELD(fpscr));
        ld_fword(t, 10, rb, false);
        a64_mov32(b, 11, mask);
        a64_log(b, A64_AND, 10, 10, 11);
        a64_log(b, A64_BIC, 9, 9, 11);
        a64_log(b, A64_ORR, 9, 9, 10);
        stf(t, 9, FIELD(fpscr));
        break;
    }
    default:
        return false;
    }
    fp_record(t, op);
    return true;
}

/* Floating-point loads (the address in w1): lfs, lfd and their forms. */
static void fp_load(tctx *t, uint32_t op, bool dbl, bool update)
{
    a64_buf *b = &t->b;
    if (!dbl) {
        load(t, 4, false, false);
        a64_fmov_from_gp(b, false, 0, 0);
        a64_fcvt_ds(b, 0, 0);
        std_(t, 0, RD(op));
    } else { /* two words, as the interpreter reads them */
        a64_mov(b, false, 10, 1);
        load(t, 4, false, false);
        a64_mov(b, false, 9, 0);
        a64_addsub_imm(b, A64_ADDI, false, 1, 10, 4);
        load(t, 4, false, false);
        a64_logic(b, A64_ORR, true, 0, 0, 9, 0, 32);
        st_fbits(t, 0, (int)RD(op));
        a64_mov(b, false, 1, 10);
    }
    if (update)
        stg(t, 1, RA(op));
    t->keeps_flags = true;
}

/* Floating-point stores (the address in w1): stfs, stfd, stfiwx. */
enum { FS_SINGLE, FS_DOUBLE, FS_INT };
static void fp_store(tctx *t, uint32_t op, int kind, bool update)
{
    a64_buf *b = &t->b;
    int d = (int)RD(op);
    if (update)
        stg(t, 1, RA(op));
    if (kind == FS_SINGLE) {
        ldd(t, 0, d);
        a64_fcvt_sd(b, 0, 0);
        a64_fmov_to_gp(b, false, 2, 0);
        store(t, 4, false);
    } else if (kind == FS_INT) {
        ld_fword(t, 2, d, false);
        store(t, 4, false);
    } else { /* the high word, then the low one */
        a64_ldst(b, A64_STRW, 1, JR_CTX, JIT_CTX(keep));
        ld_fword(t, 2, d, true);
        store(t, 4, false);
        a64_ldst(b, A64_LDRW, 1, JR_CTX, JIT_CTX(keep));
        a64_addsub_imm(b, A64_ADDI, false, 1, 1, 4);
        ld_fword(t, 2, d, false);
        store(t, 4, false);
    }
}

/* Opcodes 48-55, 59 and 63. */
static bool emit_fp(tctx *t, uint32_t op)
{
    int o = (int)OPCD(op);
    if (o >= 48 && o <= 55) {
        ldg0(t, 1, (int)RA(op));
        add_imm(t, 1, 1, SIMM(op));
        bool update = o & 1;
        if (o <= 51)
            fp_load(t, op, o >= 50, update);
        else
            fp_store(t, op, o >= 54 ? FS_DOUBLE : FS_SINGLE, update);
        return true;
    }
    if (fp_a_form(XO5(op))) {
        fp_arith(t, op, o == 59);
        return true;
    }
    return o == 63 && fp_x(t, op);
}

/* Condition register logic: mcrf, and a bit from two. */
static bool cr_logic(tctx *t, uint32_t op)
{
    a64_buf *b = &t->b;
    int d = (int)RD(op), a = (int)RA(op), rb = (int)RB(op);
    if (XO10(op) == 0) { /* mcrf */
        if (t->cr_dead[t->at] & (1 << (d >> 2)))
            return true;
        ldf(t, 9, FIELD(cr));
        a64_ubfx(b, 10, 9, 28 - 4 * (a >> 2), 4);
        a64_bfi(b, 9, 10, 28 - 4 * (d >> 2), 4);
        stf(t, 9, FIELD(cr));
        return true;
    }
    ldf(t, 9, FIELD(cr));
    a64_ubfx(b, 10, 9, 31 - a, 1);
    a64_ubfx(b, 11, 9, 31 - rb, 1);
    switch (XO10(op)) {
    case 33: a64_log(b, A64_ORR, 10, 10, 11); a64_log(b, A64_ORN, 10, A64_ZR, 10); break; /* crnor */
    case 129: a64_log(b, A64_BIC, 10, 10, 11); break;                                    /* crandc */
    case 193: a64_log(b, A64_EOR, 10, 10, 11); break;                                    /* crxor */
    case 225: a64_log(b, A64_AND, 10, 10, 11); a64_log(b, A64_ORN, 10, A64_ZR, 10); break; /* crnand */
    case 257: a64_log(b, A64_AND, 10, 10, 11); break;                                    /* crand */
    case 289: a64_log(b, A64_EON, 10, 10, 11); break;                                    /* creqv */
    case 417: a64_log(b, A64_ORN, 10, 10, 11); break;                                    /* crorc */
    case 449: a64_log(b, A64_ORR, 10, 10, 11); break;                                    /* cror */
    default: return false;
    }
    a64_bfi(b, 9, 10, 31 - d, 1);
    stf(t, 9, FIELD(cr));
    return true;
}

/* Returns false when the instruction can't be translated after all. */
static bool emit(tctx *t, uint32_t op, uint32_t pc)
{
    a64_buf *b = &t->b;
    int d = RD(op), a = RA(op), rb = RB(op);
    t->keeps_flags = false;
    t->sets_flags = -1;
    switch (OPCD(op)) {
    case 7: /* mulli */
        ldg(t, 1, a);
        a64_mov32(b, 9, (uint32_t)SIMM(op));
        a64_mul(b, 0, 1, 9);
        stg(t, 0, d);
        t->keeps_flags = true;
        return true;
    case 8: /* subfic */
        ldg(t, 1, a);
        a64_mov32(b, 2, (uint32_t)SIMM(op));
        a64_addsub(b, A64_SUBS, false, 0, 2, 1, 0, 0);
        stg(t, 0, d);
        ca_from_flags(t);
        return true;
    case 10: /* cmpli */
        ldg(t, 1, a);
        a64_mov32(b, 2, UIMM(op));
        a64_cmp(b, 1, 2);
        cr_from_flags(t, d >> 2, false);
        return true;
    case 11: /* cmpi */
        ldg(t, 1, a);
        if (SIMM(op) >= 0 && SIMM(op) < 4096) {
            a64_cmp_imm(b, 1, (uint32_t)SIMM(op));
        } else {
            a64_mov32(b, 2, (uint32_t)SIMM(op));
            a64_cmp(b, 1, 2);
        }
        cr_from_flags(t, d >> 2, true);
        return true;
    case 12: /* addic */
    case 13: /* addic. */
        ldg(t, 1, a);
        a64_mov32(b, 2, (uint32_t)SIMM(op));
        a64_addsub(b, A64_ADDS, false, 0, 1, 2, 0, 0);
        stg(t, 0, d);
        ca_from_flags(t);
        if (OPCD(op) == 13)
            record(t);
        return true;
    case 14: /* addi */
    case 15: /* addis */ {
        int32_t imm = OPCD(op) == 14 ? SIMM(op) : (int32_t)(UIMM(op) << 16);
        if (a) {
            ldg(t, 1, a);
            add_imm(t, 0, 1, imm);
        } else {
            a64_mov32(b, 0, (uint32_t)imm);
        }
        stg(t, 0, d);
        t->keeps_flags = true;
        return true;
    }
    case 20: { /* rlwimi */
        int sh = rb, mb = RC_(op), me = XO5(op);
        ldg(t, 1, d);
        ldg(t, 2, a);
        uint32_t m = rot_mask(mb, me);
        int width = me - mb + 1, dst = 31 - me;
        int src = mb <= me ? ((dst - sh) % 32 + 32) % 32 : -1;
        if (mb <= me && src + width <= 32 && (src == 0 || dst == 0)) {
            if (src == 0)
                a64_bfi(b, 2, 1, dst, width);
            else
                a64_bfm(b, 2, 1, src, src + width - 1); /* bfxil */
            a64_mov(b, false, 0, 2);
        } else {
            a64_ror(b, 10, 1, (32 - sh) & 31);
            a64_mov32(b, 9, m);
            a64_log(b, A64_AND, 10, 10, 9);
            a64_log(b, A64_BIC, 2, 2, 9);
            a64_log(b, A64_ORR, 0, 2, 10);
        }
        stg(t, 0, a);
        if (RCBIT(op))
            record(t);
        else
            t->keeps_flags = true;
        return true;
    }
    case 21: /* rlwinm */
        ldg(t, 1, d);
        rotate_mask(t, rb, RC_(op), XO5(op));
        stg(t, 0, a);
        if (RCBIT(op))
            record(t);
        else
            t->keeps_flags = true;
        return true;
    case 23: { /* rlwnm */
        ldg(t, 1, d);
        ldg(t, 2, rb);
        a64_sub(b, 9, A64_ZR, 2);
        a64_shiftv(b, false, 3, 0, 1, 9); /* rorv by -n: rotl by n */
        uint32_t m = rot_mask(RC_(op), XO5(op));
        if (m != 0xFFFFFFFFu) {
            a64_mov32(b, 9, m);
            a64_log(b, A64_AND, 0, 0, 9);
        }
        stg(t, 0, a);
        if (RCBIT(op))
            record(t);
        else
            t->keeps_flags = true;
        return true;
    }
    case 24: case 25: case 26: case 27: case 28: case 29: { /* ori oris xori xoris andi. andis. */
        uint32_t imm = (OPCD(op) & 1) ? UIMM(op) << 16 : UIMM(op);
        if (OPCD(op) == 24 && d == a && imm == 0) { /* nop */
            t->keeps_flags = true;
            return true;
        }
        ldg(t, 1, d);
        a64_mov32(b, 9, imm);
        a64_log(b, OPCD(op) <= 25 ? A64_ORR : OPCD(op) <= 27 ? A64_EOR : A64_AND, 0, 1, 9);
        stg(t, 0, a);
        if (OPCD(op) >= 28)
            record(t);
        else
            t->keeps_flags = true;
        return true;
    }
    case 32: case 33: case 34: case 35: case 40: case 41: case 42: case 43: { /* lwz lbz lhz lha (u) */
        bool update = OPCD(op) & 1;
        int o = (int)OPCD(op) & ~1;
        ldg0(t, 1, a);
        add_imm(t, 1, 1, SIMM(op));
        load(t, o == 32 ? 4 : o == 34 ? 1 : 2, o == 42, false);
        stg(t, 0, d);
        if (update)
            stg(t, 1, a);
        t->keeps_flags = true;
        return true;
    }
    case 36: case 37: case 38: case 39: case 44: case 45: { /* stw stb sth (u) */
        bool update = OPCD(op) & 1;
        int o = (int)OPCD(op) & ~1;
        ldg0(t, 1, a);
        add_imm(t, 1, 1, SIMM(op));
        ldg(t, 2, d);
        if (update)
            stg(t, 1, a); /* before the store's helper call clobbers w1 */
        store(t, o == 36 ? 4 : o == 38 ? 1 : 2, false);
        return true;
    }
    case 46: { /* lmw: a word for each register from rD up, the address
                * taken once (rA may be among them) */
        ldg0(t, 10, a);
        add_imm(t, 10, 10, SIMM(op));
        for (int r = d; r < 32; r++) {
            add_imm(t, 1, 10, 4 * (r - d));
            load(t, 4, false, false);
            stg(t, 0, r);
        }
        t->keeps_flags = true;
        return true;
    }
    case 47: /* stmw (each store may call out: the address made again) */
        for (int r = d; r < 32; r++) {
            ldg0(t, 1, a);
            add_imm(t, 1, 1, SIMM(op) + 4 * (r - d));
            ldg(t, 2, r);
            store(t, 4, false);
        }
        return true;
    case 19: /* isync, mcrf, condition register logic */
        if (XO10(op) == 150) {
            t->keeps_flags = true;
            return true;
        }
        return cr_logic(t, op);
    case 48: case 49: case 50: case 51: case 52: case 53: case 54: case 55: case 59: case 63:
        return emit_fp(t, op);
    case 16: case 18:
        return false; /* branches: emit_branch */
    case 4:
        t->vec = true;
        return emit_vec4(t, op);
    case 31:
        break;
    default:
        return false;
    }
    if (classify(op) == K_NATIVE && !arith_xo9(XO9(op)))
        switch (XO10(op)) {
        case 6: case 38: case 7: case 39: case 71: case 103: case 359: case 135: case 167: case 199:
        case 231: case 487: case 342: case 374: case 822:
            t->vec = true;
            return emit_vec31(t, op);
        default:
            break;
        }

    /* Opcode 31 */
    if (arith_xo9(XO9(op))) {
        ldg(t, 1, a);
        ldg(t, 2, rb);
        switch (XO9(op)) {
        case 266: a64_add(b, 0, 1, 2); break;                                    /* add */
        case 10: a64_addsub(b, A64_ADDS, false, 0, 1, 2, 0, 0); ca_from_flags(t); break; /* addc */
        case 138: flags_from_ca(t); a64_carry(b, A64_ADCS, 0, 1, 2); ca_from_flags(t); break; /* adde */
        case 202: flags_from_ca(t); a64_carry(b, A64_ADCS, 0, 1, A64_ZR); ca_from_flags(t); break; /* addze */
        case 234: /* addme */
            flags_from_ca(t);
            a64_movn(b, false, 11, 0, 0);
            a64_carry(b, A64_ADCS, 0, 1, 11);
            ca_from_flags(t);
            break;
        case 40: a64_sub(b, 0, 2, 1); break;                                     /* subf */
        case 8: a64_addsub(b, A64_SUBS, false, 0, 2, 1, 0, 0); ca_from_flags(t); break; /* subfc */
        case 136: flags_from_ca(t); a64_carry(b, A64_SBCS, 0, 2, 1); ca_from_flags(t); break; /* subfe */
        case 200: flags_from_ca(t); a64_carry(b, A64_SBCS, 0, A64_ZR, 1); ca_from_flags(t); break; /* subfze */
        case 232: /* subfme */
            flags_from_ca(t);
            a64_movn(b, false, 11, 0, 0);
            a64_carry(b, A64_SBCS, 0, 11, 1);
            ca_from_flags(t);
            break;
        case 104: a64_sub(b, 0, A64_ZR, 1); break;                               /* neg */
        case 235: a64_mul(b, 0, 1, 2); break;                                    /* mullw */
        case 75: a64_smull(b, 0, 1, 2); a64_ubfm(b, true, 0, 0, 32, 63); break;   /* mulhw */
        case 11: a64_umull(b, 0, 1, 2); a64_ubfm(b, true, 0, 0, 32, 63); break;   /* mulhwu */
        case 459: a64_udiv(b, 0, 1, 2); break;                                   /* divwu: 0 for /0 */
        default: return false;
        }
        stg(t, 0, d);
        int x = (int)XO9(op);
        bool carries = x == 10 || x == 138 || x == 202 || x == 234 || x == 8 || x == 136 || x == 200 || x == 232;
        if (RCBIT(op))
            record(t);
        else
            t->keeps_flags = !carries;
        return true;
    }

    switch (XO10(op)) {
    case 0: /* cmp */
    case 32: /* cmpl */
        ldg(t, 1, a);
        ldg(t, 2, rb);
        a64_cmp(b, 1, 2);
        cr_from_flags(t, d >> 2, XO10(op) == 0);
        return true;
    case 19: /* mfcr */
        ldf(t, 0, FIELD(cr));
        stg(t, 0, d);
        t->keeps_flags = true;
        return true;
    case 144: { /* mtcrf */
        uint32_t fxm = (op >> 12) & 0xFF, m = 0;
        for (int i = 0; i < 8; i++)
            if (fxm & (0x80 >> i))
                m |= 0xF0000000u >> (4 * i);
        ldg(t, 1, d);
        ldf(t, 2, FIELD(cr));
        a64_mov32(b, 9, m);
        a64_log(b, A64_AND, 1, 1, 9);
        a64_log(b, A64_BIC, 2, 2, 9);
        a64_log(b, A64_ORR, 0, 1, 2);
        stf(t, 0, FIELD(cr));
        return true; /* the flags no longer describe any field */
    }
    case 339: { /* mfspr: XER, LR, CTR */
        uint32_t spr = ((op >> 16) & 31) | (((op >> 11) & 31) << 5);
        ldf(t, 0, spr == 1 ? FIELD(xer) : spr == 8 ? FIELD(lr) : FIELD(ctr));
        stg(t, 0, d);
        t->keeps_flags = true;
        return true;
    }
    case 467: { /* mtspr */
        uint32_t spr = ((op >> 16) & 31) | (((op >> 11) & 31) << 5);
        ldg(t, 0, d);
        stf(t, 0, spr == 1 ? FIELD(xer) : spr == 8 ? FIELD(lr) : FIELD(ctr));
        t->keeps_flags = true;
        return true;
    }
    /* Indexed loads and stores */
    case 23: case 55: case 87: case 119: case 279: case 311: case 343: case 375: case 534: case 790: {
        int x = (int)XO10(op);
        bool update = x == 55 || x == 119 || x == 311 || x == 375;
        int size = (x == 23 || x == 55 || x == 534) ? 4 : (x == 87 || x == 119) ? 1 : 2;
        ldg0(t, 1, a);
        ldg(t, 2, rb);
        a64_add(b, 1, 1, 2);
        load(t, size, x == 343 || x == 375, x == 534 || x == 790);
        stg(t, 0, d);
        if (update)
            stg(t, 1, a);
        t->keeps_flags = true;
        return true;
    }
    case 151: case 183: case 215: case 247: case 407: case 439: case 662: case 918: {
        int x = (int)XO10(op);
        bool update = x == 183 || x == 247 || x == 439;
        int size = (x == 151 || x == 183 || x == 662) ? 4 : (x == 215 || x == 247) ? 1 : 2;
        ldg0(t, 1, a);
        ldg(t, 2, rb);
        a64_add(b, 1, 1, 2);
        ldg(t, 2, d);
        if (update)
            stg(t, 1, a);
        store(t, size, x == 662 || x == 918);
        return true;
    }
    /* Logical, shifts, extends: result to rA */
    case 28: case 60: case 444: case 412: case 316: case 476: case 124: case 284: {
        static const struct { int x; uint32_t kind; bool invert; } L[] = {
            { 28, A64_AND, false }, { 60, A64_BIC, false }, { 444, A64_ORR, false }, { 412, A64_ORN, false },
            { 316, A64_EOR, false }, { 476, A64_AND, true }, { 124, A64_ORR, true }, { 284, A64_EON, false },
        };
        int i = 0;
        while (L[i].x != (int)XO10(op))
            i++;
        ldg(t, 1, d);
        if (rb == d && (XO10(op) == 444 || XO10(op) == 28)) { /* mr */
            a64_mov(b, false, 0, 1);
        } else {
            ldg(t, 2, rb);
            a64_log(b, L[i].kind, 0, 1, 2);
        }
        if (L[i].invert)
            a64_log(b, A64_ORN, 0, A64_ZR, 0);
        break;
    }
    case 954: ldg(t, 1, d); a64_sxtb(b, 0, 1); break; /* extsb */
    case 922: ldg(t, 1, d); a64_sxth(b, 0, 1); break; /* extsh */
    case 26: ldg(t, 1, d); a64_clz(b, 0, 1); break;   /* cntlzw */
    case 24: case 536: /* slw srw: by 0-63, 32 and up giving 0 */
        ldg(t, 1, d);
        ldg(t, 2, rb);
        a64_ubfx(b, 9, 2, 0, 6);
        a64_shiftv(b, true, XO10(op) == 24 ? 0 : 1, 0, 1, 9);
        break;
    case 792: /* sraw */
        ldg(t, 1, d);
        ldg(t, 2, rb);
        a64_ubfx(b, 9, 2, 0, 6);
        a64_sxtw(b, 10, 1);
        a64_shiftv(b, true, 2, 0, 10, 9);
        a64_shiftv(b, true, 0, 11, 0, 9);
        a64_addsub(b, A64_SUBS, true, A64_ZR, 11, 10, 0, 0);
        a64_cset(b, 12, A64_NE);
        a64_logic(b, A64_AND, false, 12, 12, 1, 1, 31);
        bits_into(t, 12, FIELD(xer), 29, 1, 9);
        stg(t, 0, a);
        if (RCBIT(op))
            record(t);
        return true;
    case 824: { /* srawi */
        int n = rb;
        ldg(t, 1, d);
        if (n == 0) {
            a64_mov(b, false, 0, 1);
            a64_mov(b, false, 12, A64_ZR);
        } else {
            a64_asr(b, 0, 1, n);
            a64_lsl(b, 9, 1, 32 - n);
            a64_logic(b, A64_AND, false, 9, 9, 1, 2, 31);
            a64_cmp_imm(b, 9, 0);
            a64_cset(b, 12, A64_NE);
        }
        bits_into(t, 12, FIELD(xer), 29, 1, 9);
        stg(t, 0, a);
        if (RCBIT(op))
            record(t);
        return true;
    }
    case 535: case 567: case 599: case 631: /* lfsx lfsux lfdx lfdux */
    case 663: case 695: case 727: case 759: case 983: { /* stfsx stfsux stfdx stfdux stfiwx */
        int x = (int)XO10(op);
        ldg0(t, 1, a);
        ldg(t, 2, rb);
        a64_add(b, 1, 1, 2);
        bool update = x == 567 || x == 631 || x == 695 || x == 759;
        if (x <= 631)
            fp_load(t, op, x >= 599, update);
        else
            fp_store(t, op, x == 983 ? FS_INT : x >= 727 ? FS_DOUBLE : FS_SINGLE, update);
        return true;
    }
    case 982: /* icbi */
        ldg0(t, 1, a);
        ldg(t, 2, rb);
        a64_add(b, 0, 1, 2);
        if (t->loop) {
            vc_spill(t);
            jit_call(&t->b, H_ICBI);
            vc_refill(t);
        } else {
            vc_flush(t);
            jit_call(&t->b, H_ICBI);
        }
        t->vc.xv = false;
        return true;
    case 54: case 86: case 246: case 278: case 470: case 758: /* data cache hints */
    case 598: case 854: case 306: case 370: case 566: case 146: case 210: case 242: /* sync and supervisor no-ops */
        t->keeps_flags = true;
        return true;
    default:
        return false;
    }
    /* The logical group's result. */
    stg(t, 0, a);
    if (RCBIT(op))
        record(t);
    else
        t->keeps_flags = true;
    return true;
}

/* The block's last instruction, a branch: its exits. */
static void emit_branch(tctx *t, uint32_t op, uint32_t pc)
{
    a64_buf *b = &t->b;
    uint32_t next = pc + 4;
    uint32_t not_taken[3];
    switch (OPCD(op)) {
    case 18: { /* b */
        int32_t li = (int32_t)(op << 6) >> 6 & ~3;
        uint32_t target = (op & 2) ? (uint32_t)li : pc + (uint32_t)li;
        if (op & 1) {
            a64_mov32(b, 0, next);
            stf(t, 0, FIELD(lr));
        }
        exit_to(t, target);
        return;
    }
    case 16: { /* bc */
        uint32_t target = (uint32_t)(int32_t)(int16_t)(op & 0xFFFC);
        if (!(op & 2))
            target += pc;
        if (op & 1) {
            a64_mov32(b, 0, next);
            stf(t, 0, FIELD(lr));
        }
        cond_branch(t, op, not_taken);
        exit_to(t, target);
        for (int i = 0; not_taken[i] != UINT32_MAX; i++)
            a64_patch_here(b, not_taken[i]);
        if (not_taken[0] != UINT32_MAX)
            exit_to(t, next);
        return;
    }
    default: { /* bclr, bcctr */
        bool to_lr = XO10(op) == 16;
        ldf(t, 12, to_lr ? FIELD(lr) : FIELD(ctr));
        a64_lsr(b, 12, 12, 2);
        a64_lsl(b, 12, 12, 2);
        if (to_lr) {
            cond_branch(t, op, not_taken);
        } else {
            uint32_t no_ctr = op | (4u << 21); /* bcctr doesn't count */
            cond_branch(t, no_ctr, not_taken);
        }
        /* LR is set either way: before the paths split, after the test
         * (which may have read the old LR's target into w12 already). */
        if (op & 1) {
            /* The tests branch away before this point; the not-taken path
             * sets LR itself below. */
            a64_mov32(b, 0, next);
            stf(t, 0, FIELD(lr));
        }
        exit_indirect(t);
        if (not_taken[0] != UINT32_MAX) {
            for (int i = 0; not_taken[i] != UINT32_MAX; i++)
                a64_patch_here(b, not_taken[i]);
            if (op & 1) {
                a64_mov32(b, 0, next);
                stf(t, 0, FIELD(lr));
            }
            exit_to(t, next);
        }
        return;
    }
    }
}

/* The branch back to its start of a block keeping vector registers from
 * round to round (vc_to_head done): round again while the budget covers
 * the block and no block was dropped (this one may have been); otherwise
 * out as a chained exit and the next block's budget test would go, the
 * registers given back. */
static void emit_loop_branch(tctx *t, uint32_t op, uint32_t pc)
{
    a64_buf *b = &t->b;
    uint32_t not_taken[3] = { UINT32_MAX };
    if (op & 1) {
        a64_mov32(b, 0, pc + 4);
        stf(t, 0, FIELD(lr));
    }
    if (OPCD(op) == 16)
        cond_branch(t, op, not_taken);
    a64_ldst(b, A64_LDRW, 9, JR_CTX, JIT_CTX(killed));
    uint32_t dropped = a64_here(b);
    a64_cbz(b, true, 9, 0);
    a64_addsub_imm(b, A64_SUBSI, true, HB, HB, t->ninsn);
    a64_bcond(b, A64_GE, (int32_t)t->loop_head - (int32_t)a64_here(b));
    a64_addsub_imm(b, A64_ADDI, true, HB, HB, t->ninsn);
    a64_patch_here(b, dropped);
    vcache head = t->vc;
    vc_flush(t);
    exit_pcs(t);
    a64_mov32(b, 0, t->pc);
    stf(t, 0, FIELD(pc));
    exit_plain(t);
    if (not_taken[0] != UINT32_MAX) {
        for (int i = 0; not_taken[i] != UINT32_MAX; i++)
            a64_patch_here(b, not_taken[i]);
        t->vc = head;
        vc_flush(t);
        exit_to(t, pc + 4);
    }
}

/* ------------------------------------------------------------------ */
/* Blocks */

/* State the liveness passes follow: the CR fields (0x80 for field 0) and
 * the FPSCR's FPRF. */
enum { LIVE_FPRF = 0x100, LIVE_ALL = 0x1FF, LOOKAHEAD = 16 };

BB_HOST static bool lookahead = true; /* off: everything taken to be read after every block */

static void state_use(uint32_t op, enum kind k, uint16_t *reads, uint16_t *writes)
{
    uint8_t rd, wr;
    bool frd, fwr;
    cr_use(op, k, &rd, &wr);
    fprf_use(op, k, &frd, &fwr);
    *reads = (uint16_t)(rd | (frd ? LIVE_FPRF : 0));
    *writes = (uint16_t)(wr | (fwr ? LIVE_FPRF : 0));
}

/* What the code at addr may read before it sets it: straight on, up to
 * LOOKAHEAD instructions, everything not yet set taken as read at a
 * branch (after its own test), at an instruction that ends blocks (sc,
 * a native call, a trap: those may read anything) or one the interpreter
 * runs.  *len: the bytes looked at. */
static uint16_t live_at(uint32_t addr, uint32_t *len)
{
    uint16_t need = 0, set = 0;
    uint32_t at = addr;
    for (int k = 0; k < LOOKAHEAD && set != LIVE_ALL; k++) {
        uint32_t op = jit_rd32(at);
        enum kind kd = classify(op);
        if (kd == K_STOP)
            break;
        uint16_t rd, wr;
        state_use(op, kd, &rd, &wr);
        need |= (uint16_t)(rd & ~set);
        set |= wr;
        at += 4;
        /* A store may change the code after it (the block it is in
         * leaves then, and what follows is translated afresh). */
        if (kd == K_BRANCH || kd == K_EXEC || may_store(op, kd))
            break;
    }
    *len = at - addr;
    return (uint16_t)(need | (LIVE_ALL & ~set));
}

static uint64_t now_ns(void)
{
    return bb_clock_ns();
}

/* Whether the translations are a G4's (vector instructions translated)
 * or a G3's (illegal: left to the interpreter, which says so). */
BB_HOST static bool jit_g4;

static uint64_t build_id(void)
{
    char id[256];
    snprintf(id, sizeof id, "ppc %d %s %s %zu %zu %zu %s", TRANSLATOR_VERSION, __DATE__, __TIME__, sizeof(ppc_cpu),
             sizeof(jit_ctx), offsetof(ppc_cpu, cr), jit_g4 ? "g4" : "g3");
    return jit_hash(id, strlen(id), 0);
}

/* Translate the block at pc (or take it from the cache).  A cache record
 * holds the host code followed by one word: the offset of the block's dead
 * path, where kill() points its entry. */
static jit_block *translate(uint32_t pc)
{
    uint64_t t0 = now_ns();
    if (jit_churning(&E, pc))
        return jit_marker(&E, pc, 0);
#if defined(__x86_64__)
again:;
#endif

    /* How far the block goes. */
    uint32_t ops[MAX_INSN];
    enum kind kinds[MAX_INSN];
    uint32_t n = 0;
    bool ends_in_branch = false;
    while (n < MAX_INSN) {
        uint32_t op = jit_rd32(pc + 4 * n);
        enum kind k = classify(op);
        if (k == K_STOP)
            break;
        ops[n] = op;
        kinds[n] = k;
        n++;
        if (k == K_BRANCH) {
            ends_in_branch = true;
            break;
        }
    }
    if (n == 0)
        return jit_marker(&E, pc, 4);

    jit_block *cached = jit_from_cache(&E, pc, 4 * n, 0);
    if (cached) {
        st.from_cache++;
        st.translate_ns += now_ns() - t0;
        return cached;
    }

    bool loop = false;
    if (ends_in_branch && (OPCD(ops[n - 1]) == 16 || OPCD(ops[n - 1]) == 18) && !(ops[n - 1] & 2)) {
        uint32_t last = ops[n - 1];
        int32_t disp = OPCD(last) == 18 ? (int32_t)(last << 6) >> 6 & ~3 : (int32_t)(int16_t)(last & 0xFFFC);
        loop = disp == -4 * (int32_t)(n - 1);
    }
retry:;
    tctx t = { 0 };
    t.b.p = scratch;
    t.b.cap = 16384 - 1;
    t.pc = pc;
    t.ninsn = n;
    t.flags_crf = -1;
    vc_start(&t, ops, kinds, n);

    /* What is read after the block: what its successors may read before
     * setting it (none known after blr or bctr: everything).  The block
     * then depends on the code looked at. */
    uint16_t live_out = LIVE_ALL;
    jit_dep deps[JIT_MAX_DEPS];
    int ndeps = 0;
    uint32_t last = ops[n - 1];
    if (lookahead && !(ends_in_branch && OPCD(last) == 19)) {
        uint32_t succ[2] = { pc + 4 * n, 0 };
        int nsucc = 1;
        if (ends_in_branch) {
            uint32_t bpc = pc + 4 * (n - 1);
            if (OPCD(last) == 18) {
                int32_t li = (int32_t)(last << 6) >> 6 & ~3;
                succ[0] = (last & 2) ? (uint32_t)li : bpc + (uint32_t)li;
            } else {
                uint32_t target = (uint32_t)(int32_t)(int16_t)(last & 0xFFFC);
                succ[0] = (last & 2) ? target : bpc + target;
                succ[1] = pc + 4 * n;
                nsucc = 2;
            }
        }
        live_out = 0;
        for (int k = 0; k < nsucc; k++) {
            uint32_t dlen;
            live_out |= live_at(succ[k], &dlen);
            if (dlen)
                deps[ndeps++] = (jit_dep){ succ[k], dlen };
        }
        if (live_out == LIVE_ALL)
            ndeps = 0;
    }

    /* CR fields and FPRF written and never read before the block ends or
     * writes them again.  Everything is kept up to date before a store,
     * after which the block may leave early (the store dropped translated
     * code: what follows, in the block or after it, may be new code that
     * reads it). */
    uint16_t live = live_out;
    for (int i = (int)n - 1; i >= 0; i--) {
        if (may_store(ops[i], kinds[i]))
            live = LIVE_ALL;
        uint16_t rd, wr;
        state_use(ops[i], kinds[i], &rd, &wr);
        uint16_t dead = (uint16_t)(wr & ~live);
        uint8_t m = 0;
        for (int f = 0; f < 8; f++)
            if (dead & (0x80 >> f))
                m |= (uint8_t)(1 << f);
        t.cr_dead[i] = m;
        t.fprf_dead[i] = !(live & LIVE_FPRF);
        live = (uint16_t)((live & ~wr) | rd);
    }
    vc_plan(&t, ops, kinds, n, loop);

    a64_buf *b = &t.b;
    a64_addsub_imm(b, A64_SUBSI, true, HB, HB, n);
    uint32_t to_over = a64_here(b);
    a64_bcond(b, A64_LT, 0);
    if (t.loop) {
        vc_loop_enter(&t);
        t.loop_head = a64_here(b);
    }

    for (uint32_t i = 0; i < n; i++) {
        uint32_t op = ops[i], ipc = pc + 4 * i;
        t.at = (int)i;
        t.last_pc = ipc;
        if (kinds[i] == K_BRANCH) {
            if (t.loop) {
                if (!vc_to_head(&t)) {
                    loop = false;
                    goto retry;
                }
                emit_loop_branch(&t, op, ipc);
            } else {
                vc_flush(&t);
                emit_branch(&t, op, ipc);
            }
            break;
        }
        if (OPCD(op) != 4)
            t.vc.xv = false; /* (x12 is anyone's) */
        t.stored = false;
        bool ok = kinds[i] == K_NATIVE && emit(&t, op, ipc);
        if (!ok) {
            execute(&t, op);
            t.keeps_flags = false;
            t.sets_flags = -1;
            t.stored = exec_stores(op);
        }
        if (t.stored && i + 1 < n) {
            /* A store into translated code: leave after this instruction,
             * the dispatcher translating what follows afresh. */
            uint32_t skip = jit_killed_check(b);
            vc_spill(&t);
            a64_addsub_imm(b, A64_ADDI, true, HB, HB, n - (i + 1));
            uint32_t ninsn = t.ninsn;
            t.ninsn = i + 1;
            exit_pcs(&t);
            t.ninsn = ninsn;
            a64_mov32(b, 0, ipc + 4);
            stf(&t, 0, FIELD(pc));
            exit_plain(&t);
            a64_patch_here(b, skip);
            t.flags_crf = -1;
            t.keeps_flags = false;
            t.sets_flags = -1;
        }
        if (t.sets_flags >= 0)
            t.flags_crf = t.sets_flags;
        else if (!t.keeps_flags)
            t.flags_crf = -1;
    }
    if (!ends_in_branch) {
        t.last_pc = pc + 4 * (n - 1);
        vc_flush(&t);
        exit_to(&t, pc + 4 * n);
    }
    a64_patch_here(b, to_over);
    a64_addsub_imm(b, A64_ADDI, true, HB, HB, n);
    uint32_t dead_at = a64_here(b);
    a64_mov32(b, 0, pc);
    stf(&t, 0, FIELD(pc));
    exit_plain(&t);
    if (b->full)
        return jit_marker(&E, pc, 4); /* too big: leave it to the interpreter */
#if defined(__x86_64__)
    /* Vector code the lowering can't take (an instruction it doesn't know,
     * or a feature this processor lacks): the block again, its vector
     * instructions left to the interpreter, so the rest still runs
     * translated. */
    if (t.vec && vec_kind == K_NATIVE && !E.shadow) {
        uint32_t bytes, dead_off;
        if (!jit_x64_lower(&E, b->p, b->n, dead_at, &bytes, &dead_off) && g_jit_x64_why_vec) {
            if (getenv("BLUEBOX_JIT_X64_DEBUG"))
                fprintf(stderr, "jit x64: block at %08X has its vector instructions interpreted: %s\n", pc,
                        g_jit_x64_why);
            st.vec_interpreted++;
            vec_kind = K_EXEC;
            goto again;
        }
    }
    vec_kind = K_NATIVE;
#endif

    jit_block *blk = jit_install(&E, pc, n, 4 * n, b->p, b->n, dead_at, deps, ndeps);
    if (blk) {
        st.translated++;
        jit_remember(&E, pc, n, 4 * n, 0, b->p, b->n, dead_at, deps, ndeps);
    }
    st.translate_ns += now_ns() - t0;
    return blk;
}

static bool setup(void)
{
    if (E.ready)
        return true;
    scratch = bb_host_malloc(16384 * 4);
    if (!scratch)
        return false;
    /* The pinned registers, in the order of their offsets. */
    E.npins = 0;
#if defined(__x86_64__)
    /* x86-64's host registers (jit_x64.h): the translator's busiest
     * registers, by their use in translated code. */
    static const uint8_t hot[] = { 9, 1, 0, 10, 2, 17, 16, 12 };
    E.x64_nhot = sizeof hot;
    memcpy(E.x64_hot, hot, sizeof hot);
#endif
    for (int i = 0; i < NGP_PINS; i++)
        E.pins[E.npins++] = gp_pins[i];
    for (int f = 0; f < 32; f++)
        if (pinned_fpr(f) >= 0)
            E.pins[E.npins++] = (jit_pin){ (uint8_t)pinned_fpr(f), JIT_PIN_D, (uint16_t)FPR(f) };
    for (int i = 1; i < E.npins; i++)
        for (int k = i; k > 0 && E.pins[k].off < E.pins[k - 1].off; k--) {
            jit_pin p = E.pins[k];
            E.pins[k] = E.pins[k - 1];
            E.pins[k - 1] = p;
        }
    if (!jit_engine_init(&E, CODE_PPC, 2, CODE_SIZE))
        return false;
    jit_g4 = ppc_altivec;
    E.build = build_id();
    E.translate = translate;
    E.ctx.helper[H_EXECUTE] = (void *)ppc_execute;
    E.ctx.helper[H_ST8] = (void *)st8;
    E.ctx.helper[H_ST16] = (void *)st16;
    E.ctx.helper[H_ST32] = (void *)st32;
    E.ctx.helper[H_ICBI] = (void *)do_icbi;
    return true;
}

bool ppc_jit_available(void) { return true; }

void ppc_jit_enable(bool on, const char *cache_dir, const char *cache_name)
{
    ppc_jit_enabled = on;
    jit_engine_cache(&E, cache_dir, cache_name);
}

uint64_t ppc_jit_run(ppc_cpu *c, uint64_t max)
{
    uint64_t start = c->icount;
    if (!E.ready && !setup()) {
        ppc_jit_enabled = false;
        while (!c->halted && !c->stop && c->icount - start < max)
            ppc_step(c);
        return c->icount - start;
    }
    if (jit_g4 != ppc_altivec) { /* the processor changed (a test, a new machine) */
        jit_g4 = ppc_altivec;
        jit_flush(&E);
        E.build = build_id();
        char dir[sizeof E.cache_dir], name[sizeof E.cache_name];
        memcpy(dir, E.cache_dir, sizeof dir);
        memcpy(name, E.cache_name, sizeof name);
        jit_engine_cache(&E, dir, name);
    }
    E.ctx.mem = g_mem;
    /* A trace hook set meanwhile (the debugger's, from a native that
     * stopped in it) sends the rest of the run to the interpreter. */
    uint32_t settle = 0;
    while (!c->halted && !c->stop && !c->trace) {
        uint64_t done = c->icount - start;
        if (done >= max)
            break;
        uint64_t left = max - done;
        c->pc &= ~3u; /* the word a branch's low bits are in, as ppc_step */
        jit_block *b = jit_lookup(&E, c->pc);
        /* Near a slice's end the interpreter takes what is left, and at a
         * slice's start what is left of a block the last one ended in:
         * blocks made there, one an instruction further on each time,
         * would be suffixes of others, which no other run starts at. */
        if (!b && settle < MAX_INSN && done == settle && jit_inside(&E, c->pc))
            settle++;
        else if (!b && !(done && left < MAX_INSN))
            b = translate(c->pc);
        if (!b || !b->ninsn || b->ninsn > left) {
            ppc_step(c);
            st.interpreted++;
            continue;
        }
        E.ctx.watch_lo = g_watch_lo;
        E.ctx.watch_len = g_watch_len;
        E.ctx.last_stub = NULL;
        E.ctx.killed = 0;
        uint64_t ran = left - jit_enter(&E, c, (int64_t)left, b->entry);
        c->icount += ran;
        c->tb += ran;
        st.jitted += ran;
        st.blocks++;
        /* Chain the exit just taken to its successor. */
        if (E.ctx.last_stub) {
            uint64_t gen = E.generation;
            c->pc &= ~3u;
            jit_block *n = jit_lookup(&E, c->pc);
            if (!n)
                n = translate(c->pc);
            jit_chain(&E, n, gen);
        }
    }
    return c->icount - start;
}

void ppc_jit_get_stats(ppc_jit_stats *s)
{
    *s = st;
    s->invalidated = E.invalidated;
    s->flushes = E.flushes;
    s->chained = E.chained;
    s->cache_moved = E.cache_moved;
    s->cache_fixed = E.cache_fixed;
#if defined(__x86_64__)
    s->unlowered = E.x64_unlowered;
#endif
}

int ppc_jit_vector_registers(int n)
{
    int was = vc_limit;
    vc_limit = n < 0 ? 32 : n;
    if (E.ready)
        jit_flush(&E);
    return was;
}

int ppc_jit_x64_features(const char *off)
{
#if defined(__x86_64__)
    jit_x64_features(off);
    if (E.ready)
        jit_flush(&E);
    return jit_x64_level();
#else
    (void)off;
    return -1;
#endif
}

uint32_t ppc_jit_pretranslate(uint32_t pc, uint32_t *ninsn)
{
    *ninsn = 0;
    if (!setup())
        return 0;
    E.ctx.mem = g_mem;
    pc &= ~3u;
    jit_block *b = jit_lookup(&E, pc);
    E.relocate_now = true; /* (the program may load its code elsewhere when it runs) */
    if (!b)
        b = translate(pc);
    E.relocate_now = false;
    if (!b)
        return 0;
    *ninsn = b->ninsn;
    return b->len;
}

void ppc_jit_cache_counts(uint64_t *records, uint64_t *bytes) { jit_engine_cache_counts(&E, records, bytes); }

/* ------------------------------------------------------------------ */
/* Differential self-test */

static uint32_t rnd(uint32_t *s)
{
    *s ^= *s << 13;
    *s ^= *s >> 17;
    *s ^= *s << 5;
    return *s;
}

/* A random instruction of the kinds translated, writing none of r29-r31
 * (the scratch area's bases and index), its memory operands inside the
 * scratch area. */
/* A vector instruction (any of opcode 4's, the loads and stores off r31
 * and r30). */
static uint32_t random_vec_op(uint32_t *s)
{
    if (rnd(s) % 8 == 0) {
        static const uint32_t x[] = { 6, 38, 7, 39, 71, 103, 359, 135, 167, 199, 231, 487, 342, 822 };
        uint32_t xo = x[rnd(s) % 14];
        return 31u << 26 | (rnd(s) % 32) << 21 | 31u << 16 | 30u << 11 | xo << 1;
    }
    for (;;) {
        uint32_t op = 4u << 26 | (rnd(s) & 0x03FFFFFFu);
        if ((op & 0x7FF) == 1604 && rnd(s) % 4) /* mtvscr, now and then */
            continue;
        if (ppc_vec_insn(op))
            return op;
    }
}

/* Vector instructions are among those random_op makes (most of them). */
BB_HOST static bool selftest_vec;

static uint32_t random_op(uint32_t *s)
{
    if (selftest_vec && rnd(s) % 4)
        return random_vec_op(s);
    for (;;) {
        uint32_t r = rnd(s);
        uint32_t d = rnd(s) % 29, a = rnd(s) % 32, b = rnd(s) % 32, imm = rnd(s) & 0xFFFF;
        uint32_t rc = rnd(s) & 1;
        uint32_t crf = (rnd(s) % 8) << 2;
        if (rnd(s) % 4 == 0)
            imm = (uint32_t)(int32_t)(int16_t)(rnd(s) % 64 - 32) & 0xFFFF;
        switch (r % 30) {
        case 0: { static const uint32_t o[] = { 7, 8, 12, 13, 14, 15 };
            return o[rnd(s) % 6] << 26 | d << 21 | a << 16 | imm; }
        case 1: return (rnd(s) & 1 ? 10u : 11u) << 26 | crf << 21 | a << 16 | imm;
        case 2: { static const uint32_t o[] = { 24, 25, 26, 27, 28, 29 };
            return o[rnd(s) % 6] << 26 | a << 21 | (d) << 16 | imm; }
        case 3: case 4: { /* rotates */
            uint32_t o = (uint32_t[]){ 20, 21, 23 }[rnd(s) % 3];
            return o << 26 | a << 21 | d << 16 | b << 11 | (rnd(s) % 32) << 6 | (rnd(s) % 32) << 1 | rc;
        }
        case 5: case 6: case 7: { /* arithmetic */
            static const uint32_t x[] = { 266, 10, 138, 234, 202, 40, 8, 136, 232, 200, 104, 235, 75, 11, 459, 491 };
            uint32_t oe = rnd(s) % 8 == 0;
            return 31u << 26 | d << 21 | a << 16 | b << 11 | oe << 10 | x[rnd(s) % 16] << 1 | rc;
        }
        case 8: case 9: { /* logical, shifts */
            static const uint32_t x[] = { 28, 60, 444, 412, 316, 476, 124, 284, 954, 922, 26, 24, 536, 792, 824 };
            return 31u << 26 | a << 21 | d << 16 | b << 11 | x[rnd(s) % 15] << 1 | rc;
        }
        case 10: /* cmp, cmpl */
            return 31u << 26 | crf << 21 | a << 16 | b << 11 | (rnd(s) & 1 ? 32u : 0u) << 1;
        case 11: { /* mfcr, mtcrf, mfspr/mtspr xer lr ctr */
            uint32_t spr = (uint32_t[]){ 1, 8, 9 }[rnd(s) % 3];
            uint32_t sprf = (spr & 31) << 16 | (spr >> 5) << 11;
            switch (rnd(s) % 4) {
            case 0: return 31u << 26 | d << 21 | 19u << 1;
            case 1: return 31u << 26 | d << 21 | (rnd(s) & 0xFF) << 12 | 144u << 1;
            case 2: return 31u << 26 | d << 21 | sprf | 339u << 1;
            default: return 31u << 26 | d << 21 | sprf | 467u << 1;
            }
        }
        case 12: case 13: case 14: { /* D-form loads and stores off r31 */
            static const uint32_t o[] = { 32, 34, 40, 42, 36, 38, 44, 48, 50, 52, 54 };
            uint32_t oo = o[rnd(s) % 11];
            return oo << 26 | (oo >= 48 ? rnd(s) % 32 : d) << 21 | 31u << 16 | (rnd(s) & 0x7FF8);
        }
        case 15: case 16: { /* X-form loads and stores, r31 + r30 */
            static const uint32_t x[] = { 23, 87, 279, 343, 151, 215, 407, 534, 790, 662, 918 };
            return 31u << 26 | d << 21 | 31u << 16 | 30u << 11 | x[rnd(s) % 11] << 1;
        }
        case 17: { /* update forms off r29, kept pointing in the area below */
            static const uint32_t o[] = { 33, 35, 41, 43, 37, 39, 45 };
            uint32_t dd = rnd(s) % 28;
            return o[rnd(s) % 7] << 26 | dd << 21 | 29u << 16 | ((rnd(s) % 64) * 4);
        }
        case 18: case 22: case 23: { /* floating-point arithmetic */
            static const uint32_t x5[] = { 18, 20, 21, 22, 23, 24, 25, 26, 28, 29, 30, 31 };
            uint32_t o = rnd(s) & 1 ? 59u : 63u;
            return o << 26 | (rnd(s) % 32) << 21 | (rnd(s) % 32) << 16 | (rnd(s) % 32) << 11 | (rnd(s) % 32) << 6 |
                   x5[rnd(s) % 12] << 1 | rc;
        }
        case 19: /* condition register logic, mcrf */
            if (rnd(s) % 4 == 0)
                return 19u << 26 | crf << 21 | (rnd(s) % 8) << 18;
            return 19u << 26 | (rnd(s) % 32) << 21 | (rnd(s) % 32) << 16 | (rnd(s) % 32) << 11 |
                   (uint32_t[]){ 33, 129, 193, 225, 257, 289, 417, 449 }[rnd(s) % 8] << 1;
        case 24: case 25: { /* opcode 63's X forms */
            static const uint32_t x[] = { 0, 32, 12, 14, 15, 38, 70, 40, 72, 136, 264, 64, 134, 583, 711, 12, 0 };
            uint32_t xo = x[rnd(s) % 17], fd = rnd(s) % 32, fa = rnd(s) % 32, fb = rnd(s) % 32;
            switch (xo) {
            case 0: case 32: return 63u << 26 | crf << 21 | fa << 16 | fb << 11 | xo << 1;
            case 64: return 63u << 26 | crf << 21 | (rnd(s) % 8) << 18 | xo << 1;
            case 134: return 63u << 26 | crf << 21 | (rnd(s) & 0xF) << 12 | xo << 1 | rc;
            case 711: return 63u << 26 | (rnd(s) & 0xFF) << 17 | fb << 11 | xo << 1 | rc;
            case 38: case 70: /* not the rounding mode: fctiw gets it from the start */
                return 63u << 26 | (rnd(s) % 30) << 21 | xo << 1 | rc;
            default: return 63u << 26 | fd << 21 | fb << 11 | xo << 1 | rc;
            }
        }
        case 26: case 27: { /* floating-point loads and stores, D and X forms */
            static const uint32_t o[] = { 48, 50, 52, 54 };
            static const uint32_t x[] = { 535, 599, 663, 727, 983 };
            uint32_t fr = rnd(s) % 32;
            if (rnd(s) & 1)
                return o[rnd(s) % 4] << 26 | fr << 21 | 31u << 16 | (rnd(s) & 0x7FF8);
            return 31u << 26 | fr << 21 | 31u << 16 | 30u << 11 | x[rnd(s) % 5] << 1;
        }
        case 28: { /* their update forms off r29 */
            static const uint32_t o[] = { 49, 51, 53, 55 };
            return o[rnd(s) % 4] << 26 | (rnd(s) % 32) << 21 | 29u << 16 | ((rnd(s) % 64) * 4);
        }
        case 20: /* srawi with small shifts too */
            return 31u << 26 | a << 21 | d << 16 | (rnd(s) % 32) << 11 | 824u << 1 | rc;
        case 21: /* stmw off r31 */
            return 47u << 26 | (rnd(s) % 32) << 21 | 31u << 16 | (rnd(s) & 0xFF0);
        default:
            continue;
        }
    }
}

/* A double for a floating-point register: ordinary values, and often the
 * edges (zeros, infinities, NaNs with payloads, denormals, values a single
 * rounds or overflows, halfway cases, the integer conversion's limits). */
static uint64_t random_double(uint32_t *s)
{
    static const double edge[] = {
        0.0, -0.0, 1.0, -1.0, 0.5, 1.5, 2.5, -2.5, 3.0, 1e-40, -1e-40, 3.4028234663852886e38,
        3.4028235677973366e38, 3.5e38, -3.5e38, 1.0000000596046448, 1.0000000894069672, 2147483647.0,
        2147483647.5, 2147483648.0, -2147483648.0, -2147483648.5, -2147483649.0, 1e300, 1e-300, 4.9e-324,
    };
    uint64_t v;
    double d;
    switch (rnd(s) % 8) {
    case 0: /* any bits */
        return (uint64_t)rnd(s) << 32 | rnd(s);
    case 1:
        d = edge[rnd(s) % (sizeof edge / sizeof edge[0])];
        break;
    case 2: { /* infinities and NaNs, quiet and signalling, with payloads */
        v = 0x7FF0000000000000ull | (rnd(s) & 1 ? 0x8000000000000000ull : 0);
        switch (rnd(s) % 3) {
        case 0: break;
        case 1: v |= 0x0008000000000000ull | (uint64_t)(rnd(s) & 0xFFFF) << 16; break;
        default: v |= ((uint64_t)rnd(s) << 20 | rnd(s)) & 0x0007FFFFFFFFFFFFull; v |= 1; break;
        }
        return v;
    }
    case 3: /* denormals */
        return (rnd(s) & 1 ? 0x8000000000000000ull : 0) | (((uint64_t)rnd(s) << 32 | rnd(s)) & 0x000FFFFFFFFFFFFFull);
    case 4: { /* singles, and singles with bits below their precision */
        uint32_t f = rnd(s);
        float x;
        memcpy(&x, &f, 4);
        d = x;
        memcpy(&v, &d, 8);
        if (rnd(s) & 1)
            v ^= rnd(s) & 0x1FFFFFFF;
        return v;
    }
    default:
        d = (double)(int32_t)rnd(s) / (double)(1u << (rnd(s) % 24));
        break;
    }
    memcpy(&v, &d, 8);
    return v;
}

/* Chained blocks: runs of random instructions, each ending in a branch
 * forward (to a later run or the end) on a random condition, and a NATIVE
 * opcode at the end, which stops both runs (no native hook); with `loop`,
 * a bdnz back to the start before it, so the chained exits are taken
 * again and again.  Returns the number of words. */
static int random_chain(uint32_t *s, uint32_t *code, int cap, bool loop)
{
    int nruns = 2 + (int)(rnd(s) % 5), n = 0;
    int starts[8], fix[8];
    for (int r = 0; r < nruns; r++) {
        starts[r] = n;
        int len = 1 + (int)(rnd(s) % 12);
        for (int i = 0; i < len && n < cap - 2; i++)
            code[n++] = random_op(s);
        fix[r] = n;
        code[n++] = 0; /* the branch, below */
    }
    starts[nruns] = n;
    if (loop) {
        code[n] = 16u << 26 | 16u << 21 | ((uint32_t)(-4 * n) & 0xFFFC);
        n++;
    }
    code[n++] = PPC_NATIVE_OP;
    for (int r = 0; r < nruns; r++) {
        int to = starts[r + 1 + (int)(rnd(s) % (uint32_t)(nruns - r))];
        uint32_t disp = (uint32_t)(4 * (to - fix[r]));
        uint32_t bo = (uint32_t[]){ 12, 4, 16, 18, 20, 8, 0, 12, 4 }[rnd(s) % 9];
        uint32_t lk = rnd(s) % 8 == 0;
        if (rnd(s) % 6 == 0)
            code[fix[r]] = 18u << 26 | (disp & 0x03FFFFFC) | lk;
        else
            code[fix[r]] = 16u << 26 | bo << 21 | (rnd(s) % 32) << 16 | (disp & 0xFFFC) | lk;
    }
    return n;
}

/* A loop of one block: random instructions and a conditional branch back
 * to the first (on the counter, a CR bit or both, now and then setting
 * LR), then a NATIVE opcode.  Returns the number of words. */
static int random_self_loop(uint32_t *s, uint32_t *code, int cap)
{
    int n = 0, len = 1 + (int)(rnd(s) % 30);
    for (int i = 0; i < len && n < cap - 2; i++)
        code[n++] = random_op(s);
    uint32_t bo = (uint32_t[]){ 16, 16, 16, 0, 8, 4, 12, 20 }[rnd(s) % 8];
    code[n] = 16u << 26 | bo << 21 | (rnd(s) % 32) << 16 | ((uint32_t)(-4 * n) & 0xFFFC) | (rnd(s) % 8 == 0);
    n++;
    code[n++] = PPC_NATIVE_OP;
    return n;
}

/* A word of a vector register: often a float at an edge (zeros, the
 * least normal and denormals, infinities, NaNs quiet and signalling with
 * payloads, the conversions' limits), or an integer at saturation's. */
static uint32_t random_vword(uint32_t *s)
{
    static const uint32_t edge[] = {
        0x00000000, 0x80000000, 0x00800000, 0x80800000, 0x007FFFFF, 0x807FFFFF, 0x00000001, 0x80000001,
        0x7F800000, 0xFF800000, 0x7FC00000, 0xFFC00000, 0x7F800001, 0x7FA00000, 0xFFBFFFFF, 0x3F800000,
        0xBF800000, 0x3F000000, 0x3FC00000, 0x40200000, 0xC0200000, 0x4F000000, 0xCF000000, 0x4F800000,
        0x4EFFFFFF, 0x7F7FFFFF, 0x00FFFFFF, 0x7FFFFFFF, 0x7FFF8000, 0x80007FFF, 0xFFFF0001, 0x00010000,
    };
    uint32_t r = rnd(s);
    switch (rnd(s) % 6) {
    case 0: return edge[r % (sizeof edge / sizeof edge[0])];
    case 1: return edge[r % 32] ^ (rnd(s) & 0x0000000F); /* near one */
    case 2: { /* an ordinary float */
        float f = (float)(int32_t)r / (float)(1u << (rnd(s) % 24));
        uint32_t u;
        memcpy(&u, &f, 4);
        return u;
    }
    case 3: return (r & 0x007FFFFFu) | (rnd(s) & 1 ? 0x80000000u : 0); /* a denormal */
    case 4: return (uint32_t)(int32_t)(int8_t)r * 0x01010101u ^ (rnd(s) & 0x03030303u); /* small bytes */
    default: return r;
    }
}

static void selftest_watch(gaddr a, uint32_t len) { (void)a, (void)len; }

int ppc_jit_selftest_vec(uint32_t seed, int blocks, uint32_t code_at, uint32_t scratch, char *why, int whylen)
{
    bool was = ppc_altivec;
    ppc_altivec = true;
    selftest_vec = true;
    int bad = ppc_jit_selftest(seed, blocks, code_at, scratch, why, whylen);
    selftest_vec = false;
    ppc_altivec = was;
    return bad;
}

int ppc_jit_selftest(uint32_t seed, int blocks, uint32_t code_at, uint32_t scratch, char *why, int whylen)
{
    uint32_t s = seed ? seed : 1;
    int bad = 0;
    why[0] = 0;
    enum { AREA = 0x10000, BEYOND = 0x400000 };
    uint8_t *before = bb_host_malloc(AREA), *after_i = bb_host_malloc(AREA);
    if (!before || !after_i) {
        bb_host_free(before);
        bb_host_free(after_i);
        return -1;
    }
    bool was = ppc_jit_enabled;
    /* Stores into part of the area go through the store watch (a helper
     * call, the pinned registers stored and loaded around it). */
    gaddr was_lo = g_watch_lo, was_len = g_watch_len;
    void (*was_fn)(gaddr, uint32_t) = g_watch_fn;
    g_watch_fn = selftest_watch;
    jit_churn_watch(false); /* every block at one place, each translated */
    if (E.npool)
        jit_flush(&E); /* (and no churning pc's marker left from before) */
    for (int iter = 0; iter < blocks; iter++) {
        /* Odd iterations chain blocks, CR fields and FPRF then looked for
         * after each (the run ends at a NATIVE opcode, before which
         * everything is kept, so all of it is compared).  Some loop, the
         * JIT running them twice (translated and chained, then again
         * through the chained exits; half of them one block branching
         * back to itself, which keeps vector registers from round to
         * round), some stop on the instruction count
         * in the middle, and some are in the area the stores go to, which
         * may write over code ahead of them. */
        bool chained = iter & 1;
        bool loop = chained && rnd(&s) % 2 == 0;
        bool self = loop && rnd(&s) % 2 == 0; /* a block that loops to itself */
        uint32_t base = chained && rnd(&s) % 4 == 0 ? scratch + 0x4000 : code_at;
        g_watch_lo = scratch + (rnd(&s) % 4) * 0x2000;
        g_watch_len = rnd(&s) % 2 ? 0x1000 : 0;
        uint32_t code[160];
        int n, words;
        uint32_t end;
        uint64_t count;
        if (chained) {
            words = self ? random_self_loop(&s, code, 150) : random_chain(&s, code, 150, loop);
            n = words - 1;
            end = base + 4 * (uint32_t)n;
            /* (A loop's update forms walk r29 up through the megabytes
             * above the area, cleared before each run.) */
            count = rnd(&s) % 3 == 0 ? 1 + rnd(&s) % 200 : loop ? 2000 : 100000;
        } else {
            n = 1 + (int)(rnd(&s) % 40);
            for (int i = 0; i < n; i++)
                code[i] = random_op(&s);
            if (rnd(&s) % 8 == 0) /* lmw last (it writes r31, the area's base) */
                code[n - 1] = 46u << 26 | (rnd(&s) % 32) << 21 | 31u << 16 | (rnd(&s) & 0xFF0);
            /* A conditional branch on a random CR bit (or the counter) to
             * either of two addresses holding a NATIVE opcode. */
            uint32_t bo = (uint32_t[]){ 12, 4, 16, 18, 20, 8, 0 }[rnd(&s) % 7];
            uint32_t bi = rnd(&s) % 32;
            end = base + 4 * (uint32_t)n;
            code[n] = 16u << 26 | bo << 21 | bi << 16 | 8u; /* bc to end + 8 */
            if (rnd(&s) % 4 == 0) /* or blr / bctr */
                code[n] = 19u << 26 | (bo | 0) << 21 | bi << 16 | ((rnd(&s) & 1) ? 16u : 528u) << 1;
            if ((code[n] >> 26) == 19 && ((code[n] >> 1) & 0x3FF) == 528)
                code[n] |= 4u << 21; /* bcctr with a counter test is invalid */
            code[n + 1] = PPC_NATIVE_OP;
            code[n + 2] = PPC_NATIVE_OP;
            words = n + 3;
            count = (uint64_t)n + 1;
        }

        ppc_cpu start;
        ppc_init(&start);
        for (int i = 0; i < 32; i++) {
            start.gpr[i] = rnd(&s);
            if (rnd(&s) % 4 == 0)
                start.gpr[i] = rnd(&s) % 8;
            start.fpr[i] = random_double(&s);
        }
        start.gpr[31] = scratch + 0x100;
        start.gpr[30] = rnd(&s) % 0x8000;
        start.gpr[29] = scratch + 0x8000;
        start.cr = rnd(&s);
        start.xer = rnd(&s) & 0xE000007Fu;
        start.fpscr = rnd(&s);
        start.ctr = rnd(&s) % 3;
        start.lr = rnd(&s) % 2 ? end + 4 : end + 8;
        start.ctr = rnd(&s) % 2 ? start.ctr : (rnd(&s) % 2 ? end + 4 : end + 8);
        if (loop)
            start.ctr = 1 + rnd(&s) % (self ? 40 : 6);
        start.pc = base;
        start.op_pc = base - 4;
        for (int v = 0; v < 32; v++)
            for (int i = 0; i < 4; i++) {
                uint32_t w = random_vword(&s);
                for (int k = 0; k < 4; k++)
                    start.vr[v][4 * i + k] = (uint8_t)(w >> (24 - 8 * k));
            }
        start.vscr = (rnd(&s) % 4 ? PPC_VSCR_NJ : 0) | (rnd(&s) % 4 == 0 ? PPC_VSCR_SAT : 0);
        for (uint32_t i = 0; i < AREA; i++)
            before[i] = (uint8_t)rnd(&s);
        for (uint32_t i = 0; i + 8 <= AREA; i += 8) /* some doubles worth loading */
            if (rnd(&s) % 4 == 0) {
                uint64_t v = random_double(&s);
                for (int k = 0; k < 8; k++)
                    before[i + (uint32_t)k] = (uint8_t)(v >> (56 - 8 * k));
            }

        /* The interpreter. */
        gput(scratch, before, AREA);
        memset(g_mem + scratch + AREA, 0, BEYOND);
        for (int i = 0; i < words; i++)
            wr32(base + 4 * (uint32_t)i, code[i]);
        ppc_cpu ci = start;
        ppc_jit_enabled = false;
        ppc_run(&ci, count);
        memcpy(after_i, g_mem + scratch, AREA);

        /* The JIT, from the same state (a loop twice: the second run
         * through the exits the first chained). */
        ppc_cpu cj = start;
        ppc_jit_enabled = true;
        if (chained)
            jit_flush(&E);
        for (int pass = 0; pass < (loop ? 2 : 1); pass++) {
            gput(scratch, before, AREA);
            memset(g_mem + scratch + AREA, 0, BEYOND);
            for (int i = 0; i < words; i++)
                wr32(base + 4 * (uint32_t)i, code[i]);
            cj = start;
            ppc_run(&cj, count);
        }

        const char *what = NULL;
        int which = -1;
        for (int i = 0; i < 32 && !what; i++)
            if (ci.gpr[i] != cj.gpr[i]) {
                what = "gpr";
                which = i;
            }
        for (int i = 0; i < 32 && !what; i++)
            if (ci.fpr[i] != cj.fpr[i]) {
                what = "fpr";
                which = i;
            }
        for (int i = 0; i < 32 && !what; i++)
            if (memcmp(ci.vr[i], cj.vr[i], 16)) {
                what = "vr";
                which = i;
            }
        /* A run the count stops at a block's entry may leave CR fields and
         * FPRF stale where the code there sets them before reading them
         * (what the lookahead leaves out), as it may op_pc and prev_pc;
         * only a run that reached the NATIVE opcode has them all exact. */
        if (!what) {
            if (ci.halted && ci.cr != cj.cr) what = "cr";
            else if (ci.vscr != cj.vscr) what = "vscr";
            else if (ci.xer != cj.xer) what = "xer";
            else if (ci.lr != cj.lr) what = "lr";
            else if (ci.ctr != cj.ctr) what = "ctr";
            else if (ci.pc != cj.pc) what = "pc";
            else if ((ci.fpscr ^ cj.fpscr) & (ci.halted ? ~0u : ~0x1F000u)) what = "fpscr";
            else if (ci.icount != cj.icount) what = "icount";
            else if (ci.tb != cj.tb) what = "tb";
            else if (ci.halted && ci.op_pc != cj.op_pc) what = "op_pc";
            /* (A store that drops code ahead leaves at once: when that is
             * the first instruction of a block entered by a chained exit,
             * prev_pc still names an earlier block's.) */
            else if (ci.halted && base == code_at && ci.prev_pc != cj.prev_pc) what = "prev_pc";
            else if (ci.halted != cj.halted) what = "halted";
            else if (memcmp(after_i, g_mem + scratch, AREA)) what = "memory";
        }
        if (what) {
            if (!bad) {
                int at = snprintf(why, (size_t)whylen, "block %d (%s%s%s, %d words, %llu of %llu run): %s", iter,
                                  chained ? "chained" : "one block", self ? ", a loop of one block" : loop ? ", a loop" : "", base != code_at ? ", among the stores" : "", words,
                                  (unsigned long long)ci.icount, (unsigned long long)count, what);
                if (which >= 0 && what[0] == 'v') {
                    at += snprintf(why + at, (size_t)(whylen - at), "%d ", which);
                    for (int k = 0; k < 16; k++)
                        at += snprintf(why + at, (size_t)(whylen - at), "%02X", ci.vr[which][k]);
                    at += snprintf(why + at, (size_t)(whylen - at), " vs ");
                    for (int k = 0; k < 16; k++)
                        at += snprintf(why + at, (size_t)(whylen - at), "%02X", cj.vr[which][k]);
                } else if (which >= 0)
                    at += snprintf(why + at, (size_t)(whylen - at), "%d %016llX vs %016llX", which,
                                   (unsigned long long)(what[0] == 'g' ? ci.gpr[which] : ci.fpr[which]),
                                   (unsigned long long)(what[0] == 'g' ? cj.gpr[which] : cj.fpr[which]));
                else if (!strcmp(what, "cr"))
                    at += snprintf(why + at, (size_t)(whylen - at), " %08X vs %08X", ci.cr, cj.cr);
                else if (!strcmp(what, "xer"))
                    at += snprintf(why + at, (size_t)(whylen - at), " %08X vs %08X", ci.xer, cj.xer);
                else if (!strcmp(what, "vscr"))
                    at += snprintf(why + at, (size_t)(whylen - at), " %08X vs %08X", ci.vscr, cj.vscr);
                else if (!strcmp(what, "fpscr"))
                    at += snprintf(why + at, (size_t)(whylen - at), " %08X vs %08X", ci.fpscr, cj.fpscr);
                for (int i = 0; i < words && at < whylen - 10; i++)
                    at += snprintf(why + at, (size_t)(whylen - at), " %08X", code[i]);
            }
            bad++;
        }
    }
    ppc_jit_enabled = was;
    g_watch_lo = was_lo;
    g_watch_len = was_len;
    g_watch_fn = was_fn;
    jit_churn_watch(true);
    bb_host_free(before);
    bb_host_free(after_i);
    return bad;
}

#endif
