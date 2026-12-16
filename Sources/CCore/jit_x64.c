/*
 * The JITs' x86-64 back end: arm64 blocks lowered to x86-64 (jit_x64.h).
 *
 * The lowering takes a block's words one at a time, each the instruction
 * forms a64.h encodes (anything else, the AltiVec translator's NEON say,
 * makes the block the interpreter's), after a pass that finds the branch
 * targets and, for each word, which arm64 flags may be read after it.
 * Branches inside the block become rel32 jumps; the block's code refers to
 * nothing outside it but through registers (the context's helpers and
 * routines), so it can be put anywhere.
 */
#include "jit_x64.h"

#if defined(__x86_64__)

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "a64.h"

enum { RAX, RCX, RDX, RBX, RSP, RBP, RSI, RDI, R8, R9, R10, R11, R12, R13, R14, R15 };
enum { XT = 14, XS = 15 }; /* the lowering's xmm registers */

BB_HOST const char *g_jit_x64_why;
BB_HOST bool g_jit_x64_why_vec;

#define CTX(f) ((int32_t)offsetof(jit_ctx, f))

/* ------------------------------------------------------------------ */
/* Encoding */

typedef struct xb {
    uint8_t *p;
    uint32_t n, cap;
    bool full;
} xb;

static void b1(xb *b, unsigned v)
{
    if (b->n < b->cap)
        b->p[b->n++] = (uint8_t)v;
    else
        b->full = true;
}
static void b4(xb *b, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        b1(b, (v >> 8 * i) & 0xFF);
}
static void b8(xb *b, uint64_t v)
{
    b4(b, (uint32_t)v);
    b4(b, (uint32_t)(v >> 32));
}

/* An r/m operand: a register, or [base + index << scale + disp] (base -1:
 * rip-relative; index -1: none). */
typedef struct rm {
    bool mem;
    int8_t reg, base, index;
    uint8_t scale;
    int32_t disp;
} rm;
static rm R(int r) { return (rm){ false, (int8_t)r, 0, -1, 0, 0 }; }
static rm M(int base, int32_t disp) { return (rm){ true, 0, (int8_t)base, -1, 0, disp }; }
static rm MX(int base, int index, int scale, int32_t disp)
{
    return (rm){ true, 0, (int8_t)base, (int8_t)index, (uint8_t)scale, disp };
}
static rm moff(rm m, int32_t d)
{
    m.disp += d;
    return m;
}

enum { W = 1, BYTE = 2 }; /* 64-bit operands; byte registers (sil, dil, bpl want a REX) */

static void modrm(xb *b, int reg, rm o)
{
    int r = reg & 7;
    if (!o.mem) {
        b1(b, 0xC0 | r << 3 | (o.reg & 7));
        return;
    }
    if (o.base < 0) {
        b1(b, 0x05 | r << 3);
        b4(b, (uint32_t)o.disp);
        return;
    }
    int base = o.base & 7;
    int mod = o.disp == 0 && base != 5 ? 0 : o.disp >= -128 && o.disp <= 127 ? 1 : 2;
    if (o.index >= 0 || base == 4) {
        b1(b, mod << 6 | r << 3 | 4);
        b1(b, o.scale << 6 | (o.index >= 0 ? o.index & 7 : 4) << 3 | base);
    } else {
        b1(b, mod << 6 | r << 3 | base);
    }
    if (mod == 1)
        b1(b, (uint8_t)o.disp);
    else if (mod == 2)
        b4(b, (uint32_t)o.disp);
}

/* [pfx] [REX] opcode bytes, ModRM (+ SIB, displacement). */
static void enc(xb *b, int pfx, int fl, const uint8_t *op, int nop, int reg, rm o)
{
    if (pfx)
        b1(b, pfx);
    int rex = (fl & W) ? 8 : 0;
    if (reg & 8)
        rex |= 4;
    if (o.mem) {
        if (o.index >= 0 && (o.index & 8))
            rex |= 2;
        if (o.base >= 0 && (o.base & 8))
            rex |= 1;
    } else if (o.reg & 8) {
        rex |= 1;
    }
    bool bytereg = (fl & BYTE) && ((reg >= 4 && reg < 8) || (!o.mem && o.reg >= 4 && o.reg < 8));
    if (rex || bytereg)
        b1(b, 0x40 | rex);
    for (int i = 0; i < nop; i++)
        b1(b, op[i]);
    modrm(b, reg, o);
}
static void e1(xb *b, int pfx, int fl, unsigned o1, int reg, rm m)
{
    uint8_t op[1] = { (uint8_t)o1 };
    enc(b, pfx, fl, op, 1, reg, m);
}
static void e2(xb *b, int pfx, int fl, unsigned o2, int reg, rm m)
{
    uint8_t op[2] = { 0x0F, (uint8_t)o2 };
    enc(b, pfx, fl, op, 2, reg, m);
}
static int wf(bool x) { return x ? W : 0; }

/* mov r, r (32: zero-extending) */
static void mov_rr(xb *b, bool x, int d, int s) { e1(b, 0, wf(x), 0x89, s, R(d)); }
/* A zero-extended load of 1, 2, 4 or 8 bytes. */
static void load(xb *b, int size, int r, rm m)
{
    switch (size) {
    case 1: e2(b, 0, 0, 0xB6, r, m); break;
    case 2: e2(b, 0, 0, 0xB7, r, m); break;
    case 4: e1(b, 0, 0, 0x8B, r, m); break;
    default: e1(b, 0, W, 0x8B, r, m); break;
    }
}
static void store(xb *b, int size, int r, rm m)
{
    switch (size) {
    case 1: e1(b, 0, BYTE, 0x88, r, m); break;
    case 2: e1(b, 0x66, 0, 0x89, r, m); break;
    case 4: e1(b, 0, 0, 0x89, r, m); break;
    default: e1(b, 0, W, 0x89, r, m); break;
    }
}
static void store_imm(xb *b, int size, rm m, int32_t v)
{
    switch (size) {
    case 1: e1(b, 0, 0, 0xC6, 0, m); b1(b, (uint8_t)v); break;
    case 2: e1(b, 0x66, 0, 0xC7, 0, m); b1(b, (uint8_t)v); b1(b, (uint8_t)(v >> 8)); break;
    case 4: e1(b, 0, 0, 0xC7, 0, m); b4(b, (uint32_t)v); break;
    default: e1(b, 0, W, 0xC7, 0, m); b4(b, (uint32_t)v); break;
    }
}
/* mov r, imm (no flags) */
static void mov_imm(xb *b, int r, uint64_t v)
{
    if (v <= 0xFFFFFFFFu) {
        if (r & 8)
            b1(b, 0x41);
        b1(b, 0xB8 + (r & 7));
        b4(b, (uint32_t)v);
    } else if ((uint64_t)(int64_t)(int32_t)v == v) {
        e1(b, 0, W, 0xC7, 0, R(r));
        b4(b, (uint32_t)v);
    } else {
        b1(b, 0x48 | ((r & 8) ? 1 : 0));
        b1(b, 0xB8 + (r & 7));
        b8(b, v);
    }
}
/* The eight ALU operations: add or adc sbb and sub xor cmp. */
enum { ADD, OR, ADC, SBB, AND, SUB, XOR, CMP };
static void alu(xb *b, bool x, int op, rm d, int s) { e1(b, 0, wf(x), (unsigned)op * 8 + 1, s, d); }
static void alu_ld(xb *b, bool x, int op, int d, rm s) { e1(b, 0, wf(x), (unsigned)op * 8 + 3, d, s); }
static void alu_imm(xb *b, bool x, int op, rm d, int32_t v)
{
    if (v >= -128 && v <= 127) {
        e1(b, 0, wf(x), 0x83, op, d);
        b1(b, (uint8_t)v);
    } else {
        e1(b, 0, wf(x), 0x81, op, d);
        b4(b, (uint32_t)v);
    }
}
enum { ROL = 0, ROR = 1, SHL = 4, SHR = 5, SAR = 7 };
static void shift_imm(xb *b, bool x, int kind, rm d, int n)
{
    if (n == 1) {
        e1(b, 0, wf(x), 0xD1, kind, d);
    } else {
        e1(b, 0, wf(x), 0xC1, kind, d);
        b1(b, (uint8_t)n);
    }
}
static void shift_cl(xb *b, bool x, int kind, rm d) { e1(b, 0, wf(x), 0xD3, kind, d); }
static void lea(xb *b, bool x, int r, rm m) { e1(b, 0, wf(x), 0x8D, r, m); }
static void unary(xb *b, bool x, int kind, rm d) { e1(b, 0, wf(x), 0xF7, kind, d); } /* 2 not, 3 neg, 6 div, 7 idiv */
static void push_r(xb *b, int r)
{
    if (r & 8)
        b1(b, 0x41);
    b1(b, 0x50 + (r & 7));
}
static void pop_r(xb *b, int r)
{
    if (r & 8)
        b1(b, 0x41);
    b1(b, 0x58 + (r & 7));
}
static void push_rm(xb *b, rm m)
{
    if (m.mem)
        e1(b, 0, 0, 0xFF, 6, m);
    else
        push_r(b, m.reg);
}
static void sse(xb *b, int pfx, int fl, unsigned op, int x, rm m) { e2(b, pfx, fl, op, x, m); }
/* movq xmm <- r64 / r64 <- xmm; movd the same for 32 bits */
static void movq_xg(xb *b, int x, int r) { sse(b, 0x66, W, 0x6E, x, R(r)); }
static void movq_gx(xb *b, int r, int x) { sse(b, 0x66, W, 0x7E, x, R(r)); }
static void movd_xg(xb *b, int x, int r) { sse(b, 0x66, 0, 0x6E, x, R(r)); }
static void movd_gx(xb *b, int r, int x) { sse(b, 0x66, 0, 0x7E, x, R(r)); }
static void nop_to(xb *b, unsigned align)
{
    while (b->n % align)
        b1(b, 0x90);
}

/* Forward rel8 jumps inside one instruction's lowering. */
static uint32_t jcc8(xb *b, int cc)
{
    b1(b, cc < 0 ? 0xEB : 0x70 + (unsigned)cc);
    b1(b, 0);
    return b->n - 1;
}
static void here8(xb *b, uint32_t at)
{
    if (at < b->n && !b->full)
        b->p[at] = (uint8_t)(b->n - (at + 1));
}

/* x86 condition codes for arm64's (C kept inverted in CF). */
enum { XO, XNO, XB, XAE, XE, XNE, XBE, XA, XS_, XNS, XP, XNP, XL, XGE, XLE, XG };
static const int8_t xcc[16] = { XE, XNE, XAE, XB, XS_, XNS, XO, XNO, XA, XBE, XGE, XL, XG, XLE, -1, -1 };

/* ------------------------------------------------------------------ */
/* Flags: N Z C V as bits */

