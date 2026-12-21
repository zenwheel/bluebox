/*
 * 68k JIT: basic blocks of 68020 code translated to arm64, on the block
 * engine the PowerPC JIT uses (jit.h).  See m68k.h.
 *
 * A block runs from an address to its first change of flow (Bcc, BRA,
 * BSR, DBcc, JMP, JSR, RTS, RTD), at most 64 instructions.  Translated:
 * MOVE, MOVEA, MOVEQ, MOVEM, LEA, PEA, CLR, NEG, NOT, TST, EXT, EXTB,
 * SWAP, EXG, ADD, ADDA, ADDI, ADDQ, SUB, SUBA, SUBI, SUBQ, CMP, CMPA,
 * CMPI, AND, ANDI, OR, ORI, EOR, EORI, MULU.W, MULS.W, LSL, LSR and ASR by
 * an immediate count, Scc, LINK, UNLK and NOP, in every addressing mode
 * (the 68020's full-format index and memory-indirect ones too).  Other
 * instructions whose length the translator can tell (bit operations,
 * shifts and rotates by a register, ASL, ROXd, ADDX, SUBX, NEGX, CMPM,
 * MOVE to and from CCR and SR, MULL, DIVL, DIVU, DIVS, CHK, BCD, bit
 * fields, TAS ...) run inside the block through the interpreter's
 * cpu_execute_at; when one takes an exception the block leaves at once.
 * A-line traps, the NATIVE opcode, TRAP, RTE, STOP and the floating point
 * unit end the block, and the interpreter runs them.
 *
 * Guest registers (D0-D7 then A0-A7, which the translator numbers 0-15,
 * and FP0-FP7) stay in host registers for the whole of a run, across
 * blocks and the jumps between them (pinned, jit.h): loaded when the
 * dispatcher enters translated code, stored when it leaves and around
 * every helper call (cpu_execute_at, the store watch's, the devices'), so
 * the cpu68k is exact whenever anything but translated code looks at it;
 * SR and the rest are used in place.  Memory goes through the arena with the address
 * mask the block was translated for, stores through the screen watch and
 * the code map as the interpreter's do (pushes, as cpu_push32, unwatched),
 * and loads and stores in a megabyte a device answers in (g_hw_map: the
 * VIA, SCC, IWM and sound chip at $50Fxxxxx) through g_hw_read and
 * g_hw_write as well.
 *
 * Condition codes are not computed where nothing reads them.  A pass
 * over the block finds, for each instruction, which of X N Z V C are read
 * after it before something sets them again; after the block, those its
 * successors may read before setting them (looked for along up to 16
 * instructions from each known successor; everything after an indirect
 * jump, a trap or an instruction the JIT doesn't know; X always).  The
 * block then depends on the code looked at, and goes when it is written.
 * An instruction whose flags nothing reads sets none.  A Bcc, DBcc or Scc
 * whose flags were set by an instruction in the block, the host flags
 * untouched since, branches on the host's (set from operands shifted to
 * the top of the register, so byte and word results flag as the 68k
 * does), and they are stored in SR only if read again later.  So between
 * blocks, SR's N Z V C may be stale where the code that follows sets them
 * before reading them, and op_pc and op name an earlier instruction when
 * a run stops at a block's entry after a chained exit; neither is read
 * there (traps and exceptions run in the interpreter, which sets them).
 */
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "bbclock.h"
#include "jit.h"
#include "m68k.h"

BB_HOST bool cpu_jit_enabled;

#if !(defined(__aarch64__) || defined(__arm64__) || defined(__x86_64__))

bool cpu_jit_available(void) { return false; }
void cpu_jit_enable(bool on, const char *cache_dir, const char *cache_name) { cpu_jit_enabled = false; }
uint64_t cpu_jit_run(cpu68k *c, uint64_t max)
{
    uint64_t start = c->icount;
    while (!c->halted && !c->stopped && c->icount - start < max)
        cpu_step(c);
    return c->icount - start;
}
void cpu_jit_step1(cpu68k *c) { cpu_step(c); }
void cpu_jit_flush(void) {}
void cpu_jit_get_stats(cpu_jit_stats *s) { memset(s, 0, sizeof *s); }
uint32_t cpu_jit_pretranslate(cpu68k *c, uint32_t pc, uint32_t *ninsn)
{
    *ninsn = 0;
    return 0;
}
void cpu_jit_cache_counts(uint64_t *records, uint64_t *bytes) { *records = *bytes = 0; }
int cpu_jit_selftest(uint32_t seed, int blocks, uint32_t code_at, uint32_t scratch, char *why, int whylen)
{
    snprintf(why, (size_t)whylen, "no JIT on this host");
    return -1;
}
int cpu_jit_selftest_model(uint32_t seed, int blocks, uint32_t code_at, uint32_t scratch, int model, uint32_t cacr,
                           char *why, int whylen)
{
    snprintf(why, (size_t)whylen, "no JIT on this host");
    return -1;
}
int cpu_jit_x64_features(const char *off)
{
    (void)off;
    return -1;
}

#else

#include "jit_a64.h"
#include "jit_x64.h"

extern bool cpu68k_ic_bypass;
extern void (*cpu68k_ic_jit_written)(gaddr lo, gaddr hi);

enum { HC = JR_CPU, HB = JR_BUDGET };
enum { MAX_INSN = 64, MAX_BYTES = 512, CODE_SIZE = 64 << 20 };
#define TRANSLATOR_VERSION 8

enum { H_ST8, H_ST16, H_ST32, H_PST8, H_PST16, H_PST32, H_EXEC, H_HWLOAD, H_HWREAD, H_HWWRITE };

/* Flags, as in the CCR. */
enum { FX = 0x10, FN = 8, FZ = 4, FV = 2, FC = 1, FNZVC = 0xF, FALL = 0x1F };

/* What the host flags hold. */
enum fkind { FK_NONE, FK_SUB, FK_ADD, FK_LOGIC };

BB_HOST static jit_engine E;
BB_HOST static uint32_t *scratch;
BB_HOST static cpu_jit_stats st;
BB_HOST static uint32_t cur_mask = 0xFFFFFFFFu;
BB_HOST static int cur_model = 68020;
BB_HOST static int cur_fpu = 0; /* the FPU blocks are translated for (0: none) */
BB_HOST static int max_insn = MAX_INSN; /* 1 for single-instruction tests */

/* The CPU a run is for, and its instruction count and budget as the run
 * began: a helper called mid-block puts the count where the interpreter
 * would have it (the instruction calling included) while it runs, so a
 * device's timers and the clock read the same as interpreted. */
BB_HOST static cpu68k *running;
BB_HOST static uint64_t run_icount;
BB_HOST static int64_t run_left;
static uint64_t live_begin(void)
{
    uint64_t was = running->icount;
    running->icount = run_icount + (uint64_t)(run_left - E.ctx.budget_at);
    return was;
}
static void live_end(uint64_t was) { running->icount = was; }

/* A 68020's or 68030's stores are the CPU's own, which its instruction
 * cache doesn't see (cpu68k.c); with a cache on they may go to code it
 * holds (cached_store). */
extern bool cpu68k_own_store;
BB_HOST static bool cached_model;
#define OWN(store)                       \
    do {                                 \
        if (cached_model) {              \
            cpu68k_own_store = true;     \
            store;                       \
            cpu68k_own_store = false;    \
        } else {                         \
            store;                       \
        }                                \
    } while (0)
static void st8(uint32_t a, uint32_t v)
{
    watch_store(a, 1);
    OWN(wr8(a, (uint8_t)v));
}
static void st16(uint32_t a, uint32_t v)
{
    watch_store(a, 2);
    OWN(wr16(a, (uint16_t)v));
}
static void st32(uint32_t a, uint32_t v)
{
    watch_store(a, 4);
    OWN(wr32(a, v));
}
static void pst8(uint32_t a, uint32_t v) { OWN(wr8(a, (uint8_t)v)); }
static void pst16(uint32_t a, uint32_t v) { OWN(wr16(a, (uint16_t)v)); }
static void pst32(uint32_t a, uint32_t v) { OWN(wr32(a, v)); }
/* A device window's access (hw68k.c), as the interpreter's mrN and mwN. */
static uint32_t hw_read(uint32_t a, uint32_t size)
{
    uint64_t was = live_begin();
    uint32_t v = g_hw_read(a, (int)size);
    live_end(was);
    return v;
}
static void hw_write(uint32_t a, uint32_t v, uint32_t size)
{
    uint64_t was = live_begin();
    g_hw_write(a, (int)size, v);
    live_end(was);
}
/* An instruction the interpreter runs inside a block. */
static void exec_at(cpu68k *c, uint32_t pc)
{
    uint64_t was = live_begin();
    cpu_execute_at(c, pc);
    live_end(was);
}

void cpu_jit_flush(void)
{
    if (E.ready)
        jit_flush(&E);
}

/* ------------------------------------------------------------------ */
/* Translation state */

#define REG(n) ((uint32_t)offsetof(cpu68k, d) + 4u * (uint32_t)(n)) /* 0-7 D, 8-15 A */
#define FIELD(f) ((uint32_t)offsetof(cpu68k, f))

typedef struct tctx {
    a64_buf b;
    bool scanning;           /* first pass: lengths, flags, register use */
    uint32_t pc0;            /* block start */
    uint32_t ipc;            /* the instruction being translated */
    uint16_t iop;
    uint32_t at;             /* where its next extension word is */
    uint32_t mask;           /* address mask */
    int model;
    uint32_t ninsn;
    uint8_t reads, writes;   /* the instruction's flags (scan) */
    bool ends;               /* it ends the block (scan) */
    uint8_t live;            /* flags read from SR after the instruction (emit) */
    /* Flags read after the instruction only if its store drops code (the
     * block leaving then for what may be new code): put in SR on the
     * store's slow path, from the host flags kept in x11 (lazy_kind). */
    uint8_t lazy;
    bool lazy_pending;
    enum fkind lazy_kind;
    uint8_t lazy_writes;
    bool host_need;          /* a later instruction branches on its host flags */
    enum fkind fk;           /* what the host flags hold */
    /* Scan: what the instruction did to the host flags, the condition it
     * tested, where it can go. */
    enum fkind setkind;
    bool clobber;            /* host flags not its flags at its end */
    int cc;
    uint32_t succ[2];
    int nsucc;
    bool indirect;
    bool stored;             /* the instruction stored */
    uint32_t last_pc;        /* for exits */
    uint16_t last_op;
    int uses[16];
    uint32_t idx;            /* the instruction's place in the block */
    /* A 68000's: a word or long at an odd address, or a jump to one,
     * leaves for the interpreter, which takes the address error as the
     * chip did, from the instruction's start: the register steps it made
     * before are undone (undo), and the flags before it are in SR (the
     * instruction reads them all, may_fault). */
    bool odd_checks;
    bool may_fault;
    struct jundo { int8_t reg, delta; } undo[4];
    int nundo;
    struct jstub {
        uint32_t at, ipc, left;
        int nundo;
        struct jundo undo[4];
    } stubs[96];
    int nstubs;
    bool cached;             /* a 68020 or 68030: the cache's ring kept */
} tctx;

static uint16_t ext16(tctx *t)
{
    uint16_t v = jit_rd16(t->at & t->mask);
    t->at += 2;
    return v;
}
static uint32_t ext32(tctx *t)
{
    uint32_t v = jit_rd32(t->at & t->mask);
    t->at += 4;
    return v;
}

/* Pinned state (jit.h): D0-D7 and A0-A7 stay in host registers for the
 * whole of a run, across blocks: D0, D1, A0, A1, A6 and A7 each in a w
 * register of its own, the others two to an x register (the even one in
 * the low half, so an 8-byte load or store moves both); FP0-FP7 in
 * v16-v23.  The translator's own registers are x0-x4, x8-x12, x16, x17
 * (x30 between calls) and v0-v7. */
static const int8_t reg_host[16] = { 5, 6, 24, 24, 25, 25, 26, 26, 7, 13, 27, 27, 28, 28, 14, 15 };
static const int8_t reg_sh[16] = { -1, -1, 0, 32, 0, 32, 0, 32, -1, -1, 0, 32, 0, 32, -1, -1 };
static int fp_host(int n) { return 16 + n; }

/* Guest registers (0-7 D, 8-15 A). */
static void getr(tctx *t, int w, int r)
{
    t->uses[r]++;
    if (reg_sh[r] == 32)
        a64_ubfm(&t->b, true, w, reg_host[r], 32, 63);
    else
        a64_mov(&t->b, false, w, reg_host[r]);
}
static void setr(tctx *t, int w, int r)
{
    t->uses[r]++;
    if (reg_sh[r] < 0)
        a64_mov(&t->b, false, reg_host[r], w);
    else
        a64_bfi64(&t->b, reg_host[r], w, reg_sh[r], 32);
}
/* The low sz bytes of register r from w. */
static void setr_sz(tctx *t, int w, int r, int sz)
{
    t->uses[r]++;
    if (reg_sh[r] < 0)
        a64_bfi(&t->b, reg_host[r], w, 0, 8 * sz);
    else
        a64_bfi64(&t->b, reg_host[r], w, reg_sh[r], 8 * sz);
}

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

/* An address register stepped by the instruction so far (a 68000's
 * address error undoes it). */
static void stepped(tctx *t, int reg, int delta)
{
    if (t->odd_checks && t->nundo < 4)
        t->undo[t->nundo++] = (struct jundo){ (int8_t)reg, (int8_t)delta };
}

/* A 68000's word or long at the address in w, or a jump there: if it is
 * odd, to a stub after the block (odd_stubs). */
static void odd_check(tctx *t, int w)
{
    if (!t->odd_checks)
        return;
    t->may_fault = true;
    if (t->scanning)
        return;
    if (t->nstubs == (int)(sizeof t->stubs / sizeof t->stubs[0])) {
        t->b.full = true; /* (a block this busy is left to the interpreter) */
        return;
    }
    struct jstub *s = &t->stubs[t->nstubs++];
    s->at = a64_here(&t->b);
    s->ipc = t->ipc;
    s->left = t->ninsn - (t->idx + 1);
    s->nundo = t->nundo;
    memcpy(s->undo, t->undo, sizeof s->undo);
    a64_tbz(&t->b, true, w, 0, 0);
}

/* The budget at this instruction (see jit_ctx's budget_at), through x`xr`. */
static void note_budget(tctx *t, int xr)
{
    a64_addsub_imm(&t->b, A64_ADDI, true, xr, HB, t->scanning ? 0 : t->ninsn - (t->idx + 1));
    a64_ldst(&t->b, A64_STRX, xr, JR_CTX, JIT_CTX(budget_at));
}

/* w1 &= the address mask (24-bit mode). */
static void mask_addr(tctx *t)
{
    if (t->mask != 0xFFFFFFFFu) {
        a64_mov32(&t->b, 9, t->mask);
        a64_log(&t->b, A64_AND, 1, 1, 9);
    }
}
/* Branch (patched later) if w1 is in a megabyte a device answers in
 * (g_hw_map: the VIA, SCC, IWM and sound chip of the machine presented,
 * hw68k.c), which the interpreter's accesses reach through g_hw_read and
 * g_hw_write.  Uses x16 and x17 only. */
static uint32_t hw_check(tctx *t)
{
    a64_ldst(&t->b, A64_LDRX, 16, JR_CTX, JIT_CTX(hw));
    a64_lsr(&t->b, 17, 1, 20);
    a64_ldst_r(&t->b, A64_LDRB_R, 16, 16, 17);
    uint32_t at = a64_here(&t->b);
    a64_cbz(&t->b, true, 16, 0);
    return at;
}
/* w0 = the sz bytes at w1 (zero-extended).  Only w0 and x16-x17 change
 * (a device's goes through H_HWLOAD, which keeps the rest and the flags). */
static void load(tctx *t, int sz)
{
    if (sz > 1)
        odd_check(t, 1);
    mask_addr(t);
    uint32_t to_hw = hw_check(t);
    jit_load(&t->b, sz, false, false);
    uint32_t to_done = a64_here(&t->b);
    a64_b(&t->b, 0);
    a64_patch_here(&t->b, to_hw);
    note_budget(t, 17);
    a64_movz(&t->b, false, 0, (uint16_t)sz, 0);
    a64_ldst(&t->b, A64_LDRX, 30, JR_CTX, JIT_HELPER(H_HWLOAD));
    a64_blr(&t->b, 30);
    a64_patch_here(&t->b, to_done);
}
/* The sz bytes of w2 to w1 (flags and x0-x18 lost). */
static void sr_from_flags(tctx *t, enum fkind k, uint8_t writes, int creg);

