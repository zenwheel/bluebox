/*
 * The x86-64 back end's vectors (included by jit_x64.c): the NEON the
 * PowerPC translator emits for AltiVec (ppc_jit_vec.h) lowered to SSE2,
 * with SSSE3's and SSE4.1's shorter forms where the processor has them
 * (jit_x64_level; BLUEBOX_JIT_X64_OFF=ssse3 or sse4 tries the others),
 * FMA3 for the fused multiply-add (else it is made exact in doubles) and
 * AVX2 for shifts of words by a count in each.
 *
 * Each instruction is lowered as arm64 has it, bit for bit, but for which
 * NaN a floating-point operation returns: x86's choice of NaN differs
 * (the first operand's, or a negative default NaN; maxps and minps return
 * the second operand when either is a NaN), and the translator sets every
 * lane that has a NaN to the interpreter's after each such instruction
 * (fp_result), so only "a NaN or not" has to hold, and it does.  The
 * default MXCSR is assumed, as FPCR is on arm64: round to nearest, no
 * flushing of denormals.
 *
 * Registers: q0-q5 live in xmm0-xmm5 (d0-d5's homes), the others in 16
 * bytes of the context (x64_f, aligned for SSE's memory operands); a
 * pinned d register (8 bytes in the CPU structure) has no q form, and the
 * block is then the interpreter's.  An instruction works in xmm14 and
 * xmm15, and in more registers borrowed from arm64 registers it doesn't
 * name, kept in ctx.x64_vkeep while it runs.  No x86 flags change.
 *
 * What is lowered: the loads and stores of q registers (unsigned offset,
 * register offset, a literal); three registers of the same size (integer
 * add and subtract, plain and saturating, halving add, maximum and
 * minimum, compares, shifts by register, multiply and multiply-add,
 * pairwise add, the logical ones; floating-point add, subtract, multiply,
 * divide, maximum, minimum, fused multiply-add and compares); long
 * multiplies; two-register ones (byte reversal, pairwise add long, not,
 * negate, narrowing plain and saturating, conversions between sizes,
 * rounding to an integer, to and from integers, negate, absolute value,
 * square root); umaxv and uminv; shifts by an immediate, lengthening,
 * fixed-point conversions; the immediates (movi, mvni, orr, bic, fmov);
 * zip, uzp, ext, tbl; dup and ins; scalar addp and sqxtn.  Anything else
 * fails the block (and ppc_jit.c makes it again with its vector
 * instructions left to the interpreter).
 */

/* ------------------------------------------------------------------ */
/* Encodings */

/* 66 0F op (the integer forms), 0F op (the single-precision ones) */
static void p66(low *L, unsigned op, int x, rm m) { sse(&L->x, 0x66, 0, op, x, m); }
static void p0f(low *L, unsigned op, int x, rm m) { sse(&L->x, 0, 0, op, x, m); }
/* 66 0F 38 op (SSSE3, SSE4.1) */
static void p38(low *L, unsigned op, int x, rm m)
{
    uint8_t o[3] = { 0x0F, 0x38, (uint8_t)op };
    enc(&L->x, 0x66, 0, o, 3, x, m);
}
/* 66 0F 3A op ib */
static void p3a(low *L, unsigned op, int x, rm m, unsigned imm)
{
    uint8_t o[3] = { 0x0F, 0x3A, (uint8_t)op };
    enc(&L->x, 0x66, 0, o, 3, x, m);
    b1(&L->x, imm & 0xFF);
}
/* pfx 0F op ib (pshufd 66 70, pshuflw F2 70, pshufhw F3 70, shufps 0F C6, cmpps) */
static void pib(low *L, int pfx, unsigned op, int x, rm m, unsigned imm)
{
    sse(&L->x, pfx, 0, op, x, m);
    b1(&L->x, imm & 0xFF);
}
/* Shifts by an immediate: 66 0F grp /ext ib (grp 71 words, 72 doublewords,
 * 73 quadwords; ext 2 logical right, 4 arithmetic, 6 left, and for 73,
 * 3 and 7 the whole register by bytes). */
static void psh(low *L, unsigned grp, int ext, int x, unsigned n)
{
    sse(&L->x, 0x66, 0, grp, ext, R(x));
    b1(&L->x, n & 0xFF);
}

/* VEX.128.66.0F38.W0 op: x = op(v, m) (AVX2's shifts, FMA3) */
static void vex38(low *L, unsigned op, int x, int v, rm m)
{
    xb *b = &L->x;
    int rbit = !(x & 8), xbit = !(m.mem && m.index >= 0 && (m.index & 8));
    int bbit = !(m.mem ? (m.base >= 0 && (m.base & 8)) : (m.reg & 8));
    b1(b, 0xC4);
    b1(b, (unsigned)(rbit << 7 | xbit << 6 | bbit << 5 | 0x02));
    b1(b, (unsigned)((~v & 15) << 3) | 0x01);
    b1(b, op);
    modrm(b, x, m);
}

enum {
    PAND = 0xDB, PANDN = 0xDF, POR = 0xEB, PXOR = 0xEF, PUNPCKLBW = 0x60, PUNPCKLWD = 0x61, PUNPCKLDQ = 0x62,
    PUNPCKLQDQ = 0x6C, PUNPCKHBW = 0x68, PUNPCKHWD = 0x69, PUNPCKHDQ = 0x6A, PUNPCKHQDQ = 0x6D, PACKSSWB = 0x63,
    PACKUSWB = 0x67, PACKSSDW = 0x6B, PMULLW = 0xD5, PMULHW = 0xE5, PMULHUW = 0xE4, PMULUDQ = 0xF4, PMADDWD = 0xF5,
    MOVDQA = 0x6F, MOVDQA_ST = 0x7F
};
static const uint8_t o_add[4] = { 0xFC, 0xFD, 0xFE, 0xD4 }, o_sub[4] = { 0xF8, 0xF9, 0xFA, 0xFB };
static const uint8_t o_cmpeq[3] = { 0x74, 0x75, 0x76 }, o_cmpgt[3] = { 0x64, 0x65, 0x66 };
static const uint32_t sign_bias[3] = { 0x80808080u, 0x80008000u, 0x80000000u };

/* ------------------------------------------------------------------ */
/* Registers */

/* Whether arm64 register v has a 16-byte home. */
static bool qok(low *L, int v)
{
    home h = fph(L, v);
    return h.reg >= 0 || h.size == 16 || fail(L, "a vector register without a 16-byte home");
}
static rm vq(low *L, int v) { return hm(fph(L, v)); }
static void vused(low *L, int v)
{
    if (fph(L, v).reg >= 0)
        L->vused |= (uint16_t)(1u << fph(L, v).reg);
}

/* A temporary: xmm15, xmm14, one borrowed already, then one more borrowed. */
static int vtmp(low *L)
{
    for (int x = 15; x >= 14; x--)
        if (!(L->vtaken & (1u << x))) {
            L->vtaken |= (uint16_t)(1u << x);
            return x;
        }
    for (int i = 0; i < L->nkept; i++)
        if (!(L->vtaken & (1u << L->kept[i]))) {
            L->vtaken |= (uint16_t)(1u << L->kept[i]);
            return L->kept[i];
        }
    for (int x = 13; x >= 0; x--)
        if (!((L->vused | L->vtaken) & (1u << x))) {
            if (L->nkept == 8)
                break;
            L->vtaken |= (uint16_t)(1u << x);
            sse(&L->x, 0x66, 0, MOVDQA_ST, x, M(R15, CTX(x64_vkeep) + 16 * L->nkept));
            L->kept[L->nkept++] = (int8_t)x;
            return x;
        }
    fail(L, "too many vector temporaries");
    return XS;
}
static void vfree(low *L, int x) { L->vtaken &= (uint16_t)~(1u << x); }
/* The borrowed registers given back. */
static void vdone(low *L)
{
    while (L->nkept) {
        L->nkept--;
        sse(&L->x, 0x66, 0, MOVDQA, L->kept[L->nkept], M(R15, CTX(x64_vkeep) + 16 * L->nkept));
    }
    L->vtaken = L->vused = 0;
}

/* x = m (movdqa; nothing if they are one). */
static void vmova(low *L, int x, rm m)
{
    if (!m.mem && m.reg == x)
        return;
    sse(&L->x, 0x66, 0, MOVDQA, x, m);
}
/* A temporary holding v. */
static int vcp(low *L, int v)
{
    int x = vtmp(L);
    vmova(L, x, vq(L, v));
    return x;
}
/* A register holding v: its home, or a temporary. */
static int vin(low *L, int v)
{
    home h = fph(L, v);
    return h.reg >= 0 ? h.reg : vcp(L, v);
}
/* A temporary holding register x. */
static int vdup(low *L, int x)
{
    int t = vtmp(L);
    vmova(L, t, R(x));
    return t;
}
/* x into v. */
static void vout(low *L, int v, int x)
{
    home h = fph(L, v);
    if (h.reg >= 0)
        vmova(L, h.reg, R(x));
    else
        sse(&L->x, 0x66, 0, MOVDQA_ST, x, M(h.base, h.disp));
}