enum { FN = 8, FZ = 4, FC = 2, FV = 1, FALL = 15 };
static uint8_t cond_reads(int c)
{
    static const uint8_t r[16] = { FZ, FZ, FC, FC, FN, FN, FV, FV, FC | FZ, FC | FZ, FN | FV, FN | FV,
                                   FN | FV | FZ, FN | FV | FZ, 0, 0 };
    return r[c & 15];
}

enum { F_NEXT, F_JUMP, F_COND, F_EXIT };
/* What a word does to the flags and where it goes. */
static void word_info(uint32_t w, uint8_t *use, uint8_t *def, int *flow, int32_t *rel)
{
    *use = *def = 0;
    *flow = F_NEXT;
    *rel = 0;
    if ((w & 0xFC000000u) == 0x14000000u) {
        *flow = F_JUMP;
        *rel = (int32_t)(w << 6) >> 6;
    } else if ((w & 0xFF000010u) == 0x54000000u) {
        int c = w & 15;
        *use = cond_reads(c);
        *flow = c >= 14 ? F_JUMP : F_COND;
        *rel = (int32_t)(w << 8) >> 13;
    } else if ((w & 0x7E000000u) == 0x34000000u) {
        *flow = F_COND;
        *rel = (int32_t)(w << 8) >> 13;
    } else if ((w & 0x7E000000u) == 0x36000000u) {
        *flow = F_COND;
        *rel = (int32_t)(w << 13) >> 18;
    } else if ((w & 0xFFFFFC1Fu) == 0xD61F0000u || (w & 0xFFFFFC1Fu) == 0xD65F0000u) {
        *flow = F_EXIT;
    } else if ((w & 0x1F200000u) == 0x0B000000u || (w & 0x1F000000u) == 0x11000000u) {
        if (w & 0x20000000u) /* adds, subs */
            *def = FALL;
    } else if ((w & 0x1F000000u) == 0x0A000000u) {
        if (((w >> 29) & 3) == 3) /* ands */
            *def = FALL;
    } else if ((w & 0x1FE0FC00u) == 0x1A000000u) { /* adc, sbc */
        *use = FC;
        if (w & 0x20000000u)
            *def = FALL;
    } else if ((w & 0x7FE00800u) == 0x1A800000u) { /* csel, csinc */
        *use = cond_reads((int)(w >> 12) & 15);
    } else if ((w & 0xFF200C00u) == 0x1E200C00u) { /* fcsel */
        *use = cond_reads((int)(w >> 12) & 15);
    } else if ((w & 0xFF20FC07u) == 0x1E202000u) { /* fcmp */
        *def = FALL;
    } else if ((w & 0xFFFFFFE0u) == 0xD51B4200u) { /* msr nzcv */
        *def = FALL;
    } else if ((w & 0xFFFFFFE0u) == 0xD53B4200u) { /* mrs nzcv */
        *use = FALL;
    }
}

/* ------------------------------------------------------------------ */
/* Lowering */

typedef struct jit_x64_home home;

typedef struct fixup {
    uint32_t at; /* the rel32 */
    uint32_t to; /* the word it goes to */
} fixup;

typedef struct low {
    xb x;
    jit_engine *e;
    const uint32_t *ir;
    uint32_t n, i;
    uint32_t *off;
    uint8_t *live;
    uint8_t *target;
    fixup *fix;
    uint32_t nfix, capfix;
    const char *why;
    bool saved; /* the flags are in ctx.x64_saved, not in EFLAGS */
    /* A vector instruction's xmm registers (jit_x64_vec.h): its operands'
     * homes, those taken as temporaries, and those borrowed from other
     * arm64 registers (kept in ctx.x64_vkeep until it ends). */
    uint16_t vused, vtaken;
    uint8_t nkept;
    int8_t kept[8];
} low;

BB_HOST static bool have_fma, have_sse41, have_ssse3, have_avx2, have_vec, features_known;

static void features_from(const char *off)
{
    features_known = true;
    __builtin_cpu_init();
    have_ssse3 = __builtin_cpu_supports("ssse3");
    have_sse41 = __builtin_cpu_supports("sse4.1");
    have_fma = __builtin_cpu_supports("fma") && __builtin_cpu_supports("avx");
    have_avx2 = __builtin_cpu_supports("avx2");
    if (off && strstr(off, "avx2"))
        have_avx2 = false;
    if (off && strstr(off, "fma"))
        have_fma = false;
    if (off && strstr(off, "sse4"))
        have_sse41 = false;
    if (off && strstr(off, "ssse3"))
        have_ssse3 = have_sse41 = false;
    if (!have_sse41)
        have_avx2 = false; /* (each level has the ones below it) */
    have_vec = !(off && strstr(off, "vec")); /* (the vector lowering, to compare it with the interpreter) */
}

static void features(void)
{
    if (!features_known)
        features_from(getenv("BLUEBOX_JIT_X64_OFF"));
}

void jit_x64_features(const char *off)
{
    features_from(off ? off : getenv("BLUEBOX_JIT_X64_OFF"));
}

int jit_x64_level(void)
{
    features();
    return (have_ssse3 ? JIT_X64_SSSE3 : 0) | (have_sse41 ? JIT_X64_SSE41 : 0) | (have_fma ? JIT_X64_FMA : 0) |
           (have_avx2 ? JIT_X64_AVX2 : 0);
}

static bool fail(low *L, const char *why)
{
    if (!L->why)
        L->why = why;
    return false;
}

static home gph(low *L, int v) { return L->e->x64_gp[v]; }
static home fph(low *L, int v) { return L->e->x64_fp[v]; }
static rm hm(home h) { return h.reg >= 0 ? R(h.reg) : M(h.base, h.disp); }

/* Register v (31: zero) into x86 register r. */
static void load_to(low *L, int v, bool x, int r)
{
    if (v == 31) {
        mov_imm(&L->x, r, 0);
        return;
    }
    home h = gph(L, v);
    if (h.reg == r)
        return; /* (a 32-bit use reads the low half only) */
    if (h.reg >= 0)
        mov_rr(&L->x, x, r, h.reg);
    else
        load(&L->x, x && h.size == 8 ? 8 : 4, r, M(h.base, h.disp));
}
/* Register v in an x86 register: its home, or tmp loaded. */
static int get(low *L, int v, bool x, int tmp)
{
    if (v != 31 && gph(L, v).reg >= 0)
        return gph(L, v).reg;
    load_to(L, v, x, tmp);
    return tmp;
}
/* An operand reading register v (not 31; for 64 bits, a home of 8 bytes
 * or a register). */
static bool src_rm(low *L, int v, bool x, rm *o)
{
    home h = gph(L, v);
    if (v == 31 || (h.reg < 0 && x && h.size != 8))
        return false;
    *o = hm(h);
    return true;
}
/* x86 register r into register v: 64 bits, or the low 32 zero-extended
 * (clean: r's upper half is zero already). */
static bool put(low *L, int v, bool x, int r, bool clean)
{
    if (v == 31)
        return true;
    home h = gph(L, v);
    if (h.reg >= 0) {
        if (h.reg != r || (!x && !clean))
            mov_rr(&L->x, x, h.reg, r);
        return true;
    }
    if (h.size == 4) {
        if (x)
            return fail(L, "a 64-bit write to a pinned word");
        store(&L->x, 4, r, M(h.base, h.disp));
        return true;
    }
    if (!x && !clean) {
        mov_rr(&L->x, false, R11, r);
        r = R11;
    }
    store(&L->x, 8, r, M(h.base, h.disp));
    return true;
}

/* Where to compute a result for register v: its own host register, or
 * rax. */
static int dst(low *L, int v)
{
    return v != 31 && gph(L, v).reg >= 0 ? gph(L, v).reg : RAX;
}
/* Whether register v's home is x86 register r. */
static bool homed(low *L, int v, int r) { return r >= 0 && v != 31 && gph(L, v).reg == r; }

/* The flags while instructions that change x86's but not arm64's run:
 * put aside (pushfq) when a later instruction reads them, then read from
 * there (cond_to) by csets, csels and conditional branches, and put back
 * (popfq, slow) only where EFLAGS itself is wanted: an add or subtract
 * with carry, and every jump into code that reads them (where they are
 * always in EFLAGS). */
static rm saved_at(void) { return M(R15, (int32_t)offsetof(jit_ctx, x64_saved)); }
static void clobbers(low *L)
{
    if (!L->live[L->i] || L->saved)
        return;
    b1(&L->x, 0x9C);
    e1(&L->x, 0, 0, 0x8F, 0, saved_at()); /* pop [saved] */
    L->saved = true;
}
static void restore(low *L)
{
    if (!L->saved)
        return;
    push_rm(&L->x, saved_at());
    b1(&L->x, 0x9D);
    L->saved = false;
}
/* The flags word i reads, or that are read after it if it doesn't set them. */
static uint8_t live_in(low *L, uint32_t i)
{
    if (i >= L->n)
        return 0;
    uint8_t use, def;
    int flow;
    int32_t rel;
    word_info(L->ir[i], &use, &def, &flow, &rel);
    return (uint8_t)(use | (L->live[i] & ~def));
}

/* x86 register r (not r11) = 1 if arm64 condition c holds, else 0. */
static void cond_to(low *L, int c, int r)
{
    xb *b = &L->x;
    if (c >= 14) {
        mov_imm(b, r, 1);
        return;
    }
    if (!L->saved) {
        e2(b, 0, BYTE, 0x90 + (unsigned)xcc[c], 0, R(r));
        e2(b, 0, BYTE, 0xB6, r, R(r));
        return;
    }
    /* From the flags put aside: SF bit 7, ZF 6, CF 0 (C inverted), OF 11. */
    rm m = saved_at();
    int set; /* setz (0) or setnz (1) */
    switch (c >> 1) {
    case 0: case 1: case 2: case 4: { /* eq ne, hs lo, mi pl, hi ls */
        static const uint8_t bits[5] = { 0x40, 0x01, 0x80, 0, 0x41 };
        e1(b, 0, 0, 0xF6, 0, m); /* test byte [saved], bits */
        b1(b, bits[c >> 1]);
        set = (c >> 1) == 1 || (c >> 1) == 4 ? (c & 1) : !(c & 1);
        break;
    }
    case 3: /* vs vc */
        e1(b, 0, 0, 0xF6, 0, moff(m, 1));
        b1(b, 0x08);
        set = !(c & 1);
        break;
    default: /* ge lt (N == V), gt le (also Z clear) */
        load(b, 4, R11, m);
        mov_rr(b, false, r, R11);
        shift_imm(b, false, SHR, R(r), 4);
        alu(b, false, XOR, R(r), R11);
        alu_imm(b, false, AND, R(r), 0x80);
        if (c >= 12) {
            alu_imm(b, false, AND, R(R11), 0x40);
            alu(b, false, OR, R(r), R11);
        }
        set = c & 1;
        break;
    }
    e2(b, 0, BYTE, set ? 0x95 : 0x94, 0, R(r));
    e2(b, 0, BYTE, 0xB6, r, R(r));
}