/* The lazy flags into SR (from x11, the host flags before the store). */
static void lazy_flags(void *arg)
{
    tctx *t = arg;
    a64_emit(&t->b, 0xD51B4200u | 11); /* msr nzcv, x11 */
    sr_from_flags(t, t->lazy_kind, t->lazy_writes, -1);
}
static void store(tctx *t, int sz, bool watched)
{
    if (sz > 1)
        odd_check(t, 1);
    bool lazy = t->lazy_pending;
    t->lazy_pending = false;
    if (lazy)
        a64_emit(&t->b, 0xD53B4200u | 11); /* mrs x11, nzcv */
    /* Which instruction stored: for the heap watch, and for a cache's
     * stores into the code it holds (which it fetched up to there). */
    if ((watched && g_jit_store_pcs) || t->cached) {
        a64_mov32(&t->b, 9, t->ipc);
        a64_ldst(&t->b, A64_STRW, 9, HC, FIELD(op_pc));
    }
    mask_addr(t);
    uint32_t to_hw = hw_check(t);
    jit_store_ex(&t->b, sz, watched, watched ? H_ST8 : H_PST8, lazy ? lazy_flags : NULL, NULL, t);
    uint32_t to_done = a64_here(&t->b);
    a64_b(&t->b, 0);
    a64_patch_here(&t->b, to_hw);
    if (lazy)
        lazy_flags(t);
    note_budget(t, 17);
    a64_mov(&t->b, false, 0, 1);
    a64_mov(&t->b, false, 1, 2);
    a64_movz(&t->b, false, 2, (uint16_t)sz, 0);
    jit_call(&t->b, H_HWWRITE);
    a64_patch_here(&t->b, to_done);
    t->fk = FK_NONE;
    t->stored = true;
    t->clobber = true;
}

/* wd = ws shifted so its sz bytes are at the top. */
static void top(tctx *t, int wd, int ws, int sz)
{
    if (sz == 4)
        a64_mov(&t->b, false, wd, ws);
    else
        a64_lsl(&t->b, wd, ws, 32 - 8 * sz);
}

/* ------------------------------------------------------------------ */
/* Flags */

static bool flags_needed(tctx *t, uint8_t writes)
{
    t->writes |= writes;
    if (t->scanning || (writes & (t->live | t->lazy)) || t->host_need)
        return true;
    t->fk = FK_NONE; /* the 68k's flags change; nothing reads them */
    return false;
}

/* Store the flags in `writes` from the host flags (of kind k) to SR; C
 * from host register creg instead when creg >= 0. */
static void flags_store(tctx *t, enum fkind k, uint8_t writes, int creg)
{
    t->fk = k;
    t->setkind = k;
    t->clobber = false;
    if (t->scanning) {
        sr_from_flags(t, k, writes, creg);
        return;
    }
    if (!(writes & t->live)) {
        if (writes & t->lazy) {
            if (creg < 0) { /* on the store's slow path */
                t->lazy_pending = true;
                t->lazy_kind = k;
                t->lazy_writes = writes;
            } else {
                sr_from_flags(t, k, writes, creg);
            }
        }
        return;
    }
    sr_from_flags(t, k, writes, creg);
}
/* SR's flags in `writes` from the host flags (of kind k; C from w`creg`
 * if creg >= 0).  Uses w10-w12. */
static void sr_from_flags(tctx *t, enum fkind k, uint8_t writes, int creg)
{
    a64_buf *b = &t->b;
    /* w10 = N Z V C (and X), each from the host flags. */
    a64_cset(b, 10, A64_MI);
    a64_cset(b, 11, A64_EQ);
    a64_logic(b, A64_ORR, false, 10, 11, 10, 0, 1);
    if (k == FK_LOGIC) {
        a64_lsl(b, 10, 10, 2);
    } else {
        a64_cset(b, 11, A64_VS);
        a64_logic(b, A64_ORR, false, 10, 11, 10, 0, 1);
        if (creg >= 0)
            a64_mov(b, false, 11, creg);
        else
            a64_cset(b, 11, k == FK_SUB ? A64_LO : A64_HS);
        a64_logic(b, A64_ORR, false, 10, 11, 10, 0, 1);
        if (writes & FX)
            a64_logic(b, A64_ORR, false, 10, 10, 11, 0, 4);
    }
    a64_ldst(b, A64_LDRH, 12, HC, FIELD(sr));
    a64_bfi(b, 12, 10, 0, (writes & FX) ? 5 : 4);
    a64_ldst(b, A64_STRH, 12, HC, FIELD(sr));
}

/* Logic flags (N Z from the sz-byte value in w, V = C = 0). */
static void flags_logic(tctx *t, int w, int sz)
{
    if (!flags_needed(t, FNZVC))
        return;
    top(t, 16, w, sz);
    a64_logic(&t->b, A64_ANDS, false, A64_ZR, 16, 16, 0, 0);
    flags_store(t, FK_LOGIC, FNZVC, -1);
}

/* Arm64 conditions for 68k condition cc given the host flags' kind, or -1
 * if they can't say it; A64_AL for always, 16 for never. */
enum { NEVER = 16 };
static int host_cond(enum fkind k, int cc)
{
    static const int same[16] = { A64_AL, NEVER, A64_HI, A64_LS, A64_HS, A64_LO, A64_NE, A64_EQ,
                                  A64_VC, A64_VS, A64_PL, A64_MI, A64_GE, A64_LT, A64_GT, A64_LE };
    if (cc < 2)
        return same[cc];
    switch (k) {
    case FK_SUB:
        return same[cc];
    case FK_ADD:
        if (cc == 2 || cc == 3)
            return -1;
        if (cc == 4)
            return A64_LO;
        if (cc == 5)
            return A64_HS;
        return same[cc];
    case FK_LOGIC:
        switch (cc) {
        case 2: return A64_NE;
        case 3: return A64_EQ;
        case 4: case 8: return A64_AL;
        case 5: case 9: return NEVER;
        default: return same[cc];
        }
    default:
        return -1;
    }
}

static uint8_t cc_reads(int cc)
{
    static const uint8_t r[16] = { 0, 0, FC | FZ, FC | FZ, FC, FC, FZ, FZ, FV, FV, FN, FN,
                                   FN | FV, FN | FV, FN | FV | FZ, FN | FV | FZ };
    return r[cc];
}

/* The host flags set for condition cc; returns the arm64 condition. */
static int cond_flags(tctx *t, int cc)
{
    t->reads |= cc_reads(cc);
    t->cc = cc;
    int h = host_cond(t->fk, cc);
    if (h >= 0)
        return h;
    /* From SR: N Z (V) and C inverted into NZCV, as after a subtract. */
    a64_buf *b = &t->b;
    a64_ldst(b, A64_LDRH, 9, HC, FIELD(sr));
    a64_ubfx(b, 10, 9, 2, 2);
    a64_lsl(b, 10, 10, 30);
    a64_ubfx(b, 11, 9, 1, 1);
    a64_logic(b, A64_ORR, false, 10, 10, 11, 0, 28);
    a64_ubfx(b, 11, 9, 0, 1);
    a64_movz(b, false, 12, 1, 0);
    a64_sub(b, 11, 12, 11);
    a64_logic(b, A64_ORR, false, 10, 10, 11, 0, 29);
    a64_emit(b, 0xD51B4200u | 10); /* msr nzcv, x10 */
    t->fk = FK_SUB;
    return host_cond(FK_SUB, cc);
}

/* ------------------------------------------------------------------ */
/* Effective addresses */

enum { EA_D, EA_A, EA_M, EA_I };
typedef struct {
    int kind;
    int reg;
    uint32_t imm;
    bool constant;           /* EA_M: the address is known: addr */
    uint32_t addr;
} jea;

/* The index register of an extension word into w9, scaled, added to w1. */
static void add_index(tctx *t, uint16_t ext)
{
    int xr = (ext >> 12) & 7;
    getr(t, 9, (ext & 0x8000) ? 8 + xr : xr);
    if (!(ext & 0x0800))
        a64_sxth(&t->b, 9, 9);
    int scale = t->model == 68000 ? 0 : (ext >> 9) & 3;
    a64_addsub(&t->b, A64_ADD, false, 1, 1, 9, 0, scale);
}

/* An index extension word's address into w1 (which holds the base: An,
 * or the PC-relative base).  The 68020's full format, as the
 * interpreter's ea_index: base and index each suppressible, a base
 * displacement, and memory indirection, the index added before or after
 * the pointer is read, then an outer displacement.  The pointer's load
 * leaves w0 as it was (an operand read before this address is computed). */
static bool index_brief(tctx *t, uint16_t ext)
{
    if (!(ext & 0x0100) || t->model == 68000) {
        add_index(t, ext);
        add_imm(t, 1, 1, (int8_t)(ext & 0xFF));
        return true;
    }
    a64_buf *b = &t->b;
    bool xs = ext & 0x40;
    int iis = ext & 7;
    if (ext & 0x80)
        a64_movz(b, false, 1, 0, 0);
    uint32_t bd = 0;
    switch ((ext >> 4) & 3) {
    case 2: bd = (uint32_t)(int32_t)(int16_t)ext16(t); break;
    case 3: bd = ext32(t); break;
    default: break;
    }
    if (bd) {
        a64_mov32(b, 9, bd);
        a64_add(b, 1, 1, 9);
    }
    if (!xs && !(iis & 4))
        add_index(t, ext); /* no indirection, or preindexed */
    if (iis == 0)
        return true;
    uint32_t od = 0;
    switch (iis & 3) {
    case 2: od = (uint32_t)(int32_t)(int16_t)ext16(t); break;
    case 3: od = ext32(t); break;
    default: break;
    }
    a64_mov(b, false, 8, 0);
    load(t, 4);
    a64_mov(b, false, 1, 0);
    a64_mov(b, false, 0, 8);
    if (!xs && (iis & 4))
        add_index(t, ext); /* postindexed */
    if (od) {
        a64_mov32(b, 9, od);
        a64_add(b, 1, 1, 9);
    }
    return true;
}

/* Resolve an EA (the address of a memory operand into w1, with the
 * register updates of (An)+ and -(An)).  False if not translated. */
static bool ea(tctx *t, int mode, int reg, int sz, jea *e)
{
    *e = (jea){ EA_M, reg, 0, false, 0 };
    a64_buf *b = &t->b;
    uint32_t inc = (sz == 1 && reg == 7) ? 2 : (uint32_t)sz;
    switch (mode) {
    case 0: e->kind = EA_D; return true;
    case 1: e->kind = EA_A; return true;
    case 2: getr(t, 1, 8 + reg); return true;
    case 3:
        getr(t, 1, 8 + reg);
        a64_addsub_imm(b, A64_ADDI, false, 9, 1, inc);
        setr(t, 9, 8 + reg);
        stepped(t, 8 + reg, (int)inc);
        return true;
    case 4:
        getr(t, 1, 8 + reg);
        a64_addsub_imm(b, A64_SUBI, false, 1, 1, inc);
        setr(t, 1, 8 + reg);
        stepped(t, 8 + reg, -(int)inc);
        return true;
    case 5:
        getr(t, 1, 8 + reg);
        add_imm(t, 1, 1, (int16_t)ext16(t));
        return true;
    case 6: {
        uint16_t x = ext16(t);
        getr(t, 1, 8 + reg);
        return index_brief(t, x);
    }
    case 7:
        switch (reg) {
        case 0:
            e->constant = true;
            e->addr = (uint32_t)(int32_t)(int16_t)ext16(t);
            a64_mov32(b, 1, e->addr);
            return true;
        case 1:
            e->constant = true;
            e->addr = ext32(t);
            a64_mov32(b, 1, e->addr);
            return true;
        case 2: {
            uint32_t base = t->at;
            e->constant = true;
            e->addr = base + (uint32_t)(int32_t)(int16_t)ext16(t);
            a64_mov32(b, 1, e->addr);
            return true;
        }
        case 3: {
            uint32_t base = t->at;
            uint16_t x = ext16(t);
            a64_mov32(b, 1, base);
            return index_brief(t, x);
        }
        case 4:
            e->kind = EA_I;
            e->imm = sz == 1 ? ext16(t) & 0xFFu : sz == 2 ? ext16(t) : ext32(t);
            return true;
        default:
            return false;
        }
    default:
        return false;
    }
}

/* The operand's sz-byte value into w0 (zero-extended); w1 keeps a memory
 * operand's address. */
static void ea_get(tctx *t, const jea *e, int sz)
{
    switch (e->kind) {
    case EA_D:
    case EA_A:
        getr(t, 0, e->kind == EA_D ? e->reg : 8 + e->reg);
        if (sz < 4)
            a64_ubfx(&t->b, 0, 0, 0, 8 * sz);
        break;
    case EA_M:
        a64_mov(&t->b, false, 3, 1); /* the unmasked address, kept */
        load(t, sz);
        a64_mov(&t->b, false, 1, 3);
        break;
    default:
        a64_mov32(&t->b, 0, e->imm);
        break;
    }
}

/* Store w2 to the operand (w1 its address). */
static void ea_put(tctx *t, const jea *e, int sz)
{
    switch (e->kind) {
    case EA_D:
        setr_sz(t, 2, e->reg, sz);
        break;
    case EA_A:
        setr(t, 2, 8 + e->reg);
        break;
    case EA_M:
        store(t, sz, true);
        break;
    default:
        break;
    }
}

static bool data_alterable(int mode, int reg) { return mode != 1 && (mode != 7 || reg < 2); }
static bool control(int mode, int reg) { return mode == 2 || mode == 5 || mode == 6 || (mode == 7 && reg < 4); }

/* Push w2 (32 bits), as cpu_push32: unwatched. */
static void push32(tctx *t)
{
    getr(t, 1, 15);
    a64_addsub_imm(&t->b, A64_SUBI, false, 1, 1, 4);
    setr(t, 1, 15);
    stepped(t, 15, -4);
    store(t, 4, false);
}

/* ------------------------------------------------------------------ */
/* Exits */

static void exit_pcs(tctx *t)
{
    a64_buf *b = &t->b;
    a64_mov32(b, 0, t->last_pc);
    a64_ldst(b, A64_STRW, 0, HC, FIELD(op_pc));
    a64_movz(b, false, 0, t->last_op, 0);
    a64_ldst(b, A64_STRH, 0, HC, FIELD(op));
}

static void exit_to(tctx *t, uint32_t target)
{
    a64_buf *b = &t->b;
    jit_exit_chainable_head(b);
    a64_mov32(b, 0, target);
    a64_ldst(b, A64_STRW, 0, HC, FIELD(pc));
    exit_pcs(t);
    jit_exit_chainable_tail(b);
}

/* To the address in c->pc (already stored). */
static void exit_indirect(tctx *t)
{
    exit_pcs(t);
    a64_ldst(&t->b, A64_LDRW, 12, HC, FIELD(pc));
    jit_fast_lookup(&t->b, 12, 1);
    jit_exit_plain(&t->b);
}

/* ------------------------------------------------------------------ */
/* Instructions */

static int size_bits(int bits) { return bits == 0 ? 1 : bits == 1 ? 2 : 4; }

/* add/sub of w0 (source) and the destination value in w4, both sz bytes,
 * result into w2; flags of kind ADD/SUB (CMP: no result, no X). */
static void arith(tctx *t, bool sub, int sz, bool cmp)
{
    a64_buf *b = &t->b;
    uint8_t w = cmp ? FNZVC : FALL;
    if (!cmp)
        a64_addsub(b, sub ? A64_SUB : A64_ADD, false, 2, 4, 0, 0, 0);
    if (flags_needed(t, w)) {
        top(t, 16, 4, sz);
        top(t, 17, 0, sz);
        a64_addsub(b, sub ? A64_SUBS : A64_ADDS, false, A64_ZR, 16, 17, 0, 0);
        flags_store(t, sub ? FK_SUB : FK_ADD, w, -1);
    }
}

/* Returns false if the instruction isn't translated. */
/* ------------------------------------------------------------------ */
/* The FPU, as the interpreter has it: host doubles (not the 68881's 80-bit
 * extended precision), so its common instructions translate exactly.
 * FMOVE, FINT, FINTRZ, FSQRT, FABS, FNEG, FADD, FSUB, FMUL, FDIV, FSGLMUL,
 * FSGLDIV, FCMP and FTST (the 68040's FS and FD forms on a 68040), from a
 * register or memory in .L .S .W .D .B, and FMOVE to a data register or
 * memory in those formats; FBcc is a branch and FScc sets a byte.  Extended
 * and packed operands, the transcendental functions, FMOVECR, the control
 * registers, FMOVEM, FTRAPcc, FSAVE and FRESTORE run in the interpreter
 * inside the block (FDBcc ends it).  They leave the CCR alone. */

#define FP(n) ((uint32_t)offsetof(cpu68k, fp) + 8u * (uint32_t)(n))

static const int fp_fmt_size[8] = { 4, 4, 12, 12, 2, 8, 1, 12 };

/* FPn (pinned) to or from a d register; a word of its bits into w. */
static void ldfp(tctx *t, int dreg, int n) { a64_fop1(&t->b, A64_FMOV, true, dreg, fp_host(n)); }
static void stfp(tctx *t, int dreg, int n) { a64_fop1(&t->b, A64_FMOV, true, fp_host(n), dreg); }
static void ldfp_word(tctx *t, int w, int n, bool hi)
{
    if (hi) {
        a64_fmov_to_gp(&t->b, true, w, fp_host(n));
        a64_ubfm(&t->b, true, w, w, 32, 63);
    } else {
        a64_fmov_to_gp(&t->b, false, w, fp_host(n));
    }
}