/* Constants: a word in every word, a doubleword in each half. */
static void vconst32(low *L, int x, uint32_t v)
{
    if (v == 0) {
        p66(L, PXOR, x, R(x));
    } else if (v == 0xFFFFFFFFu) {
        p66(L, 0x76, x, R(x)); /* pcmpeqd */
    } else {
        mov_imm(&L->x, R11, v);
        movd_xg(&L->x, x, R11);
        pib(L, 0x66, 0x70, x, R(x), 0);
    }
}
static void vconst64(low *L, int x, uint64_t v)
{
    if (v == (v & 0xFFFFFFFFu) * 0x100000001ull) {
        vconst32(L, x, (uint32_t)v);
        return;
    }
    mov_imm(&L->x, R11, v);
    movq_xg(&L->x, x, R11);
    p66(L, PUNPCKLQDQ, x, R(x));
}
static int vk32(low *L, uint32_t v)
{
    int x = vtmp(L);
    vconst32(L, x, v);
    return x;
}
static uint32_t rep(unsigned size, uint32_t v)
{
    return size == 0 ? (v & 0xFF) * 0x01010101u : size == 1 ? (v & 0xFFFF) * 0x00010001u : v;
}

/* x = mask ? x : y (mask is lost). */
static void vsel(low *L, int mask, int x, rm y)
{
    p66(L, PAND, x, R(mask));
    p66(L, PANDN, mask, y);
    p66(L, POR, x, R(mask));
}

/* ---- integer helpers on elements of 8 << size bits ---- */

/* x = x > y, signed (or unsigned) */
static void vcmpgt(low *L, unsigned size, bool sgn, int x, rm y)
{
    if (sgn) {
        p66(L, o_cmpgt[size], x, y);
        return;
    }
    int k = vk32(L, sign_bias[size]), t = vtmp(L);
    vmova(L, t, y);
    p66(L, PXOR, t, R(k));
    p66(L, PXOR, x, R(k));
    p66(L, o_cmpgt[size], x, R(t));
    vfree(L, k);
    vfree(L, t);
}

static void vnot(low *L, int x)
{
    int k = vk32(L, 0xFFFFFFFFu);
    p66(L, PXOR, x, R(k));
    vfree(L, k);
}

/* x = max or min of x and y */
static void vminmax(low *L, unsigned size, bool sgn, bool max, int x, rm y)
{
    if (size == 0 && !sgn) {
        p66(L, max ? 0xDE : 0xDA, x, y); /* pmaxub, pminub */
        return;
    }
    if (size == 1 && sgn) {
        p66(L, max ? 0xEE : 0xEA, x, y); /* pmaxsw, pminsw */
        return;
    }
    if (have_sse41) { /* pmaxsb pmaxuw pmaxsd pmaxud, pminsb ... */
        static const uint8_t omax[2][3] = { { 0, 0x3E, 0x3F }, { 0x3C, 0, 0x3D } }, omin[2][3] = { { 0, 0x3A, 0x3B }, { 0x38, 0, 0x39 } };
        p38(L, max ? omax[sgn][size] : omin[sgn][size], x, y);
        return;
    }
    if (size == 1) { /* unsigned words: biased into pmaxsw's */
        int k = vk32(L, 0x80008000u), t = vtmp(L);
        vmova(L, t, y);
        p66(L, PXOR, t, R(k));
        p66(L, PXOR, x, R(k));
        p66(L, max ? 0xEE : 0xEA, x, R(t));
        p66(L, PXOR, x, R(k));
        vfree(L, k);
        vfree(L, t);
        return;
    }
    int m = vdup(L, x);
    vcmpgt(L, size, sgn, m, y); /* x > y */
    if (max) {
        vsel(L, m, x, y);
    } else {
        int t = vtmp(L);
        vmova(L, t, y);
        vsel(L, m, t, R(x));
        vmova(L, x, R(t));
        vfree(L, t);
    }
    vfree(L, m);
}

/* Shifts by an immediate n (0 to the element's bits). */
static void vshl_imm(low *L, unsigned size, int x, unsigned n)
{
    if (n == 0)
        return;
    if (n >= 8u << size) {
        p66(L, PXOR, x, R(x));
        return;
    }
    if (size == 0) {
        psh(L, 0x71, 6, x, n);
        int k = vk32(L, rep(0, 0xFFu << n));
        p66(L, PAND, x, R(k));
        vfree(L, k);
    } else {
        psh(L, 0x70 + size, 6, x, n);
    }
}
static void vshr_imm(low *L, unsigned size, bool sgn, int x, unsigned n)
{
    unsigned bits = 8u << size;
    if (n == 0)
        return;
    if (!sgn && n >= bits) {
        p66(L, PXOR, x, R(x));
        return;
    }
    if (sgn && n >= bits)
        n = bits - 1;
    switch (size) {
    case 0: {
        /* bytes: words shifted and masked; signed, (x ^ 0x80) >> n - (0x80 >> n) */
        int k = vtmp(L);
        if (sgn) {
            vconst32(L, k, 0x80808080u);
            p66(L, PXOR, x, R(k));
        }
        psh(L, 0x71, 2, x, n);
        vconst32(L, k, rep(0, 0xFFu >> n));
        p66(L, PAND, x, R(k));
        if (sgn) {
            vconst32(L, k, rep(0, 0x80u >> n));
            p66(L, o_sub[0], x, R(k));
        }
        vfree(L, k);
        break;
    }
    case 1: case 2:
        psh(L, 0x70 + size, sgn ? 4 : 2, x, n);
        break;
    default:
        if (!sgn) {
            psh(L, 0x73, 2, x, n);
        } else { /* quadwords: the sign shifted in from a copy of the high words' */
            int t = vtmp(L);
            pib(L, 0x66, 0x70, t, R(x), 0xF5);
            psh(L, 0x72, 4, t, 31);
            psh(L, 0x73, 2, x, n);
            if (n < 64) {
                psh(L, 0x73, 6, t, 64 - n);
                p66(L, POR, x, R(t));
            } else {
                vmova(L, x, R(t));
            }
            vfree(L, t);
        }
        break;
    }
}

/* sxtl, uxtl: the low (or high) half of x's elements of `size` made twice
 * as wide, into x. */
static void vextend(low *L, unsigned size, bool sgn, bool high, int x)
{
    if (high)
        p66(L, PUNPCKHQDQ, x, R(x));
    if (have_sse41) {
        static const uint8_t o[2][3] = { { 0x30, 0x33, 0x35 }, { 0x20, 0x23, 0x25 } }; /* pmovzx, pmovsx bw wd dq */
        p38(L, o[sgn][size], x, R(x));
        return;
    }
    static const uint8_t lo[3] = { PUNPCKLBW, PUNPCKLWD, PUNPCKLDQ };
    if (size < 2) {
        if (sgn) {
            p66(L, lo[size], x, R(x));
            psh(L, 0x71 + size, 4, x, 8u << size);
        } else {
            int z = vk32(L, 0);
            p66(L, lo[size], x, R(z));
            vfree(L, z);
        }
        return;
    }
    int s = vtmp(L);
    if (sgn) {
        vmova(L, s, R(x));
        psh(L, 0x72, 4, s, 31);
    } else {
        p66(L, PXOR, s, R(s));
    }
    p66(L, PUNPCKLDQ, x, R(s));
    vfree(L, s);
}

/* ------------------------------------------------------------------ */
/* Loads and stores */

static bool lower_ldst_q(low *L, int rt, rm m, bool ld)
{
    xb *b = &L->x;
    if (!have_vec)
        return fail(L, "vectors off");
    if (!qok(L, rt))
        return false;
    home h = fph(L, rt);
    if (ld) {
        int x = h.reg >= 0 ? h.reg : XS;
        sse(b, 0xF3, 0, 0x6F, x, m); /* movdqu */
        if (h.reg < 0)
            sse(b, 0x66, 0, MOVDQA_ST, XS, M(h.base, h.disp));
    } else {
        int x = h.reg;
        if (x < 0) {
            sse(b, 0x66, 0, MOVDQA, XS, M(h.base, h.disp));
            x = XS;
        }
        sse(b, 0xF3, 0, 0x7F, x, m);
    }
    return true;
}

/* ldr q, literal: the 16 bytes are in the block (jit_x64_lower leaves them
 * out of the code). */