static void add_fix(low *L, uint32_t at, uint32_t to)
{
    if (L->nfix == L->capfix) {
        uint32_t cap = L->capfix ? 2 * L->capfix : 256;
        fixup *f = bb_host_realloc(L->fix, cap * sizeof *f);
        if (!f) {
            L->x.full = true;
            return;
        }
        L->fix = f;
        L->capfix = cap;
    }
    L->fix[L->nfix++] = (fixup){ at, to };
}
/* A jump (cc -1: always) to word `to`. */
static void jump_to(low *L, int cc, uint32_t to)
{
    if (cc < 0) {
        b1(&L->x, 0xE9);
    } else {
        b1(&L->x, 0x0F);
        b1(&L->x, 0x80 + (unsigned)cc);
    }
    add_fix(L, L->x.n, to);
    b4(&L->x, 0);
}
static bool branch_target(low *L, int32_t rel, uint32_t *to)
{
    int64_t t = (int64_t)L->i + rel;
    if (t < 0 || t > (int64_t)L->n)
        return fail(L, "a branch out of the block");
    *to = (uint32_t)t;
    return true;
}

/* ---- data processing ---- */

static bool lower_movw(low *L, uint32_t w)
{
    xb *b = &L->x;
    bool x = w >> 31;
    int rd = w & 31, hw = (w >> 21) & 3, opc = (w >> 29) & 3;
    uint64_t imm = (uint64_t)((w >> 5) & 0xFFFF);
    if (!x && hw > 1)
        return fail(L, "movz hw");
    if (rd == 31)
        return true;
    home h = gph(L, rd);
    if (opc == 3) { /* movk */
        if (h.reg < 0) {
            if (h.size == 4 && hw > 1)
                return fail(L, "movk into a pinned word");
            store_imm(b, 2, M(h.base, h.disp + 2 * hw), (int32_t)imm);
            if (!x && h.size == 8)
                store_imm(b, 4, M(h.base, h.disp + 4), 0);
            return true;
        }
        clobbers(L);
        if (x) {
            mov_imm(b, R11, ~(0xFFFFull << 16 * hw));
            alu(b, true, AND, R(h.reg), R11);
            mov_imm(b, R11, imm << 16 * hw);
            alu(b, true, OR, R(h.reg), R11);
        } else {
            alu_imm(b, false, AND, R(h.reg), (int32_t)~(0xFFFFu << 16 * hw));
            alu_imm(b, false, OR, R(h.reg), (int32_t)(uint32_t)(imm << 16 * hw));
        }
        return true;
    }
    uint64_t v = imm << 16 * hw;
    if (opc == 0)
        v = ~v;
    if (!x)
        v &= 0xFFFFFFFFu;
    if (h.reg >= 0) {
        mov_imm(b, h.reg, v);
    } else if (h.size == 4) {
        if (x && v > 0xFFFFFFFFu)
            return fail(L, "a 64-bit constant for a pinned word");
        store_imm(b, 4, M(h.base, h.disp), (int32_t)v);
    } else if ((uint64_t)(int64_t)(int32_t)v == v) {
        store_imm(b, 8, M(h.base, h.disp), (int32_t)v);
    } else {
        mov_imm(b, RAX, v);
        store(b, 8, RAX, M(h.base, h.disp));
    }
    return true;
}

/* movz wd, #lo; movk wd, #hi, lsl 16 as one mov. */
static bool fuse_pair(low *L, uint32_t w, uint32_t w2)
{
    if ((w & 0xFFE00000u) != 0x52800000u || (w2 & 0xFFE00000u) != 0x72A00000u || (w & 31) != (w2 & 31) ||
        L->target[L->i + 1])
        return false;
    uint32_t v = ((w2 >> 5) & 0xFFFF) << 16 | ((w >> 5) & 0xFFFF);
    int rd = w & 31;
    if (rd == 31)
        return true;
    home h = gph(L, rd);
    if (h.reg >= 0)
        mov_imm(&L->x, h.reg, v);
    else if (h.size == 4 || v < 0x80000000u)
        store_imm(&L->x, h.size == 4 ? 4 : 8, M(h.base, h.disp), (int32_t)v);
    else {
        mov_imm(&L->x, RAX, v);
        store(&L->x, 8, RAX, M(h.base, h.disp));
    }
    return true;
}

/* The shifted operand of a shifted-register form into rcx. */
static void shifted(low *L, int rm_, bool x, int shift, int amount)
{
    load_to(L, rm_, x, RCX);
    if (amount) {
        static const int k[4] = { SHL, SHR, SAR, ROR };
        shift_imm(&L->x, x, k[shift], R(RCX), amount);
    }
}

static bool lower_logic(low *L, uint32_t w)
{
    xb *b = &L->x;
    bool x = w >> 31;
    int opc = (w >> 29) & 3, shift = (w >> 22) & 3, amount = (w >> 10) & 63;
    bool inv = (w >> 21) & 1;
    int rd = w & 31, rn = (w >> 5) & 31, rm_ = (w >> 16) & 31;
    if (!x && amount > 31)
        return fail(L, "shift amount");
    if (opc == 1 && rn == 31 && !inv && amount == 0) { /* mov */
        if (rd == 31)
            return true;
        int d = dst(L, rd);
        load_to(L, rm_, x, d);
        if (!x && rm_ == rd && d != RAX)
            mov_rr(b, false, d, d); /* mov w, w: the upper half cleared */
        return put(L, rd, x, d, true);
    }
    bool sets = opc == 3;
    static const int op[4] = { AND, OR, XOR, AND };
    if (sets && rd == 31 && !inv && amount == 0 && rn != 31 && rm_ != 31) { /* tst */
        int a = get(L, rn, x, RAX);
        rm o;
        if (rn == rm_)
            o = R(a);
        else if (!src_rm(L, rm_, x, &o)) {
            load_to(L, rm_, x, RCX);
            o = R(RCX);
        }
        e1(b, 0, wf(x), 0x85, a, o);
        if (L->live[L->i] & FC)
            b1(b, 0xF9);
        return true;
    }
    if (!sets)
        clobbers(L);
    int res = dst(L, rd);
    rm o;
    if (!inv && amount == 0 && rn != 31 && src_rm(L, rm_, x, &o) && (homed(L, rd, gph(L, rn).reg) || !homed(L, rm_, res))) {
        /* the operand as it is, into the destination */
        load_to(L, rn, x, res);
        alu_ld(b, x, op[opc], res, o);
    } else {
        shifted(L, rm_, x, shift, amount);
        if (inv)
            unary(b, x, 2, R(RCX));
        if (!(opc == 1 && rn == 31)) {
            load_to(L, rn, x, res);
            alu(b, x, op[opc], R(res), RCX);
        } else {
            res = RCX;
        }
    }
    if (sets && (L->live[L->i] & FC))
        b1(b, 0xF9); /* stc: arm64's C clear */
    bool ok = put(L, rd, x, res, true);
    return ok;
}

static bool lower_addsub(low *L, uint32_t w)
{
    xb *b = &L->x;
    bool x = w >> 31, sub = (w >> 30) & 1, sets = (w >> 29) & 1;
    int shift = (w >> 22) & 3, amount = (w >> 10) & 63;
    int rd = w & 31, rn = (w >> 5) & 31, rm_ = (w >> 16) & 31;
    if (shift == 3 || (!x && amount > 31))
        return fail(L, "add/sub shift");
    if (!sets && !sub && shift == 0 && amount <= 3 && rn != 31 && rm_ != 31) {
        if (rd == 31)
            return true;
        int a = get(L, rn, x, RAX), c = get(L, rm_, x, RCX);
        int d = dst(L, rd);
        lea(b, x, d, MX(a, c, amount, 0));
        return put(L, rd, x, d, true);
    }
    rm o;
    if (sets && sub && rd == 31 && amount == 0 && rn != 31 && rm_ != 31) { /* cmp */
        int a = get(L, rn, x, RAX);
        if (!src_rm(L, rm_, x, &o)) {
            load_to(L, rm_, x, RCX);
            o = R(RCX);
        }
        alu_ld(b, x, CMP, a, o);
        return true;
    }
    if (!sets)
        clobbers(L);
    int d = dst(L, rd);
    if (amount == 0 && src_rm(L, rm_, x, &o) && (homed(L, rd, gph(L, rn).reg) || !homed(L, rm_, d))) {
        load_to(L, rn, x, d);
        alu_ld(b, x, sub ? SUB : ADD, d, o);
    } else {
        shifted(L, rm_, x, shift, amount);
        load_to(L, rn, x, d);
        alu(b, x, sub ? SUB : ADD, R(d), RCX);
    }
    if (sets && !sub && (L->live[L->i] & FC))
        b1(b, 0xF5); /* cmc: arm64's carry, inverted */
    bool ok = put(L, rd, x, d, true);
    return ok;
}

static bool lower_addsub_imm(low *L, uint32_t w)
{
    xb *b = &L->x;
    bool x = w >> 31, sub = (w >> 30) & 1, sets = (w >> 29) & 1;
    int rd = w & 31, rn = (w >> 5) & 31;
    int32_t imm = (int32_t)((w >> 10) & 0xFFF) << (((w >> 22) & 1) ? 12 : 0);
    if (rn == 31 || (rd == 31 && !sets))
        return fail(L, "sp");
    if (!sets) {
        int a = get(L, rn, x, RAX), d = dst(L, rd);
        lea(b, x, d, M(a, sub ? -imm : imm));
        return put(L, rd, x, d, true);
    }
    home hn = gph(L, rn);
    if (sub && rd == 31) { /* cmp */
        rm o;
        if (src_rm(L, rn, x, &o)) {
            alu_imm(b, x, CMP, o, imm);
            return true;
        }
    }
    if (rd == rn && hn.reg < 0 && hn.size == (x ? 8 : 4)) {
        alu_imm(b, x, sub ? SUB : ADD, M(hn.base, hn.disp), imm);
    } else {
        int d = dst(L, rd);
        load_to(L, rn, x, d);
        alu_imm(b, x, sub ? SUB : ADD, R(d), imm);
        if (!put(L, rd, x, d, true))
            return false;
    }
    if (!sub && (L->live[L->i] & FC))
        b1(b, 0xF5);
    return true;
}

static bool lower_carry(low *L, uint32_t w)
{
    xb *b = &L->x;
    bool x = w >> 31, sbc = (w >> 30) & 1, sets = (w >> 29) & 1;
    int rd = w & 31, rn = (w >> 5) & 31, rm_ = (w >> 16) & 31;
    restore(L); /* (the carry in, in EFLAGS) */
    if (!sets)
        clobbers(L);
    load_to(L, rm_, x, RCX); /* (movs: the carry in the flags stays) */
    load_to(L, rn, x, RAX);
    if (sbc) {
        alu(b, x, SBB, R(RAX), RCX);
    } else {
        b1(b, 0xF5);
        alu(b, x, ADC, R(RAX), RCX);
        if (sets && (L->live[L->i] & FC))
            b1(b, 0xF5);
    }
    bool ok = put(L, rd, x, RAX, true);
    return ok;
}