/* FPSR's condition code byte from the double in d0 (the interpreter's
 * fp_setcc: N, Z, I, NaN).  Uses w9-w12 and w16. */
static void fp_setcc(tctx *t)
{
    a64_buf *b = &t->b;
    a64_fmov_to_gp(b, true, 9, 0);
    a64_ubfm(b, true, 10, 9, 63, 62); /* the bits less the sign */
    a64_ubfm(b, true, 11, 9, 63, 63); /* N */
    a64_addsub_imm(b, A64_SUBSI, true, A64_ZR, 10, 0);
    a64_cset(b, 12, A64_EQ);          /* Z */
    a64_logic(b, A64_ORR, false, 11, 12, 11, 0, 1);
    a64_movz(b, true, 16, 0xFFE0, 3);
    a64_addsub(b, A64_SUBS, true, A64_ZR, 10, 16, 0, 0);
    a64_cset(b, 12, A64_EQ);          /* I */
    a64_logic(b, A64_ORR, false, 11, 12, 11, 0, 1);
    a64_cset(b, 12, A64_HI);          /* NaN */
    a64_logic(b, A64_ORR, false, 11, 12, 11, 0, 1);
    a64_ldst(b, A64_LDRW, 9, HC, FIELD(fpsr));
    a64_bfi(b, 9, 11, 24, 8);
    a64_ldst(b, A64_STRW, 9, HC, FIELD(fpsr));
}

/* An integer in w0 of format fmt (L, S, W, B) as a double in d1. */
static void fp_from_int(tctx *t, int fmt)
{
    a64_buf *b = &t->b;
    if (fmt == 1) {
        a64_fmov_from_gp(b, false, 1, 0);
        a64_fcvt_ds(b, 1, 1);
        return;
    }
    if (fmt == 4)
        a64_sxth(b, 0, 0);
    else if (fmt == 6)
        a64_sxtb(b, 0, 0);
    a64_scvtf(b, 1, 0);
}

/* The source operand <ea> of format fmt into d1; false if not translated. */
static bool fp_src(tctx *t, int mode, int reg, int fmt)
{
    a64_buf *b = &t->b;
    if (fmt != 0 && fmt != 1 && fmt != 4 && fmt != 5 && fmt != 6)
        return false;
    int sz = fp_fmt_size[fmt];
    if (mode == 0) {
        if (fmt == 5)
            return false;
        getr(t, 0, reg);
        fp_from_int(t, fmt);
        return true;
    }
    if (mode == 1)
        return false;
    if (mode == 7 && reg == 4) { /* immediate: the value is known */
        double v;
        uint64_t bits;
        switch (fmt) {
        case 0: v = (int32_t)ext32(t); break;
        case 1: { uint32_t f = ext32(t); float x; memcpy(&x, &f, 4); v = x; break; }
        case 4: v = (int16_t)ext16(t); break;
        case 6: v = (int8_t)(ext16(t) & 0xFF); break;
        default: bits = (uint64_t)ext32(t) << 32; bits |= ext32(t); memcpy(&v, &bits, 8); break;
        }
        memcpy(&bits, &v, 8);
        a64_movz(b, true, 9, (uint16_t)bits, 0);
        for (int hw = 1; hw < 4; hw++)
            a64_movk(b, true, 9, (uint16_t)(bits >> (16 * hw)), hw);
        a64_fmov_from_gp(b, true, 1, 9);
        return true;
    }
    jea e;
    if (!ea(t, mode, reg, sz, &e) || e.kind != EA_M)
        return false;
    if (fmt == 5) { /* two longs, as the interpreter reads them */
        a64_mov(b, false, 4, 1);
        load(t, 4);
        a64_mov(b, false, 3, 0);
        a64_addsub_imm(b, A64_ADDI, false, 1, 4, 4);
        load(t, 4);
        a64_logic(b, A64_ORR, true, 0, 0, 3, 0, 32);
        a64_fmov_from_gp(b, true, 1, 0);
    } else {
        load(t, sz);
        fp_from_int(t, fmt);
    }
    return true;
}

/* The operation of a general instruction's opmode (the 68040's FS and FD
 * forms as the interpreter maps them), or -1 if not translated. */
static int fp_opmode(int opmode)
{
    int op = opmode & 0x7F;
    if (op >= 0x40) {
        if (cur_fpu != 68040)
            return -1;
        switch (op) {
        case 0x40: case 0x44: return 0x00;
        case 0x41: case 0x45: return 0x04;
        case 0x58: case 0x5C: return 0x18;
        case 0x5A: case 0x5E: return 0x1A;
        case 0x60: case 0x64: return 0x20;
        case 0x62: case 0x66: return 0x22;
        case 0x63: case 0x67: return 0x23;
        case 0x68: case 0x6C: return 0x28;
        default: return -1;
        }
    }
    switch (op) {
    case 0x00: case 0x01: case 0x03: case 0x04: case 0x18: case 0x1A: case 0x20: case 0x22: case 0x23:
    case 0x24: case 0x27: case 0x28: case 0x38: case 0x3A:
        return op;
    default:
        return -1;
    }
}

/* The operation on the source in d1 and FPn: the result to FPn (rounded
 * to single by FS forms) and FPSR's condition codes. */
static void fp_operate(tctx *t, int opmode, int op, int ry)
{
    a64_buf *b = &t->b;
    if (op >= 0x20)
        ldfp(t, 2, ry);
    switch (op) {
    case 0x00: a64_fop1(b, A64_FMOV, true, 0, 1); break;
    case 0x01: a64_fop1(b, A64_FRINTI, true, 0, 1); break;  /* FINT: nearbyint */
    case 0x03: a64_fop1(b, A64_FRINTZ, true, 0, 1); break;  /* FINTRZ */
    case 0x04: a64_fop1(b, A64_FSQRT, true, 0, 1); break;
    case 0x18: a64_fop1(b, A64_FABS, true, 0, 1); break;
    case 0x1A: a64_fop1(b, A64_FNEG, true, 0, 1); break;
    case 0x20: a64_fop(b, A64_FDIV, true, 0, 2, 1); break;
    case 0x22: a64_fop(b, A64_FADD, true, 0, 2, 1); break;
    case 0x23: a64_fop(b, A64_FMUL, true, 0, 2, 1); break;
    case 0x24: /* FSGLDIV: the quotient as a single */
        a64_fop(b, A64_FDIV, true, 0, 2, 1);
        a64_fcvt_sd(b, 0, 0);
        a64_fcvt_ds(b, 0, 0);
        break;
    case 0x27: /* FSGLMUL: the operands as singles */
        a64_fcvt_sd(b, 2, 2);
        a64_fcvt_sd(b, 1, 1);
        a64_fop(b, A64_FMUL, false, 0, 2, 1);
        a64_fcvt_ds(b, 0, 0);
        break;
    case 0x28: a64_fop(b, A64_FSUB, true, 0, 2, 1); break;
    case 0x38: /* FCMP: the flags of FPn - source */
        a64_fop(b, A64_FSUB, true, 0, 2, 1);
        fp_setcc(t);
        return;
    default: /* 0x3A FTST */
        a64_fop1(b, A64_FMOV, true, 0, 1);
        fp_setcc(t);
        return;
    }
    if ((opmode & 0x44) == 0x40) {
        a64_fcvt_sd(b, 0, 0);
        a64_fcvt_ds(b, 0, 0);
    }
    stfp(t, 0, ry);
    fp_setcc(t);
}

/* The double in d0 to an integer of format fmt (L, W, B) in w2: by
 * FPCR's rounding mode, saturating, a NaN the largest. */
static void fp_to_int(tctx *t, int fmt)
{
    a64_buf *b = &t->b;
    int32_t lo = fmt == 0 ? INT32_MIN : fmt == 4 ? -32768 : -128;
    int32_t hi = fmt == 0 ? INT32_MAX : fmt == 4 ? 32767 : 127;
    a64_fcmp(b, true, 0, 0);
    uint32_t ordered = a64_here(b);
    a64_bcond(b, A64_VC, 0);
    a64_mov32(b, 2, (uint32_t)hi);
    uint32_t done = a64_here(b);
    a64_b(b, 0);
    a64_patch_here(b, ordered);
    /* nearest (as nearbyint), zero, minus, plus */
    static const uint32_t rint[4] = { A64_FRINTI, A64_FRINTZ, A64_FRINTM, A64_FRINTP };
    uint32_t rounded[3];
    a64_ldst(b, A64_LDRW, 9, HC, FIELD(fpcr));
    a64_ubfx(b, 9, 9, 4, 2);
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
    a64_fcvtzs(b, 2, 1); /* saturates at the long's limits */
    if (fmt != 0) {
        a64_mov32(b, 9, (uint32_t)hi);
        a64_cmp(b, 2, 9);
        a64_csel(b, 2, 9, 2, A64_GT);
        a64_mov32(b, 9, (uint32_t)lo);
        a64_cmp(b, 2, 9);
        a64_csel(b, 2, 9, 2, A64_LT);
    }
    a64_patch_here(b, done);
}

/* FMOVE FPn,<ea> of format fmt; false if not translated. */
static bool fp_dst(tctx *t, int mode, int reg, int fmt, int ry)
{
    a64_buf *b = &t->b;
    if (fmt != 0 && fmt != 1 && fmt != 4 && fmt != 5 && fmt != 6)
        return false;
    int sz = fp_fmt_size[fmt];
    if (mode == 0) {
        if (fmt == 5)
            return false;
        ldfp(t, 0, ry);
        if (fmt == 1) {
            a64_fcvt_sd(b, 0, 0);
            a64_fmov_to_gp(b, false, 2, 0);
        } else {
            fp_to_int(t, fmt);
        }
        setr_sz(t, 2, reg, sz);
        return true;
    }
    jea e;
    if (mode == 1 || !ea(t, mode, reg, sz, &e) || e.kind != EA_M)
        return false;
    /* The value after the address (whose reads may call out). */
    if (fmt == 5) { /* the high long, then the low */
        a64_ldst(b, A64_STRW, 1, JR_CTX, JIT_CTX(keep));
        ldfp_word(t, 2, ry, true);
        store(t, 4, true);
        a64_ldst(b, A64_LDRW, 1, JR_CTX, JIT_CTX(keep));
        a64_addsub_imm(b, A64_ADDI, false, 1, 1, 4);
        ldfp_word(t, 2, ry, false);
        store(t, 4, true);
        return true;
    }
    ldfp(t, 0, ry);
    if (fmt == 1) {
        a64_fcvt_sd(b, 0, 0);
        a64_fmov_to_gp(b, false, 2, 0);
    } else {
        fp_to_int(t, fmt);
    }
    store(t, sz, true);
    return true;
}

/* A general FPU instruction (coprocessor 1, type 0); false if not one
 * translated. */
static bool fpu_insn(tctx *t)
{
    uint16_t op = t->iop;
    if (!cur_fpu || (op & 0x0FC0) != 0x0200)
        return false;
    int mode = (op >> 3) & 7, reg = op & 7;
    uint16_t w = ext16(t);
    int opclass = w >> 13, rx = (w >> 10) & 7, ry = (w >> 7) & 7;
    bool ok = false;
    switch (opclass) {
    case 0: { /* FPm to FPn */
        int o = fp_opmode(w & 0x7F);
        if (o < 0)
            return false;
        ldfp(t, 1, rx);
        fp_operate(t, w & 0x7F, o, ry);
        ok = true;
        break;
    }
    case 2: { /* <ea> to FPn (rx 7: FMOVECR) */
        int o = fp_opmode(w & 0x7F);
        if (rx == 7 || o < 0 || !fp_src(t, mode, reg, rx))
            return false;
        fp_operate(t, w & 0x7F, o, ry);
        ok = true;
        break;
    }
    case 3:
        ok = fp_dst(t, mode, reg, rx, ry);
        break;
    default:
        return false;
    }
    t->fk = FK_NONE;
    t->clobber = true;
    return ok;
}

/* Whether FBcc's condition (the interpreter's fp_cond) holds for the
 * FPSR condition codes N Z I NaN in the four bits of cc4. */
static bool fp_cond_holds(int cc, int cc4)
{
    bool N = cc4 & 8, Z = cc4 & 4, U = cc4 & 1;
    switch (cc & 15) {
    case 0: return false;
    case 1: return Z;
    case 2: return !(U || Z || N);
    case 3: return Z || !(U || N);
    case 4: return N && !(U || Z);
    case 5: return Z || (N && !U);
    case 6: return !(U || Z);
    case 7: return !U;
    case 8: return U;
    case 9: return U || Z;
    case 10: return U || !(N || Z);
    case 11: return U || Z || !N;
    case 12: return U || (N && !Z);
    case 13: return U || Z || N;
    case 14: return !Z;
    default: return true;
    }
}

/* FScc: a byte of all ones where FBcc's condition holds, else zero, to a
 * data register or memory, by FPSR's condition codes.  false if not one
 * translated (FDBcc branches and ends the block; FTRAPcc, which may trap,
 * runs in the interpreter).  Leaves the CCR alone. */
static bool fscc_insn(tctx *t)
{
    a64_buf *b = &t->b;
    uint16_t op = t->iop;
    if (!cur_fpu || (op & 0x0FC0) != 0x0240)
        return false;
    int mode = (op >> 3) & 7, reg = op & 7;
    int cc = ext16(t) & 0x3F;
    if (!data_alterable(mode, reg)) /* An direct is FDBcc; immediate is FTRAPcc */
        return false;
    jea d;
    if (!ea(t, mode, reg, 1, &d))
        return false;
    uint32_t holds = 0;
    for (int i = 0; i < 16; i++)
        if (fp_cond_holds(cc, i))
            holds |= 1u << i;
    if (d.kind == EA_M)
        a64_mov(b, false, 3, 1); /* the address, kept over the FPSR read */
    if (holds == 0)
        a64_movz(b, false, 2, 0, 0);
    else if (holds == 0xFFFF)
        a64_movz(b, false, 2, 0xFF, 0);
    else {
        a64_ldst(b, A64_LDRW, 9, HC, FIELD(fpsr));
        a64_ubfx(b, 9, 9, 24, 4); /* N Z I NaN */
        a64_mov32(b, 10, holds);
        a64_shiftv(b, false, 1, 10, 10, 9); /* holds >> the condition code */
        a64_ubfx(b, 2, 10, 0, 1);
        a64_sub(b, 2, A64_ZR, 2); /* 0 or all ones; the byte stored */
    }
    if (d.kind == EA_M)
        a64_mov(b, false, 1, 3);
    ea_put(t, &d, 1);
    t->fk = FK_NONE;
    t->clobber = true;
    return true;
}