static bool lower_ldr_lit(low *L, uint32_t w)
{
    int64_t at = (int64_t)L->i + ((int32_t)(w << 8) >> 13);
    int t = w & 31;
    if (at < 0 || at + 4 > (int64_t)L->n || !qok(L, t))
        return fail(L, "a literal out of the block");
    const uint32_t *p = L->ir + at;
    int x = vtmp(L), y = vtmp(L);
    mov_imm(&L->x, R11, (uint64_t)p[1] << 32 | p[0]);
    movq_xg(&L->x, x, R11);
    mov_imm(&L->x, R11, (uint64_t)p[3] << 32 | p[2]);
    movq_xg(&L->x, y, R11);
    p66(L, PUNPCKLQDQ, x, R(y));
    vout(L, t, x);
    return true;
}

/* ------------------------------------------------------------------ */
/* Three registers of the same size */

/* Saturating add or subtract of words (SSE has them for bytes and
 * halfwords only). */
static void vqaddsub32(low *L, bool u, bool sub, int x, rm y)
{
    int a = vdup(L, x);
    if (u && have_sse41) {
        /* a + min(b, ~a); max(a, b) - b */
        int t = vtmp(L);
        vmova(L, t, y);
        if (!sub) {
            vnot(L, x);
            p38(L, 0x3B, x, R(t)); /* pminud: min(~a, b) */
            p66(L, o_add[2], x, R(a));
        } else {
            p38(L, 0x3F, x, R(t)); /* pmaxud */
            p66(L, o_sub[2], x, R(t));
        }
        vfree(L, t);
        vfree(L, a);
        return;
    }
    p66(L, sub ? o_sub[2] : o_add[2], x, y); /* the modular result */
    if (u) {
        /* add: carry where the sum < a (ones); subtract: borrow where b > a (zeros) */
        int m = vtmp(L);
        if (!sub) {
            vmova(L, m, R(a));
            vcmpgt(L, 2, false, m, R(x));
            p66(L, POR, x, R(m));
        } else {
            vmova(L, m, y);
            vcmpgt(L, 2, false, m, R(a));
            p66(L, PANDN, m, R(x));
            vmova(L, x, R(m));
        }
        vfree(L, m);
    } else {
        /* overflow: add, (a ^ s) & (b ^ s); subtract, (a ^ b) & (a ^ s);
         * then a's sign ^ 0x7FFFFFFF */
        int m = vtmp(L), t = vtmp(L);
        vmova(L, m, R(a));
        p66(L, PXOR, m, R(x));
        vmova(L, t, y);
        p66(L, PXOR, t, R(sub ? a : x));
        p66(L, PAND, m, R(t));
        psh(L, 0x72, 4, m, 31);
        vmova(L, t, R(a));
        psh(L, 0x72, 4, t, 31);
        int k = vk32(L, 0x7FFFFFFFu);
        p66(L, PXOR, t, R(k));
        vfree(L, k);
        vsel(L, m, t, R(x));
        vmova(L, x, R(t));
        vfree(L, m);
        vfree(L, t);
    }
    vfree(L, a);
}

/* sshl, ushl: each element of x by the signed low byte of y's: left when
 * positive, right when negative, past the element's width all shifted out
 * (sshl's right: copies of the sign).  The shift is made of shifts by each
 * bit of the count, chosen per element. */
static void vshift_var(low *L, unsigned size, bool sgn, int x, rm y)
{
    unsigned bits = 8u << size, steps = 3 + size;
    if (size == 2 && have_avx2) {
        /* vpsllvd and vpsrlvd shift out what is past 31 (and a negative
         * count is past it), vpsravd copies the sign */
        int n = vtmp(L), k = vtmp(L), r = vtmp(L);
        vmova(L, n, y);
        psh(L, 0x72, 6, n, 24);
        psh(L, 0x72, 4, n, 24);
        p66(L, PXOR, k, R(k));
        p66(L, o_sub[2], k, R(n)); /* -n */
        vex38(L, sgn ? 0x46 : 0x45, r, x, R(k)); /* right by -n */
        vex38(L, 0x47, x, x, R(n));             /* left by n */
        if (sgn) {
            p66(L, PXOR, k, R(k));
            p66(L, o_cmpgt[2], k, R(n)); /* n < 0 */
            vsel(L, k, r, R(x));
            vmova(L, x, R(r));
        } else {
            p66(L, POR, x, R(r));
        }
        vfree(L, n);
        vfree(L, k);
        vfree(L, r);
        return;
    }
    int n = vtmp(L), a = vdup(L, x), r = vtmp(L), m = vtmp(L), t = vtmp(L);
    vmova(L, n, y);
    if (size)
        for (int g = 6; g >= 4; g -= 2) /* the low byte, sign-extended */
            psh(L, 0x70 + size, g, n, bits - 8);
    for (int dir = 0; dir < 2; dir++) {
        /* dir 0: x (left by n); dir 1: r (right by -n) */
        int out = dir ? r : x, cnt = m;
        if (dir) {
            vmova(L, r, R(a));
            p66(L, PXOR, cnt, R(cnt));
            p66(L, o_sub[size], cnt, R(n));
        } else {
            vmova(L, cnt, R(n));
        }
        int c = vtmp(L);
        for (unsigned k = 0; k < steps; k++) {
            /* t: out shifted by 2^k; c: where bit k of the count is set */
            vmova(L, t, R(out));
            if (dir)
                vshr_imm(L, size, sgn, t, 1u << k);
            else
                vshl_imm(L, size, t, 1u << k);
            vmova(L, c, R(cnt));
            if (size == 0) {
                psh(L, 0x71, 6, c, 7 - k);
                int z = vk32(L, 0);
                p66(L, o_cmpgt[0], z, R(c));
                vmova(L, c, R(z));
                vfree(L, z);
            } else {
                psh(L, 0x70 + size, 6, c, bits - 1 - k);
                psh(L, 0x70 + size, 4, c, bits - 1);
            }
            vsel(L, c, t, R(out));
            vmova(L, out, R(t));
        }
        /* counts past the width */
        if (!dir) {
            vconst32(L, c, rep(size, bits - 1));
            vmova(L, t, R(n));
            p66(L, o_cmpgt[size], t, R(c)); /* n > bits - 1 */
            p66(L, PANDN, t, R(x));
            vmova(L, x, R(t));
        } else {
            vconst32(L, c, rep(size, 1 - bits));
            p66(L, o_cmpgt[size], c, R(n)); /* n < 1 - bits */
            if (sgn) {
                vmova(L, t, R(a));
                vshr_imm(L, size, true, t, bits - 1);
                vsel(L, c, t, R(r));
                vmova(L, r, R(t));
            } else {
                p66(L, PANDN, c, R(r));
                vmova(L, r, R(c));
            }
        }
        vfree(L, c);
    }
    /* negative counts take the right shift */
    p66(L, PXOR, m, R(m));
    p66(L, o_cmpgt[size], m, R(n));
    vsel(L, m, r, R(x));
    vmova(L, x, R(r));
    vfree(L, n);
    vfree(L, a);
    vfree(L, r);
    vfree(L, m);
    vfree(L, t);
}

/* x = x * y, elements of `size` (the low half of each product) */
static void vmul(low *L, unsigned size, int x, rm y)
{
    if (size == 1) {
        p66(L, PMULLW, x, y);
    } else if (size == 2 && have_sse41) {
        p38(L, 0x40, x, y); /* pmulld */
    } else if (size == 2) {
        /* the even words' products, then the odd ones', interleaved */
        int t = vtmp(L), u = vtmp(L);
        pib(L, 0x66, 0x70, t, R(x), 0xF5);
        vmova(L, u, y);
        pib(L, 0x66, 0x70, u, R(u), 0xF5);
        p66(L, PMULUDQ, t, R(u));
        p66(L, PMULUDQ, x, y);
        pib(L, 0x66, 0x70, x, R(x), 0x08);
        pib(L, 0x66, 0x70, t, R(t), 0x08);
        p66(L, PUNPCKLDQ, x, R(t));
        vfree(L, t);
        vfree(L, u);
    } else {
        /* bytes: the even ones' products in the words' low bytes, the odd
         * ones' in their high bytes */
        int t = vdup(L, x), u = vtmp(L), k = vk32(L, 0x00FF00FFu);
        vmova(L, u, y);
        p66(L, PMULLW, x, R(u));
        p66(L, PAND, x, R(k));
        psh(L, 0x71, 2, t, 8);
        psh(L, 0x71, 2, u, 8);
        p66(L, PMULLW, t, R(u));
        psh(L, 0x71, 6, t, 8);
        p66(L, POR, x, R(t));
        vfree(L, t);
        vfree(L, u);
        vfree(L, k);
    }
}

/* The fused multiply-add x += n * m of singles, rounded once: FMA3's, or
 * in doubles (the product exact) with the sum rounded to odd, which then
 * rounds to single as the fused one would. */