static bool lower_shiftv(low *L, uint32_t w)
{
    bool x = w >> 31;
    int kind = (w >> 10) & 3, rd = w & 31, rn = (w >> 5) & 31, rm_ = (w >> 16) & 31;
    static const int k4[4] = { SHL, SHR, SAR, ROR };
    clobbers(L);
    load_to(L, rm_, false, RCX);
    load_to(L, rn, x, RAX);
    shift_cl(&L->x, x, k4[kind], R(RAX));
    bool ok = put(L, rd, x, RAX, true);
    return ok;
}

static bool lower_div(low *L, uint32_t w)
{
    xb *b = &L->x;
    bool x = w >> 31, sdiv = (w >> 10) & 1;
    int rd = w & 31, rn = (w >> 5) & 31, rm_ = (w >> 16) & 31;
    clobbers(L);
    load_to(L, rm_, x, RCX);
    load_to(L, rn, x, RAX);
    alu(b, x, OR, R(RCX), RCX); /* test */
    uint32_t to_zero = jcc8(b, XE), to_done2 = UINT32_MAX;
    if (sdiv) {
        alu_imm(b, x, CMP, R(RCX), -1);
        uint32_t to_div = jcc8(b, XNE);
        unary(b, x, 3, R(RAX)); /* x / -1: no trap for the smallest */
        to_done2 = jcc8(b, -1);
        here8(b, to_div);
        if (x)
            b1(b, 0x48);
        b1(b, 0x99); /* cdq / cqo */
        unary(b, x, 7, R(RCX));
    } else {
        alu(b, false, XOR, R(RDX), RDX);
        unary(b, x, 6, R(RCX));
    }
    uint32_t to_done = jcc8(b, -1);
    here8(b, to_zero);
    alu(b, false, XOR, R(RAX), RAX);
    here8(b, to_done);
    if (to_done2 != UINT32_MAX)
        here8(b, to_done2);
    bool ok = put(L, rd, x, RAX, true);
    return ok;
}

static bool lower_bitfield(low *L, uint32_t w)
{
    xb *b = &L->x;
    bool x = w >> 31;
    int opc = (w >> 29) & 3, immr = (w >> 16) & 63, imms = (w >> 10) & 63;
    int rd = w & 31, rn = (w >> 5) & 31, ds = x ? 64 : 32;
    if (opc == 3 || (((w >> 22) & 1) != (unsigned)x) || (!x && (immr > 31 || imms > 31)))
        return fail(L, "bitfield form");
    if (opc != 1) { /* sbfm, ubfm */
        bool sgn = opc == 0;
        home hn = gph(L, rn);
        if (immr == 0 && (imms == 7 || imms == 15 || (imms == 31 && x))) {
            rm o = hn.reg >= 0 ? R(hn.reg) : M(hn.base, hn.disp);
            if (rn == 31) {
                mov_imm(b, RAX, 0);
            } else if (imms == 31) {
                if (sgn)
                    e1(b, 0, W, 0x63, RAX, o);
                else
                    load(b, 4, RAX, o);
            } else {
                e2(b, 0, (sgn && x ? W : 0) | BYTE, (sgn ? 0xBE : 0xB6) + (imms == 15), RAX, o);
            }
            return put(L, rd, x, RAX, true);
        }
        /* A byte-aligned field of a register at home in memory: loaded alone. */
        if (!sgn && imms >= immr && rn != 31 && hn.reg < 0 && immr % 8 == 0) {
            int width = imms - immr + 1;
            if ((width == 8 || width == 16 || width == 32) && immr / 8 + width / 8 <= hn.size) {
                load(b, width / 8, RAX, M(hn.base, hn.disp + immr / 8));
                return put(L, rd, x, RAX, true);
            }
        }
        clobbers(L);
        load_to(L, rn, x, RAX);
        if (imms >= immr) {
            int s1 = ds - 1 - imms, s2 = s1 + immr;
            if (s1)
                shift_imm(b, x, SHL, R(RAX), s1);
            if (s2)
                shift_imm(b, x, sgn ? SAR : SHR, R(RAX), s2);
        } else {
            int s1 = ds - 1 - imms, s2 = immr - 1 - imms;
            if (s1)
                shift_imm(b, x, SHL, R(RAX), s1);
            if (s2)
                shift_imm(b, x, sgn ? SAR : SHR, R(RAX), s2);
        }
        bool ok = put(L, rd, x, RAX, true);
        return ok;
    }
    /* bfm: bfxil (a field to the bottom) or bfi (the bottom to a field) */
    int src_lsb, dst_lsb, width;
    if (imms >= immr) {
        src_lsb = immr;
        dst_lsb = 0;
        width = imms - immr + 1;
    } else {
        src_lsb = 0;
        dst_lsb = ds - immr;
        width = imms + 1;
    }
    if (rd == 31)
        return true;
    home hd = gph(L, rd);
    if (src_lsb == 0 && dst_lsb % 8 == 0 && (width == 8 || width == 16 || width == 32)) {
        if (hd.reg < 0 && dst_lsb / 8 + width / 8 <= hd.size) {
            int s = get(L, rn, false, RAX);
            store(b, width / 8, s, M(hd.base, hd.disp + dst_lsb / 8));
            if (!x && hd.size == 8)
                store_imm(b, 4, M(hd.base, hd.disp + 4), 0);
            return true;
        }
        if (hd.reg >= 0 && dst_lsb == 0 && width < 32) {
            int s = get(L, rn, false, RAX);
            store(b, width / 8, s, R(hd.reg));
            if (!x)
                mov_rr(b, false, hd.reg, hd.reg);
            return true;
        }
    }
    clobbers(L);
    uint64_t mask = width == 64 ? ~0ull : (1ull << width) - 1;
    load_to(L, rn, x, RCX);
    if (src_lsb)
        shift_imm(b, x, SHR, R(RCX), src_lsb);
    if (width < ds) {
        if (x && width > 31) {
            mov_imm(b, R11, mask);
            alu(b, true, AND, R(RCX), R11);
        } else {
            alu_imm(b, x, AND, R(RCX), (int32_t)mask);
        }
    }
    if (dst_lsb)
        shift_imm(b, x, SHL, R(RCX), dst_lsb);
    load_to(L, rd, x, RAX);
    uint64_t keepm = ~(mask << dst_lsb);
    if (!x)
        keepm &= 0xFFFFFFFFu;
    if (x) {
        mov_imm(b, R11, keepm);
        alu(b, true, AND, R(RAX), R11);
    } else {
        alu_imm(b, false, AND, R(RAX), (int32_t)(uint32_t)keepm);
    }
    alu(b, x, OR, R(RAX), RCX);
    bool ok = put(L, rd, x, RAX, true);
    return ok;
}

static bool lower_extr(low *L, uint32_t w)
{
    xb *b = &L->x;
    int rd = w & 31, rn = (w >> 5) & 31, rm_ = (w >> 16) & 31, lsb = (w >> 10) & 63;
    if (lsb > 31)
        return fail(L, "extr");
    clobbers(L);
    load_to(L, rm_, false, RAX);
    if (lsb) {
        if (rn == rm_) {
            shift_imm(b, false, ROR, R(RAX), lsb);
        } else {
            load_to(L, rn, false, RDX);
            e2(b, 0, 0, 0xAC, RDX, R(RAX)); /* shrd eax, edx, lsb */
            b1(b, (uint8_t)lsb);
        }
    }
    bool ok = put(L, rd, false, RAX, true);
    return ok;
}

static bool lower_mul(low *L, uint32_t w)
{
    xb *b = &L->x;
    int rd = w & 31, rn = (w >> 5) & 31, rm_ = (w >> 16) & 31;
    clobbers(L);
    bool x = false;
    if ((w & 0xFFE0FC00u) == 0x1B007C00u) { /* mul w */
        load_to(L, rn, false, RAX);
        rm o;
        if (!src_rm(L, rm_, false, &o)) {
            load_to(L, rm_, false, RCX);
            o = R(RCX);
        }
        e2(b, 0, 0, 0xAF, RAX, o);
    } else {
        x = true;
        bool sgn = (w & 0xFFE0FC00u) == 0x9B207C00u;
        if (sgn) {
            rm o;
            if (src_rm(L, rn, false, &o))
                e1(b, 0, W, 0x63, RAX, o);
            else {
                load_to(L, rn, false, RAX);
                e1(b, 0, W, 0x63, RAX, R(RAX));
            }
            if (src_rm(L, rm_, false, &o))
                e1(b, 0, W, 0x63, RCX, o);
            else {
                load_to(L, rm_, false, RCX);
                e1(b, 0, W, 0x63, RCX, R(RCX));
            }
        } else {
            load_to(L, rn, false, RAX);
            load_to(L, rm_, false, RCX);
        }
        e2(b, 0, W, 0xAF, RAX, R(RCX));
    }
    bool ok = put(L, rd, x, RAX, true);
    return ok;
}

static bool lower_bits(low *L, uint32_t w)
{
    xb *b = &L->x;
    int rd = w & 31, rn = (w >> 5) & 31;
    if ((w & 0xFFFFFC00u) == 0x5AC00800u) { /* rev */
        load_to(L, rn, false, RAX);
        b1(b, 0x0F); /* bswap eax */
        b1(b, 0xC8);
        return put(L, rd, false, RAX, true);
    }
    if ((w & 0xFFFFFC00u) == 0xDAC00C00u) { /* rev64 */
        load_to(L, rn, true, RAX);
        b1(b, 0x48);
        b1(b, 0x0F);
        b1(b, 0xC8);
        return put(L, rd, true, RAX, true);
    }
    clobbers(L);
    bool ok;
    if ((w & 0xFFFFFC00u) == 0x5AC00400u) { /* rev16 */
        load_to(L, rn, false, RAX);
        b1(b, 0x0F);
        b1(b, 0xC8);
        shift_imm(b, false, ROR, R(RAX), 16);
        ok = put(L, rd, false, RAX, true);
    } else { /* clz */
        mov_imm(b, RCX, 0xFFFFFFFFu);
        rm o;
        if (!src_rm(L, rn, false, &o)) {
            load_to(L, rn, false, RDX);
            o = R(RDX);
        }
        e2(b, 0, 0, 0xBD, RAX, o);     /* bsr */
        e2(b, 0, 0, 0x40 + XE, RAX, R(RCX)); /* cmovz */
        unary(b, false, 3, R(RAX));
        alu_imm(b, false, ADD, R(RAX), 31);
        ok = put(L, rd, false, RAX, true);
    }
    return ok;
}