static bool insn(tctx *t)
{
    a64_buf *b = &t->b;
    uint16_t op = t->iop;
    int mode = (op >> 3) & 7, reg = op & 7, rn = (op >> 9) & 7;
    jea s, d;

    switch (op >> 12) {
    case 0x0: {
        if (op & 0x0100)
            return false;
        int kind = (op >> 9) & 7, szb = (op >> 6) & 3;
        if (kind == 4 || kind == 7 || szb == 3 || (mode == 7 && reg == 4))
            return false;
        if (kind != 0 && kind != 1 && kind != 2 && kind != 3 && kind != 5 && kind != 6)
            return false;
        int sz = size_bits(szb);
        uint32_t imm = sz == 1 ? ext16(t) & 0xFFu : sz == 2 ? ext16(t) : ext32(t);
        if (kind == 6 ? (mode == 1 || (mode == 7 && reg > (t->model == 68000 ? 1 : 3))) : !data_alterable(mode, reg))
            return false; /* (CMPI to (PC) from the 68020 on) */
        if (!ea(t, mode, reg, sz, &d))
            return false;
        ea_get(t, &d, sz);
        a64_mov(b, false, 4, 0);  /* the destination's value */
        a64_mov32(b, 0, imm);     /* the immediate */
        if (kind == 2 || kind == 3 || kind == 6) {
            arith(t, kind != 3, sz, kind == 6);
            if (kind == 6)
                return true;
        } else {
            a64_log(b, kind == 0 ? A64_ORR : kind == 1 ? A64_AND : A64_EOR, 2, 4, 0);
            flags_logic(t, 2, sz);
        }
        ea_put(t, &d, sz);
        return true;
    }
    case 0x1: case 0x2: case 0x3: { /* MOVE, MOVEA */
        int top4 = op >> 12;
        int sz = top4 == 1 ? 1 : top4 == 3 ? 2 : 4;
        int dmode = (op >> 6) & 7;
        if (mode == 7 && reg > 4)
            return false;
        if (sz == 1 && (mode == 1 || dmode == 1))
            return false;
        if (!ea(t, mode, reg, sz, &s))
            return false;
        ea_get(t, &s, sz);
        if (dmode == 1) {
            if (sz == 2)
                a64_sxth(b, 0, 0);
            setr(t, 0, 8 + rn);
            return true;
        }
        if (!data_alterable(dmode, rn))
            return false;
        a64_mov(b, false, 2, 0);
        if (!ea(t, dmode, rn, sz, &d))
            return false;
        flags_logic(t, 2, sz);
        ea_put(t, &d, sz);
        return true;
    }
    case 0x4:
        break;
    case 0x5: {
        int szb = (op >> 6) & 3;
        if (szb == 3) {
            int cc = (op >> 8) & 15;
            if (mode == 1) { /* DBcc: handled as a branch */
                return false;
            }
            if (!data_alterable(mode, reg))
                return false; /* TRAPcc, or not alterable */
            if (!ea(t, mode, reg, 1, &d))
                return false; /* Scc */
            if (d.kind == EA_M)
                a64_mov(b, false, 3, 1);
            int h = cond_flags(t, cc);
            if (h == A64_AL)
                a64_movz(b, false, 2, 0xFF, 0);
            else if (h == NEVER)
                a64_movz(b, false, 2, 0, 0);
            else {
                a64_cset(b, 2, h);
                a64_sub(b, 2, A64_ZR, 2);
            }
            if (d.kind == EA_M)
                a64_mov(b, false, 1, 3);
            ea_put(t, &d, 1);
            return true;
        }
        int sz = size_bits(szb);
        uint32_t q = (uint32_t)rn ? (uint32_t)rn : 8;
        bool sub = op & 0x0100;
        if (mode == 1) {
            if (sz == 1)
                return false;
            getr(t, 0, 8 + reg);
            a64_addsub_imm(b, sub ? A64_SUBI : A64_ADDI, false, 0, 0, q);
            setr(t, 0, 8 + reg);
            return true;
        }
        if (!data_alterable(mode, reg))
            return false;
        if (!ea(t, mode, reg, sz, &d))
            return false;
        ea_get(t, &d, sz);
        a64_mov(b, false, 4, 0);
        a64_movz(b, false, 0, (uint16_t)q, 0);
        arith(t, sub, sz, false);
        ea_put(t, &d, sz);
        return true;
    }
    case 0x7: {
        if (op & 0x0100)
            return false;
        a64_mov32(b, 0, (uint32_t)(int32_t)(int8_t)(op & 0xFF));
        setr(t, 0, rn);
        flags_logic(t, 0, 4);
        return true;
    }
    case 0x8: case 0x9: case 0xB: case 0xC: case 0xD: {
        int line = op >> 12, opmode = (op >> 6) & 7;
        if (opmode == 3 || opmode == 7) {
            int sz = opmode == 3 ? 2 : 4;
            if (line == 0x8)
                return false; /* DIVU/DIVS */
            if (mode == 7 && reg > 4)
                return false;
            if (line == 0xC) { /* MULU.W / MULS.W */
                if (mode == 1 || !ea(t, mode, reg, 2, &s))
                    return false;
                ea_get(t, &s, 2);
                getr(t, 4, rn);
                if (opmode == 7) {
                    a64_sxth(b, 0, 0);
                    a64_sxth(b, 4, 4);
                } else {
                    a64_ubfx(b, 4, 4, 0, 16);
                }
                a64_mul(b, 2, 0, 4);
                setr(t, 2, rn);
                flags_logic(t, 2, 4);
                return true;
            }
            /* ADDA, SUBA, CMPA */
            if (!ea(t, mode, reg, sz, &s))
                return false;
            ea_get(t, &s, sz);
            if (sz == 2)
                a64_sxth(b, 0, 0);
            getr(t, 4, 8 + rn);
            if (line == 0xB) {
                arith(t, true, 4, true);
                return true;
            }
            a64_addsub(b, line == 0xD ? A64_ADD : A64_SUB, false, 2, 4, 0, 0, 0);
            setr(t, 2, 8 + rn);
            return true;
        }
        int sz = size_bits(opmode & 3);
        bool to_ea = opmode & 4;
        if (to_ea && mode <= 1) {
            if (line == 0xC && mode <= 1 && (opmode == 5 || opmode == 6)) { /* EXG */
                int x, y;
                if (opmode == 5 && mode == 0) { x = rn; y = reg; }
                else if (opmode == 5 && mode == 1) { x = 8 + rn; y = 8 + reg; }
                else if (opmode == 6 && mode == 1) { x = rn; y = 8 + reg; }
                else return false;
                getr(t, 0, x);
                getr(t, 2, y);
                setr(t, 2, x);
                setr(t, 0, y);
                return true;
            }
            if (line != 0xB || mode != 0)
                return false; /* ABCD, SBCD, ADDX, SUBX, CMPM, PACK, UNPK */
        }
        if (line == 0xB) {
            if (to_ea) { /* EOR Dn,<ea> */
                if (!data_alterable(mode, reg) || !ea(t, mode, reg, sz, &d))
                    return false;
                ea_get(t, &d, sz);
                getr(t, 4, rn);
                a64_log(b, A64_EOR, 2, 0, 4);
                flags_logic(t, 2, sz);
                ea_put(t, &d, sz);
                return true;
            }
            /* CMP <ea>,Dn */
            if ((mode == 7 && reg > 4) || (sz == 1 && mode == 1) || !ea(t, mode, reg, sz, &s))
                return false;
            ea_get(t, &s, sz);
            getr(t, 4, rn);
            arith(t, true, sz, true);
            return true;
        }
        if (to_ea) {
            if (!data_alterable(mode, reg) || mode == 0 || !ea(t, mode, reg, sz, &d))
                return false;
            ea_get(t, &d, sz);       /* destination */
            a64_mov(b, false, 4, 0);
            getr(t, 0, rn);          /* source */
        } else {
            if ((mode == 7 && reg > 4) || (sz == 1 && mode == 1))
                return false;
            if ((line == 0x8 || line == 0xC) && mode == 1)
                return false;
            if (!ea(t, mode, reg, sz, &s))
                return false;
            ea_get(t, &s, sz);
            getr(t, 4, rn);
            d.kind = EA_D;
            d.reg = rn;
        }
        if (line == 0x8 || line == 0xC) {
            a64_log(b, line == 0x8 ? A64_ORR : A64_AND, 2, 0, 4);
            flags_logic(t, 2, sz);
        } else {
            arith(t, line == 0x9, sz, false);
        }
        ea_put(t, &d, sz);
        return true;
    }
    case 0xE: {
        if ((op & 0xF8C0) == 0xE8C0 || ((op >> 6) & 3) == 3 || (op & 0x20))
            return false; /* bit fields, memory shifts, counts in registers */
        int type = (op >> 3) & 3;
        bool left = op & 0x0100;
        if (type > 1 || (type == 0 && left))
            return false; /* ASL (its V), ROXd, ROd */
        int sz = size_bits((op >> 6) & 3), bits = 8 * sz;
        int cnt = rn ? rn : 8;
        getr(t, 0, reg);
        if (sz < 4)
            a64_ubfx(b, 0, 0, 0, bits);
        if (left) { /* LSL */
            a64_lsl(b, 2, 0, cnt);
            a64_ubfx(b, 17, 0, bits - cnt, 1);
        } else if (type == 1) { /* LSR */
            a64_lsr(b, 2, 0, cnt);
            a64_ubfx(b, 17, 0, cnt - 1, 1);
        } else { /* ASR */
            if (sz == 1)
                a64_sxtb(b, 2, 0);
            else if (sz == 2)
                a64_sxth(b, 2, 0);
            else
                a64_mov(b, false, 2, 0);
            a64_ubfx(b, 17, 2, cnt - 1, 1);
            a64_asr(b, 2, 2, cnt);
        }
        if (sz < 4)
            a64_ubfx(b, 2, 2, 0, bits);
        setr_sz(t, 2, reg, sz);
        if (flags_needed(t, FALL)) {
            top(t, 16, 2, sz);
            a64_logic(b, A64_ANDS, false, A64_ZR, 16, 16, 0, 0);
            flags_store(t, FK_NONE, FALL, 17);
            t->fk = FK_NONE;
        }
        return true;
    }
    case 0xF:
        return fpu_insn(t) || fscc_insn(t);
    default:
        return false;
    }

    /* Line 4 */
    if ((op & 0xF1C0) == 0x41C0) { /* LEA */
        if (!control(mode, reg)) {
            if ((op & 0xFFF8) == 0x49C0 && t->model != 68000) { /* EXTB.L */
                getr(t, 0, reg);
                a64_sxtb(b, 0, 0);
                setr(t, 0, reg);
                flags_logic(t, 0, 4);
                return true;
            }
            return false;
        }
        if (!ea(t, mode, reg, 4, &s))
            return false;
        setr(t, 1, 8 + rn);
        return true;
    }
    if ((op & 0xF140) == 0x4100)
        return false; /* CHK */
    switch (op & 0x0FC0) {
    case 0x0840:
        if (mode == 0) { /* SWAP */
            getr(t, 0, reg);
            a64_ror(b, 0, 0, 16);
            setr(t, 0, reg);
            flags_logic(t, 0, 4);
            return true;
        }
        if (!control(mode, reg) || !ea(t, mode, reg, 4, &s))
            return false; /* PEA */
        a64_mov(b, false, 2, 1);
        push32(t);
        return true;
    case 0x0880:
    case 0x08C0:
        if (mode == 0) { /* EXT.W / EXT.L */
            getr(t, 0, reg);
            if (op & 0x40) {
                a64_sxth(b, 0, 0);
                setr(t, 0, reg);
                flags_logic(t, 0, 4);
            } else {
                a64_sxtb(b, 2, 0);
                setr_sz(t, 2, reg, 2);
                flags_logic(t, 2, 2);
            }
            return true;
        }
        /* fall through: MOVEM to memory */
    case 0x0C80:
    case 0x0CC0: { /* MOVEM */
        bool to_regs = op & 0x0400;
        int sz = (op & 0x40) ? 4 : 2;
        uint16_t list = ext16(t);
        a64_buf *bb = b;
        if (!to_regs && mode == 4) {
            getr(t, 1, 8 + reg);
            a64_ldst(bb, A64_STRW, 1, JR_CTX, JIT_CTX(keep));
            for (int i = 0; i < 16; i++) {
                if (!(list & (1u << i)))
                    continue;
                int r = 15 - i;
                a64_ldst(bb, A64_LDRW, 1, JR_CTX, JIT_CTX(keep));
                a64_addsub_imm(bb, A64_SUBI, false, 1, 1, (uint32_t)sz);
                a64_ldst(bb, A64_STRW, 1, JR_CTX, JIT_CTX(keep));
                getr(t, 2, r);
                store(t, sz, true);
            }
            a64_ldst(bb, A64_LDRW, 1, JR_CTX, JIT_CTX(keep));
            setr(t, 1, 8 + reg);
            return true;
        }
        if (to_regs ? !(control(mode, reg) || mode == 3) : !(control(mode, reg) && !(mode == 7 && reg >= 2)))
            return false;
        if (mode == 3)
            getr(t, 1, 8 + reg);
        else if (!ea(t, mode, reg, 4, &s))
            return false;
        if (to_regs) {
            for (int i = 0; i < 16; i++) {
                if (!(list & (1u << i)))
                    continue;
                a64_mov(bb, false, 3, 1);
                load(t, sz);
                a64_mov(bb, false, 1, 3);
                if (sz == 2)
                    a64_sxth(bb, 0, 0);
                setr(t, 0, i);
                a64_addsub_imm(bb, A64_ADDI, false, 1, 1, (uint32_t)sz);
            }
            if (mode == 3)
                setr(t, 1, 8 + reg);
            return true;
        }
        a64_ldst(bb, A64_STRW, 1, JR_CTX, JIT_CTX(keep));
        for (int i = 0; i < 16; i++) {
            if (!(list & (1u << i)))
                continue;
            a64_ldst(bb, A64_LDRW, 1, JR_CTX, JIT_CTX(keep));
            getr(t, 2, i);
            a64_addsub_imm(bb, A64_ADDI, false, 3, 1, (uint32_t)sz);
            a64_ldst(bb, A64_STRW, 3, JR_CTX, JIT_CTX(keep));
            store(t, sz, true);
        }
        return true;
    }
    default:
        break;
    }
    if ((op & 0xFFF8) == 0x4E50) { /* LINK.W */
        int16_t disp = (int16_t)ext16(t);
        getr(t, 2, 8 + reg);
        if (reg == 7)
            a64_addsub_imm(b, A64_SUBI, false, 2, 2, 4);
        push32(t);
        getr(t, 0, 15);
        setr(t, 0, 8 + reg);
        add_imm(t, 0, 0, disp);
        setr(t, 0, 15);
        return true;
    }
    if ((op & 0xFFF8) == 0x4E58) { /* UNLK */
        getr(t, 1, 8 + reg);
        a64_mov(b, false, 3, 1);
        load(t, 4);
        a64_addsub_imm(b, A64_ADDI, false, 3, 3, 4);
        setr(t, 3, 15);
        setr(t, 0, 8 + reg);
        return true;
    }
    if (op == 0x4E71) /* NOP */
        return true;
    /* NEGX / CLR / NEG / NOT / TST */
    int szb = (op >> 6) & 3;
    if (szb == 3)
        return false;
    int sz = size_bits(szb);
    switch (op & 0x0F00) {
    case 0x0200: /* CLR (a 68000 reads the operand first) */
        if (!data_alterable(mode, reg) || !ea(t, mode, reg, sz, &d))
            return false;
        if (t->model == 68000 && d.kind == EA_M) {
            a64_mov(b, false, 3, 1);
            load(t, sz);
            a64_mov(b, false, 1, 3);
        }
        a64_movz(b, false, 2, 0, 0);
        flags_logic(t, 2, sz);
        ea_put(t, &d, sz);
        return true;
    case 0x0400: /* NEG */
        if (!data_alterable(mode, reg) || !ea(t, mode, reg, sz, &d))
            return false;
        ea_get(t, &d, sz);
        a64_movz(b, false, 4, 0, 0);
        arith(t, true, sz, false);
        ea_put(t, &d, sz);
        return true;
    case 0x0600: /* NOT */
        if (!data_alterable(mode, reg) || !ea(t, mode, reg, sz, &d))
            return false;
        ea_get(t, &d, sz);
        a64_log(b, A64_ORN, 2, A64_ZR, 0);
        flags_logic(t, 2, sz);
        ea_put(t, &d, sz);
        return true;
    case 0x0A00: /* TST (of An, an immediate or (PC) from the 68020 on) */
        if ((mode == 7 && reg > 4) || (sz == 1 && mode == 1))
            return false;
        if (t->model == 68000 && (mode == 1 || (mode == 7 && reg >= 2)))
            return false;
        if (!ea(t, mode, reg, sz, &s))
            return false;
        ea_get(t, &s, sz);
        flags_logic(t, 0, sz);
        return true;
    default:
        return false;
    }
}

/* Branches end the block.  Returns false if not one we translate. */
static bool is_branch(uint16_t op, int model)
{
    if ((op & 0xF000) == 0x6000)
        return true;
    if ((op & 0xF0F8) == 0x50C8)
        return true; /* DBcc */
    if (op == 0x4E75 || (op == 0x4E74 && model != 68000))
        return true; /* RTS, RTD (the 68010's on) */
    if ((op & 0xFF80) == 0x4E80) { /* JSR, JMP */
        int mode = (op >> 3) & 7, reg = op & 7;
        return control(mode, reg);
    }
    if ((op & 0xFF80) == 0xF280 && cur_fpu)
        return true; /* FBcc */
    return false;
}