static void vfmla(low *L, int x, int n, rm m)
{
    if (have_fma) {
        vex38(L, 0xB8, x, n, m); /* vfmadd231ps x, n, m */
        return;
    }
    int res = vtmp(L), cm = vtmp(L);
    vmova(L, cm, m);
    for (int half = 0; half < 2; half++) {
        int A = vtmp(L), C = vtmp(L), S = vtmp(L), P = vtmp(L), T = vtmp(L), E = vtmp(L);
        /* A, C, S: n, m and x's two singles as doubles */
        vmova(L, A, R(n));
        vmova(L, C, R(cm));
        vmova(L, S, R(x));
        if (half) {
            p0f(L, 0x12, A, R(A)); /* movhlps */
            p0f(L, 0x12, C, R(C));
            p0f(L, 0x12, S, R(S));
        }
        p0f(L, 0x5A, A, R(A)); /* cvtps2pd */
        p0f(L, 0x5A, C, R(C));
        p0f(L, 0x5A, S, R(S));
        p66(L, 0x59, A, R(C)); /* P = A*C (mulpd), exact */
        vmova(L, P, R(A));
        vmova(L, E, R(S));     /* E = B */
        p66(L, 0x58, S, R(P)); /* S = P + B */
        /* the sum's error, exactly (two-sum): (P - (S - bb)) + (B - bb), bb = S - P */
        vmova(L, T, R(S));
        p66(L, 0x5C, T, R(P)); /* bb */
        vmova(L, C, R(S));
        p66(L, 0x5C, C, R(T)); /* S - bb */
        p66(L, 0x5C, P, R(C)); /* P - (S - bb) */
        p66(L, 0x5C, E, R(T)); /* B - bb */
        p66(L, 0x58, E, R(P)); /* the error (a NaN for infinities and NaNs) */
        /* where it isn't zero (nor a NaN) and S is even: S one step toward it */
        vmova(L, T, R(E));
        vconst32(L, C, 0);
        pib(L, 0x66, 0xC2, T, R(C), 1); /* err < 0 */
        pib(L, 0x66, 0xC2, C, R(E), 1); /* 0 < err */
        p66(L, POR, T, R(C));
        vconst64(L, C, 1);
        vmova(L, A, R(S));
        p66(L, PAND, A, R(C));
        vconst32(L, P, 0);
        p66(L, 0x76, A, R(P));            /* the low word's bit clear */
        pib(L, 0x66, 0x70, A, R(A), 0xA0); /* (as the quadword's mask) */
        p66(L, PAND, T, R(A));
        p66(L, PXOR, E, R(S));             /* the signs differ: down, else up */
        pib(L, 0x66, 0x70, E, R(E), 0xF5);
        psh(L, 0x72, 4, E, 31);
        p66(L, POR, E, R(C));
        p66(L, PAND, E, R(T));
        p66(L, o_add[3], S, R(E));
        p66(L, 0x5A, S, R(S)); /* cvtpd2ps */
        if (half)
            p0f(L, 0x16, res, R(S)); /* movlhps */
        else
            vmova(L, res, R(S));
        vfree(L, A);
        vfree(L, C);
        vfree(L, S);
        vfree(L, P);
        vfree(L, T);
        vfree(L, E);
    }
    vmova(L, x, R(res));
    vfree(L, res);
    vfree(L, cm);
}

static bool lower_n3(low *L, uint32_t w)
{
    int d = w & 31, n = (w >> 5) & 31, m = (w >> 16) & 31;
    unsigned u = (w >> 29) & 1, size = (w >> 22) & 3, opc = (w >> 11) & 31;
    if (!((w >> 30) & 1))
        return fail(L, "a 64-bit vector operation");
    rm M_ = vq(L, m);
    int x;
    if (opc >= 0x18) { /* floating point: size is a:sz */
        bool a = size >> 1, dbl = size & 1;
        int pfx = dbl ? 0x66 : 0;
        x = vcp(L, n);
        switch (u << 6 | a << 5 | opc) {
        case 0x1A: case 0x3A: /* fadd, fsub */
            sse(&L->x, pfx, 0, a ? 0x5C : 0x58, x, M_);
            break;
        case 0x5B: /* fmul */
            sse(&L->x, pfx, 0, 0x59, x, M_);
            break;
        case 0x5F: /* fdiv */
            sse(&L->x, pfx, 0, 0x5E, x, M_);
            break;
        case 0x1E: case 0x3E: { /* fmax, fmin: +0 over -0 (and -0 under +0), a NaN if either is */
            unsigned op = a ? 0x5D : 0x5F;
            int t = vcp(L, m);
            sse(&L->x, pfx, 0, op, x, M_);
            sse(&L->x, pfx, 0, op, t, vq(L, n));
            p66(L, a ? POR : PAND, x, R(t));
            vmova(L, t, vq(L, n));
            pib(L, pfx, 0xC2, t, M_, 3); /* unordered */
            p66(L, POR, x, R(t));
            vfree(L, t);
            break;
        }
        case 0x19: case 0x39: { /* fmla, fmls */
            if (dbl)
                return fail(L, "fmla .2d");
            int nn = x; /* n, negated for fmls */
            if (a) {
                int k = vk32(L, 0x80000000u);
                p66(L, PXOR, nn, R(k));
                vfree(L, k);
            }
            x = vcp(L, d);
            vfmla(L, x, nn, M_);
            break;
        }
        case 0x1C: case 0x5C: case 0x7C: /* fcmeq; fcmge, fcmgt: m <= n, m < n */
            if (u) {
                vmova(L, x, M_);
                pib(L, pfx, 0xC2, x, vq(L, n), a ? 1 : 2);
            } else {
                pib(L, pfx, 0xC2, x, M_, 0);
            }
            break;
        default:
            return fail(L, "a floating-point vector operation");
        }
        vout(L, d, x);
        return true;
    }
    if (size == 3 && opc != 0x10 && opc != 0x03 && opc != 0x17)
        return fail(L, "a vector operation on doublewords");
    if (opc == 0x03 && !u && size == 2 && n == m) { /* mov (orr of one register) */
        x = vin(L, n);
        vout(L, d, x);
        return true;
    }
    x = vcp(L, n);
    switch (opc) {
    case 0x10: /* add, sub */
        p66(L, u ? o_sub[size] : o_add[size], x, M_);
        break;
    case 0x01: case 0x05: /* [su]qadd, [su]qsub */
        if (size == 2) {
            vqaddsub32(L, u, opc == 0x05, x, M_);
        } else {
            static const uint8_t o[2][2][2] = { { { 0xEC, 0xED }, { 0xDC, 0xDD } }, { { 0xE8, 0xE9 }, { 0xD8, 0xD9 } } };
            p66(L, o[opc == 0x05][u][size], x, M_);
        }
        break;
    case 0x02: /* [su]rhadd */
        if (size < 2) {
            int k = -1;
            if (!u) { /* signed: biased into pavg's unsigned */
                k = vk32(L, sign_bias[size]);
                p66(L, PXOR, x, R(k));
            }
            int t = vcp(L, m);
            if (!u)
                p66(L, PXOR, t, R(k));
            p66(L, size ? 0xE3 : 0xE0, x, R(t)); /* pavgw, pavgb */
            if (!u) {
                p66(L, PXOR, x, R(k));
                vfree(L, k);
            }
            vfree(L, t);
        } else { /* (a | b) - ((a ^ b) >> 1) */
            int t = vdup(L, x);
            p66(L, PXOR, t, M_);
            psh(L, 0x72, u ? 2 : 4, t, 1);
            p66(L, POR, x, M_);
            p66(L, o_sub[2], x, R(t));
            vfree(L, t);
        }
        break;
    case 0x0C: case 0x0D: /* max, min */
        vminmax(L, size, !u, opc == 0x0C, x, M_);
        break;
    case 0x06: /* cmgt, cmhi */
        vcmpgt(L, size, !u, x, M_);
        break;
    case 0x07: /* cmge, cmhs: not m > n */
        vmova(L, x, M_);
        vcmpgt(L, size, !u, x, vq(L, n));
        vnot(L, x);
        break;
    case 0x11: /* cmtst, cmeq */
        if (u) {
            p66(L, o_cmpeq[size], x, M_);
        } else {
            p66(L, PAND, x, M_);
            int z = vk32(L, 0);
            p66(L, o_cmpeq[size], x, R(z));
            vfree(L, z);
            vnot(L, x);
        }
        break;
    case 0x08: /* sshl, ushl */
        vshift_var(L, size, !u, x, M_);
        break;
    case 0x13: /* mul */
        if (u)
            return fail(L, "pmul");
        vmul(L, size, x, M_);
        break;
    case 0x12: { /* mla, mls */
        vmul(L, size, x, M_);
        int t = vcp(L, d);
        p66(L, u ? o_sub[size] : o_add[size], t, R(x));
        vmova(L, x, R(t));
        vfree(L, t);
        break;
    }
    case 0x17: /* addp */
        if (u || size < 2)
            return fail(L, "addp of bytes or halfwords");
        if (size == 2) {
            int t = vdup(L, x);
            pib(L, 0, 0xC6, x, M_, 0x88); /* shufps: the even ones of n, then m */
            pib(L, 0, 0xC6, t, M_, 0xDD);
            p66(L, o_add[2], x, R(t));
            vfree(L, t);
        } else {
            int t = vdup(L, x);
            p66(L, PUNPCKLQDQ, x, M_);
            p66(L, PUNPCKHQDQ, t, M_);
            p66(L, o_add[3], x, R(t));
            vfree(L, t);
        }
        break;
    case 0x03: /* the logical ones */
        switch (u << 2 | size) {
        case 0: p66(L, PAND, x, M_); break;
        case 1: { /* bic */
            int t = vcp(L, m);
            p66(L, PANDN, t, R(x));
            vmova(L, x, R(t));
            vfree(L, t);
            break;
        }
        case 2: p66(L, POR, x, M_); break;
        case 3: { /* orn */
            int t = vcp(L, m);
            vnot(L, t);
            p66(L, POR, x, R(t));
            vfree(L, t);
            break;
        }
        case 4: p66(L, PXOR, x, M_); break;
        default: { /* bsl, bit, bif: a select by d, m, or m inverted */
            int t = vtmp(L);
            if (size == 1) { /* bsl: d ? n : m */
                int dd = vcp(L, d);
                vmova(L, t, M_);
                vsel(L, dd, x, R(t));
                vfree(L, dd);
            } else { /* bit: m ? n : d; bif: m ? d : n */
                int dd = vcp(L, d);
                vmova(L, t, M_);
                if (size == 2) {
                    vsel(L, t, x, R(dd));
                } else {
                    vsel(L, t, dd, R(x));
                    vmova(L, x, R(dd));
                }
                vfree(L, dd);
            }
            vfree(L, t);
            break;
        }
        }
        break;
    default:
        return fail(L, "a vector operation");
    }
    vout(L, d, x);
    return true;
}