static bool lower_csel(low *L, uint32_t w)
{
    xb *b = &L->x;
    bool x = w >> 31, inc = (w >> 10) & 1;
    int c = (w >> 12) & 15, rd = w & 31, rn = (w >> 5) & 31, rm_ = (w >> 16) & 31;
    if (rd == 31)
        return true;
    if (inc && rn == 31 && rm_ == 31) { /* cset: 1 when the condition fails */
        int d = dst(L, rd);
        if (c >= 14)
            mov_imm(b, d, 0);
        else
            cond_to(L, c ^ 1, d);
        return put(L, rd, x, d, true);
    }
    int cc = c >= 14 ? -1 : xcc[c];
    if (L->saved && cc >= 0) {
        cond_to(L, c, RDX);
        alu(b, false, OR, R(RDX), RDX);
        cc = XNE;
    }
    load_to(L, rm_, x, RAX);
    if (inc)
        lea(b, x, RAX, M(RAX, 1));
    if (cc < 0) {
        load_to(L, rn, x, RAX);
    } else {
        rm o;
        if (!src_rm(L, rn, x, &o)) {
            load_to(L, rn, x, RCX);
            o = R(RCX);
        }
        e2(b, 0, wf(x), 0x40 + (unsigned)cc, RAX, o);
    }
    return put(L, rd, x, RAX, true);
}

/* ---- loads and stores ---- */

static bool lower_ldst_q(low *L, int rt, rm m, bool ld); /* (jit_x64_vec.h) */

static bool lower_ldst(low *L, uint32_t w, rm m, int size, bool ld, bool fp)
{
    xb *b = &L->x;
    int rt = w & 31;
    if (fp && size == 16)
        return lower_ldst_q(L, rt, m, ld);
    if (fp) {
        if (size != 8 && size != 4)
            return fail(L, "fp load size");
        int pfx = size == 8 ? 0xF2 : 0xF3;
        home h = fph(L, rt);
        if (ld) {
            if (h.reg >= 0)
                sse(b, pfx, 0, 0x10, h.reg, m);
            else {
                sse(b, pfx, 0, 0x10, XS, m);
                sse(b, 0xF2, 0, 0x11, XS, M(h.base, h.disp));
            }
        } else {
            int x = h.reg;
            if (x < 0) {
                sse(b, pfx, 0, 0x10, XS, M(h.base, h.disp));
                x = XS;
            }
            sse(b, pfx, 0, 0x11, x, m);
        }
        return true;
    }
    if (ld) {
        if (rt == 31)
            return true;
        home h = gph(L, rt);
        if (h.reg >= 0) {
            load(b, size, h.reg, m);
            return true;
        }
        load(b, size, RAX, m);
        return put(L, rt, size == 8, RAX, true);
    }
    if (rt == 31) {
        store_imm(b, size, m, 0);
        return true;
    }
    int s = get(L, rt, size == 8, RAX);
    store(b, size, s, m);
    return true;
}

/* The base register of an access (not sp) in an x86 register. */
static bool base_reg(low *L, int rn, int *r)
{
    if (rn == 31)
        return fail(L, "sp base");
    *r = get(L, rn, true, R11);
    return true;
}

static bool lower_mem(low *L, uint32_t w)
{
    int size = 1 << (w >> 30), opc = (w >> 22) & 3, rn = (w >> 5) & 31;
    bool fp = (w >> 26) & 1;
    if (fp && size == 1 && opc >= 2) { /* ldr, str q */
        size = 16;
        opc -= 2;
    }
    if (opc > 1 || (fp && size < 4))
        return fail(L, "load form");
    int base;
    if ((w & 0x3B000000u) == 0x39000000u) { /* unsigned offset */
        if (!base_reg(L, rn, &base))
            return false;
        return lower_ldst(L, w, M(base, (int32_t)(((w >> 10) & 0xFFF) * (uint32_t)size)), size, opc == 1, fp);
    }
    /* register offset, uxtw, unscaled */
    if (((w >> 13) & 7) != 2 || ((w >> 12) & 1))
        return fail(L, "register offset form");
    int rm_ = (w >> 16) & 31;
    if (!base_reg(L, rn, &base))
        return false;
    load_to(L, rm_, false, RCX);
    return lower_ldst(L, w, MX(base, RCX, 0, 0), size, opc == 1, fp);
}

static bool lower_pair(low *L, uint32_t w)
{
    int opc = (w >> 30) & 3, rt = w & 31, rt2 = (w >> 10) & 31, rn = (w >> 5) & 31;
    bool fp = (w >> 26) & 1, ld = (w >> 22) & 1;
    int size = fp ? (opc == 1 ? 8 : 0) : (opc == 0 ? 4 : opc == 2 ? 8 : 0);
    if (!size || (fp && opc != 1))
        return fail(L, "pair form");
    int32_t off = ((int32_t)(w << 10) >> 25) * size;
    int base;
    if (!base_reg(L, rn, &base))
        return false;
    if (ld && base != R11 && ((!fp && rn != 31 && (gph(L, rt).reg == base || gph(L, rt2).reg == base)))) {
        mov_rr(&L->x, true, R11, base);
        base = R11;
    }
    uint32_t w1 = (fp ? 0x3D000000u : 0x39000000u) | (uint32_t)rt, w2 = (fp ? 0x3D000000u : 0x39000000u) | (uint32_t)rt2;
    return lower_ldst(L, w1, M(base, off), size, ld, fp) && lower_ldst(L, w2, M(base, off + size), size, ld, fp);
}

/* ---- branches ---- */

/* A jump to word `to` when rcx is zero (nonzero if nz), leaving the flags. */
static void jump_rcx(low *L, bool nz, uint32_t to)
{
    xb *b = &L->x;
    if (nz) {
        b1(b, 0xE3); /* jrcxz over */
        b1(b, 5);
        jump_to(L, -1, to);
    } else {
        b1(b, 0xE3);
        b1(b, 2);
        b1(b, 0xEB); /* jmp over */
        b1(b, 5);
        jump_to(L, -1, to);
    }
}

static bool lower_cbz(low *L, uint32_t w)
{
    bool x = w >> 31, nz = (w >> 24) & 1;
    int rt = w & 31;
    uint32_t to;
    if (!branch_target(L, (int32_t)(w << 8) >> 13, &to))
        return false;
    if (!L->live[L->i]) {
        int r = get(L, rt, x, RAX);
        e1(&L->x, 0, wf(x), 0x85, r, R(r));
        jump_to(L, nz ? XNE : XE, to);
        return true;
    }
    if (L->live[L->i])
        restore(L);
    load_to(L, rt, x, RCX);
    jump_rcx(L, nz, to);
    return true;
}

static bool lower_tbz(low *L, uint32_t w)
{
    xb *b = &L->x;
    bool nz = (w >> 24) & 1;
    int rt = w & 31, bit = (int)((w >> 31) << 5 | ((w >> 19) & 31));
    uint32_t to;
    if (!branch_target(L, (int32_t)(w << 13) >> 18, &to))
        return false;
    home h = gph(L, rt);
    if (!L->live[L->i]) {
        if (rt != 31 && h.reg < 0 && bit / 8 < h.size) {
            e1(b, 0, 0, 0xF6, 0, M(h.base, h.disp + bit / 8)); /* test byte [m], imm8 */
            b1(b, (uint8_t)(1u << (bit % 8)));
            jump_to(L, nz ? XNE : XE, to);
            return true;
        }
        int r = get(L, rt, true, RAX);
        e2(b, 0, W, 0xBA, 4, R(r)); /* bt r, bit */
        b1(b, (uint8_t)bit);
        jump_to(L, nz ? XB : XAE, to);
        return true;
    }
    clobbers(L);
    load_to(L, rt, true, RCX);
    if (bit)
        shift_imm(b, true, SHR, R(RCX), bit);
    alu_imm(b, false, AND, R(RCX), 1);
    restore(L);
    jump_rcx(L, nz, to);
    return true;
}

static bool lower_adr(low *L, uint32_t w)
{
    int rd = w & 31;
    int32_t imm = (int32_t)((((w >> 5) & 0x7FFFF) << 2 | ((w >> 29) & 3)) << 11) >> 11;
    if (imm & 3)
        return fail(L, "adr offset");
    uint32_t to;
    if (!branch_target(L, imm / 4, &to))
        return false;
    home h = gph(L, rd);
    int r = h.reg >= 0 ? h.reg : RAX;
    e1(&L->x, 0, W, 0x8D, r, M(-1, 0)); /* lea r, [rip + to] */
    add_fix(L, L->x.n - 4, to);
    return h.reg >= 0 || put(L, rd, true, RAX, true);
}

/* ---- the flags as a value ---- */

static bool lower_mrs(low *L, uint32_t w)
{
    xb *b = &L->x;
    int rt = w & 31;
    clobbers(L);
    if (L->saved) {
        load(b, 8, RAX, saved_at());
    } else {
        b1(b, 0x9C);
        pop_r(b, RAX);
    }
    mov_rr(b, false, RCX, RAX); /* N: bit 7 to 31 */
    alu_imm(b, false, AND, R(RCX), 0x80);
    shift_imm(b, false, SHL, R(RCX), 24);
    mov_rr(b, false, R11, RAX); /* Z: bit 6 to 30 */
    alu_imm(b, false, AND, R(R11), 0x40);
    shift_imm(b, false, SHL, R(R11), 24);
    alu(b, false, OR, R(RCX), R11);
    mov_rr(b, false, R11, RAX); /* C: not CF, to 29 */
    alu_imm(b, false, AND, R(R11), 1);
    alu_imm(b, false, XOR, R(R11), 1);
    shift_imm(b, false, SHL, R(R11), 29);
    alu(b, false, OR, R(RCX), R11);
    mov_rr(b, false, R11, RAX); /* V: bit 11 to 28 */
    shift_imm(b, false, SHR, R(R11), 11);
    alu_imm(b, false, AND, R(R11), 1);
    shift_imm(b, false, SHL, R(R11), 28);
    alu(b, false, OR, R(RCX), R11);
    return put(L, rt, true, RCX, true);
}

static bool lower_msr(low *L, uint32_t w)
{
    xb *b = &L->x;
    load_to(L, w & 31, false, RAX);
    shift_imm(b, false, SHR, R(RAX), 28);
    push_rm(b, MX(R15, RAX, 3, (int32_t)offsetof(jit_ctx, x64_nzcv)));
    b1(b, 0x9D);
    return true;
}

/* ---- floating point ---- */

/* FP register v's value (d or s) in an xmm register: its home, or tmp. */
static int fget(low *L, int v, bool dbl, int tmp)
{
    home h = fph(L, v);
    if (h.reg >= 0)
        return h.reg;
    sse(&L->x, dbl ? 0xF2 : 0xF3, 0, 0x10, tmp, M(h.base, h.disp));
    return tmp;
}
static void fload_to(low *L, int v, bool dbl, int x)
{
    home h = fph(L, v);
    if (h.reg == x)
        return;
    sse(&L->x, dbl ? 0xF2 : 0xF3, 0, 0x10, x, hm(h));
}
static rm frm(low *L, int v) { return hm(fph(L, v)); }
/* xmm x into FP register v: a double, or a single (the rest of the 64 bits zero). */
static void fput(low *L, int v, bool dbl, int x)
{
    xb *b = &L->x;
    home h = fph(L, v);
    if (dbl) {
        if (h.reg >= 0) {
            if (h.reg != x)
                sse(b, 0xF2, 0, 0x10, h.reg, R(x));
        } else {
            sse(b, 0xF2, 0, 0x11, x, M(h.base, h.disp));
        }
        return;
    }
    if (h.reg >= 0) {
        movd_gx(b, RAX, x);
        movd_xg(b, h.reg, RAX);
    } else {
        sse(b, 0xF3, 0, 0x11, x, M(h.base, h.disp));
        store_imm(b, 4, M(h.base, h.disp + 4), 0);
    }
}