static bool branch(tctx *t)
{
    a64_buf *b = &t->b;
    uint16_t op = t->iop;
    uint32_t base = t->ipc + 2;
    if ((op & 0xF000) == 0x6000) {
        int cc = (op >> 8) & 15;
        int32_t disp = (int8_t)(op & 0xFF);
        if (disp == 0)
            disp = (int16_t)ext16(t);
        else if (disp == -1 && t->model != 68000)
            disp = (int32_t)ext32(t);
        uint32_t target = base + (uint32_t)disp, next = t->at;
        if (t->odd_checks && (target & 1))
            return false; /* a 68000's address error: the interpreter's */
        t->succ[0] = target;
        t->succ[1] = next;
        t->nsucc = cc < 2 ? 1 : 2;
        if (cc == 1) { /* BSR */
            a64_mov32(b, 2, next);
            push32(t);
            exit_to(t, target);
            return true;
        }
        if (cc == 0) {
            exit_to(t, target);
            return true;
        }
        int h = cond_flags(t, cc);
        if (h == NEVER) {
            exit_to(t, next);
            return true;
        }
        if (h == A64_AL) {
            exit_to(t, target);
            return true;
        }
        uint32_t nt = a64_here(b);
        a64_bcond(b, a64_invert(h), 0);
        exit_to(t, target);
        a64_patch_here(b, nt);
        exit_to(t, next);
        return true;
    }
    if ((op & 0xFF80) == 0xF280) { /* FBcc: on FPSR's condition codes */
        int cc = op & 0x3F;
        int32_t disp = (op & 0x40) ? (int32_t)ext32(t) : (int16_t)ext16(t);
        uint32_t target = base + (uint32_t)disp, next = t->at;
        uint32_t holds = 0;
        for (int i = 0; i < 16; i++)
            if (fp_cond_holds(cc, i))
                holds |= 1u << i;
        if (holds == 0 || holds == 0xFFFF) {
            t->succ[0] = holds ? target : next;
            t->nsucc = 1;
            exit_to(t, holds ? target : next);
            return true;
        }
        t->succ[0] = target;
        t->succ[1] = next;
        t->nsucc = 2;
        a64_ldst(b, A64_LDRW, 9, HC, FIELD(fpsr));
        a64_ubfx(b, 9, 9, 24, 4);
        a64_mov32(b, 10, holds);
        a64_shiftv(b, false, 1, 10, 10, 9);
        uint32_t nt = a64_here(b);
        a64_tbz(b, false, 10, 0, 0);
        exit_to(t, target);
        a64_patch_here(b, nt);
        exit_to(t, next);
        return true;
    }
    if ((op & 0xF0F8) == 0x50C8) { /* DBcc */
        int cc = (op >> 8) & 15, reg = op & 7;
        int16_t disp = (int16_t)ext16(t);
        uint32_t target = base + (uint32_t)(int32_t)disp, next = t->at;
        if (t->odd_checks && (target & 1))
            return false;
        t->succ[0] = target;
        t->succ[1] = next;
        t->nsucc = 2;
        t->clobber = true; /* the count's compare */
        uint32_t to_next = UINT32_MAX;
        int h = cond_flags(t, cc);
        if (h == A64_AL) {
            exit_to(t, next);
            return true;
        }
        if (h != NEVER) {
            to_next = a64_here(b);
            a64_bcond(b, h, 0);
        }
        getr(t, 0, reg);
        a64_addsub_imm(b, A64_SUBI, false, 9, 0, 1);
        a64_bfi(b, 0, 9, 0, 16);
        setr(t, 0, reg);
        a64_ubfx(b, 9, 9, 0, 16);
        a64_mov32(b, 10, 0xFFFF);
        a64_cmp(b, 9, 10);
        uint32_t expired = a64_here(b);
        a64_bcond(b, A64_EQ, 0);
        exit_to(t, target);
        a64_patch_here(b, expired);
        if (to_next != UINT32_MAX) {
            uint32_t skip = a64_here(b);
            a64_b(b, 0);
            a64_patch_here(b, to_next);
            a64_patch_here(b, skip);
        }
        exit_to(t, next);
        return true;
    }
    if (op == 0x4E75 || op == 0x4E74) { /* RTS, RTD */
        int32_t disp = op == 0x4E74 ? (int16_t)ext16(t) : 0;
        t->indirect = true;
        getr(t, 1, 15);
        a64_mov(b, false, 3, 1);
        load(t, 4);
        odd_check(t, 0); /* returning to an odd address */
        a64_ldst(b, A64_STRW, 0, HC, FIELD(pc));
        add_imm(t, 3, 3, 4 + disp);
        setr(t, 3, 15);
        exit_indirect(t);
        return true;
    }
    /* JSR, JMP */
    int mode = (op >> 3) & 7, reg = op & 7;
    jea e;
    if (!ea(t, mode, reg, 4, &e))
        return false;
    if (t->odd_checks) {
        if (e.constant && (e.addr & 1))
            return false;
        if (!e.constant)
            odd_check(t, 1);
    }
    bool jsr = !(op & 0x40);
    uint32_t next = t->at;
    if (jsr) {
        a64_ldst(b, A64_STRW, 1, HC, FIELD(pc));
        a64_mov32(b, 2, next);
        push32(t);
    }
    if (e.constant) {
        t->succ[0] = e.addr;
        t->nsucc = 1;
        exit_to(t, e.addr);
    } else {
        t->indirect = true;
        if (!jsr)
            a64_ldst(b, A64_STRW, 1, HC, FIELD(pc));
        exit_indirect(t);
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Instructions the interpreter runs inside a block */

/* Decode enough of an instruction left to the interpreter to know its
 * length (t->at moves past it); false if it isn't one the block may run:
 * it must neither change the flow (an exception taken is seen after it)
 * nor stop the processor. */
static bool exec_decode(tctx *t)
{
    uint16_t op = t->iop;
    int mode = (op >> 3) & 7, reg = op & 7, szb = (op >> 6) & 3;
    jea e;
    switch (op >> 12) {
    case 0x0:
        if (op & 0x0100) {
            if (mode == 1) { /* MOVEP */
                ext16(t);
                return true;
            }
            return ea(t, mode, reg, mode == 0 ? 4 : 1, &e); /* dynamic bit operation */
        }
        if (((op >> 9) & 7) == 4) { /* static bit operation */
            ext16(t);
            return ea(t, mode, reg, mode == 0 ? 4 : 1, &e);
        }
        if (szb == 3) { /* CHK2, CMP2, CAS */
            if (((op >> 9) & 7) == 3 || ((op >> 9) & 7) == 4)
                return false;
            ext16(t);
            return ea(t, mode, reg, 4, &e);
        }
        if (mode == 7 && reg == 4) { /* to CCR or SR */
            ext16(t);
            return true;
        }
        return false;
    case 0x4:
        if ((op & 0xF140) == 0x4100) /* CHK */
            return ea(t, mode, reg, (op & 0x80) ? 2 : 4, &e);
        switch (op & 0x0FC0) {
        case 0x00C0: case 0x02C0: case 0x04C0: case 0x06C0: /* MOVE from/to SR/CCR */
            return ea(t, mode, reg, 2, &e);
        case 0x0C00: case 0x0C40: /* MULL, DIVL */
            ext16(t);
            return ea(t, mode, reg, 4, &e);
        case 0x0800:
            if (mode == 1) { /* LINK.L */
                ext32(t);
                return true;
            }
            return ea(t, mode, reg, 1, &e); /* NBCD */
        case 0x0AC0:
            return op != 0x4AFC && ea(t, mode, reg, 1, &e); /* TAS */
        default:
            break;
        }
        if ((op & 0x0F00) == 0x0000 && szb != 3) /* NEGX */
            return ea(t, mode, reg, szb == 0 ? 1 : szb == 1 ? 2 : 4, &e);
        return false;
    case 0x8: case 0x9: case 0xB: case 0xC: case 0xD: {
        int line = op >> 12, opmode = (op >> 6) & 7;
        if (line == 0x8 && (opmode == 3 || opmode == 7)) /* DIVU, DIVS */
            return ea(t, mode, reg, 2, &e);
        if ((opmode & 4) && mode <= 1 && opmode != 7) {
            if (line == 0x8 && (opmode == 5 || opmode == 6)) { /* PACK, UNPK */
                ext16(t);
                return true;
            }
            if (line == 0xB)
                return mode == 1; /* CMPM */
            return (opmode & 3) != 3; /* SBCD, ABCD, ADDX, SUBX */
        }
        return false;
    }
    case 0xE:
        if ((op & 0xF8C0) == 0xE8C0) { /* bit fields */
            ext16(t);
            return ea(t, mode, reg, 4, &e);
        }
        if (szb == 3) /* memory shifts */
            return ea(t, mode, reg, 2, &e);
        return true; /* register shifts and rotates */
    case 0xF: { /* the FPU's (an F-line exception leaves the block) */
        if (!cur_fpu || (op & 0x0E00) != 0x0200)
            return false;
        int type = (op >> 6) & 7;
        if (type == 4 || type == 5) /* FSAVE, FRESTORE */
            return ea(t, mode, reg, 4, &e);
        if (type == 1) { /* FScc, FTRAPcc (FDBcc branches: not here) */
            ext16(t);
            if (mode == 1)
                return false;
            if (mode == 7 && reg >= 2) {
                if (reg == 2)
                    ext16(t);
                else if (reg == 3)
                    ext32(t);
                return reg <= 4;
            }
            return ea(t, mode, reg, 1, &e);
        }
        if (type != 0)
            return false;
        uint16_t w = ext16(t);
        int opclass = w >> 13, rx = (w >> 10) & 7;
        switch (opclass) {
        case 0:
            return true;
        case 2: case 3: {
            if (opclass == 2 && rx == 7) /* FMOVECR */
                return true;
            int sz = fp_fmt_size[rx];
            if (mode == 7 && reg == 4) { /* an immediate source */
                if (opclass == 3)
                    return false;
                t->at += (uint32_t)(sz == 1 ? 2 : sz);
                return true;
            }
            return ea(t, mode, reg, sz > 4 ? 4 : sz, &e);
        }
        case 4: case 5: { /* FMOVE(M) of the control registers */
            if (mode == 7 && reg == 4) {
                if (opclass == 5)
                    return false;
                t->at += 4u * (uint32_t)(((rx >> 2) & 1) + ((rx >> 1) & 1) + (rx & 1));
                return true;
            }
            return ea(t, mode, reg, 4, &e);
        }
        case 6: case 7: /* FMOVEM */
            return ea(t, mode, reg, 4, &e);
        default:
            return false;
        }
    }
    default:
        return false;
    }
}

/* Its length in bytes (0: not run in the block), emitting nothing. */
static uint32_t exec_len(tctx *t)
{
    BB_HOST static uint32_t dummy[1];
    a64_buf saved = t->b;
    int uses[16];
    memcpy(uses, t->uses, sizeof uses);
    t->b = (a64_buf){ dummy, 0, 0, false };
    t->at = t->ipc + 2;
    bool ok = exec_decode(t);
    t->b = saved;
    memcpy(t->uses, uses, sizeof uses);
    return ok ? t->at - t->ipc : 0;
}

/* Run the instruction through the interpreter; leave the block if it took
 * an exception or stopped the processor (`left` instructions not run). */
static void exec_insn(tctx *t, uint32_t len, uint32_t left)
{
    a64_buf *b = &t->b;
    note_budget(t, 17);
    a64_mov(b, true, 0, HC);
    a64_mov32(b, 1, t->ipc);
    jit_call(b, H_EXEC);
    a64_ldst(b, A64_LDRW, 0, HC, FIELD(pc));
    a64_mov32(b, 9, t->ipc + len);
    a64_cmp(b, 0, 9);
    uint32_t away = a64_here(b);
    a64_bcond(b, A64_NE, 0);
    /* An instruction that set SR's T bit (MOVE, ORI or EORI to SR): the
     * rest traced, in the interpreter. */
    a64_ldst(b, A64_LDRH, 0, HC, FIELD(sr));
    uint32_t traced = a64_here(b);
    a64_tbz(b, true, 0, 15, 0);
    a64_ldst(b, A64_LDRB, 0, HC, FIELD(halted));
    uint32_t stays = a64_here(b);
    a64_cbz(b, false, 0, 0);
    a64_patch_here(b, away);
    a64_patch_here(b, traced);
    if (left)
        a64_addsub_imm(b, A64_ADDI, true, HB, HB, left);
    jit_exit_plain(b);
    a64_patch_here(b, stays);
    t->fk = FK_NONE;
    t->stored = true;
    t->clobber = true;
}

/* ------------------------------------------------------------------ */
/* Blocks */

static uint64_t now_ns(void)
{
    return bb_clock_ns();
}

static uint64_t build_id(void)
{
    char id[256];
    snprintf(id, sizeof id, "68k %d %s %s %zu %zu %zu", TRANSLATOR_VERSION, __DATE__, __TIME__, sizeof(cpu68k),
             sizeof(jit_ctx), offsetof(cpu68k, sr));
    return jit_hash(id, strlen(id), 0);
}

static uint64_t seed(void) { return (uint64_t)cur_mask << 20 ^ (uint64_t)cur_model ^ (uint64_t)cur_fpu << 52; }

typedef struct scan_info {
    uint32_t pc;
    uint16_t op;
    uint8_t reads, writes;
    bool branch;
    uint32_t exec;           /* run by the interpreter: its length */
    enum fkind kind;         /* the host flags it sets */
    bool clobber;            /* host flags not its own at its end */
    int cc;                  /* the condition it tests, or -1 */
    bool stores;             /* it may store (and the block leave after it) */
} scan_info;

BB_HOST static bool lookahead = true; /* off: flags are taken to be read after every block */

/* Decode the instruction at `at` (t scanning): false if not translated
 * or run in a block. */
static bool scan_one(tctx *t, uint32_t at, scan_info *si)
{
    BB_HOST static uint32_t dummy[1];
    t->b = (a64_buf){ dummy, 0, 0, false };
    t->ipc = at;
    t->iop = jit_rd16(at & t->mask);
    t->at = at + 2;
    t->reads = t->writes = 0;
    t->fk = FK_NONE;
    t->setkind = FK_NONE;
    t->clobber = false;
    t->cc = -1;
    t->stored = false;
    t->may_fault = false;
    t->nundo = 0;
    bool br = is_branch(t->iop, t->model);
    bool ok = br ? branch(t) : insn(t);
    if (ok && t->may_fault)
        t->reads = FALL; /* SR exact before it: its address error stacks it */
    uint32_t elen = 0;
    if (!ok && !br && (elen = exec_len(t)) != 0) {
        ok = true;
        t->at = at + elen;
        t->reads = FALL; /* it may read any flag; it sets them in SR */
        t->writes = 0;
        t->clobber = true;
        t->cc = -1;
    }
    *si = (scan_info){ at, t->iop, t->reads, t->writes, br, elen, t->setkind, t->clobber, t->cc, t->stored };
    return ok;
}

/* The flags the code at addr may read before it sets them: straight on,
 * up to 16 instructions, everything not yet set taken as read at a branch
 * or at an instruction the JIT doesn't know.  *len: the bytes looked at. */
static uint8_t flags_read_at(uint32_t addr, uint32_t *len)
{
    tctx t;
    memset(&t, 0, sizeof t);
    t.mask = cur_mask;
    t.model = cur_model;
    t.odd_checks = cur_model == 68000;
    t.scanning = true;
    t.live = FALL;
    uint8_t need = 0, set = 0;
    uint32_t at = addr;
    for (int k = 0; k < 16 && set != FALL; k++) {
        scan_info si;
        if (!scan_one(&t, at, &si))
            break;
        need |= si.reads & ~set;
        set |= si.writes;
        at = t.at;
        /* A store may change the code after it (the block it is in
         * leaves then, and what follows is translated afresh). */
        if (si.branch || si.stores)
            break;
    }
    *len = at - addr;
    return (uint8_t)(need | (FALL & ~set));
}

/* A 68020's or 68030's block notes that it ran in the ring of recent
 * fetches (jit_ctx's ring: pc and bytes, 32 of them). */
static void ring_note(tctx *t, uint32_t pc, uint32_t len)
{
    a64_buf *b = &t->b;
    a64_ldst(b, A64_LDRW, 16, JR_CTX, JIT_CTX(ring_at));
    a64_addsub_imm(b, A64_ADDI, true, 17, JR_CTX, JIT_CTX(ring));
    a64_addsub(b, A64_ADD, true, 17, 17, 16, 0, 3);
    a64_mov32(b, 9, pc);
    a64_mov32(b, 10, len);
    a64_stpw(b, 9, 10, 17, 0);
    a64_addsub_imm(b, A64_ADDI, false, 16, 16, 1);
    a64_ubfx(b, 16, 16, 0, 5);
    a64_ldst(b, A64_STRW, 16, JR_CTX, JIT_CTX(ring_at));
}

/* The 68000's address errors: each odd_check's branch lands on a stub that
 * undoes the instruction's register steps, has the interpreter run it
 * (which takes the error, its frame and side effects as the chip's) and
 * leaves, the block's later instructions not run. */
static void odd_stubs(tctx *t)
{
    a64_buf *b = &t->b;
    for (int k = 0; k < t->nstubs; k++) {
        const struct jstub *s = &t->stubs[k];
        if (a64_here(b) - s->at >= 0x2000) { /* past tbnz's reach */
            b->full = true;
            return;
        }
        a64_patch_here(b, s->at);
        for (int u = s->nundo - 1; u >= 0; u--) {
            getr(t, 9, s->undo[u].reg);
            add_imm(t, 9, 9, -s->undo[u].delta);
            setr(t, 9, s->undo[u].reg);
        }
        a64_addsub_imm(b, A64_ADDI, true, 17, HB, s->left);
        a64_ldst(b, A64_STRX, 17, JR_CTX, JIT_CTX(budget_at));
        a64_mov(b, true, 0, HC);
        a64_mov32(b, 1, s->ipc);
        jit_call(b, H_EXEC);
        if (s->left)
            a64_addsub_imm(b, A64_ADDI, true, HB, HB, s->left);
        jit_exit_plain(b);
    }
}

static jit_block *translate(uint32_t pc)
{
    uint64_t t0 = now_ns();
    if (jit_churning(&E, pc))
        return jit_marker(&E, pc, 0);
    tctx t;
    memset(&t, 0, sizeof t);
    t.mask = cur_mask;
    t.model = cur_model;
    t.odd_checks = cur_model == 68000;
    t.cached = cur_model == 68020 || cur_model == 68030;
    t.pc0 = pc;

    /* Scan: how far the block goes, each instruction's flags. */
    scan_info info[MAX_INSN];
    uint32_t n = 0, at = pc;
    t.scanning = true;
    t.live = FALL;
    while (n < (uint32_t)max_insn && at - pc < MAX_BYTES) {
        if (!scan_one(&t, at, &info[n]))
            break;
        n++;
        at = t.at;
        if (info[n - 1].branch)
            break;
    }
    uint32_t len = at - pc;
    if (n == 0)
        return jit_marker(&E, pc, 2);

    jit_block *cached = jit_from_cache(&E, pc, len, seed());
    if (cached) {
        st.from_cache++;
        st.translate_ns += now_ns() - t0;
        return cached;
    }

    /* The flags read after the block: what its successors may read before
     * setting them (X is always kept).  The block then depends on the code
     * looked at. */
    uint8_t live_out = FALL;
    jit_dep deps[JIT_MAX_DEPS];
    int ndeps = 0;
    if (lookahead && max_insn == MAX_INSN && !t.indirect) {
        uint32_t succ[2] = { at, 0 };
        int nsucc = 1;
        if (info[n - 1].branch) {
            succ[0] = t.succ[0];
            succ[1] = t.succ[1];
            nsucc = t.nsucc;
        }
        live_out = FX;
        for (int k = 0; k < nsucc; k++) {
            uint32_t dlen;
            live_out |= flags_read_at(succ[k], &dlen);
            if (dlen)
                deps[ndeps++] = (jit_dep){ succ[k], dlen };
        }
        if (live_out == FALL)
            ndeps = 0;
    }

    /* Flags read from SR after each instruction.  A Bcc, DBcc or Scc
     * branching on the host flags of the instruction that set them (none
     * clobbered in between) doesn't need them in SR; that instruction
     * must set the host's (host_need). */
    uint8_t live_after[MAX_INSN], lazy_after[MAX_INSN];
    bool host_need[MAX_INSN] = { false };
    uint8_t live = live_out;
    for (int i = (int)n - 1; i >= 0; i--) {
        /* Everything is in SR after a store that drops translated code:
         * the block leaves then, and what follows, in the block or after
         * it, may be new code that reads any of it.  What only that needs
         * the store itself puts in SR, on its slow path (lazy). */
        lazy_after[i] = 0;
        if (info[i].stores) {
            lazy_after[i] = (uint8_t)(FALL & ~live);
            live = FALL;
        }
        live_after[i] = (uint8_t)(live & ~lazy_after[i]);
        uint8_t reads = info[i].reads;
        if (info[i].cc >= 2) {
            uint8_t r = cc_reads(info[i].cc);
            for (int k = i - 1; k >= 0; k--) {
                if (info[k].writes) {
                    if (!info[k].clobber && host_cond(info[k].kind, info[i].cc) != -1 && (info[k].writes & r) == r) {
                        host_need[k] = true;
                        reads &= (uint8_t)~r;
                    }
                    break;
                }
                if (info[k].clobber)
                    break;
            }
        }
        live = (uint8_t)((live & ~info[i].writes) | reads);
    }

    t.scanning = false;
    t.b = (a64_buf){ scratch, 0, 16384 - 1, false };
    t.ninsn = n;
    t.fk = FK_NONE;
    a64_buf *b = &t.b;
    a64_addsub_imm(b, A64_SUBSI, true, HB, HB, n);
    uint32_t to_over = a64_here(b);
    a64_bcond(b, A64_LT, 0);
    if (t.cached)
        ring_note(&t, pc, len);
    for (uint32_t i = 0; i < n; i++) {
        t.idx = i;
        t.nundo = 0;
        t.ipc = info[i].pc;
        t.iop = info[i].op;
        t.at = t.ipc + 2;
        t.live = live_after[i];
        t.lazy = lazy_after[i];
        t.lazy_pending = false;
        t.host_need = host_need[i];
        t.last_pc = t.ipc;
        t.last_op = t.iop;
        t.stored = false;
        if (info[i].exec) {
            exec_insn(&t, info[i].exec, n - (i + 1));
            t.at = t.ipc + info[i].exec;
        } else {
            bool ok = info[i].branch ? branch(&t) : insn(&t);
            (void)ok; /* the scan said it translates */
        }
        if (t.stored && !info[i].branch && i + 1 < n) {
            /* A store into translated code: leave after this instruction,
             * the dispatcher translating what follows afresh. */
            uint32_t skip = jit_killed_check(b);
            a64_addsub_imm(b, A64_ADDI, true, HB, HB, n - (i + 1));
            a64_mov32(b, 0, t.at);
            a64_ldst(b, A64_STRW, 0, HC, FIELD(pc));
            exit_pcs(&t);
            jit_exit_plain(b);
            a64_patch_here(b, skip);
            t.fk = FK_NONE;
        }
    }
    if (!info[n - 1].branch) {
        exit_to(&t, at);
    }
    odd_stubs(&t);
    a64_patch_here(b, to_over);
    a64_addsub_imm(b, A64_ADDI, true, HB, HB, n);
    uint32_t dead_at = a64_here(b);
    a64_mov32(b, 0, pc);
    a64_ldst(b, A64_STRW, 0, HC, FIELD(pc));
    jit_exit_plain(b);
    if (b->full)
        return jit_marker(&E, pc, 2);

    jit_block *blk = jit_install(&E, pc, n, len, b->p, b->n, dead_at, deps, ndeps);
    if (blk && t.cached) /* the cache's: stores there may go to code it holds */
        mem_code_mark(pc & cur_mask, (pc & cur_mask) + len, CODE_ICACHE);
    if (blk) {
        st.translated++;
        if (max_insn == MAX_INSN)
            jit_remember(&E, pc, n, len, seed(), b->p, b->n, dead_at, deps, ndeps);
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
    E.npins = 0;
    for (int r = 0; r < 16; r++)
        if (reg_sh[r] < 0)
            E.pins[E.npins++] = (jit_pin){ (uint8_t)reg_host[r], JIT_PIN_W, (uint16_t)REG(r) };
        else if (reg_sh[r] == 0)
            E.pins[E.npins++] = (jit_pin){ (uint8_t)reg_host[r], JIT_PIN_X, (uint16_t)REG(r) };
    for (int n = 0; n < 8; n++)
        E.pins[E.npins++] = (jit_pin){ (uint8_t)fp_host(n), JIT_PIN_D, (uint16_t)FP(n) };
#if defined(__x86_64__)
    /* x86-64's host registers (jit_x64.h): the translator's busiest
     * registers, by their use in translated code. */
    static const uint8_t hot[] = { 0, 1, 9, 16, 17, 10, 2, 11 };
    E.x64_nhot = sizeof hot;
    memcpy(E.x64_hot, hot, sizeof hot);
#endif
    if (!jit_engine_init(&E, CODE_68K, 1, CODE_SIZE))
        return false;
    E.build = build_id();
    E.translate = translate;
    E.ctx.helper[H_ST8] = (void *)st8;
    E.ctx.helper[H_ST16] = (void *)st16;
    E.ctx.helper[H_ST32] = (void *)st32;
    E.ctx.helper[H_PST8] = (void *)pst8;
    E.ctx.helper[H_PST16] = (void *)pst16;
    E.ctx.helper[H_PST32] = (void *)pst32;
    E.ctx.helper[H_EXEC] = (void *)exec_at;
    E.ctx.helper[H_HWREAD] = (void *)hw_read;
    E.ctx.helper[H_HWWRITE] = (void *)hw_write;
    E.ctx.hw = g_hw_map;
    /* A device load (w0 the size, w1 the address; the value in w0): a
     * routine keeping x1-x17 and the flags, which the code around a load
     * relies on, around the call to hw_read. */
#if defined(__x86_64__)
    void *hwload = jit_x64_keeping_call(&E, H_HWREAD, true);
    if (!hwload)
        return false;
    E.code_start = E.code.used;
    E.ctx.helper[H_HWLOAD] = hwload;
    return true;
#else
    uint32_t words[64];
    a64_buf b = { words, 0, 64, false };
    a64_stp_pre(&b, 29, 30, A64_SP, -160);
    for (int r = 1; r < 17; r += 2)
        a64_stp(&b, r, r + 1, A64_SP, 8 * (r + 1));
    a64_emit(&b, 0xD53B4200u | 16); /* mrs x16, nzcv */
    a64_stp(&b, 17, 16, A64_SP, 144);
    a64_mov(&b, false, 2, 0);
    a64_mov(&b, false, 0, 1);
    a64_mov(&b, false, 1, 2);
    jit_call(&b, H_HWREAD);
    a64_ldp(&b, 17, 16, A64_SP, 144);
    a64_emit(&b, 0xD51B4200u | 16); /* msr nzcv, x16 */
    for (int r = 1; r < 17; r += 2)
        a64_ldp(&b, r, r + 1, A64_SP, 8 * (r + 1));
    a64_ldp_post(&b, 29, 30, A64_SP, 160);
    a64_ret(&b);
    uint32_t *at = jit_code_alloc(&E.code, b.n * 4);
    if (!at)
        return false;
    jit_code_write_begin(&E.code, at, b.n * 4);
    memcpy(at, words, b.n * 4);
    jit_code_write_end(&E.code, at, b.n * 4);
    E.code_start = E.code.used;
    E.ctx.helper[H_HWLOAD] = at;
    return true;
#endif
}

bool cpu_jit_available(void) { return true; }

void cpu_jit_enable(bool on, const char *cache_dir, const char *cache_name)
{
    cpu_jit_enabled = on;
    jit_engine_cache(&E, cache_dir, cache_name);
}

/* Blocks are translated for one address mask, processor model and FPU. */
static void check_mode(cpu68k *c)
{
    if (c->addr_mask != cur_mask || c->model != cur_model || c->fpu != cur_fpu) {
        if (E.npool)
            jit_flush(&E);
        cur_mask = c->addr_mask;
        cur_model = c->model;
        cur_fpu = c->fpu;
        E.addr_mask = cur_mask;
    }
}

/* One block run from the dispatcher; false if the interpreter must step. */
static bool run_block(cpu68k *c, uint64_t left, bool tail, bool settling)
{
    jit_block *b = jit_lookup(&E, c->pc);
    /* Near a slice's end the interpreter takes what is left, and at a
     * slice's start what is left of a block the last one ended in: blocks
     * made there, one an instruction further on each time, would be
     * suffixes of others, which no other run starts at. */
    if (!b && settling && jit_inside(&E, c->pc))
        return false;
    if (!b && !(tail && left < MAX_INSN))
        b = translate(c->pc);
    if (!b || !b->ninsn || b->ninsn > left)
        return false;
    E.ctx.watch_lo = g_watch_lo;
    E.ctx.watch_len = g_watch_len;
    E.ctx.last_stub = NULL;
    E.ctx.killed = 0;
    running = c;
    run_icount = c->icount;
    run_left = (int64_t)left;
    uint64_t ran = left - jit_enter(&E, c, (int64_t)left, b->entry);
    c->icount += ran;
    st.jitted += ran;
    st.blocks++;
    if (E.ctx.last_stub && !(c->pc & 1)) { /* (an odd address is the interpreter's: its address error) */
        uint64_t gen = E.generation;
        jit_block *n = jit_lookup(&E, c->pc);
        if (!n)
            n = translate(c->pc);
        jit_chain(&E, n, gen);
    }
    return true;
}

/* A 68020's or 68030's cache, with the JIT running it: the CPU's own store
 * into code the cache would hold now (by the ring of recent fetches, the
 * running instruction's the last) fills the cache as that left it, before
 * the store changes memory; the run then goes back to the interpreter,
 * which runs what the cache holds. */
BB_HOST static bool went_stale;
static bool cache_on(const cpu68k *c) { return c->icache && (c->cacr & 1); }

static void ring_add(uint32_t pc, uint32_t len)
{
    uint32_t i = E.ctx.ring_at;
    E.ctx.ring[2 * i] = pc;
    E.ctx.ring[2 * i + 1] = len;
    E.ctx.ring_at = (i + 1) & 31;
}

static void cached_store(gaddr lo, gaddr hi)
{
    cpu68k *c = running;
    if (!c || went_stale || !cache_on(c))
        return;
    uint32_t fetched[32][2];
    int n = 0;
    for (uint32_t k = 0; k < 32; k++) {
        uint32_t i = (E.ctx.ring_at + k) & 31, pc = E.ctx.ring[2 * i], len = E.ctx.ring[2 * i + 1];
        if (!pc && !len)
            continue;
        if (!len) { /* an instruction the interpreter ran: its length */
            char buf[96];
            len = (uint32_t)cpu_disasm(pc & cur_mask, buf, sizeof buf);
        }
        fetched[n][0] = pc;
        fetched[n][1] = len;
        n++;
    }
    /* The running block or instruction was fetched up to the end of the
     * instruction storing. */
    if (n) {
        uint32_t at = c->op_pc;
        if (at - fetched[n - 1][0] < fetched[n - 1][1]) {
            char buf[96];
            fetched[n - 1][1] = at - fetched[n - 1][0] + (uint32_t)cpu_disasm(at & cur_mask, buf, sizeof buf);
        }
    }
    if (cpu_icache_recall(c, (const uint32_t (*)[2])fetched, n, lo, hi))
        went_stale = true;
}

uint64_t cpu_jit_run(cpu68k *c, uint64_t max)
{
    uint64_t start = c->icount;
    if (!E.ready && !setup()) {
        cpu_jit_enabled = false;
        while (!c->halted && !c->stopped && c->icount - start < max)
            cpu_step(c);
        return c->icount - start;
    }
    E.ctx.mem = g_mem;
    check_mode(c);
    uint32_t settle = 0;
    bool cached = c->icache != NULL, was_on = cache_on(c);
    if (cached) {
        cached_model = true;
        cpu68k_ic_bypass = true;
        cpu68k_ic_jit_written = cached_store;
        went_stale = false;
        running = c;
        memset(E.ctx.ring, 0, sizeof E.ctx.ring);
    }
    /* A trace hook set meanwhile (the debugger's, from a native that
     * stopped in it) sends the rest of the run to the interpreter. */
    while (!c->halted && !c->stopped && !c->trace) {
        uint64_t done = c->icount - start;
        if (done >= max)
            break;
        /* Tracing (SR's T bit): the interpreter, which takes the trace
         * exception after each instruction; an odd address too, where
         * the processor takes its address error fetching. */
        bool settling = done == settle && settle < MAX_INSN;
        /* A trap is the interpreter's (no block starts with one): a
         * program calling the Toolbox in a loop (TickCount, Button) isn't
         * looked up in the blocks at each call. */
        bool trap = !cached && (rd16(c->pc & cur_mask) & 0xF000) == 0xA000;
        if ((c->sr & SR_T) || (c->pc & 1) || trap || !run_block(c, max - done, done != 0, settling)) {
            if (settling)
                settle++;
            if (cached) {
                ring_add(c->pc, 0);
                mem_code_mark(c->pc & cur_mask, (c->pc & cur_mask) + 16, CODE_ICACHE);
            }
            cpu_step(c);
            st.interpreted++;
            check_mode(c);
        }
        if (cached && (went_stale || cache_on(c) != was_on))
            break;
    }
    if (cached) {
        cached_model = false;
        cpu68k_ic_bypass = false;
    }
    return c->icount - start;
}

void cpu_jit_step1(cpu68k *c)
{
    if (!E.ready && !setup()) {
        cpu_step(c);
        return;
    }
    E.ctx.mem = g_mem;
    check_mode(c);
    int was = max_insn;
    max_insn = 1;
    /* A one-instruction block, made afresh (the test rewrites the code). */
    jit_block *b = jit_lookup(&E, c->pc);
    if (b && b->ninsn != 1)
        jit_flush(&E);
    if ((c->pc & 1) || !run_block(c, 1, false, false))
        cpu_step(c);
    max_insn = was;
}

void cpu_jit_get_stats(cpu_jit_stats *s)
{
    *s = st;
    s->invalidated = E.invalidated;
    s->flushes = E.flushes;
    s->chained = E.chained;
    s->cache_moved = E.cache_moved;
    s->cache_fixed = E.cache_fixed;
}

uint32_t cpu_jit_pretranslate(cpu68k *c, uint32_t pc, uint32_t *ninsn)
{
    *ninsn = 0;
    if (!setup())
        return 0;
    E.ctx.mem = g_mem;
    check_mode(c);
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

void cpu_jit_cache_counts(uint64_t *records, uint64_t *bytes) { jit_engine_cache_counts(&E, records, bytes); }

int cpu_jit_x64_features(const char *off)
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

/* ------------------------------------------------------------------ */
/* Differential self-test */

static uint32_t rnd(uint32_t *s)
{
    *s ^= *s << 13;
    *s ^= *s >> 17;
    *s ^= *s << 5;
    return *s;
}

typedef struct gen {
    uint32_t *s;
    uint16_t w[16];
    int n;
    uint32_t scratch;
    int model;               /* 68000: only its instructions and modes */
} gen;

static void put(gen *g, uint16_t v) { g->w[g->n++] = v; }
static void put32(gen *g, uint32_t v)
{
    put(g, (uint16_t)(v >> 16));
    put(g, (uint16_t)v);
}
static int size_code(int sz) { return sz == 1 ? 0 : sz == 2 ? 1 : 2; }

/* A brief extension word: index D or A .W (so addresses stay within 64 KB
 * of their base), scale 1 or 2, a small displacement. */
static uint16_t brief(gen *g)
{
    uint32_t r = rnd(g->s);
    return (uint16_t)((r & 0xF000) | (g->model == 68000 ? 0 : (r >> 4) & 0x0200) | (rnd(g->s) & 0xFF));
}
/* A displacement or address, for a 68000 mostly even (odd ones take
 * address errors). */
static uint32_t even_mostly(gen *g, uint32_t v, int sz)
{
    return g->model == 68000 && sz > 1 && rnd(g->s) % 8 ? v & ~1u : v;
}

/* Where the self-test keeps pointers for memory-indirect operands (out of
 * reach of its stores), and how many. */
enum { POINTERS = 0x70000, NPOINTERS = 256 };

/* A full-format extension word and its displacements: the base
 * suppressed, a long base displacement into the scratch area (with an
 * index .W, as brief's) or to one of its pointers, read pre- or
 * postindexed (the index then suppressed or after the read), with a null,
 * word or long outer displacement. */
static void full_gen(gen *g)
{
    uint32_t r = rnd(g->s);
    uint16_t x = (uint16_t)((brief(g) & 0xFE00) | 0x01B0);
    int iis = (int)(r % 7);
    if (iis == 0) {
        put(g, x);
        put32(g, g->scratch + 0x40000 + (rnd(g->s) % 0x1000));
        return;
    }
    if (iis <= 3)
        x |= 0x40; /* memory indirect, index suppressed */
    else
        iis++; /* postindexed: 5, 6, 7 */
    put(g, (uint16_t)(x | iis));
    put32(g, g->scratch + POINTERS + 4 * (rnd(g->s) % NPOINTERS));
    if ((iis & 3) == 2)
        put(g, (uint16_t)((rnd(g->s) % 0x200) - 0x100));
    else if ((iis & 3) == 3)
        put32(g, (rnd(g->s) % 0x200) - 0x100);
}

/* An EA's mode and register (extension words added): memory operands
 * near the address registers (all pointing into the scratch area), or
 * abs.L inside it, or through a full-format extension word (full_gen).
 * Sources may also be immediate, PC-relative or abs.W (reads only). */
static int ea_gen(gen *g, int sz, bool dest, bool allow_an)
{
    for (;;) {
        int m = (int)(rnd(g->s) % 13), r = (int)(rnd(g->s) % 8);
        if (m == 12 && g->model == 68000)
            continue;
        if (m == 12) {
            full_gen(g);
            return 6 << 3 | r;
        }
        switch (m) {
        case 0: return 0 << 3 | r;
        case 1:
            if (!allow_an || sz == 1)
                continue;
            return 1 << 3 | r;
        case 2: case 3: case 4: return m << 3 | r;
        case 5:
            put(g, (uint16_t)even_mostly(g, (rnd(g->s) % 0x400) - 0x200, sz));
            return 5 << 3 | r;
        case 6:
            put(g, brief(g));
            return 6 << 3 | r;
        case 7:
            put32(g, even_mostly(g, g->scratch + 0x40000 + (rnd(g->s) % 0x1000), sz));
            return 7 << 3 | 1;
        case 8:
            if (dest)
                continue;
            put(g, (uint16_t)(rnd(g->s) % 0x100));
            return 7 << 3 | 0;
        case 9:
            if (dest)
                continue;
            put(g, (uint16_t)(rnd(g->s) % 0x40));
            return 7 << 3 | 2;
        case 10:
            if (dest)
                continue;
            put(g, (uint16_t)(brief(g) & 0x0FFF)); /* index D0 */
            return 7 << 3 | 3;
        default:
            if (dest)
                continue;
            if (sz == 4)
                put32(g, rnd(g->s));
            else
                put(g, (uint16_t)(sz == 1 ? rnd(g->s) & 0xFF : rnd(g->s)));
            return 7 << 3 | 4;
        }
    }
}

/* A control EA (for LEA, PEA): (An), d16(An), d8(An,Xn) (PEA only, so
 * the address registers stay near the middle of the area), abs.L. */
static int control_gen(gen *g, bool indexed)
{
    int r = (int)(rnd(g->s) % 8);
    switch (rnd(g->s) % 4) {
    case 0: return 2 << 3 | r;
    case 1: put(g, (uint16_t)((rnd(g->s) % 0x400) - 0x200)); return 5 << 3 | r;
    case 2:
        if (indexed) {
            put(g, brief(g));
            return 6 << 3 | r;
        }
        return 2 << 3 | r;
    default: put32(g, g->scratch + 0x40000 + (rnd(g->s) % 0x1000)); return 7 << 3 | 1;
    }
}

/* A double for an FPU register or operand: ordinary values and the edges
 * (zeros, infinities, NaNs with payloads, denormals, singles' limits,
 * halfway cases, the integer formats' limits). */
static uint64_t random_double(uint32_t *s)
{
    static const double edge[] = {
        0.0, -0.0, 1.0, -1.0, 0.5, 1.5, 2.5, -2.5, 1e-40, 3.4028235677973366e38, 3.5e38, 1.0000000596046448,
        2147483647.5, 2147483648.0, -2147483649.0, 32767.5, -32768.5, 127.5, -128.5, 1e300, 4.9e-324,
    };
    uint64_t v;
    double d;
    switch (rnd(s) % 7) {
    case 0:
        return (uint64_t)rnd(s) << 32 | rnd(s);
    case 1:
        d = edge[rnd(s) % (sizeof edge / sizeof edge[0])];
        break;
    case 2: /* infinities and NaNs */
        v = 0x7FF0000000000000ull | (rnd(s) & 1 ? 0x8000000000000000ull : 0);
        if (rnd(s) % 3)
            v |= ((uint64_t)rnd(s) << 20 | rnd(s) | 1) & 0x000FFFFFFFFFFFFFull;
        return v;
    case 3: /* denormals */
        return (rnd(s) & 1 ? 0x8000000000000000ull : 0) | (((uint64_t)rnd(s) << 32 | rnd(s)) & 0x000FFFFFFFFFFFFFull);
    case 4: {
        uint32_t f = rnd(s);
        float x;
        memcpy(&x, &f, 4);
        d = x;
        break;
    }
    default:
        d = (double)(int32_t)rnd(s) / (double)(1u << (rnd(s) % 20));
        break;
    }
    memcpy(&v, &d, 8);
    return v;
}

/* An FPU instruction: mostly the translated kinds (FPm to FPn, <ea> to
 * FPn and FPn to <ea> in .L .S .W .D .B, and FScc), now and then one the
 * interpreter runs in the block (a transcendental function, an extended
 * operand, FMOVE to and from FPCR and FPSR). */
static void fpu_gen(gen *g)
{
    uint32_t *s = g->s;
    static const uint16_t ops[] = {
        0x00, 0x01, 0x03, 0x04, 0x18, 0x1A, 0x20, 0x22, 0x23, 0x24, 0x27, 0x28, 0x38, 0x3A, 0x38, 0x3A,
        0x40, 0x44, 0x41, 0x45, 0x58, 0x5C, 0x5A, 0x5E, 0x60, 0x64, 0x62, 0x66, 0x63, 0x67, 0x68, 0x6C,
    };
    static const int fmts[] = { 0, 1, 4, 5, 6, 5, 1 };
    int rx = (int)(rnd(s) % 8), ry = (int)(rnd(s) % 8);
    uint16_t opmode = ops[rnd(s) % (g->model == 68040 ? 32 : 16)]; /* (the single and double forms: the 68040's) */
    put(g, 0xF200);
    switch (rnd(s) % 8) {
    case 0: case 1: /* FPm to FPn */
        put(g, (uint16_t)(rx << 10 | ry << 7 | opmode));
        return;
    case 2: case 3: case 4: { /* <ea> to FPn */
        int fmt = fmts[rnd(s) % 7];
        int sz = fp_fmt_size[fmt];
        put(g, (uint16_t)(0x4000 | fmt << 10 | ry << 7 | opmode));
        int e;
        if (fmt == 5 && rnd(s) % 4 == 0) { /* #immediate double */
            uint64_t v = random_double(s);
            put32(g, (uint32_t)(v >> 32));
            put32(g, (uint32_t)v);
            e = 7 << 3 | 4;
        } else {
            e = ea_gen(g, sz == 8 ? 4 : sz, sz == 8, false);
            if (sz == 8 && e < 8) /* a double from a data register: none */
                e = 2 << 3 | (e & 7);
        }
        g->w[0] |= (uint16_t)e;
        return;
    }
    case 5: case 6: { /* FPn to <ea> */
        int fmt = fmts[rnd(s) % 7];
        int sz = fp_fmt_size[fmt];
        put(g, (uint16_t)(0x6000 | fmt << 10 | ry << 7));
        int e = ea_gen(g, sz == 8 ? 4 : sz, true, false);
        if (sz == 8 && e < 8)
            e = 3 << 3 | (e & 7);
        g->w[0] |= (uint16_t)e;
        return;
    }
    default: { /* the interpreter's */
        int dn = (int)(rnd(s) % 8);
        switch (rnd(s) % 5) {
        case 0: put(g, (uint16_t)(rx << 10 | ry << 7 | (rnd(s) & 1 ? 0x0E : 0x10))); return; /* FSIN, FETOX */
        case 1: g->w[0] |= (uint16_t)dn; put(g, 0x9000); return; /* Dn to FPCR: a rounding mode */
        case 2: g->w[0] |= (uint16_t)dn; put(g, (uint16_t)(0xA000 | (rnd(s) & 1 ? 0x1000 : 0x0800))); return;
        case 3: { /* FScc, to a data register or through an address register */
            int m = (int[]){ 0, 2, 3, 4 }[rnd(s) % 4];
            g->w[0] = (uint16_t)(0xF240 | m << 3 | dn);
            put(g, (uint16_t)(rnd(s) % 0x20));
            return;
        }
        default: g->w[0] |= (uint16_t)(2 << 3 | (rnd(s) % 8)); put(g, (uint16_t)(0x4800 | ry << 7 | opmode)); return; /* .X */
        }
    }
    }
}

/* One instruction of the kinds translated (or now and then one that
 * isn't, to end a block early), into g->w. */
static void random_insn(gen *g)
{
    uint32_t *s = g->s;
    g->n = 0;
    int dn = (int)(rnd(s) % 8), an = (int)(rnd(s) % 8);
    int sz = (int[]){ 1, 2, 4 }[rnd(s) % 3];
    switch (rnd(s) % 26) {
    case 22: case 23: case 24: case 25:
        if (g->model == 68000) { /* no FPU: a MOVE instead */
            put(g, 0);
            int src = ea_gen(g, 2, false, true);
            int dst = ea_gen(g, 2, true, false);
            g->w[0] = (uint16_t)(0x3000 | (dst & 7) << 9 | (dst >> 3) << 6 | src);
            return;
        }
        fpu_gen(g);
        return;
    case 0: { /* MOVE */
        put(g, 0);
        int src = ea_gen(g, sz, false, true);
        int dst = ea_gen(g, sz, true, false);
        g->w[0] = (uint16_t)((sz == 1 ? 0x1000 : sz == 2 ? 0x3000 : 0x2000) | (dst & 7) << 9 | (dst >> 3) << 6 | src);
        return;
    }
    case 1: put(g, (uint16_t)(0x7000 | dn << 9 | (rnd(s) & 0xFF))); return; /* MOVEQ */
    case 2: { /* LEA, PEA */
        put(g, 0);
        bool lea = rnd(s) & 1;
        int e = control_gen(g, !lea);
        g->w[0] = (uint16_t)(lea ? 0x41C0 | an << 9 | e : 0x4840 | e);
        return;
    }
    case 3: { /* CLR NEG NOT TST */
        put(g, 0);
        static const uint16_t o[] = { 0x4200, 0x4400, 0x4600, 0x4A00 };
        uint16_t base = o[rnd(s) % 4];
        bool any = base == 0x4A00 && g->model != 68000; /* TST An, #, (PC): the 68020's */
        int e = ea_gen(g, sz, !any, any);
        g->w[0] = (uint16_t)(base | size_code(sz) << 6 | e);
        return;
    }
    case 4: { /* EXT.W EXT.L EXTB.L SWAP */
        static const uint16_t o[] = { 0x4880, 0x48C0, 0x49C0, 0x4840 };
        put(g, (uint16_t)(o[rnd(s) % (g->model == 68000 ? 2 : 4)] | dn));
        return;
    }
    case 5: case 6: { /* ADD SUB AND OR CMP <ea>,Dn */
        static const uint16_t l[] = { 0xD000, 0x9000, 0xC000, 0x8000, 0xB000 };
        uint16_t line = l[rnd(s) % 5];
        put(g, 0);
        int e = ea_gen(g, sz, false, line == 0xD000 || line == 0x9000 || line == 0xB000);
        g->w[0] = (uint16_t)(line | dn << 9 | size_code(sz) << 6 | e);
        return;
    }
    case 7: { /* ADD SUB AND OR EOR Dn,<ea> (memory) */
        static const uint16_t l[] = { 0xD000, 0x9000, 0xC000, 0x8000, 0xB000 };
        uint16_t line = l[rnd(s) % 5];
        put(g, 0);
        int e;
        do {
            g->n = 1;
            e = ea_gen(g, sz, true, false);
        } while ((e >> 3) == 0 && line != 0xB000);
        g->w[0] = (uint16_t)(line | dn << 9 | (4 + size_code(sz)) << 6 | e);
        return;
    }
    case 8: { /* ADDA SUBA #small; CMPA <ea> */
        int w = rnd(s) & 1;
        if (rnd(s) & 1) {
            put(g, (uint16_t)((rnd(s) & 1 ? 0xD000 : 0x9000) | an << 9 | (w ? 3 : 7) << 6 | 0x3C));
            if (w)
                put(g, (uint16_t)((rnd(s) % 0x200) - 0x100));
            else
                put32(g, (rnd(s) % 0x200) - 0x100);
        } else {
            put(g, 0);
            int e = ea_gen(g, w ? 2 : 4, false, true);
            g->w[0] = (uint16_t)(0xB000 | an << 9 | (w ? 3 : 7) << 6 | e);
        }
        return;
    }
    case 9: { /* ADDI SUBI ANDI ORI EORI CMPI */
        static const uint16_t o[] = { 0x0600, 0x0400, 0x0200, 0x0000, 0x0A00, 0x0C00 };
        uint16_t base = o[rnd(s) % 6];
        put(g, 0);
        if (sz == 4)
            put32(g, rnd(s));
        else
            put(g, (uint16_t)(sz == 1 ? rnd(s) & 0xFF : rnd(s)));
        int e = ea_gen(g, sz, true, false);
        g->w[0] = (uint16_t)(base | size_code(sz) << 6 | e);
        return;
    }
    case 10: { /* ADDQ SUBQ */
        put(g, 0);
        int e = rnd(s) % 4 == 0 && sz != 1 ? 1 << 3 | an : ea_gen(g, sz, true, false);
        g->w[0] = (uint16_t)(0x5000 | (rnd(s) % 8) << 9 | (rnd(s) & 1) << 8 | size_code(sz) << 6 | e);
        return;
    }
    case 11: { /* MULU MULS */
        put(g, 0);
        int e = ea_gen(g, 2, false, false);
        g->w[0] = (uint16_t)(0xC000 | dn << 9 | (rnd(s) & 1 ? 7 : 3) << 6 | e);
        return;
    }
    case 12: case 13: { /* LSL LSR ASR #n (and now and then ASL, which isn't translated) */
        uint16_t kind = (uint16_t[]){ 0x0108, 0x0008, 0x0000, 0x0100 }[rnd(s) % 4];
        put(g, (uint16_t)(0xE000 | (rnd(s) % 8) << 9 | kind | size_code(sz) << 6 | dn));
        return;
    }
    case 14: { /* Scc */
        put(g, 0);
        int e = ea_gen(g, 1, true, false);
        g->w[0] = (uint16_t)(0x50C0 | (rnd(s) % 16) << 8 | e);
        return;
    }
    case 15: { /* MOVEM */
        int w = rnd(s) & 1;
        put(g, 0);
        if (rnd(s) & 1) { /* registers to memory */
            put(g, (uint16_t)rnd(s));
            int e;
            switch (rnd(s) % 3) {
            case 0: e = 4 << 3 | 7; break;
            case 1: e = 2 << 3 | an; break;
            default: put(g, (uint16_t)((rnd(s) % 0x100) - 0x80)); e = 5 << 3 | an; break;
            }
            g->w[0] = (uint16_t)(0x4880 | w << 6 | e);
        } else { /* memory to data registers */
            put(g, (uint16_t)(rnd(s) & 0xFF));
            int e = rnd(s) & 1 ? 3 << 3 | an : 2 << 3 | an;
            g->w[0] = (uint16_t)(0x4C80 | w << 6 | e);
        }
        return;
    }
    case 16: /* LINK */
        put(g, (uint16_t)(0x4E50 | an));
        put(g, (uint16_t)(-(int)(rnd(s) % 64) * 2));
        return;
    case 17: /* EXG */
        put(g, (uint16_t)(rnd(s) & 1 ? 0xC140 | dn << 9 | (rnd(s) % 8) : 0xC148 | an << 9 | (rnd(s) % 8)));
        return;
    case 18: put(g, 0x4E71); return; /* NOP */
    case 19: /* ADDX: the interpreter's, run in the block */
        put(g, (uint16_t)(0xD100 | dn << 9 | size_code(sz) << 6 | (rnd(s) % 8)));
        return;
    default: /* more of the interpreter's */
        switch (rnd(s) % 7) {
        case 5: /* DIVU.W DIVS.W, often by zero: an exception in the block */
            if (rnd(s) & 1) {
                put(g, (uint16_t)((rnd(s) & 1 ? 0x80FC : 0x81FC) | dn << 9));
                put(g, (uint16_t)(rnd(s) % 3));
            } else {
                put(g, 0);
                int e = ea_gen(g, 2, false, false);
                g->w[0] = (uint16_t)((rnd(s) & 1 ? 0x80C0 : 0x81C0) | dn << 9 | e);
            }
            return;
        case 6: /* CHK.W #n,Dn: an exception when Dn is out of range */
            put(g, (uint16_t)(0x41BC | dn << 9));
            put(g, (uint16_t)(rnd(s) % 32));
            return;
        case 0: { /* BTST BCHG BCLR BSET #n,<ea> */
            put(g, 0);
            put(g, (uint16_t)(rnd(s) % 64));
            int e = ea_gen(g, 1, true, false);
            g->w[0] = (uint16_t)(0x0800 | (rnd(s) % 4) << 6 | e);
            return;
        }
        case 1: /* shifts and rotates by a register */
            put(g, (uint16_t)(0xE020 | (rnd(s) % 8) << 9 | (rnd(s) & 1) << 8 | size_code(sz) << 6 |
                              (rnd(s) % 4) << 3 | dn));
            return;
        case 2: { /* MULU.L / MULS.L <ea>,Dl */
            if (g->model == 68000) {
                put(g, 0x4E71);
                return;
            }
            put(g, 0x4C00);
            put(g, (uint16_t)(dn << 12 | (rnd(s) & 1) << 11));
            int e = ea_gen(g, 4, false, false);
            g->w[0] |= (uint16_t)e;
            return;
        }
        case 3: { /* MOVE <ea>,CCR */
            put(g, 0);
            int e = ea_gen(g, 2, false, false);
            g->w[0] = (uint16_t)(0x44C0 | e);
            return;
        }
        default: /* ASL, ROXL, ROXR #n */
            put(g, (uint16_t)(0xE000 | (rnd(s) % 8) << 9 | (rnd(s) & 1) << 8 | size_code(sz) << 6 |
                              (rnd(s) & 1 ? 0 : 2) << 3 | dn));
            return;
        }
    }
}

/* Random code at code_at: in the single-block form, one block of up to 30
 * instructions closed by a branch of any kind; in the chained form, four
 * blocks 0x200 bytes apart, each closed by a Bcc, DBcc, BSR or JMP to one
 * of the four and followed by a BRA to another (for a branch not taken).
 * Returns the end of the code; *n the instructions of the single block. */
static uint32_t random_code(gen *g, uint32_t code_at, bool chained, int *n)
{
    uint32_t *s = g->s;
    uint32_t end = code_at;
    for (int blk = 0; blk < (chained ? 4 : 1); blk++) {
        uint32_t at = code_at + (uint32_t)blk * 0x200;
        int k = 1 + (int)(rnd(s) % (chained ? 20 : 30));
        for (int i = 0; i < k; i++) {
            random_insn(g);
            for (int w = 0; w < g->n; w++, at += 2)
                wr16(at, g->w[w]);
        }
        *n = k + 1;
        uint32_t to = code_at + (rnd(s) % 4) * 0x200, other = code_at + (rnd(s) % 4) * 0x200;
        int16_t disp = (int16_t)(to - (at + 2));
        unsigned kind = rnd(s) % (chained ? 5 : 7);
        if (g->model == 68000 && chained && kind == 4)
            kind = 0; /* no FPU: a Bcc */
        switch (kind) {
        case 6: case 4: /* FBcc.W */
            if (g->model == 68000 || (!chained && (rnd(s) & 1))) {
                wr16(at, 0x4E75); /* RTS */
                at += 2;
                break;
            }
            wr16(at, (uint16_t)(0xF280 | (rnd(s) % 32)));
            wr16(at + 2, chained ? (uint16_t)disp : 0x40);
            at += 4;
            break;
        case 0: /* Bcc.W */
            wr16(at, (uint16_t)(0x6000 | (rnd(s) % 16) << 8));
            wr16(at + 2, chained ? (uint16_t)disp : 0x40);
            at += 4;
            break;
        case 1: /* DBcc */
            wr16(at, (uint16_t)(0x50C8 | (rnd(s) % 16) << 8 | (rnd(s) % 8)));
            wr16(at + 2, chained ? (uint16_t)disp : 0x40);
            at += 4;
            break;
        case 2: /* BSR.W */
            wr16(at, 0x6100);
            wr16(at + 2, chained ? (uint16_t)disp : 0x40);
            at += 4;
            break;
        case 3: /* JMP abs.L */
            wr16(at, 0x4EF9);
            wr32(at + 2, chained ? to : code_at + 0x1000);
            at += 6;
            break;
        default: wr16(at, (uint16_t)(0x4ED0 | (rnd(s) % 8))); at += 2; /* JMP (An) */
        }
        if (chained) { /* BRA.W, for a branch not taken */
            wr16(at, 0x6000);
            wr16(at + 2, (uint16_t)(int16_t)(other - (at + 2)));
            at += 4;
        }
        end = at;
    }
    return end;
}

static bool g_selftest_escaped;
static void selftest_watch(gaddr a, uint32_t len) { (void)a, (void)len; g_selftest_escaped = true; }

int cpu_jit_selftest(uint32_t seed, int blocks, uint32_t code_at, uint32_t scratch, char *why, int whylen)
{
    return cpu_jit_selftest_model(seed, blocks, code_at, scratch, 68040, 0, why, whylen);
}

int cpu_jit_selftest_model(uint32_t seed, int blocks, uint32_t code_at, uint32_t scratch, int model, uint32_t cacr,
                           char *why, int whylen)
{
    uint32_t s = seed ? seed : 1;
    int bad = 0;
    why[0] = 0;
    enum { AREA = 0x80000 };
    uint8_t *before = bb_host_malloc(AREA), *after_i = bb_host_malloc(AREA);
    if (!before || !after_i) {
        bb_host_free(before);
        bb_host_free(after_i);
        return -1;
    }
    bool was = cpu_jit_enabled, was_lookahead = lookahead;
    gen g = { &s, { 0 }, 0, scratch, model };
    /* Stores into part of the area go through the store watch (a helper
     * call, the pinned registers stored and loaded around it). */
    gaddr was_lo = g_watch_lo, was_len = g_watch_len;
    void (*was_fn)(gaddr, uint32_t) = g_watch_fn;
    g_watch_fn = selftest_watch;
    jit_churn_watch(false); /* every block at one place, each translated */
    if (E.npool)
        jit_flush(&E); /* (and no churning pc's marker left from before) */
    for (int iter = 0; iter < blocks; iter++) {
        /* Odd iterations chain blocks, with the flags looked for after
         * each: N Z V C may then be stale in SR where the code that
         * follows sets them before reading them (so the final SR's are
         * not compared), and any other difference shows in what runs.
         * op_pc and op are not compared either: a chained exit doesn't
         * set them, so when the run stops at the next block's budget
         * check they still name an earlier block's last instruction.
         * The JIT runs a chain twice, the second time through the exits
         * the first chained.  A divide by zero or a CHK out of range
         * takes its exception to a handler that counts it in D7 and
         * returns. */
        bool chained = iter & 1;
        int n;
        /* Some chains are among the stores (A0-A6 point there), which may
         * write over code ahead of them. */
        uint32_t base = chained && rnd(&s) % 4 == 0 ? scratch + 0x41000 : code_at;
        uint32_t end = random_code(&g, base, chained, &n);
        uint32_t handler = base + 0x1800, vbr = scratch + 0x7F000;
        wr16(handler, 0x5287); /* ADDQ.L #1,D7 */
        wr16(handler + 2, 0x4E73); /* RTE */
        /* An illegal instruction or a line F one (the 68000's 68020
         * instructions, a processor without an FPU): counted, and the PC
         * stepped past its first word; a 68000's address error: counted,
         * and the run waits there (its frame's PC may be inside an
         * instruction, and what is at absolute addresses decoded from
         * there isn't the same from run to run). */
        static const uint16_t skip[] = { 0x5287, 0x54AF, 0x0002, 0x4E73 }, odd[] = { 0x5287, 0x60FE, 0x4E71 };
        for (int k = 0; k < 4; k++)
            wr16(handler + 4 + 2 * (uint32_t)k, skip[k]);
        for (int k = 0; k < 3; k++)
            wr16(handler + 12 + 2 * (uint32_t)k, odd[k]);
        enum { CODE_KEPT = 0x1820 };
        uint16_t code[CODE_KEPT / 2];
        for (uint32_t k = 0; k < CODE_KEPT / 2; k++)
            code[k] = rd16(base + 2 * k);
        g_watch_lo = scratch + 0x40000 + (rnd(&s) % 4) * 0x1000;
        g_watch_len = rnd(&s) % 2 ? 0x1000 : 0;
        /* Among the stores an address register loaded from the rewritten code
         * can point outside the area, and a read or write there touches
         * memory the harness neither seeds nor restores between the runs, so
         * they diverge for no fault of the translator (An may hold any value,
         * M68000PRM 2).  Watch all but the area, and leave such a case out. */
        if (base != code_at) {
            g_watch_lo = scratch + AREA;
            g_watch_len = 0u - (uint32_t)AREA;
        }
        uint64_t count = chained ? 50 + rnd(&s) % 250 : (uint64_t)n;

        cpu68k start;
        cpu_init(&start);
        if (model == 68040) {
            start.model = 68040;
            start.fpu = rnd(&s) % 3 ? 68040 : 68882;
        } else {
            cpu_set_model(&start, model, model == 68000 ? 0 : 68881);
            start.cacr = cacr;
        }
        for (int i = 0; i < 8; i++) {
            uint64_t v = random_double(&s);
            memcpy(&start.fp[i], &v, 8);
        }
        start.fpcr = rnd(&s) & 0x30;
        start.fpsr = rnd(&s) & 0x0F00FFF8u;
        for (int i = 0; i < 8; i++) {
            start.d[i] = rnd(&s);
            if (rnd(&s) % 4 == 0)
                start.d[i] = rnd(&s) % 16;
            start.a[i] = scratch + 0x40000 + (rnd(&s) % 0x2000) * 2;
        }
        start.a[7] = scratch + 0x60000;
        start.sr = (uint16_t)(0x2700 | (rnd(&s) & 0x1F));
        start.vbr = vbr;
        start.pc = base;
        for (uint32_t i = 0; i < AREA; i++)
            before[i] = (uint8_t)rnd(&s);
        for (uint32_t i = 0; i < NPOINTERS; i++) {
            uint32_t p = scratch + 0x40000 + (rnd(&s) % 0x2000) * 2;
            for (int k = 0; k < 4; k++)
                before[POINTERS + 4 * i + (uint32_t)k] = (uint8_t)(p >> (24 - 8 * k));
        }
        for (uint32_t v = 3; v <= 11; v++) {
            if (model == 68040 && v != 5 && v != 6)
                continue; /* (the 68040's random code runs on from them out of the area) */
            uint32_t h = v == 3 ? handler + 12 : v == 4 || v == 11 ? handler + 4 : handler;
            for (int k = 0; k < 4; k++)
                before[vbr - scratch + 4 * v + (uint32_t)k] = (uint8_t)(h >> (24 - 8 * k));
        }

        gput(scratch, before, AREA);
        for (uint32_t k = 0; k < CODE_KEPT / 2; k++)
            wr16(base + 2 * k, code[k]);
        g_selftest_escaped = false;
        cpu68k ci = start;
        cpu_icache_flush(&ci, 0, 0); /* (the one cache, the runs' in turn) */
        cpu_jit_enabled = false;
        cpu_run(&ci, count);
        memcpy(after_i, g_mem + scratch, AREA);

        cpu68k cj = start;
        cpu_jit_enabled = true;
        lookahead = chained;
        jit_flush(&E);
        for (int pass = 0; pass < (chained ? 2 : 1); pass++) {
            gput(scratch, before, AREA);
            for (uint32_t k = 0; k < CODE_KEPT / 2; k++)
                wr16(base + 2 * k, code[k]);
            cj = start;
            cpu_icache_flush(&cj, 0, 0);
            cpu_run(&cj, count);
        }
        lookahead = was_lookahead;

        uint16_t sr_mask = chained ? 0xFFF0 : 0xFFFF;
        /* Code written over may run off into memory outside the area, or
         * touch it through a stray pointer (the store watch above saw the
         * write): what is there isn't the same from run to run, so leave
         * the case out rather than compare it. */
        if (base != code_at && (ci.pc - scratch >= AREA || g_selftest_escaped))
            continue;
        const char *what = NULL;
        int which = -1;
        for (int i = 0; i < 8 && !what; i++)
            if (ci.d[i] != cj.d[i]) {
                what = "d";
                which = i;
            } else if (ci.a[i] != cj.a[i]) {
                what = "a";
                which = i;
            }
        /* (Two NaNs count as the same: which payload and sign a NaN result
         * gets is the host's, and the release interpreter's compiler may
         * swap operands or fold negations.) */
        for (int i = 0; i < 8 && !what; i++)
            if (memcmp(&ci.fp[i], &cj.fp[i], 8) && !(isnan(ci.fp[i]) && isnan(cj.fp[i]))) {
                what = "fp";
                which = i;
            }
        if (!what) {
            if ((ci.sr & sr_mask) != (cj.sr & sr_mask)) what = "sr";
            else if (ci.fpsr != cj.fpsr) what = "fpsr";
            else if (ci.fpcr != cj.fpcr) what = "fpcr";
            else if (ci.pc != cj.pc) what = "pc";
            else if (ci.icount != cj.icount) what = "icount";
            else if (!chained && ci.op_pc != cj.op_pc) what = "op_pc";
            else if (!chained && ci.op != cj.op) what = "op";
            else if (ci.halted != cj.halted) what = "halted";
            else if (memcmp(after_i, g_mem + scratch, AREA)) what = "memory";
        }
        if (what) {
            if (!bad) {
                int w = snprintf(why, (size_t)whylen, "case %d (%s%s, %llu instructions): %s", iter,
                                 chained ? "chained" : "one block", base != code_at ? ", among the stores" : "", (unsigned long long)count, what);
                if (which >= 0 && what[0] == 'f') {
                    uint64_t x, y;
                    memcpy(&x, &ci.fp[which], 8);
                    memcpy(&y, &cj.fp[which], 8);
                    w += snprintf(why + w, (size_t)(whylen - w), "%d %016llX vs %016llX", which, (unsigned long long)x,
                                  (unsigned long long)y);
                } else if (which >= 0)
                    w += snprintf(why + w, (size_t)(whylen - w), "%d %08X vs %08X", which,
                                  what[0] == 'd' ? ci.d[which] : ci.a[which], what[0] == 'd' ? cj.d[which] : cj.a[which]);
                else if (!strcmp(what, "fpsr"))
                    w += snprintf(why + w, (size_t)(whylen - w), " %08X vs %08X", ci.fpsr, cj.fpsr);
                else if (!strcmp(what, "sr"))
                    w += snprintf(why + w, (size_t)(whylen - w), " %04X vs %04X", ci.sr, cj.sr);
                for (uint32_t a = base; a < end && a < base + 0x80 && w < whylen - 6; a += 2)
                    w += snprintf(why + w, (size_t)(whylen - w), " %04X", rd16(a));
            }
            bad++;
        }
    }
    /* (the cache's CPU was this function's: the one cache let go) */
    cpu68k gone;
    cpu_init(&gone);
    cpu_set_model(&gone, 68020, 68881);
    cpu_set_model(&gone, 68040, 68040);
    cpu_jit_enabled = was;
    g_watch_lo = was_lo;
    g_watch_len = was_len;
    g_watch_fn = was_fn;
    jit_churn_watch(true);
    bb_host_free(before);
    bb_host_free(after_i);
    return bad;
}

#endif