/* smull, umull (2: of the high halves): bytes or halfwords to twice them */
static bool lower_n3l(low *L, uint32_t w)
{
    int d = w & 31, n = (w >> 5) & 31, m = (w >> 16) & 31;
    bool q = (w >> 30) & 1, u = (w >> 29) & 1;
    unsigned size = (w >> 22) & 3, opc = (w >> 12) & 15;
    if (opc != 0xC || size > 1)
        return fail(L, "a long vector operation");
    int x = vcp(L, n), t = vcp(L, m);
    if (size == 1) {
        int h = vdup(L, x);
        p66(L, PMULLW, x, R(t));
        p66(L, u ? PMULHUW : PMULHW, h, R(t));
        p66(L, q ? PUNPCKHWD : PUNPCKLWD, x, R(h));
        vfree(L, h);
    } else {
        vextend(L, 0, !u, q, x);
        vextend(L, 0, !u, q, t);
        p66(L, PMULLW, x, R(t));
    }
    vout(L, d, x);
    return true;
}

/* ------------------------------------------------------------------ */
/* Two registers */

/* x's elements of twice `size` narrowed into its low half (the high one
 * left as it falls): xtn (kind 0), sqxtn (1), uqxtn (2), sqxtun (3). */
static void vnarrow(low *L, unsigned size, int kind, int x)
{
    if (size == 2) { /* quadwords: the low words, saturated by the high ones */
        int lo = vtmp(L), hi = vtmp(L), t = vtmp(L);
        pib(L, 0x66, 0x70, lo, R(x), 0x88);
        pib(L, 0x66, 0x70, hi, R(x), 0xDD);
        switch (kind) {
        case 0:
            break;
        case 1: { /* in range when the high word is the low one's sign */
            vmova(L, t, R(lo));
            psh(L, 0x72, 4, t, 31);
            p66(L, 0x76, t, R(hi));
            psh(L, 0x72, 4, hi, 31);
            int k = vk32(L, 0x7FFFFFFFu);
            p66(L, PXOR, hi, R(k));
            vfree(L, k);
            vsel(L, t, lo, R(hi));
            break;
        }
        case 2: /* all ones unless the high word is zero */
            p66(L, PXOR, t, R(t));
            p66(L, 0x76, t, R(hi));
            vnot(L, t);
            p66(L, POR, lo, R(t));
            break;
        default: /* negative: 0; above: all ones */
            p66(L, PXOR, t, R(t));
            p66(L, o_cmpgt[2], t, R(hi)); /* hi < 0 */
            p66(L, PANDN, t, R(lo));
            vmova(L, lo, R(t));
            p66(L, PXOR, t, R(t));
            p66(L, o_cmpgt[2], hi, R(t)); /* hi > 0 */
            p66(L, POR, lo, R(hi));
            break;
        }
        vmova(L, x, R(lo));
        vfree(L, lo);
        vfree(L, hi);
        vfree(L, t);
        return;
    }
    switch (kind) {
    case 0:
        if (size == 0) {
            int k = vk32(L, 0x00FF00FFu);
            p66(L, PAND, x, R(k));
            vfree(L, k);
            p66(L, PACKUSWB, x, R(x));
        } else {
            psh(L, 0x72, 6, x, 16);
            psh(L, 0x72, 4, x, 16);
            p66(L, PACKSSDW, x, R(x));
        }
        return;
    case 1:
        p66(L, size ? PACKSSDW : PACKSSWB, x, R(x));
        return;
    case 2: /* unsigned: at most the narrow's largest first */
        if (size == 0) {
            if (have_sse41) {
                int k = vk32(L, 0x00FF00FFu);
                p38(L, 0x3A, x, R(k)); /* pminuw */
                vfree(L, k);
            } else { /* x - (x -sat 255) */
                int k = vk32(L, 0x00FF00FFu), t = vdup(L, x);
                p66(L, 0xD9, t, R(k)); /* psubusw */
                p66(L, o_sub[1], x, R(t));
                vfree(L, k);
                vfree(L, t);
            }
            p66(L, PACKUSWB, x, R(x));
        } else {
            int k = vk32(L, 0x0000FFFFu);
            vminmax(L, 2, false, false, x, R(k));
            vfree(L, k);
            if (have_sse41) {
                p38(L, 0x2B, x, R(x)); /* packusdw */
            } else {
                psh(L, 0x72, 6, x, 16);
                psh(L, 0x72, 4, x, 16);
                p66(L, PACKSSDW, x, R(x));
            }
        }
        return;
    default: /* signed to unsigned */
        if (size == 0) {
            p66(L, PACKUSWB, x, R(x));
        } else if (have_sse41) {
            p38(L, 0x2B, x, R(x));
        } else { /* clamped to 0..65535, then biased through packssdw */
            int k = vk32(L, 0);
            vminmax(L, 2, true, true, x, R(k));
            vconst32(L, k, 0xFFFFu);
            vminmax(L, 2, true, false, x, R(k));
            vconst32(L, k, 0x8000u);
            p66(L, o_sub[2], x, R(k));
            p66(L, PACKSSDW, x, R(x));
            vconst32(L, k, 0x80008000u);
            p66(L, PXOR, x, R(k));
            vfree(L, k);
        }
        return;
    }
}

/* The low half of x (the high one zero), or with q the high half of d
 * (its low one kept): a narrowing's result into d. */
static void vout_half(low *L, int d, bool q, int x)
{
    if (q) {
        int t = vcp(L, d);
        p66(L, PUNPCKLQDQ, t, R(x));
        vout(L, d, t);
        vfree(L, t);
    } else {
        sse(&L->x, 0xF3, 0, 0x7E, x, R(x)); /* movq */
        vout(L, d, x);
    }
}

/* frintn, m, p, z of singles without SSE4.1: below 2^23, through the
 * integers (nearest by adding and taking away 2^23), the sign kept. */