static bool lower_fp2(low *L, uint32_t w)
{
    bool dbl = (w >> 22) & 1;
    int op = (w >> 12) & 15, rd = w & 31, rn = (w >> 5) & 31, rm_ = (w >> 16) & 31;
    static const uint8_t x86op[4] = { 0x59, 0x5E, 0x58, 0x5C }; /* mul div add sub */
    if (op > 3)
        return fail(L, "fp op");
    fload_to(L, rn, dbl, XS);
    sse(&L->x, dbl ? 0xF2 : 0xF3, 0, x86op[op], XS, frm(L, rm_));
    fput(L, rd, dbl, XS);
    return true;
}

static bool lower_fp1(low *L, uint32_t w)
{
    xb *b = &L->x;
    bool dbl = (w >> 22) & 1;
    int op = (w >> 15) & 63, rd = w & 31, rn = (w >> 5) & 31;
    int pfx = dbl ? 0xF2 : 0xF3;
    switch (op) {
    case 0: /* fmov */
        fload_to(L, rn, dbl, XS);
        fput(L, rd, dbl, XS);
        return true;
    case 1: case 2: /* fabs, fneg */
        mov_imm(b, R11, dbl ? (op == 1 ? 0x7FFFFFFFFFFFFFFFull : 0x8000000000000000ull)
                            : (op == 1 ? 0x7FFFFFFFull : 0x80000000ull));
        movq_xg(b, XT, R11);
        fload_to(L, rn, dbl, XS);
        sse(b, 0x66, 0, op == 1 ? 0x54 : 0x57, XS, R(XT)); /* andpd / xorpd */
        fput(L, rd, dbl, XS);
        return true;
    case 3: /* fsqrt */
        sse(b, pfx, 0, 0x51, XS, frm(L, rn));
        fput(L, rd, dbl, XS);
        return true;
    case 4: case 5: /* fcvt: to single (from a double) or to double (from a single) */
        if ((op == 4) != dbl)
            return fail(L, "fcvt form");
        sse(b, dbl ? 0xF2 : 0xF3, 0, 0x5A, XS, frm(L, rn));
        fput(L, rd, !dbl, XS);
        return true;
    case 8: case 9: case 10: case 11: case 15: { /* frintn, p, m, z, i */
        static const uint8_t mode[16] = { [8] = 0, [9] = 2, [10] = 1, [11] = 3, [15] = 4 };
        if (!have_sse41)
            return fail(L, "frint without SSE4.1");
        uint8_t opc[3] = { 0x0F, 0x3A, (uint8_t)(dbl ? 0x0B : 0x0A) };
        enc(b, 0x66, 0, opc, 3, XS, frm(L, rn));
        b1(b, mode[op] | 8);
        fput(L, rd, dbl, XS);
        return true;
    }
    default:
        return fail(L, "fp op1");
    }
}

static bool lower_fma(low *L, uint32_t w)
{
    xb *b = &L->x;
    bool dbl = (w >> 22) & 1, o1 = (w >> 21) & 1, o0 = (w >> 15) & 1;
    int rd = w & 31, rn = (w >> 5) & 31, rm_ = (w >> 16) & 31, ra = (w >> 10) & 31;
    if (!have_fma)
        return fail(L, "fma without FMA3");
    /* d = a + n*m, a - n*m, -a - n*m, -a + n*m as vfmadd213, vfnmadd213,
     * vfnmsub213 and vfmsub213 with n in the destination (n = m*n op a):
     * the form the C library's fma(n, m, a) uses, so a NaN among the
     * operands is picked as the interpreter's fma picks it. */
    static const uint8_t op[4] = { 0xA9, 0xAD, 0xAF, 0xAB };
    fload_to(L, rn, dbl, XS);
    int src2 = fget(L, rm_, dbl, XT);
    rm src3 = frm(L, ra);
    int rbit = !(XS & 8), xbit = !(src3.mem && src3.index >= 0 && (src3.index & 8));
    int bbit = !(src3.mem ? (src3.base >= 0 && (src3.base & 8)) : (src3.reg & 8));
    b1(b, 0xC4);
    b1(b, (unsigned)(rbit << 7 | xbit << 6 | bbit << 5 | 0x02));
    b1(b, (dbl ? 0x80u : 0) | (unsigned)((~src2 & 15) << 3) | 0x01);
    b1(b, op[o1 << 1 | o0]);
    modrm(b, XS, src3);
    fput(L, rd, dbl, XS);
    return true;
}

static bool lower_fcmp(low *L, uint32_t w)
{
    xb *b = &L->x;
    bool dbl = (w >> 22) & 1, zero = (w >> 3) & 1, sig = (w >> 4) & 1;
    int rn = (w >> 5) & 31, rm_ = (w >> 16) & 31;
    int a = fget(L, rn, dbl, XS);
    rm o;
    if (zero) {
        sse(b, 0, 0, 0x57, XT, R(XT)); /* xorps */
        o = R(XT);
    } else {
        o = frm(L, rm_);
    }
    sse(b, dbl ? 0x66 : 0, 0, sig ? 0x2F : 0x2E, a, o); /* (u)comisd / (u)comiss */
    /* arm64's N Z C V for unordered, less, equal and greater, made by a
     * compare whose x86 flags are those (C inverted). */
    uint32_t to_u = jcc8(b, XP), to_l = jcc8(b, XB), to_e = jcc8(b, XE);
    mov_imm(b, RAX, 1); /* greater: 0010 */
    alu_imm(b, false, CMP, R(RAX), 0);
    uint32_t d1 = jcc8(b, -1);
    here8(b, to_l); /* less: 1000 */
    mov_imm(b, RAX, 0);
    alu_imm(b, false, CMP, R(RAX), 1);
    uint32_t d2 = jcc8(b, -1);
    here8(b, to_e); /* equal: 0110 */
    alu(b, false, CMP, R(RAX), RAX);
    uint32_t d3 = jcc8(b, -1);
    here8(b, to_u); /* unordered: 0011 */
    mov_imm(b, RAX, 0x80000000u);
    alu_imm(b, false, CMP, R(RAX), 1);
    here8(b, d1);
    here8(b, d2);
    here8(b, d3);
    return true;
}

static bool lower_fcsel(low *L, uint32_t w)
{
    xb *b = &L->x;
    bool dbl = (w >> 22) & 1;
    int c = (w >> 12) & 15, rd = w & 31, rn = (w >> 5) & 31, rm_ = (w >> 16) & 31;
    if (c >= 14) {
        fload_to(L, rn, dbl, XS);
    } else {
        fload_to(L, rm_, dbl, XS);
        int cc = xcc[c];
        if (L->saved) {
            cond_to(L, c, RDX);
            alu(b, false, OR, R(RDX), RDX);
            cc = XNE;
        }
        uint32_t skip = jcc8(b, cc ^ 1);
        sse(b, dbl ? 0xF2 : 0xF3, 0, 0x10, XS, frm(L, rn));
        here8(b, skip);
    }
    fput(L, rd, dbl, XS);
    return true;
}

static bool lower_fmov_gp(low *L, uint32_t w)
{
    xb *b = &L->x;
    bool x = w >> 31, to_gp = !((w >> 16) & 1);
    int rd = w & 31, rn = (w >> 5) & 31;
    if (to_gp) {
        home h = fph(L, rn);
        if (h.reg >= 0) {
            if (x)
                movq_gx(b, RAX, h.reg);
            else
                movd_gx(b, RAX, h.reg);
        } else {
            load(b, x ? 8 : 4, RAX, M(h.base, h.disp));
        }
        return put(L, rd, x, RAX, true);
    }
    load_to(L, rn, x, RAX);
    if (x)
        movq_xg(b, XS, RAX);
    else
        movd_xg(b, XS, RAX);
    fput(L, rd, true, XS);
    return true;
}

static bool lower_fcvtzs(low *L, uint32_t w)
{
    xb *b = &L->x;
    int rd = w & 31, rn = (w >> 5) & 31;
    clobbers(L);
    int a = fget(L, rn, true, XS);
    sse(b, 0x66, 0, 0x2E, a, R(a));
    uint32_t to_nan = jcc8(b, XP);
    mov_imm(b, R11, 0x41E0000000000000ull); /* 2^31 */
    movq_xg(b, XT, R11);
    sse(b, 0x66, 0, 0x2E, a, R(XT));
    uint32_t to_big = jcc8(b, XAE);
    sse(b, 0xF2, W, 0x2C, RAX, R(a)); /* cvttsd2si rax */
    alu_imm(b, true, CMP, R(RAX), INT32_MIN);
    uint32_t to_ok = jcc8(b, XGE);
    mov_imm(b, RAX, 0x80000000u);
    here8(b, to_ok);
    uint32_t d1 = jcc8(b, -1);
    here8(b, to_big);
    mov_imm(b, RAX, 0x7FFFFFFFu);
    uint32_t d2 = jcc8(b, -1);
    here8(b, to_nan);
    mov_imm(b, RAX, 0);
    here8(b, d1);
    here8(b, d2);
    bool ok = put(L, rd, false, RAX, false);
    return ok;
}

static bool lower_scvtf(low *L, uint32_t w)
{
    int rd = w & 31, rn = (w >> 5) & 31;
    load_to(L, rn, false, RAX);
    sse(&L->x, 0, 0, 0x57, XS, R(XS));
    sse(&L->x, 0xF2, 0, 0x2A, XS, R(RAX));
    fput(L, rd, true, XS);
    return true;
}

static bool lower_fmov_imm(low *L, uint32_t w)
{
    bool dbl = (w >> 22) & 1;
    uint32_t i = (w >> 13) & 0xFF;
    uint64_t a = i >> 7, bb = (i >> 6) & 1, cd = (i >> 4) & 3, efgh = i & 15;
    uint64_t v = dbl ? a << 63 | (bb ^ 1) << 62 | (bb ? 0xFFull : 0) << 54 | cd << 52 | efgh << 48
                     : a << 31 | (bb ^ 1) << 30 | (bb ? 0x1Full : 0) << 25 | cd << 23 | efgh << 19;
    mov_imm(&L->x, R11, v);
    movq_xg(&L->x, XS, R11);
    fput(L, w & 31, dbl, XS);
    return true;
}

#include "jit_x64_vec.h"

/* ---- one word ---- */