static void vround(low *L, int mode, int x)
{
    if (have_sse41) {
        p3a(L, 0x08, x, R(x), (unsigned)mode | 8); /* roundps, no inexact */
        return;
    }
    int a = vdup(L, x), s = vtmp(L), t = vtmp(L), k = vtmp(L);
    vconst32(L, s, 0x80000000u);
    p66(L, PAND, s, R(x)); /* the sign */
    p66(L, PXOR, a, R(s)); /* |x| */
    if (mode == 0) {
        vconst32(L, k, 0x4B000000u); /* 2^23 */
        vmova(L, t, R(a));
        p0f(L, 0x58, t, R(k));
        p0f(L, 0x5C, t, R(k));
    } else {
        vmova(L, t, R(x));
        sse(&L->x, 0xF3, 0, 0x5B, t, R(t)); /* cvttps2dq */
        p0f(L, 0x5B, t, R(t));              /* cvtdq2ps: truncated */
        if (mode != 3) {
            /* floor: less one where above x; ceil: plus one where below */
            vmova(L, k, R(t));
            if (mode == 1)
                pib(L, 0, 0xC2, k, R(x), 6); /* t > x: not t <= x */
            else
                pib(L, 0, 0xC2, k, R(x), 1); /* t < x */
            int one = vk32(L, 0x3F800000u);
            p66(L, PAND, k, R(one));
            vfree(L, one);
            p0f(L, mode == 1 ? 0x5C : 0x58, t, R(k));
        }
    }
    p66(L, POR, t, R(s)); /* (t's own sign but for a zero) */
    /* 2^23 and above (and infinities, NaNs) as they are */
    vconst32(L, k, 0x4B000000u);
    pib(L, 0, 0xC2, a, R(k), 1); /* |x| < 2^23 */
    vsel(L, a, t, R(x));
    vmova(L, x, R(t));
    vfree(L, a);
    vfree(L, s);
    vfree(L, t);
    vfree(L, k);
}

/* fcvtzs, fcvtzu of singles (scaled by 2^fbits first), saturating, a NaN 0 */
static void vcvt_to_int(low *L, bool u, unsigned fbits, int x)
{
    int k = vtmp(L), m = vtmp(L);
    if (fbits) {
        vconst32(L, k, (127u + fbits) << 23);
        p0f(L, 0x59, x, R(k));
    }
    if (!u) {
        vconst32(L, k, 0x4F000000u); /* 2^31 */
        pib(L, 0, 0xC2, k, R(x), 2); /* 2^31 <= x */
        vmova(L, m, R(x));
        pib(L, 0, 0xC2, m, R(x), 7); /* ordered */
        sse(&L->x, 0xF3, 0, 0x5B, x, R(x)); /* cvttps2dq: 0x80000000 out of range */
        p66(L, PXOR, x, R(k));
        p66(L, PAND, x, R(m));
    } else {
        int big = vtmp(L);
        vconst32(L, k, 0);
        p0f(L, 0x5F, x, R(k)); /* maxps: negatives and NaNs 0 */
        vconst32(L, big, 0x4F800000u);
        pib(L, 0, 0xC2, big, R(x), 2); /* 2^32 <= x: all ones */
        vconst32(L, k, 0x4F000000u);
        vmova(L, m, R(k));
        pib(L, 0, 0xC2, m, R(x), 2); /* 2^31 <= x */
        p66(L, PAND, k, R(m));
        p0f(L, 0x5C, x, R(k)); /* less 2^31 there */
        sse(&L->x, 0xF3, 0, 0x5B, x, R(x));
        psh(L, 0x72, 6, m, 31);
        p66(L, PXOR, x, R(m)); /* and the top bit back */
        p66(L, POR, x, R(big));
        vfree(L, big);
    }
    vfree(L, k);
    vfree(L, m);
}

/* scvtf, ucvtf of words (over 2^fbits after) */
static void vcvt_from_int(low *L, bool u, unsigned fbits, int x)
{
    int k = vtmp(L);
    if (!u) {
        p0f(L, 0x5B, x, R(x));
    } else { /* the high and low halfwords apart, added once */
        int h = vdup(L, x);
        psh(L, 0x72, 2, h, 16);
        p0f(L, 0x5B, h, R(h));
        vconst32(L, k, 0x47800000u); /* 65536 */
        p0f(L, 0x59, h, R(k));
        vconst32(L, k, 0x0000FFFFu);
        p66(L, PAND, x, R(k));
        p0f(L, 0x5B, x, R(x));
        p0f(L, 0x58, x, R(h));
        vfree(L, h);
    }
    if (fbits) {
        vconst32(L, k, (127u - fbits) << 23);
        p0f(L, 0x59, x, R(k));
    }
    vfree(L, k);
}

static bool lower_n2(low *L, uint32_t w)
{
    int d = w & 31, n = (w >> 5) & 31;
    bool q = (w >> 30) & 1, u = (w >> 29) & 1;
    unsigned size = (w >> 22) & 3, opc = (w >> 12) & 31;
    if ((u << 5 | opc) == 0x01 || (u << 5 | opc) == 0x20) { /* rev16, rev32 (bytes) */
        if (!q || size)
            return fail(L, "rev form");
        if (have_ssse3 && d == n && fph(L, d).reg >= 0) { /* (the translator's: in place) */
            p38(L, 0x00, fph(L, d).reg, M(R15, CTX(x64_vk) + 16 * (int)u));
            return true;
        }
    }
    int x = vcp(L, n);
    switch (u << 5 | opc) {
    case 0x01: case 0x20: /* rev16, rev32 (bytes) */
        if (have_ssse3) {
            p38(L, 0x00, x, M(R15, CTX(x64_vk) + 16 * (int)u)); /* pshufb */
        } else {
            int t = vdup(L, x);
            psh(L, 0x71, 6, x, 8);
            psh(L, 0x71, 2, t, 8);
            p66(L, POR, x, R(t));
            vfree(L, t);
            if (u) {
                pib(L, 0xF2, 0x70, x, R(x), 0xB1);
                pib(L, 0xF3, 0x70, x, R(x), 0xB1);
            }
        }
        break;
    case 0x02: case 0x22: /* saddlp, uaddlp */
        if (!q || size > 2)
            return fail(L, "addlp form");
        if (size == 2) {
            int s = vtmp(L), a = vdup(L, x);
            if (u) {
                p66(L, PXOR, s, R(s));
            } else {
                vmova(L, s, R(x));
                psh(L, 0x72, 4, s, 31);
            }
            p66(L, PUNPCKLDQ, x, R(s)); /* d0 s0 d1 s1 */
            p66(L, PUNPCKHDQ, a, R(s)); /* d2 s2 d3 s3 */
            vmova(L, s, R(x));
            p66(L, PUNPCKLQDQ, x, R(a));
            p66(L, PUNPCKHQDQ, s, R(a));
            p66(L, o_add[3], x, R(s));
            vfree(L, s);
            vfree(L, a);
        } else if (size == 1 && !u) {
            int k = vk32(L, 0x00010001u);
            p66(L, PMADDWD, x, R(k));
            vfree(L, k);
        } else if (size == 0 && u && have_ssse3) {
            int k = vk32(L, 0x01010101u);
            p38(L, 0x04, x, R(k)); /* pmaddubsw: unsigned x by signed ones */
            vfree(L, k);
        } else {
            int t = vdup(L, x);
            unsigned grp = 0x71 + size, half = 8u << size;
            if (u) {
                psh(L, grp, 6, x, half);
                psh(L, grp, 2, x, half);
                psh(L, grp, 2, t, half);
            } else {
                psh(L, grp, 6, x, half);
                psh(L, grp, 4, x, half);
                psh(L, grp, 4, t, half);
            }
            p66(L, o_add[size + 1], x, R(t));
            vfree(L, t);
        }
        break;
    case 0x25: /* not */
        if (!q || size)
            return fail(L, "rbit");
        vnot(L, x);
        break;
    case 0x2B: { /* neg */
        if (!q)
            return fail(L, "neg form");
        int t = vk32(L, 0);
        p66(L, o_sub[size], t, R(x));
        vmova(L, x, R(t));
        vfree(L, t);
        break;
    }
    case 0x12: case 0x14: case 0x34: case 0x32: /* xtn, sqxtn, uqxtn, sqxtun */
        if (size > 2)
            return fail(L, "narrow form");
        vnarrow(L, size, opc == 0x12 && !u ? 0 : opc == 0x14 && !u ? 1 : opc == 0x14 ? 2 : 3, x);
        vout_half(L, d, q, x);
        return true;
    case 0x16: /* fcvtn: doubles to singles */
        if (!(size & 1))
            return fail(L, "fcvtn of singles");
        p66(L, 0x5A, x, R(x));
        vout_half(L, d, q, x);
        return true;
    case 0x17: /* fcvtl: singles to doubles */
        if (!(size & 1))
            return fail(L, "fcvtl of halves");
        if (q)
            p0f(L, 0x12, x, R(x)); /* movhlps */
        p0f(L, 0x5A, x, R(x));
        break;
    case 0x18: case 0x19: /* frintn, frintm; frintp, frintz */
        if (!q || (size & 1))
            return fail(L, "frint form");
        vround(L, size ? (opc == 0x18 ? 2 : 3) : (opc == 0x18 ? 0 : 1), x);
        break;
    case 0x1B: case 0x3B: /* fcvtzs, fcvtzu */
        if (!q || size != 2)
            return fail(L, "fcvt form");
        vcvt_to_int(L, u, 0, x);
        break;
    case 0x1D: case 0x3D: /* scvtf, ucvtf */
        if (!q || size != 0)
            return fail(L, "cvtf form");
        vcvt_from_int(L, u, 0, x);
        break;
    case 0x0F: case 0x2F: { /* fabs, fneg */
        if (!q || size < 2)
            return fail(L, "fabs form");
        int k = vtmp(L);
        uint64_t sign = size & 1 ? 0x8000000000000000ull : 0x8000000080000000ull;
        vconst64(L, k, u ? sign : ~sign);
        p66(L, u ? PXOR : PAND, x, R(k));
        vfree(L, k);
        break;
    }
    case 0x3F: /* fsqrt */
        if (!q || size < 2)
            return fail(L, "fsqrt form");
        sse(&L->x, size & 1 ? 0x66 : 0, 0, 0x51, x, R(x));
        break;
    default:
        return fail(L, "a two-register vector operation");
    }
    vout(L, d, x);
    return true;
}