static bool lower_word(low *L, uint32_t w)
{
    if ((w & 0x9E000000u) == 0x0E000000u || (w & 0xDF000000u) == 0x5E000000u || (w & 0xFF000000u) == 0x9C000000u)
        return lower_neon(L, w);
    if ((w & 0x7F800000u) == 0x52800000u || (w & 0x7F800000u) == 0x72800000u || (w & 0x7F800000u) == 0x12800000u)
        return lower_movw(L, w);
    if ((w & 0x1F000000u) == 0x0A000000u)
        return lower_logic(L, w);
    if ((w & 0x1F200000u) == 0x0B000000u)
        return lower_addsub(L, w);
    if ((w & 0x1F000000u) == 0x11000000u)
        return lower_addsub_imm(L, w);
    if ((w & 0x1FE0FC00u) == 0x1A000000u)
        return lower_carry(L, w);
    if ((w & 0x7FE0F000u) == 0x1AC02000u)
        return lower_shiftv(L, w);
    if ((w & 0x7FE0F800u) == 0x1AC00800u)
        return lower_div(L, w);
    if ((w & 0x1F800000u) == 0x13000000u)
        return lower_bitfield(L, w);
    if ((w & 0xFFE00000u) == 0x13800000u)
        return lower_extr(L, w);
    if ((w & 0xFFE0FC00u) == 0x1B007C00u || (w & 0xFFE0FC00u) == 0x9B207C00u || (w & 0xFFE0FC00u) == 0x9BA07C00u)
        return lower_mul(L, w);
    if ((w & 0xFFFFFC00u) == 0x5AC00400u || (w & 0xFFFFFC00u) == 0x5AC00800u || (w & 0xFFFFFC00u) == 0x5AC01000u ||
        (w & 0xFFFFFC00u) == 0xDAC00C00u)
        return lower_bits(L, w);
    if ((w & 0x7FE00800u) == 0x1A800000u)
        return lower_csel(L, w);
    if ((w & 0x3B000000u) == 0x39000000u || (w & 0x3B200C00u) == 0x38200800u)
        return lower_mem(L, w);
    if ((w & 0x3BC00000u) == 0x29000000u || (w & 0x3BC00000u) == 0x29400000u)
        return lower_pair(L, w);
    if ((w & 0xFC000000u) == 0x14000000u) {
        uint32_t to;
        if (!branch_target(L, (int32_t)(w << 6) >> 6, &to))
            return false;
        if (live_in(L, to))
            restore(L);
        jump_to(L, -1, to);
        return true;
    }
    if ((w & 0xFF000010u) == 0x54000000u) {
        uint32_t to;
        int c = w & 15;
        if (!branch_target(L, (int32_t)(w << 8) >> 13, &to))
            return false;
        if (c >= 14) {
            if (live_in(L, to))
                restore(L);
            jump_to(L, -1, to);
        } else if (L->saved && !L->live[L->i]) {
            cond_to(L, c, RCX);
            alu(&L->x, false, OR, R(RCX), RCX);
            jump_to(L, XNE, to);
        } else {
            restore(L);
            jump_to(L, xcc[c], to);
        }
        return true;
    }
    if ((w & 0x7E000000u) == 0x34000000u)
        return lower_cbz(L, w);
    if ((w & 0x7E000000u) == 0x36000000u)
        return lower_tbz(L, w);
    if ((w & 0xFFFFFC1Fu) == 0xD61F0000u || (w & 0xFFFFFC1Fu) == 0xD63F0000u) { /* br, blr */
        int rn = (w >> 5) & 31;
        home h = gph(L, rn);
        if (rn == 31 || (h.reg < 0 && h.size != 8))
            return fail(L, "br register");
        restore(L); /* (the routines called keep EFLAGS, not ctx.x64_saved) */
        e1(&L->x, 0, 0, 0xFF, (w & 0x00200000u) ? 2 : 4, hm(h));
        return true;
    }
    if ((w & 0x9F000000u) == 0x10000000u)
        return lower_adr(L, w);
    if ((w & 0xFFFFFFE0u) == 0xD53B4200u)
        return lower_mrs(L, w);
    if ((w & 0xFFFFFFE0u) == 0xD51B4200u)
        return lower_msr(L, w);
    /* floating point */
    if ((w & 0xFFA00C00u) == 0x1E200800u)
        return lower_fp2(L, w);
    if ((w & 0xFFA07C00u) == 0x1E204000u)
        return lower_fp1(L, w);
    if ((w & 0xFF800000u) == 0x1F000000u)
        return lower_fma(L, w);
    if ((w & 0xFFA0FC07u) == 0x1E202000u)
        return lower_fcmp(L, w);
    if ((w & 0xFFA00C00u) == 0x1E200C00u)
        return lower_fcsel(L, w);
    if ((w & 0xFFFEFC00u) == 0x1E260000u || (w & 0xFFFEFC00u) == 0x9E660000u)
        return lower_fmov_gp(L, w);
    if ((w & 0xFFFFFC00u) == 0x1E780000u)
        return lower_fcvtzs(L, w);
    if ((w & 0xFFFFFC00u) == 0x1E620000u)
        return lower_scvtf(L, w);
    if ((w & 0xFFA01FE0u) == 0x1E201000u)
        return lower_fmov_imm(L, w);
    return fail(L, "an instruction the lowering doesn't know");
}

/* ------------------------------------------------------------------ */
/* Blocks */

BB_HOST static uint8_t *lbuf;
BB_HOST static uint32_t lbuf_cap, meta_cap;
BB_HOST static uint32_t *loff;
BB_HOST static uint8_t *llive, *ltarget, *luse, *ldef;
BB_HOST static low Lstate;

static bool grow(uint32_t n)
{
    if (n + 1 > meta_cap) {
        uint32_t cap = n + 1 > 2 * meta_cap ? n + 1 : 2 * meta_cap;
        uint32_t *o = bb_host_realloc(loff, cap * sizeof *o);
        if (o)
            loff = o;
        uint8_t *a = bb_host_realloc(llive, cap), *t = a ? bb_host_realloc(ltarget, cap) : NULL;
        if (a)
            llive = a;
        if (t)
            ltarget = t;
        uint8_t *u = t ? bb_host_realloc(luse, cap) : NULL, *d = u ? bb_host_realloc(ldef, cap) : NULL;
        if (u)
            luse = u;
        if (d)
            ldef = d;
        if (!o || !a || !t || !u || !d)
            return false;
        meta_cap = cap;
    }
    uint32_t want = 48 * n + 256;
    if (want > lbuf_cap) {
        uint8_t *p = bb_host_realloc(lbuf, want);
        if (!p)
            return false;
        lbuf = p;
        lbuf_cap = want;
    }
    return true;
}

/* BLUEBOX_JIT_X64_DUMP=path: each block lowered, its arm64 words and
 * x86 bytes (for reading the lowering's output beside its input). */
BB_HOST static FILE *dumpf;
BB_HOST static bool dump_tried;
static void dump(const uint32_t *code, uint32_t n, const uint8_t *x, uint32_t len)
{
    if (!dump_tried) {
        dump_tried = true;
        const char *path = getenv("BLUEBOX_JIT_X64_DUMP");
        if (path)
            dumpf = fopen(path, "w");
    }
    if (!dumpf)
        return;
    fprintf(dumpf, "block %u %u\n", n, len);
    for (uint32_t i = 0; i < n; i++)
        fprintf(dumpf, "%08X %u\n", code[i], loff[i]);
    for (uint32_t i = 0; i < len; i++)
        fprintf(dumpf, "%02X%s", x[i], i + 1 == len || i % 32 == 31 ? "\n" : "");
    fflush(dumpf);
}

const uint8_t *jit_x64_lower(jit_engine *e, const uint32_t *code, uint32_t n, uint32_t dead_at, uint32_t *len,
                             uint32_t *dead_off)
{
    features();
    g_jit_x64_why = NULL;
    if (!n || !grow(n)) {
        g_jit_x64_why = "no memory";
        return NULL;
    }
    low *L = &Lstate;
    L->x = (xb){ lbuf, 0, lbuf_cap, false };
    L->e = e;
    L->ir = code;
    L->n = n;
    L->off = loff;
    L->live = llive;
    L->target = ltarget;
    L->nfix = 0;
    L->why = NULL;
    L->saved = false;
    /* Branch targets and the flags each word's successors may read. */
    memset(ltarget, 0, n + 1);
    int32_t rel[1];
    for (uint32_t i = 0; i < n; i++) {
        int flow;
        word_info(code[i], &luse[i], &ldef[i], &flow, rel);
        int64_t t = (int64_t)i + rel[0];
        if ((flow == F_JUMP || flow == F_COND) && t >= 0 && t <= (int64_t)n)
            ltarget[t] = 1;
        if ((code[i] & 0x9F000000u) == 0x10000000u) { /* adr: where it points is entered too */
            int32_t imm = (int32_t)((((code[i] >> 5) & 0x7FFFF) << 2 | ((code[i] >> 29) & 3)) << 11) >> 11;
            int64_t a = (int64_t)i + imm / 4;
            if (a >= 0 && a <= (int64_t)n)
                ltarget[a] = 1;
        }
    }
    /* ldr q's literals (data in the code, which a branch goes around) */
    for (uint32_t i = 0; i < n; i++)
        if ((code[i] & 0xFF000000u) == 0x9C000000u) {
            int64_t a = (int64_t)i + ((int32_t)(code[i] << 8) >> 13);
            for (int64_t k = a; k >= 0 && k < a + 4 && k < (int64_t)n; k++)
                ltarget[k] |= 2;
        }
    ltarget[dead_at] = 1;
    memset(llive, 0, n + 1);
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t k = n; k-- > 0;) {
            int flow;
            uint8_t use, def;
            word_info(code[k], &use, &def, &flow, rel);
            uint8_t out = 0;
            int64_t t = (int64_t)k + rel[0];
            if (flow == F_NEXT || flow == F_COND)
                out |= k + 1 < n ? (uint8_t)(luse[k + 1] | (llive[k + 1] & ~ldef[k + 1])) : 0;
            if ((flow == F_JUMP || flow == F_COND) && t >= 0 && t < (int64_t)n)
                out |= (uint8_t)(luse[t] | (llive[t] & ~ldef[t]));
            if (out != llive[k]) {
                llive[k] = out;
                changed = true;
            }
        }
    }
    xb *b = &L->x;
again:
    for (uint32_t i = 0; i < n && !b->full; i++) {
        L->i = i;
        uint32_t w = code[i];
        /* The dead path and an exit's head (what chaining patches) start on
         * four bytes, as the engine's pointers to them are words. */
        if (ltarget[i] & 2) { /* a literal */
            loff[i] = b->n;
            continue;
        }
        if (ltarget[i]) {
            /* Code that jumps here has the flags in EFLAGS. */
            if (live_in(L, i))
                restore(L);
            L->saved = false;
        }
        if (i == dead_at || (w & 0x9F000000u) == 0x10000000u)
            nop_to(b, 4);
        loff[i] = b->n;
        bool first = i == 0;
        if (i + 1 < n && fuse_pair(L, w, code[i + 1]))
            loff[++i] = b->n;
        else if (!lower_word(L, w))
            break;
        if (ldef[L->i] == FALL)
            L->saved = false;
        if (first)
            while (b->n < 5) /* room for the jmp a dropped block's entry becomes */
                b1(b, 0x90);
    }
    loff[n] = b->n;
    if (b->full && !L->why && lbuf_cap < (1u << 22)) {
        /* (vector code can take many times the room of the rest) */
        uint8_t *p = bb_host_realloc(lbuf, 2 * lbuf_cap);
        if (p) {
            lbuf = p;
            lbuf_cap *= 2;
            L->x = (xb){ lbuf, 0, lbuf_cap, false };
            L->nfix = 0;
            L->saved = false;
            goto again;
        }
    }
    if (L->why || b->full) {
        g_jit_x64_why = L->why ? L->why : "too big";
        uint32_t w = L->i < n ? code[L->i] : 0;
        g_jit_x64_why_vec = L->why && ((w & 0x9E000000u) == 0x0E000000u || (w & 0xDF000000u) == 0x5E000000u ||
                                       (w & 0xFF000000u) == 0x9C000000u || (w & 0xFE800000u) == 0x3C800000u);
        return NULL;
    }
    for (uint32_t f = 0; f < L->nfix; f++) {
        int32_t d = (int32_t)loff[L->fix[f].to] - (int32_t)(L->fix[f].at + 4);
        memcpy(lbuf + L->fix[f].at, &d, 4);
    }
    *len = b->n;
    *dead_off = loff[dead_at];
    dump(code, n, lbuf, b->n);
    return lbuf;
}

void jit_x64_jump(void *at, const void *to)
{
    uint8_t *p = at;
    int32_t d = (int32_t)((const uint8_t *)to - (p + 5));
    p[0] = 0xE9;
    memcpy(p + 1, &d, 4);
}

/* ------------------------------------------------------------------ */
/* The engine's homes and routines */

static void set_homes(jit_engine *e)
{
    for (int v = 0; v < 32; v++) {
        e->x64_gp[v] = (home){ -1, R15, 8, CTX(x64_r) + 8 * v };
        e->x64_fp[v] = (home){ -1, R15, 16, CTX(x64_f) + 16 * v };
    }
    for (int i = 0; i < e->npins; i++) {
        const jit_pin *p = &e->pins[i];
        home h = { -1, R14, (uint8_t)(p->kind == JIT_PIN_W ? 4 : 8), p->off };
        if (p->kind == JIT_PIN_D)
            e->x64_fp[p->host] = h;
        else
            e->x64_gp[p->host] = h;
    }
    e->x64_gp[19] = (home){ R14, 0, 8, 0 };
    e->x64_gp[20] = (home){ R13, 0, 8, 0 };
    e->x64_gp[21] = (home){ R15, 0, 8, 0 };
    static const uint8_t dflt[] = { 0, 1, 2, 9, 10 };
    const uint8_t *hot = e->x64_nhot ? e->x64_hot : dflt;
    int nhot = e->x64_nhot ? e->x64_nhot : (int)sizeof dflt;
    int8_t callee[] = { RBX, RBP, R12 }, caller[] = { RSI, RDI, R8, R9, R10 };
    int ncallee = 0, ncaller = 0;
    for (int i = 0; i < nhot; i++) {
        int v = hot[i];
        if (v >= 31 || e->x64_gp[v].reg >= 0)
            continue;
        int r = -1;
        if (v >= 19 && v <= 30) {
            if (ncallee < 3)
                r = callee[ncallee++];
        } else if (ncaller < 5) {
            r = caller[ncaller++];
        } else if (ncallee < 3) {
            r = callee[ncallee++];
        }
        if (r >= 0)
            e->x64_gp[v] = (home){ (int8_t)r, 0, 8, 0 };
    }
    for (int v = 0; v < 6; v++)
        e->x64_fp[v] = (home){ (int8_t)v, 0, 8, 0 };
    for (int v = 16; v < 24; v++)
        e->x64_fp[v] = (home){ (int8_t)(v - 10), 0, 8, 0 };
    for (int k = 0; k < 16; k++) {
        uint64_t f = 2;
        if (k & 8) f |= 0x80;  /* N: SF */
        if (k & 4) f |= 0x40;  /* Z: ZF */
        if (!(k & 2)) f |= 1;  /* C: not CF */
        if (k & 1) f |= 0x800; /* V: OF */
        e->ctx.x64_nzcv[k] = f;
    }
    e->ctx.x64_vk[0][0] = 0x0607040502030001ull;
    e->ctx.x64_vk[0][1] = 0x0E0F0C0D0A0B0809ull;
    e->ctx.x64_vk[1][0] = 0x0405060700010203ull;
    e->ctx.x64_vk[1][1] = 0x0C0D0E0F08090A0Bull;
}

/* The pinned registers that have host registers, to or from the CPU
 * structure in r14. */
static void pins_move(xb *b, const jit_engine *e, bool ld)
{
    for (int i = 0; i < e->npins; i++) {
        const jit_pin *p = &e->pins[i];
        if (p->kind == JIT_PIN_D) {
            home h = e->x64_fp[p->host];
            if (h.reg >= 0)
                sse(b, 0xF2, 0, ld ? 0x10 : 0x11, h.reg, M(R14, p->off));
        } else {
            home h = e->x64_gp[p->host];
            if (h.reg >= 0) {
                int size = p->kind == JIT_PIN_W ? 4 : 8;
                if (ld)
                    load(b, size, h.reg, M(R14, p->off));
                else
                    store(b, size, h.reg, M(R14, p->off));
            }
        }
    }
}

static void home_load(xb *b, home h, int r)
{
    if (h.reg >= 0)
        mov_rr(b, true, r, h.reg);
    else
        load(b, h.size, r, M(h.base, h.disp));
}
static void home_store(xb *b, home h, int r)
{
    if (h.reg >= 0)
        mov_rr(b, true, h.reg, r);
    else
        store(b, h.size, r, M(h.base, h.disp));
}

static void *place(jit_engine *e, xb *b)
{
    if (b->full)
        return NULL;
    void *at = jit_code_alloc(&e->code, b->n);
    if (!at)
        return NULL;
    jit_code_write_begin(&e->code, at, b->n);
    memcpy(at, b->p, b->n);
    jit_code_write_end(&e->code, at, b->n);
    return at;
}

bool jit_x64_init(jit_engine *e)
{
    features();
    set_homes(e);
    uint8_t buf[4096];
    xb b = { buf, 0, sizeof buf, false };
    /* enter(cpu rdi, ctx rsi, budget rdx, entry rcx) -> the budget left */
    static const int8_t saved[] = { RBX, RBP, R12, R13, R14, R15 };
    for (int i = 0; i < 6; i++)
        push_r(&b, saved[i]);
    alu_imm(&b, true, SUB, R(RSP), 8);
    mov_rr(&b, true, R14, RDI);
    mov_rr(&b, true, R15, RSI);
    mov_rr(&b, true, R11, RCX);
    home_store(&b, e->x64_gp[22], RDX);
    load(&b, 8, RAX, M(R15, CTX(mem)));
    home_store(&b, e->x64_gp[20], RAX);
    load(&b, 8, RAX, M(R15, CTX(map)));
    home_store(&b, e->x64_gp[23], RAX);
    pins_move(&b, e, true);
    e1(&b, 0, 0, 0xFF, 4, R(R11)); /* jmp r11 */
    /* exit: x1 the stub to chain (or 0) */
    nop_to(&b, 16);
    uint32_t exit_at = b.n;
    home_load(&b, e->x64_gp[1], RAX);
    store(&b, 8, RAX, M(R15, CTX(last_stub)));
    pins_move(&b, e, false);
    home_load(&b, e->x64_gp[22], RAX);
    alu_imm(&b, true, ADD, R(RSP), 8);
    for (int i = 5; i >= 0; i--)
        pop_r(&b, saved[i]);
    b1(&b, 0xC3);
    /* sync: call the helper in x16 with x0-x5 as its arguments, the pinned
     * registers in the structure meanwhile; the result in x0.  The flags
     * are kept (a routine around a device load relies on it). */
    nop_to(&b, 16);
    uint32_t sync_at = b.n;
    b1(&b, 0x9C);
    pins_move(&b, e, false);
    home_load(&b, e->x64_gp[16], RAX);
    for (int v = 0; v < 6; v++)
        push_rm(&b, hm(e->x64_gp[v]));
    static const int8_t args[] = { RDI, RSI, RDX, RCX, R8, R9 };
    for (int v = 5; v >= 0; v--)
        pop_r(&b, args[v]);
    e1(&b, 0, 0, 0xFF, 2, R(RAX)); /* call rax */
    home_store(&b, e->x64_gp[0], RAX);
    pins_move(&b, e, true);
    b1(&b, 0x9D);
    b1(&b, 0xC3);
    uint8_t *at = place(e, &b);
    if (!at)
        return false;
    e->enter = (uint64_t (*)(void *, jit_ctx *, int64_t, uint32_t *))(void *)at;
    e->ctx.exit = at + exit_at;
    e->ctx.sync = at + sync_at;
    return true;
}

void *jit_x64_keeping_call(jit_engine *e, int h, bool swap01)
{
    uint8_t buf[512];
    xb b = { buf, 0, sizeof buf, false };
    int8_t kept[24];
    rm keptm[24];
    int nk = 0;
    for (int v = 1; v < 18; v++) {
        home hv = e->x64_gp[v];
        bool caller_saved = hv.reg >= 0 && hv.reg != RBX && hv.reg != RBP && hv.reg < R12;
        if (caller_saved || (hv.reg < 0 && (v == 1 || v == 16))) {
            kept[nk] = hv.reg;
            keptm[nk++] = hm(hv);
        }
    }
    b1(&b, 0x9C);
    for (int i = 0; i < nk; i++)
        push_rm(&b, keptm[i]);
    if (nk & 1)
        alu_imm(&b, true, SUB, R(RSP), 8);
    if (swap01) {
        home_load(&b, e->x64_gp[0], RAX);
        home_load(&b, e->x64_gp[1], RCX);
        home_store(&b, e->x64_gp[0], RCX);
        home_store(&b, e->x64_gp[1], RAX);
    }
    load(&b, 8, R11, M(R15, CTX(helper) + 8 * h));
    home_store(&b, e->x64_gp[16], R11);
    e1(&b, 0, 0, 0xFF, 2, M(R15, CTX(sync)));
    if (nk & 1)
        alu_imm(&b, true, ADD, R(RSP), 8);
    for (int i = nk; i-- > 0;) {
        if (kept[i] >= 0)
            pop_r(&b, kept[i]);
        else
            e1(&b, 0, 0, 0x8F, 0, keptm[i]); /* pop [m] */
    }
    b1(&b, 0x9D);
    b1(&b, 0xC3);
    return place(e, &b);
}

#endif