/* umaxv, uminv of bytes: into the low byte, the rest zero */
static bool lower_across(low *L, uint32_t w)
{
    int d = w & 31, n = (w >> 5) & 31;
    unsigned opc = (w >> 12) & 31;
    if (!((w >> 30) & 1) || !((w >> 29) & 1) || ((w >> 22) & 3) || (opc != 0x0A && opc != 0x1A))
        return fail(L, "an across-lanes operation");
    unsigned op = opc == 0x0A ? 0xDE : 0xDA;
    int x = vcp(L, n), t = vtmp(L);
    for (unsigned sh = 8; sh; sh >>= 1) {
        vmova(L, t, R(x));
        psh(L, 0x73, 3, t, sh); /* psrldq */
        p66(L, op, x, R(t));
    }
    movd_gx(&L->x, RAX, x);
    e2(&L->x, 0, 0, 0xB6, RAX, R(RAX)); /* movzx eax, al */
    movd_xg(&L->x, x, RAX);
    vout(L, d, x);
    return true;
}

/* Shifts by an immediate and the conversions with fraction bits */
static bool lower_shift_imm(low *L, uint32_t w)
{
    int d = w & 31, n = (w >> 5) & 31;
    bool q = (w >> 30) & 1, u = (w >> 29) & 1;
    unsigned immh = (w >> 19) & 15, immhb = (w >> 16) & 127, opc = (w >> 11) & 31;
    unsigned size = immh & 8 ? 3 : immh & 4 ? 2 : immh & 2 ? 1 : 0, bits = 8u << size;
    int x = vcp(L, n);
    switch (u << 5 | opc) {
    case 0x00: case 0x20: /* sshr, ushr */
        if (!q)
            return fail(L, "shr form");
        vshr_imm(L, size, !u, x, 2 * bits - immhb);
        break;
    case 0x0A: /* shl */
        if (!q)
            return fail(L, "shl form");
        vshl_imm(L, size, x, immhb - bits);
        break;
    case 0x14: case 0x34: /* sshll, ushll #0 (sxtl, uxtl) */
        if (immhb != bits || size > 2)
            return fail(L, "a lengthening shift");
        vextend(L, size, !u, q, x);
        break;
    case 0x1F: case 0x3F: /* fcvtzs, fcvtzu with fraction bits */
        if (!q || size != 2)
            return fail(L, "fcvt fixed form");
        vcvt_to_int(L, u, 2 * bits - immhb, x);
        break;
    case 0x1C: case 0x3C: /* scvtf, ucvtf with fraction bits */
        if (!q || size != 2)
            return fail(L, "cvtf fixed form");
        vcvt_from_int(L, u, 2 * bits - immhb, x);
        break;
    default:
        return fail(L, "a vector shift");
    }
    vout(L, d, x);
    return true;
}

/* movi, mvni, orr, bic (immediate), fmov (vector, immediate) */
static bool lower_movi(low *L, uint32_t w)
{
    int d = w & 31;
    bool q = (w >> 30) & 1, op = (w >> 29) & 1;
    unsigned cmode = (w >> 12) & 15, imm8 = ((w >> 16) & 7) << 5 | ((w >> 5) & 31);
    uint64_t v;
    if (!q)
        return fail(L, "a 64-bit vector immediate");
    switch (cmode >> 1) {
    case 0: case 1: case 2: case 3:
        v = (uint64_t)imm8 << (8 * (cmode >> 1));
        v |= v << 32;
        break;
    case 4: case 5:
        v = (uint64_t)imm8 << (8 * ((cmode >> 1) & 1));
        v *= 0x0001000100010001ull;
        break;
    case 6:
        v = cmode & 1 ? (uint64_t)imm8 << 16 | 0xFFFF : (uint64_t)imm8 << 8 | 0xFF;
        v |= v << 32;
        break;
    default:
        if (!(cmode & 1) && !op) {
            v = imm8 * 0x0101010101010101ull;
        } else if (!(cmode & 1)) {
            v = 0;
            for (int i = 0; i < 8; i++)
                if (imm8 & (1u << i))
                    v |= 0xFFull << (8 * i);
        } else {
            uint64_t a = imm8 >> 7, b = (imm8 >> 6) & 1, cd = (imm8 >> 4) & 3, efgh = imm8 & 15;
            if (op) {
                v = a << 63 | (b ^ 1) << 62 | (b ? 0xFFull : 0) << 54 | cd << 52 | efgh << 48;
            } else {
                v = a << 31 | (b ^ 1) << 30 | (b ? 0x1Full : 0) << 25 | cd << 23 | efgh << 19;
                v |= v << 32;
            }
        }
        break;
    }
    bool shifted = cmode < 12 && (cmode & 1); /* orr, bic */
    if (!shifted && op && cmode != 14 && cmode != 15)
        v = ~v; /* mvni */
    if (shifted && op)
        v = ~v; /* bic: and with the complement */
    int x = vtmp(L);
    vconst64(L, x, v);
    if (shifted) {
        if (!qok(L, d))
            return false;
        p66(L, op ? PAND : POR, x, vq(L, d));
    }
    vout(L, d, x);
    return true;
}

/* zip1, zip2, uzp1, uzp2 */
static bool lower_perm(low *L, uint32_t w)
{
    int d = w & 31, n = (w >> 5) & 31, m = (w >> 16) & 31;
    unsigned size = (w >> 22) & 3, opc = (w >> 12) & 7;
    if (!((w >> 30) & 1))
        return fail(L, "a 64-bit permute");
    static const uint8_t lo[4] = { PUNPCKLBW, PUNPCKLWD, PUNPCKLDQ, PUNPCKLQDQ },
                         hi[4] = { PUNPCKHBW, PUNPCKHWD, PUNPCKHDQ, PUNPCKHQDQ };
    int x = vcp(L, n);
    switch (opc) {
    case 3: p66(L, lo[size], x, vq(L, m)); break;
    case 7: p66(L, hi[size], x, vq(L, m)); break;
    case 1: case 5: { /* the even (odd) elements of n, then of m */
        bool odd = opc == 5;
        if (size == 3) {
            p66(L, odd ? PUNPCKHQDQ : PUNPCKLQDQ, x, vq(L, m));
            break;
        }
        if (size == 2) {
            pib(L, 0, 0xC6, x, vq(L, m), odd ? 0xDD : 0x88);
            break;
        }
        int t = vcp(L, m);
        for (int k = 0; k < 2; k++) {
            int r = k ? t : x;
            if (size == 0) {
                if (odd) {
                    psh(L, 0x71, 2, r, 8);
                } else {
                    int c = vk32(L, 0x00FF00FFu);
                    p66(L, PAND, r, R(c));
                    vfree(L, c);
                }
            } else {
                if (!odd)
                    psh(L, 0x72, 6, r, 16);
                psh(L, 0x72, 4, r, 16);
            }
        }
        p66(L, size ? PACKSSDW : PACKUSWB, x, R(t));
        vfree(L, t);
        break;
    }
    default:
        return fail(L, "trn");
    }
    vout(L, d, x);
    return true;
}

/* ext: bytes imm.. of n then m */
static bool lower_ext(low *L, uint32_t w)
{
    int d = w & 31, n = (w >> 5) & 31, m = (w >> 16) & 31;
    unsigned imm = (w >> 11) & 15;
    if (!((w >> 30) & 1))
        return fail(L, "a 64-bit ext");
    int x;
    if (!imm) {
        x = vcp(L, n);
    } else if (have_ssse3) {
        x = vcp(L, m);
        p3a(L, 0x0F, x, vq(L, n), imm); /* palignr */
    } else {
        x = vcp(L, n);
        int t = vcp(L, m);
        psh(L, 0x73, 3, x, imm);
        psh(L, 0x73, 7, t, 16 - imm);
        p66(L, POR, x, R(t));
        vfree(L, t);
    }
    vout(L, d, x);
    return true;
}

/* tbl of one or two registers: an index past them gives 0 */
static bool lower_tbl(low *L, uint32_t w)
{
    int d = w & 31, n = (w >> 5) & 31, m = (w >> 16) & 31;
    unsigned len = (w >> 13) & 3;
    if (!((w >> 30) & 1) || len > 1 || (len && (n == 31 || !qok(L, n + 1))))
        return fail(L, "tbl form");
    if (len)
        vused(L, n + 1);
    int x = vcp(L, m);
    if (have_ssse3) {
        /* pshufb: indexes 0-15 with the top bit clear, the rest with it set */
        int k = vk32(L, 0x70707070u), t = vdup(L, x), r = vcp(L, n);
        p66(L, 0xDC, x, R(k)); /* paddusb */
        p38(L, 0x00, r, R(x));
        if (len) {
            int s = vcp(L, n + 1);
            vconst32(L, x, 0x10101010u);
            p66(L, o_sub[0], t, R(x));
            p66(L, 0xDC, t, R(k));
            p38(L, 0x00, s, R(t));
            p66(L, POR, r, R(s));
            vfree(L, s);
        }
        vmova(L, x, R(r));
        vfree(L, k);
        vfree(L, t);
        vfree(L, r);
    } else {
        /* on the stack: the table, zeros to 256 bytes, then the indexes,
         * looked up one by one */
        xb *b = &L->x;
        lea(b, true, RSP, M(RSP, -288));
        int z = vk32(L, 0);
        for (int i = 0; i < 16; i++)
            sse(b, 0xF3, 0, 0x7F, z, M(RSP, 16 * i));
        vfree(L, z);
        int t = vcp(L, n);
        sse(b, 0xF3, 0, 0x7F, t, M(RSP, 0));
        if (len) {
            vmova(L, t, vq(L, n + 1));
            sse(b, 0xF3, 0, 0x7F, t, M(RSP, 16));
        }
        vfree(L, t);
        sse(b, 0xF3, 0, 0x7F, x, M(RSP, 256));
        for (int i = 0; i < 16; i++) {
            load(b, 1, RAX, M(RSP, 256 + i));
            load(b, 1, RAX, MX(RSP, RAX, 0, 0));
            store(b, 1, RAX, M(RSP, 256 + i));
        }
        sse(b, 0xF3, 0, 0x6F, x, M(RSP, 256));
        lea(b, true, RSP, M(RSP, 288));
    }
    vout(L, d, x);
    return true;
}

/* dup (element, general), ins (general) */
static bool lower_copy(low *L, uint32_t w)
{
    int d = w & 31, n = (w >> 5) & 31;
    unsigned imm5 = (w >> 16) & 31, imm4 = (w >> 11) & 15;
    if (!((w >> 30) & 1) || ((w >> 29) & 1) || !(imm5 & 15))
        return fail(L, "a copy form");
    unsigned size = (unsigned)__builtin_ctz(imm5), i = imm5 >> (size + 1);
    int x;
    switch (imm4) {
    case 0: /* dup vd, vn[i] */
        x = vcp(L, n);
        if (size == 3) {
            p66(L, i ? PUNPCKHQDQ : PUNPCKLQDQ, x, R(x));
        } else if (size == 2) {
            pib(L, 0x66, 0x70, x, R(x), i * 0x55);
        } else if (size == 1) {
            pib(L, i < 4 ? 0xF2 : 0xF3, 0x70, x, R(x), (i & 3) * 0x55);
            pib(L, 0x66, 0x70, x, R(x), i < 4 ? 0x00 : 0xAA);
        } else {
            if (i)
                psh(L, 0x73, 3, x, i); /* psrldq: byte i to byte 0 */
            p66(L, PUNPCKLBW, x, R(x));
            pib(L, 0xF2, 0x70, x, R(x), 0);
            pib(L, 0x66, 0x70, x, R(x), 0);
        }
        break;
    case 1: /* dup vd, wn */
        x = vtmp(L);
        load_to(L, n, size == 3, RAX);
        if (size == 3) {
            movq_xg(&L->x, x, RAX);
            p66(L, PUNPCKLQDQ, x, R(x));
        } else {
            movd_xg(&L->x, x, RAX);
            if (size == 0)
                p66(L, PUNPCKLBW, x, R(x));
            if (size < 2)
                pib(L, 0xF2, 0x70, x, R(x), 0);
            pib(L, 0x66, 0x70, x, R(x), 0);
        }
        break;
    case 3: /* mov vd.<size>[i], wn */
        if (size == 0 || size == 3)
            return fail(L, "ins of a byte or doubleword");
        if (!qok(L, d))
            return false;
        x = vcp(L, d);
        load_to(L, n, false, RAX);
        sse(&L->x, 0x66, 0, 0xC4, x, R(RAX)); /* pinsrw */
        b1(&L->x, size == 1 ? i : 2 * i);
        if (size == 2) { /* the high halfword (shifted in an xmm register: shr would change the flags) */
            int t = vtmp(L);
            movd_xg(&L->x, t, RAX);
            psh(L, 0x72, 2, t, 16);
            movd_gx(&L->x, RAX, t);
            vfree(L, t);
            sse(&L->x, 0x66, 0, 0xC4, x, R(RAX));
            b1(&L->x, 2 * i + 1);
        }
        break;
    default:
        return fail(L, "smov, umov");
    }
    vout(L, d, x);
    return true;
}

/* Scalar: addp dd, vn.2d; sqxtn sd, dn */
static bool lower_scalar(low *L, uint32_t w)
{
    int d = w & 31, n = (w >> 5) & 31;
    int x = vcp(L, n);
    if ((w & 0xFFFFFC00u) == 0x5EF1B800u) {
        int t = vtmp(L);
        pib(L, 0x66, 0x70, t, R(x), 0xEE);
        p66(L, o_add[3], x, R(t));
        sse(&L->x, 0xF3, 0, 0x7E, x, R(x)); /* movq */
    } else if ((w & 0xFFFFFC00u) == 0x5EA14800u) {
        sse(&L->x, 0xF3, 0, 0x7E, x, R(x));
        vnarrow(L, 2, 1, x);
        movd_gx(&L->x, RAX, x);
        movd_xg(&L->x, x, RAX);
    } else {
        return fail(L, "a scalar vector operation");
    }
    vout(L, d, x);
    return true;
}

BB_HOST static char vwhy[64];

static bool lower_neon(low *L, uint32_t w)
{
    int d = w & 31, n = (w >> 5) & 31, m = (w >> 16) & 31;
    L->vused = L->vtaken = 0;
    L->nkept = 0;
    if (!have_vec)
        return fail(L, "vectors off");
    bool ok;
    if ((w & 0xFF000000u) == 0x9C000000u) {
        ok = lower_ldr_lit(L, w);
    } else {
        /* Which of the fields d, n, m (bits 1, 2, 4) are vector registers. */
        bool (*f)(low *, uint32_t);
        int regs = 7;
        if ((w & 0x9F200400u) == 0x0E200400u)
            f = lower_n3;
        else if ((w & 0x9F200C00u) == 0x0E200000u)
            f = lower_n3l;
        else if ((w & 0x9F3E0C00u) == 0x0E200800u)
            f = lower_n2, regs = 3;
        else if ((w & 0x9F3E0C00u) == 0x0E300800u)
            f = lower_across, regs = 3;
        else if ((w & 0x9FF80400u) == 0x0F000400u)
            f = lower_movi, regs = 1;
        else if ((w & 0x9F800400u) == 0x0F000400u)
            f = lower_shift_imm, regs = 3;
        else if ((w & 0xBF208C00u) == 0x0E000800u)
            f = lower_perm;
        else if ((w & 0xBFE08400u) == 0x2E000000u)
            f = lower_ext;
        else if ((w & 0xBFE09C00u) == 0x0E000000u)
            f = lower_tbl;
        else if ((w & 0x9FE08400u) == 0x0E000400u)
            f = lower_copy, regs = ((w >> 11) & 15) == 0 ? 3 : 1;
        else if ((w & 0xDF000000u) == 0x5E000000u)
            f = lower_scalar, regs = 3;
        else {
            snprintf(vwhy, sizeof vwhy, "a vector instruction the lowering doesn't know (%08X)", w);
            return fail(L, vwhy);
        }
        const int field[3] = { d, n, m };
        for (int k = 0; k < 3; k++)
            if (regs & (1 << k)) {
                if (!qok(L, field[k]))
                    return false;
                vused(L, field[k]);
            }
        ok = f(L, w);
    }
    vdone(L);
    return ok && !L->why;
}
