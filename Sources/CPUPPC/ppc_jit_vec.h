/*
 * AltiVec in the PowerPC JIT: the vector instructions (ppc_vec.c's set)
 * translated to NEON, included by ppc_jit.c (on x86-64, lowered to SSE as
 * the rest is: jit_x64_vec.h).
 *
 * A vector register stays in the ppc_cpu (its 16 bytes in the guest's
 * order); each instruction loads its operands into v0 (vA), v1 (vB) and v2
 * (vC), works in v3-v7 and stores the result.  The guest's elements are
 * big-endian, so halfword and word operands are byte-reversed within each
 * element on the way in (rev16, rev32) and back on the way out; a lane
 * then holds the element of the same number.  Byte operations, the
 * logical ones, merges, splats and permutes need no reversing.
 *
 * Results are the interpreter's bit for bit:
 *   - VSCR[SAT]: a saturating operation also computes the result it would
 *     have without saturating (or widens the narrowed one back) and sets
 *     SAT when any lane differs.
 *   - Non-Java mode: with VSCR[NJ] set (tested when the instruction runs),
 *     denormal operands become zeros of their sign before the operation
 *     and denormal results after it, as ppc_vec.c's fin and fout.  The
 *     host's FPCR is left alone (its flush-to-zero tests before rounding).
 *   - NaNs: the host's choice of NaN differs from the G4's (which operand,
 *     signalling ones first), so after an arithmetic instruction the lanes
 *     where an operand is a NaN are given the first such operand quieted,
 *     and a NaN the operation made becomes the default NaN, as ppc_vec.c
 *     has them.  Compares need nothing: a NaN compares false on both.
 * vexptefp and vlogefp (2^x and log2 x, exact to single precision as the
 * interpreter has them) have no NEON form; they are left to the
 * interpreter one instruction at a time (emit returning false: ppc_jit.c
 * then calls ppc_execute inside the block).
 */

#define VD(op) (((op) >> 21) & 31)
#define VA(op) (((op) >> 16) & 31)
#define VB(op) (((op) >> 11) & 31)
#define VC(op) (((op) >> 6) & 31)
#define UIMM5(op) VA(op)
#define SIMM5(op) ((int32_t)(VA(op) ^ 16) - 16)

enum { VROFF = (uint32_t)offsetof(ppc_cpu, vr), VSCROFF = (uint32_t)offsetof(ppc_cpu, vscr) };
#define DEFAULT_VNAN 0x7FC00000u
_Static_assert(offsetof(ppc_cpu, vr) < 4096, "vector registers within an add's immediate");

/* x12 holds &cpu->vr while an instruction runs. */
enum { XV = 12 };

/* ------------------------------------------------------------------ */
/* NEON encodings (128-bit forms unless said) */

/* Three registers of the same size: integer and logical (size 0-3),
 * floating point (size is a:sz). */
static void n3(a64_buf *b, unsigned u, unsigned size, unsigned opc, int d, int n, int m)
{
    a64_emit(b, 0x4E200400u | u << 29 | size << 22 | (uint32_t)m << 16 | opc << 11 | (uint32_t)n << 5 | (uint32_t)d);
}
/* Three registers, a long result (umull, smull): q selects the "2" form. */
static void n3l(a64_buf *b, bool q, unsigned u, unsigned size, unsigned opc, int d, int n, int m)
{
    a64_emit(b, 0x0E200000u | (q ? 0x40000000u : 0) | u << 29 | size << 22 | (uint32_t)m << 16 | opc << 12 |
                    (uint32_t)n << 5 | (uint32_t)d);
}
/* Two-register miscellaneous. */
static void n2(a64_buf *b, bool q, unsigned u, unsigned size, unsigned opc, int d, int n)
{
    a64_emit(b, 0x0E200800u | (q ? 0x40000000u : 0) | u << 29 | size << 22 | opc << 12 | (uint32_t)n << 5 | (uint32_t)d);
}
/* Shift by immediate (immh:immb as the instruction wants it). */
static void nsh(a64_buf *b, bool q, unsigned u, unsigned immhb, unsigned opc, int d, int n)
{
    a64_emit(b, 0x0F000400u | (q ? 0x40000000u : 0) | u << 29 | immhb << 16 | opc << 11 | (uint32_t)n << 5 | (uint32_t)d);
}
/* Permutes: uzp1 1, trn1 2, zip1 3, uzp2 5, trn2 6, zip2 7. */
static void nperm(a64_buf *b, unsigned size, unsigned opc, int d, int n, int m)
{
    a64_emit(b, 0x4E000800u | size << 22 | (uint32_t)m << 16 | opc << 12 | (uint32_t)n << 5 | (uint32_t)d);
}
/* ext vd, vn, vm, #imm: bytes imm.. of vn:vm */
static void next(a64_buf *b, int d, int n, int m, unsigned imm)
{
    a64_emit(b, 0x6E000000u | (uint32_t)m << 16 | imm << 11 | (uint32_t)n << 5 | (uint32_t)d);
}
/* tbl vd, {vn ... vn+len}, vm */
static void ntbl(a64_buf *b, int d, int n, unsigned len, int m)
{
    a64_emit(b, 0x4E000000u | (uint32_t)m << 16 | len << 13 | (uint32_t)n << 5 | (uint32_t)d);
}
/* dup vd.<size>, vn.<size>[i] and dup vd.<size>, wn */
static void ndup_elem(a64_buf *b, unsigned size, int d, int n, unsigned i)
{
    unsigned imm5 = (i << (size + 1)) | (1u << size);
    a64_emit(b, 0x4E000400u | imm5 << 16 | (uint32_t)n << 5 | (uint32_t)d);
}
static void ndup_w(a64_buf *b, unsigned size, int d, int w)
{
    a64_emit(b, 0x4E000C00u | (1u << size) << 16 | (uint32_t)w << 5 | (uint32_t)d);
}
/* mov vd.s[i], wn */
static void nins_s(a64_buf *b, int d, unsigned i, int w)
{
    a64_emit(b, 0x4E001C00u | ((i << 3) | 4) << 16 | (uint32_t)w << 5 | (uint32_t)d);
}
/* Across the lanes (umaxv, uminv: opc 0x0A, 0x1A). */
static void nacross(a64_buf *b, unsigned u, unsigned size, unsigned opc, int d, int n)
{
    a64_emit(b, 0x4E300800u | u << 29 | size << 22 | opc << 12 | (uint32_t)n << 5 | (uint32_t)d);
}
/* movi and its relatives (op, cmode as the manual's table). */
static void nmovi(a64_buf *b, unsigned op, unsigned cmode, unsigned imm8, int d)
{
    a64_emit(b, 0x4F000400u | op << 29 | (imm8 >> 5) << 16 | cmode << 12 | (imm8 & 31) << 5 | (uint32_t)d);
}
/* ldr/str qt, [xn, #off] (off a multiple of 16) and [xn, wm, uxtw] */
static void nldq(a64_buf *b, int t, int n, uint32_t off) { a64_emit(b, 0x3DC00000u | (off / 16) << 10 | (uint32_t)n << 5 | (uint32_t)t); }
static void nstq(a64_buf *b, int t, int n, uint32_t off) { a64_emit(b, 0x3D800000u | (off / 16) << 10 | (uint32_t)n << 5 | (uint32_t)t); }
static void nldq_r(a64_buf *b, int t, int n, int m) { a64_emit(b, 0x3CE04800u | (uint32_t)m << 16 | (uint32_t)n << 5 | (uint32_t)t); }
static void nstq_r(a64_buf *b, int t, int n, int m) { a64_emit(b, 0x3CA04800u | (uint32_t)m << 16 | (uint32_t)n << 5 | (uint32_t)t); }

/* The ones used by name.  Sizes: 0 bytes, 1 halfwords, 2 words, 3 doublewords. */
enum {
    O_ADD = 0x10, O_QADD = 0x01, O_QSUB = 0x05, O_RHADD = 0x02, O_MAX = 0x0C, O_MIN = 0x0D, O_CMGT = 0x06,
    O_CMGE = 0x07, O_CMEQ = 0x11, O_SHL = 0x08, O_MUL = 0x13, O_MLA = 0x12, O_ADDP = 0x17, O_LOGIC = 0x03,
    O_FADD = 0x1A, O_FMUL = 0x1B, O_FDIV = 0x1F, O_FMAX = 0x1E, O_FMLA = 0x19, O_FCM = 0x1C
};
static void vmov(a64_buf *b, int d, int n) { n3(b, 0, 2, O_LOGIC, d, n, n); } /* orr */
static void vand(a64_buf *b, int d, int n, int m) { n3(b, 0, 0, O_LOGIC, d, n, m); }
static void vorr(a64_buf *b, int d, int n, int m) { n3(b, 0, 2, O_LOGIC, d, n, m); }
static void veor(a64_buf *b, int d, int n, int m) { n3(b, 1, 0, O_LOGIC, d, n, m); }
static void vnot(a64_buf *b, int d, int n) { n2(b, true, 1, 0, 0x05, d, n); }
static void vneg(a64_buf *b, unsigned size, int d, int n) { n2(b, true, 1, size, 0x0B, d, n); }
static void vrev(a64_buf *b, unsigned size, int q)
{
    if (size == 1)
        n2(b, true, 0, 0, 0x01, q, q); /* rev16 */
    else if (size == 2)
        n2(b, true, 1, 0, 0x00, q, q); /* rev32 */
}
static void vshl(a64_buf *b, unsigned size, int d, int n, unsigned s) { nsh(b, true, 0, (8u << size) + s, 0x0A, d, n); }
static void vshr(a64_buf *b, bool sgn, unsigned size, int d, int n, unsigned s) { nsh(b, true, !sgn, (16u << size) - s, 0x00, d, n); }
/* sxtl/uxtl (q: of the high half) */
static void vxtl(a64_buf *b, bool q, bool sgn, unsigned size, int d, int n) { nsh(b, q, !sgn, 8u << size, 0x14, d, n); }
/* A constant in every byte, or every halfword or word made of a byte. */
static void vmovi8(a64_buf *b, int d, unsigned imm8) { nmovi(b, 0, 0xE, imm8, d); }
static void vmovi16(a64_buf *b, int d, unsigned imm8) { nmovi(b, 0, 0x8, imm8, d); }
static void vmovi32(a64_buf *b, int d, unsigned imm8, unsigned shift) { nmovi(b, 0, shift / 4, imm8, d); }
static void vzero(a64_buf *b, int d) { nmovi(b, 1, 0xE, 0, d); } /* movi vd.2d, #0 */
/* Any 32-bit value in every word, or 16-bit one in every halfword (w9). */
static void vdup32(a64_buf *b, int d, uint32_t v)
{
    a64_mov32(b, 9, v);
    ndup_w(b, 2, d, 9);
}
static void vdup16(a64_buf *b, int d, uint32_t v)
{
    a64_mov32(b, 9, v & 0xFFFF);
    ndup_w(b, 1, d, 9);
}

/* ------------------------------------------------------------------ */
/* Operands and results */

static void vbase(tctx *t) { a64_addsub_imm(&t->b, A64_ADDI, true, XV, HC, VROFF); }

/* Guest register r into q, its elements of `size` made the host's order. */
static void vld(tctx *t, int q, int r, unsigned size)
{
    nldq(&t->b, q, XV, 16u * (uint32_t)r);
    vrev(&t->b, size, q);
}
static void vst(tctx *t, int q, int r, unsigned size)
{
    vrev(&t->b, size, q);
    nstq(&t->b, q, XV, 16u * (uint32_t)r);
}

/* VSCR[SAT] set (w9, w10). */
static void set_sat(tctx *t)
{
    a64_buf *b = &t->b;
    a64_ldst(b, A64_LDRW, 10, HC, VSCROFF);
    a64_movz(b, false, 9, 1, 0);
    a64_log(b, A64_ORR, 10, 10, 9);
    a64_ldst(b, A64_STRW, 10, HC, VSCROFF);
}

/* VSCR[SAT] set if any byte of q is not zero.  Uses w9, w10. */
static void sat_if_any(tctx *t, int q)
{
    a64_buf *b = &t->b;
    nacross(b, 1, 0, 0x0A, q, q); /* umaxv */
    a64_fmov_to_gp(b, false, 9, q);
    uint32_t skip = a64_here(b);
    a64_cbz(b, false, 9, 0);
    set_sat(t);
    a64_patch_here(b, skip);
}

/* SAT where a saturated result in q differs from the unsaturated one in
 * `other` (which is lost). */
static void sat_compare(tctx *t, int q, int other)
{
    veor(&t->b, other, q, other);
    sat_if_any(t, other);
}

/* Non-Java mode: denormal lanes of q made zeros of their sign (v6, v7). */
static void flush(a64_buf *b, int q)
{
    vmovi32(b, 7, 0x80, 16);          /* 0x00800000, the least normal */
    vmov(b, 6, q);
    nmovi(b, 1, 0x7, 0x80, 6);        /* bic v6.4s, #0x80, lsl #24: |x| */
    n3(b, 1, 2, O_CMGT, 7, 7, 6);     /* cmhi: exponent zero */
    vand(b, 6, 6, 7);
    veor(b, q, q, 6);                 /* the sign left */
}

/* The VSCR into w11 and, when NJ is set, operands q[0..n) flushed. */
static void nj_in(tctx *t, const int *qs, int n)
{
    a64_buf *b = &t->b;
    a64_ldst(b, A64_LDRW, 11, HC, VSCROFF);
    uint32_t skip = a64_here(b);
    a64_tbz(b, false, 11, 16, 0);
    for (int i = 0; i < n; i++)
        flush(b, qs[i]);
    a64_patch_here(b, skip);
}

static void nj_out(tctx *t, int q)
{
    a64_buf *b = &t->b;
    uint32_t skip = a64_here(b);
    a64_tbz(b, false, 11, 16, 0);
    flush(b, q);
    a64_patch_here(b, skip);
}

/* A floating-point result in q for vD, made the interpreter's: flushed
 * (NJ, w11 from nj_in), a NaN it made the default one, and where an
 * operand (of the registers in `ops`, first to last the one that wins) is
 * a NaN, that operand quieted.  Uses v4-v7. */
static void fp_result(tctx *t, int q, int d, const int *ops, int nops)
{
    a64_buf *b = &t->b;
    nj_out(t, q);
    n3(b, 0, 0, O_FCM, 4, q, q); /* fcmeq: ones where not a NaN */
    vdup32(b, 5, DEFAULT_VNAN);
    n3(b, 1, 3, O_LOGIC, q, 5, 4); /* bif */
    vmovi32(b, 7, 0x40, 16);       /* the quiet bit */
    for (int i = nops - 1; i >= 0; i--) {
        n3(b, 0, 0, O_FCM, 4, ops[i], ops[i]);
        vorr(b, 6, ops[i], 7);
        n3(b, 1, 3, O_LOGIC, q, 6, 4);
    }
    vst(t, q, d, 2);
}

/* v4 <- the bytes 0, 1, ... 15 (a literal in the code). */
static void viota(a64_buf *b, int q)
{
    a64_emit(b, 0x9C000000u | 2u << 5 | (uint32_t)q); /* ldr q, #8 */
    a64_b(b, 5);
    a64_emit(b, 0x03020100u);
    a64_emit(b, 0x07060504u);
    a64_emit(b, 0x0B0A0908u);
    a64_emit(b, 0x0F0E0D0Cu);
}

/* CR6 from a compare's result in q (Rc): LT all true, EQ none (for
 * vcmpbfp only EQ, all within bounds). */
static void vcr6(tctx *t, int q, bool bounds)
{
    if (t->cr_dead[t->at] & (1 << 6))
        return;
    a64_buf *b = &t->b;
    nacross(b, 1, 0, 0x0A, 5, q); /* umaxv: 0 when none */
    a64_fmov_to_gp(b, false, 10, 5);
    a64_cmp_imm(b, 10, 0);
    a64_cset(b, 10, A64_EQ);
    a64_lsl(b, 10, 10, 1);
    if (!bounds) {
        nacross(b, 1, 0, 0x1A, 5, q); /* uminv: 0xFF when all */
        a64_fmov_to_gp(b, false, 9, 5);
        a64_ubfx(b, 9, 9, 0, 1);
        a64_logic(b, A64_ORR, false, 10, 10, 9, 0, 3);
    }
    bits_into(t, 10, FIELD(cr), 4, 4, 11);
}

/* ------------------------------------------------------------------ */
/* Opcode 4 */

/* Element-wise on vA and vB of `size`: one instruction (u, opc); the
 * saturating ones also made modular (add, or sub) for SAT. */
static void vbin(tctx *t, uint32_t op, unsigned size, unsigned u, unsigned opc)
{
    vld(t, 0, VA(op), size);
    vld(t, 1, VB(op), size);
    n3(&t->b, u, size, opc, 3, 0, 1);
    vst(t, 3, VD(op), size);
}

/* The logical ones: bytes, whatever the element. */
static void vlogic(tctx *t, uint32_t op, unsigned u, unsigned size)
{
    vld(t, 0, VA(op), 0);
    vld(t, 1, VB(op), 0);
    n3(&t->b, u, size, O_LOGIC, 3, 0, 1);
    vst(t, 3, VD(op), 0);
}

static void vbin_sat(tctx *t, uint32_t op, unsigned size, unsigned u, unsigned opc, bool sub)
{
    vld(t, 0, VA(op), size);
    vld(t, 1, VB(op), size);
    n3(&t->b, u, size, opc, 3, 0, 1);
    n3(&t->b, sub, size, O_ADD, 4, 0, 1);
    sat_compare(t, 3, 4);
    vst(t, 3, VD(op), size);
}

/* vrl*, vsl*, vsr*, vsra*: each element by the low bits of vB's. */
static void vshift(tctx *t, uint32_t op, unsigned size, int kind /* 0 rotate, 1 left, 2 right, 3 algebraic */)
{
    a64_buf *b = &t->b;
    unsigned bits = 8u << size;
    vld(t, 0, VA(op), size);
    vld(t, 1, VB(op), size);
    if (size == 0)
        vmovi8(b, 4, bits - 1);
    else if (size == 1)
        vmovi16(b, 4, bits - 1);
    else
        vmovi32(b, 4, bits - 1, 0);
    vand(b, 5, 1, 4); /* n */
    switch (kind) {
    case 0:
        n3(b, 1, size, O_SHL, 3, 0, 5);
        if (size == 0)
            vmovi8(b, 4, bits);
        else if (size == 1)
            vmovi16(b, 4, bits);
        else
            vmovi32(b, 4, bits, 0);
        n3(b, 1, size, O_ADD, 5, 5, 4); /* n - bits: a right shift by bits - n */
        n3(b, 1, size, O_SHL, 6, 0, 5);
        vorr(b, 3, 3, 6);
        break;
    case 1:
        n3(b, 1, size, O_SHL, 3, 0, 5);
        break;
    default:
        vneg(b, size, 5, 5);
        n3(b, kind == 2, size, O_SHL, 3, 0, 5);
        break;
    }
    vst(t, 3, VD(op), size);
}

/* The saturating packs: vA's elements then vB's narrowed (from `size`),
 * sgn_in whether they are signed, sgn_out whether the result is. */
static void vpack_sat(tctx *t, uint32_t op, unsigned size, bool sgn_in, bool sgn_out)
{
    a64_buf *b = &t->b;
    vld(t, 0, VA(op), size);
    vld(t, 1, VB(op), size);
    unsigned u = sgn_in ? !sgn_out : 1, opc = sgn_in && !sgn_out ? 0x12 : 0x14; /* sqxtun / uqxtn, sqxtn */
    n2(b, false, u, size - 1, opc, 3, 0);
    n2(b, true, u, size - 1, opc, 3, 1);
    vxtl(b, false, sgn_out, size - 1, 4, 3);
    vxtl(b, true, sgn_out, size - 1, 5, 3);
    veor(b, 4, 4, 0);
    veor(b, 5, 5, 1);
    vorr(b, 4, 4, 5);
    sat_if_any(t, 4);
    vst(t, 3, VD(op), size - 1);
}

/* vmule*, vmulo*: even or odd elements of `size`, multiplied to twice it. */
static void vmul_eo(tctx *t, uint32_t op, unsigned size, bool odd, bool sgn)
{
    a64_buf *b = &t->b;
    unsigned w = size + 1, e = 8u << size;
    vld(t, 0, VA(op), size);
    vld(t, 1, VB(op), size);
    for (int q = 0; q < 2; q++) {
        if (!odd)
            vshl(b, w, q, q, e);
        vshr(b, sgn, w, q, q, e);
    }
    n3(b, 0, w, O_MUL, 3, 0, 1);
    vst(t, 3, VD(op), w);
}

/* vmhaddshs, vmhraddshs: (a*b [+ 0x4000]) >> 15, plus c, saturated. */
static void vmhadd(tctx *t, uint32_t op, bool round)
{
    a64_buf *b = &t->b;
    vld(t, 0, VA(op), 1);
    vld(t, 1, VB(op), 1);
    vld(t, 2, VC(op), 1);
    n3l(b, false, 0, 1, 0xC, 4, 0, 1); /* smull */
    n3l(b, true, 0, 1, 0xC, 5, 0, 1);  /* smull2 */
    if (round) {
        vmovi32(b, 6, 0x40, 8);
        n3(b, 0, 2, O_ADD, 4, 4, 6);
        n3(b, 0, 2, O_ADD, 5, 5, 6);
    }
    vshr(b, true, 2, 4, 4, 15);
    vshr(b, true, 2, 5, 5, 15);
    vxtl(b, false, true, 1, 6, 2);
    vxtl(b, true, true, 1, 7, 2);
    n3(b, 0, 2, O_ADD, 4, 4, 6);
    n3(b, 0, 2, O_ADD, 5, 5, 7);
    n2(b, false, 0, 1, 0x14, 3, 4); /* sqxtn */
    n2(b, true, 0, 1, 0x14, 3, 5);
    vxtl(b, false, true, 1, 6, 3);
    vxtl(b, true, true, 1, 7, 3);
    veor(b, 6, 6, 4);
    veor(b, 7, 7, 5);
    vorr(b, 6, 6, 7);
    sat_if_any(t, 6);
    vst(t, 3, VD(op), 1);
}

static bool emit_va(tctx *t, uint32_t op)
{
    a64_buf *b = &t->b;
    int d = VD(op);
    switch (op & 0x3F) {
    case 32: vmhadd(t, op, false); return true; /* vmhaddshs */
    case 33: vmhadd(t, op, true); return true;  /* vmhraddshs */
    case 34: /* vmladduhm */
        vld(t, 0, VA(op), 1);
        vld(t, 1, VB(op), 1);
        vld(t, 2, VC(op), 1);
        n3(b, 0, 1, O_MLA, 2, 0, 1);
        vst(t, 2, d, 1);
        return true;
    case 36: /* vmsumubm */
    case 37: /* vmsummbm (signed bytes of vA by unsigned of vB) */
        vld(t, 0, VA(op), 0);
        vld(t, 1, VB(op), 0);
        vld(t, 2, VC(op), 2);
        if ((op & 0x3F) == 36) {
            n3l(b, false, 1, 0, 0xC, 4, 0, 1); /* umull */
            n3l(b, true, 1, 0, 0xC, 5, 0, 1);
            n2(b, true, 1, 1, 0x02, 4, 4); /* uaddlp */
            n2(b, true, 1, 1, 0x02, 5, 5);
        } else {
            vxtl(b, false, true, 0, 4, 0);
            vxtl(b, false, false, 0, 6, 1);
            n3(b, 0, 1, O_MUL, 4, 4, 6);
            vxtl(b, true, true, 0, 5, 0);
            vxtl(b, true, false, 0, 6, 1);
            n3(b, 0, 1, O_MUL, 5, 5, 6);
            n2(b, true, 0, 1, 0x02, 4, 4); /* saddlp */
            n2(b, true, 0, 1, 0x02, 5, 5);
        }
        n3(b, 0, 2, O_ADDP, 3, 4, 5);
        n3(b, 0, 2, O_ADD, 3, 3, 2);
        vst(t, 3, d, 2);
        return true;
    case 38: /* vmsumuhm */
    case 40: /* vmsumshm */
        vld(t, 0, VA(op), 1);
        vld(t, 1, VB(op), 1);
        vld(t, 2, VC(op), 2);
        n3l(b, false, (op & 0x3F) == 38, 1, 0xC, 4, 0, 1);
        n3l(b, true, (op & 0x3F) == 38, 1, 0xC, 5, 0, 1);
        n3(b, 0, 2, O_ADDP, 3, 4, 5);
        n3(b, 0, 2, O_ADD, 3, 3, 2);
        vst(t, 3, d, 2);
        return true;
    case 42: /* vsel */
        vld(t, 0, VA(op), 0);
        vld(t, 1, VB(op), 0);
        vld(t, 2, VC(op), 0);
        n3(b, 1, 1, O_LOGIC, 2, 1, 0); /* bsl: vC's ones from vB, zeros from vA */
        vst(t, 2, d, 0);
        return true;
    case 43: /* vperm */
        vld(t, 0, VA(op), 0);
        vld(t, 1, VB(op), 0);
        vld(t, 2, VC(op), 0);
        vmovi8(b, 4, 0x1F);
        vand(b, 4, 2, 4);
        ntbl(b, 3, 0, 1, 4);
        vst(t, 3, d, 0);
        return true;
    case 44: /* vsldoi */
        vld(t, 0, VA(op), 0);
        vld(t, 1, VB(op), 0);
        next(b, 3, 0, 1, (op >> 6) & 15);
        vst(t, 3, d, 0);
        return true;
    case 46: /* vmaddfp: vA*vC + vB, rounded once */
    case 47: { /* vnmsubfp: -(vA*vC - vB) */
        vld(t, 0, VA(op), 2);
        vld(t, 1, VB(op), 2);
        vld(t, 2, VC(op), 2);
        static const int ops[] = { 0, 1, 2 };
        nj_in(t, ops, 3);
        if ((op & 0x3F) == 46)
            vmov(b, 3, 1);
        else
            n2(b, true, 1, 2, 0x0F, 3, 1); /* fneg */
        n3(b, 0, 0, O_FMLA, 3, 0, 2);
        if ((op & 0x3F) == 47)
            n2(b, true, 1, 2, 0x0F, 3, 3);
        fp_result(t, 3, d, ops, 3);
        return true;
    }
    case 39: /* vmsumuhs */
    case 41: { /* vmsumshs: the sums in 64 bits, saturated to 32 */
        bool sgn = (op & 0x3F) == 41;
        vld(t, 0, VA(op), 1);
        vld(t, 1, VB(op), 1);
        vld(t, 2, VC(op), 2);
        n3l(b, false, !sgn, 1, 0xC, 4, 0, 1); /* [us]mull */
        n3l(b, true, !sgn, 1, 0xC, 5, 0, 1);
        n2(b, true, !sgn, 2, 0x02, 4, 4);     /* [us]addlp .2d */
        n2(b, true, !sgn, 2, 0x02, 5, 5);
        vxtl(b, false, sgn, 2, 6, 2);
        vxtl(b, true, sgn, 2, 7, 2);
        n3(b, 0, 3, O_ADD, 4, 4, 6);
        n3(b, 0, 3, O_ADD, 5, 5, 7);
        n2(b, false, !sgn, 2, 0x14, 3, 4);    /* [us]qxtn */
        n2(b, true, !sgn, 2, 0x14, 3, 5);
        vxtl(b, false, sgn, 2, 6, 3);
        vxtl(b, true, sgn, 2, 7, 3);
        veor(b, 6, 6, 4);
        veor(b, 7, 7, 5);
        vorr(b, 6, 6, 7);
        sat_if_any(t, 6);
        vst(t, 3, d, 2);
        return true;
    }
    default:
        return false;
    }
}

/* VC form: the compares. */
static bool emit_vc(tctx *t, uint32_t op)
{
    a64_buf *b = &t->b;
    int xo = (int)(op & 0x3FF);
    unsigned size = 0, u = 0, opc = 0;
    bool fp = false;
    switch (xo) {
    case 6: size = 0; u = 1; opc = O_CMEQ; break;
    case 518: size = 0; u = 1; opc = O_CMGT; break; /* cmhi */
    case 774: size = 0; u = 0; opc = O_CMGT; break;
    case 70: size = 1; u = 1; opc = O_CMEQ; break;
    case 582: size = 1; u = 1; opc = O_CMGT; break;
    case 838: size = 1; u = 0; opc = O_CMGT; break;
    case 134: size = 2; u = 1; opc = O_CMEQ; break;
    case 646: size = 2; u = 1; opc = O_CMGT; break;
    case 902: size = 2; u = 0; opc = O_CMGT; break;
    case 198: size = 0; u = 0; fp = true; break; /* fcmeq */
    case 454: size = 0; u = 1; fp = true; break; /* fcmge */
    case 710: size = 2; u = 1; fp = true; break; /* fcmgt */
    case 966: fp = true; break;
    default: return false;
    }
    vld(t, 0, VA(op), fp ? 2 : size);
    vld(t, 1, VB(op), fp ? 2 : size);
    if (fp) {
        static const int ops[] = { 0, 1 };
        nj_in(t, ops, 2);
        if (xo == 966) { /* bit 31: not vA <= vB; bit 30: not vA >= -vB */
            n3(b, 1, 0, O_FCM, 3, 1, 0);   /* vB >= vA */
            n2(b, true, 1, 2, 0x0F, 4, 1); /* -vB */
            n3(b, 1, 0, O_FCM, 4, 0, 4);   /* vA >= -vB */
            vnot(b, 3, 3);
            vnot(b, 4, 4);
            vmovi32(b, 5, 0x80, 24);
            vand(b, 3, 3, 5);
            vmovi32(b, 5, 0x40, 24);
            vand(b, 4, 4, 5);
            vorr(b, 3, 3, 4);
            if (op & 0x400)
                vcr6(t, 3, true);
            vst(t, 3, VD(op), 2);
            return true;
        }
        n3(b, u, size, O_FCM, 3, 0, 1);
    } else {
        n3(b, u, size, opc, 3, 0, 1);
    }
    if (op & 0x400)
        vcr6(t, 3, false);
    vst(t, 3, VD(op), 0); /* all ones or zeros: in any order */
    return true;
}

/* vctuxs, vctsxs: toward zero after scaling by 2^uimm, saturating. */
static void vconvert_out(tctx *t, uint32_t op, bool sgn)
{
    a64_buf *b = &t->b;
    unsigned uimm = UIMM5(op);
    vld(t, 1, VB(op), 2);
    if (uimm)
        nsh(b, true, !sgn, 64 - uimm, 0x1F, 3, 1); /* fcvtz[su] #fbits */
    else
        n2(b, true, !sgn, 2, 0x1B, 3, 1);
    /* SAT where the scaled value truncated is out of range: unsigned,
     * vB <= -2^-uimm or vB >= 2^(32-uimm); signed, vB < -2^(31-uimm) or
     * vB >= 2^(31-uimm) (a NaN neither; it gives 0). */
    if (sgn) {
        vdup32(b, 4, 0x80000000u | (127u + 31 - uimm) << 23);
        n3(b, 1, 2, O_FCM, 4, 4, 1); /* fcmgt: lo > vB */
        vdup32(b, 5, (127u + 31 - uimm) << 23);
    } else {
        vdup32(b, 4, 0x80000000u | (127u - uimm) << 23);
        n3(b, 1, 0, O_FCM, 4, 4, 1); /* fcmge: lo >= vB */
        vdup32(b, 5, (127u + 32 - uimm) << 23);
    }
    n3(b, 1, 0, O_FCM, 5, 1, 5); /* vB >= hi */
    vorr(b, 4, 4, 5);
    sat_if_any(t, 4);
    vst(t, 3, VD(op), 2);
}

/* Floating-point VX forms. */
static bool emit_vfp(tctx *t, uint32_t op, int xo)
{
    a64_buf *b = &t->b;
    int d = VD(op);
    static const int ab[] = { 0, 1 }, bonly[] = { 1 };
    switch (xo) {
    case 10: case 74: case 1034: case 1098: /* vaddfp, vsubfp, vmaxfp, vminfp */
        vld(t, 0, VA(op), 2);
        vld(t, 1, VB(op), 2);
        nj_in(t, ab, 2);
        n3(b, 0, xo == 74 || xo == 1098 ? 2 : 0, xo < 1000 ? O_FADD : O_FMAX, 3, 0, 1);
        fp_result(t, 3, d, ab, 2);
        return true;
    case 266: /* vrefp: 1/x, rounded once (the interpreter's in double, then single: the same) */
        vld(t, 1, VB(op), 2);
        nj_in(t, bonly, 1);
        nmovi(b, 0, 0xF, 0x70, 4); /* fmov v4.4s, #1.0 */
        n3(b, 1, 0, O_FDIV, 3, 4, 1);
        fp_result(t, 3, d, bonly, 1);
        return true;
    case 330: /* vrsqrtefp: 1/sqrt(x) in double, then single */
        vld(t, 1, VB(op), 2);
        nj_in(t, bonly, 1);
        n2(b, false, 0, 1, 0x17, 4, 1); /* fcvtl */
        n2(b, true, 0, 1, 0x17, 5, 1);  /* fcvtl2 */
        n2(b, true, 1, 3, 0x1F, 4, 4);  /* fsqrt .2d */
        n2(b, true, 1, 3, 0x1F, 5, 5);
        nmovi(b, 1, 0xF, 0x70, 6);      /* fmov v6.2d, #1.0 */
        n3(b, 1, 1, O_FDIV, 4, 6, 4);
        n3(b, 1, 1, O_FDIV, 5, 6, 5);
        n2(b, false, 0, 1, 0x16, 3, 4); /* fcvtn */
        n2(b, true, 0, 1, 0x16, 3, 5);  /* fcvtn2 */
        fp_result(t, 3, d, bonly, 1);
        return true;
    case 522: case 586: case 650: case 714: { /* vrfin, vrfiz, vrfip, vrfim */
        vld(t, 1, VB(op), 2);
        nj_in(t, bonly, 1);
        unsigned size = xo == 522 || xo == 714 ? 0 : 2, opc = xo == 522 || xo == 650 ? 0x18 : 0x19;
        n2(b, true, 0, size, opc, 3, 1);
        fp_result(t, 3, d, bonly, 1);
        return true;
    }
    case 778: case 842: { /* vcfux, vcfsx: integers over 2^uimm */
        unsigned uimm = UIMM5(op);
        bool u = xo == 778;
        vld(t, 1, VB(op), 2);
        if (uimm)
            nsh(b, true, u, 64 - uimm, 0x1C, 3, 1);
        else
            n2(b, true, u, 0, 0x1D, 3, 1);
        vst(t, 3, d, 2);
        return true;
    }
    case 906: vconvert_out(t, op, false); return true; /* vctuxs */
    case 970: vconvert_out(t, op, true); return true;  /* vctsxs */
    default:
        return false; /* vexptefp, vlogefp */
    }
}

static bool emit_vx(tctx *t, uint32_t op)
{
    a64_buf *b = &t->b;
    int xo = (int)(op & 0x7FF), d = VD(op);
    switch (xo) {
    /* Modulo add and subtract */
    case 0: vbin(t, op, 0, 0, O_ADD); return true;    /* vaddubm */
    case 64: vbin(t, op, 1, 0, O_ADD); return true;   /* vadduhm */
    case 128: vbin(t, op, 2, 0, O_ADD); return true;  /* vadduwm */
    case 1024: vbin(t, op, 0, 1, O_ADD); return true; /* vsububm */
    case 1088: vbin(t, op, 1, 1, O_ADD); return true; /* vsubuhm */
    case 1152: vbin(t, op, 2, 1, O_ADD); return true; /* vsubuwm */
    case 384: /* vaddcuw */
    case 1408: /* vsubcuw: 1 where no borrow */
        vld(t, 0, VA(op), 2);
        vld(t, 1, VB(op), 2);
        if (xo == 384) {
            n3(b, 0, 2, O_ADD, 4, 0, 1);
            n3(b, 1, 2, O_CMGT, 3, 0, 4); /* cmhi: the sum wrapped */
        } else {
            n3(b, 1, 2, O_CMGE, 3, 0, 1); /* cmhs */
        }
        vshr(b, false, 2, 3, 3, 31);
        vst(t, 3, d, 2);
        return true;
    /* Saturating add and subtract */
    case 512: vbin_sat(t, op, 0, 1, O_QADD, false); return true;  /* vaddubs */
    case 576: vbin_sat(t, op, 1, 1, O_QADD, false); return true;  /* vadduhs */
    case 640: vbin_sat(t, op, 2, 1, O_QADD, false); return true;  /* vadduws */
    case 768: vbin_sat(t, op, 0, 0, O_QADD, false); return true;  /* vaddsbs */
    case 832: vbin_sat(t, op, 1, 0, O_QADD, false); return true;  /* vaddshs */
    case 896: vbin_sat(t, op, 2, 0, O_QADD, false); return true;  /* vaddsws */
    case 1536: vbin_sat(t, op, 0, 1, O_QSUB, true); return true;  /* vsububs */
    case 1600: vbin_sat(t, op, 1, 1, O_QSUB, true); return true;  /* vsubuhs */
    case 1664: vbin_sat(t, op, 2, 1, O_QSUB, true); return true;  /* vsubuws */
    case 1792: vbin_sat(t, op, 0, 0, O_QSUB, true); return true;  /* vsubsbs */
    case 1856: vbin_sat(t, op, 1, 0, O_QSUB, true); return true;  /* vsubshs */
    case 1920: vbin_sat(t, op, 2, 0, O_QSUB, true); return true;  /* vsubsws */
    /* Maximum, minimum, average */
    case 2: vbin(t, op, 0, 1, O_MAX); return true;
    case 66: vbin(t, op, 1, 1, O_MAX); return true;
    case 130: vbin(t, op, 2, 1, O_MAX); return true;
    case 258: vbin(t, op, 0, 0, O_MAX); return true;
    case 322: vbin(t, op, 1, 0, O_MAX); return true;
    case 386: vbin(t, op, 2, 0, O_MAX); return true;
    case 514: vbin(t, op, 0, 1, O_MIN); return true;
    case 578: vbin(t, op, 1, 1, O_MIN); return true;
    case 642: vbin(t, op, 2, 1, O_MIN); return true;
    case 770: vbin(t, op, 0, 0, O_MIN); return true;
    case 834: vbin(t, op, 1, 0, O_MIN); return true;
    case 898: vbin(t, op, 2, 0, O_MIN); return true;
    case 1026: vbin(t, op, 0, 1, O_RHADD); return true;
    case 1090: vbin(t, op, 1, 1, O_RHADD); return true;
    case 1154: vbin(t, op, 2, 1, O_RHADD); return true;
    case 1282: vbin(t, op, 0, 0, O_RHADD); return true;
    case 1346: vbin(t, op, 1, 0, O_RHADD); return true;
    case 1410: vbin(t, op, 2, 0, O_RHADD); return true;
    /* Logical */
    case 1028: vlogic(t, op, 0, 0); return true; /* vand */
    case 1092: vlogic(t, op, 0, 1); return true; /* vandc: bic */
    case 1156: vlogic(t, op, 0, 2); return true; /* vor */
    case 1220: vlogic(t, op, 1, 0); return true; /* vxor: eor */
    case 1284: /* vnor */
        vld(t, 0, VA(op), 0);
        vld(t, 1, VB(op), 0);
        vorr(b, 3, 0, 1);
        vnot(b, 3, 3);
        vst(t, 3, d, 0);
        return true;
    /* Rotates and shifts by element */
    case 4: vshift(t, op, 0, 0); return true;
    case 68: vshift(t, op, 1, 0); return true;
    case 132: vshift(t, op, 2, 0); return true;
    case 260: vshift(t, op, 0, 1); return true;
    case 324: vshift(t, op, 1, 1); return true;
    case 388: vshift(t, op, 2, 1); return true;
    case 516: vshift(t, op, 0, 2); return true;
    case 580: vshift(t, op, 1, 2); return true;
    case 644: vshift(t, op, 2, 2); return true;
    case 772: vshift(t, op, 0, 3); return true;
    case 836: vshift(t, op, 1, 3); return true;
    case 900: vshift(t, op, 2, 3); return true;
    /* The whole register by bits (vsl, vsr) and octets (vslo, vsro), the
     * count in vB's last byte */
    case 452: case 708: case 1036: case 1100:
        vld(t, 0, VA(op), 0);
        vld(t, 1, VB(op), 0);
        ndup_elem(b, 0, 5, 1, 15);
        if (xo == 452 || xo == 708) {
            vmovi8(b, 4, 7);
            vand(b, 5, 5, 4);  /* n */
            vzero(b, 7);
            vmovi8(b, 4, 8);
            if (xo == 452) {   /* vsl: a << n | the next byte >> (8 - n) */
                next(b, 6, 0, 7, 1);
                n3(b, 1, 0, O_ADD, 4, 5, 4); /* n - 8 */
                n3(b, 1, 0, O_SHL, 3, 0, 5);
            } else {           /* vsr: a >> n | the one before << (8 - n) */
                next(b, 6, 7, 0, 15);
                n3(b, 1, 0, O_ADD, 4, 4, 5); /* 8 - n */
                vneg(b, 0, 5, 5);
                n3(b, 1, 0, O_SHL, 3, 0, 5);
            }
            n3(b, 1, 0, O_SHL, 6, 6, 4);
            vorr(b, 3, 3, 6);
        } else {
            vshr(b, false, 0, 5, 5, 3);
            vmovi8(b, 4, 15);
            vand(b, 5, 5, 4);  /* n */
            viota(b, 4);
            n3(b, xo == 1100, 0, O_ADD, 4, 4, 5); /* i + n, or i - n (out of range: 0) */
            ntbl(b, 3, 0, 0, 4);
        }
        vst(t, 3, d, 0);
        return true;
    /* Merges */
    case 12: case 268: case 76: case 332: case 140: case 396: {
        unsigned size = xo == 12 || xo == 268 ? 0 : xo == 76 || xo == 332 ? 1 : 2;
        vld(t, 0, VA(op), 0);
        vld(t, 1, VB(op), 0);
        nperm(b, size, xo == 12 || xo == 76 || xo == 140 ? 3 : 7, 3, 0, 1);
        vst(t, 3, d, 0);
        return true;
    }
    /* Splats */
    case 524: case 588: case 652: {
        unsigned size = xo == 524 ? 0 : xo == 588 ? 1 : 2;
        vld(t, 1, VB(op), 0);
        ndup_elem(b, size, 3, 1, UIMM5(op) & (15u >> size));
        vst(t, 3, d, 0);
        return true;
    }
    case 780: /* vspltisb */
        vmovi8(b, 3, (uint32_t)SIMM5(op) & 0xFF);
        vst(t, 3, d, 0);
        return true;
    case 844: /* vspltish */
        vdup16(b, 3, (uint32_t)SIMM5(op));
        vst(t, 3, d, 1);
        return true;
    case 908: /* vspltisw */
        vdup32(b, 3, (uint32_t)SIMM5(op));
        vst(t, 3, d, 2);
        return true;
    /* Packs */
    case 14: case 78: /* vpkuhum, vpkuwum: the low halves, which are the odd ones */
        vld(t, 0, VA(op), 0);
        vld(t, 1, VB(op), 0);
        nperm(b, xo == 14 ? 0 : 1, 5, 3, 0, 1);
        vst(t, 3, d, 0);
        return true;
    case 142: vpack_sat(t, op, 1, false, false); return true; /* vpkuhus */
    case 270: vpack_sat(t, op, 1, true, false); return true;  /* vpkshus */
    case 398: vpack_sat(t, op, 1, true, true); return true;   /* vpkshss */
    case 206: vpack_sat(t, op, 2, false, false); return true; /* vpkuwus */
    case 334: vpack_sat(t, op, 2, true, false); return true;  /* vpkswus */
    case 462: vpack_sat(t, op, 2, true, true); return true;   /* vpkswss */
    /* Unpacks, sign-extended */
    case 526: case 654: /* vupkhsb, vupklsb */
        vld(t, 1, VB(op), 0);
        vxtl(b, xo == 654, true, 0, 3, 1);
        vst(t, 3, d, 1);
        return true;
    case 590: case 718: /* vupkhsh, vupklsh */
        vld(t, 1, VB(op), 1);
        vxtl(b, xo == 718, true, 1, 3, 1);
        vst(t, 3, d, 2);
        return true;
    case 846: case 974: /* vupkhpx, vupklpx: 1:5:5:5 to 8:8:8:8 */
        vld(t, 1, VB(op), 1);
        vxtl(b, xo == 974, false, 1, 4, 1);
        vmovi32(b, 5, 0x1F, 0);
        vand(b, 3, 4, 5);
        vshl(b, 2, 6, 4, 3);
        vmovi32(b, 5, 0x1F, 8);
        vand(b, 6, 6, 5);
        vorr(b, 3, 3, 6);
        vshl(b, 2, 6, 4, 6);
        vmovi32(b, 5, 0x1F, 16);
        vand(b, 6, 6, 5);
        vorr(b, 3, 3, 6);
        vshl(b, 2, 6, 4, 16);      /* the 1, sign-extended */
        vshr(b, true, 2, 6, 6, 31);
        vmovi32(b, 5, 0xFF, 24);
        vand(b, 6, 6, 5);
        vorr(b, 3, 3, 6);
        vst(t, 3, d, 2);
        return true;
    case 782: /* vpkpx: 8:8:8:8 to 1:5:5:5 */
        vld(t, 0, VA(op), 2);
        vld(t, 1, VB(op), 2);
        vmovi32(b, 5, 0xFC, 8);
        vmovi32(b, 7, 0x1F, 0);
        for (int q = 0; q < 2; q++) {
            vshr(b, false, 2, 4, q, 9); /* bit 24 and bits 19-23 */
            vand(b, 4, 4, 5);
            vshr(b, false, 2, 6, q, 11);
            vand(b, 6, 6, 7);
            vshl(b, 2, 6, 6, 5);
            vorr(b, 4, 4, 6);
            vshr(b, false, 2, 6, q, 3);
            vand(b, 6, 6, 7);
            vorr(b, q, 4, 6);
        }
        n2(b, false, 0, 1, 0x12, 3, 0); /* xtn */
        n2(b, true, 0, 1, 0x12, 3, 1);
        vst(t, 3, d, 1);
        return true;
    /* Even and odd multiplies */
    case 520: vmul_eo(t, op, 0, false, false); return true; /* vmuleub */
    case 8: vmul_eo(t, op, 0, true, false); return true;    /* vmuloub */
    case 776: vmul_eo(t, op, 0, false, true); return true;  /* vmulesb */
    case 264: vmul_eo(t, op, 0, true, true); return true;   /* vmulosb */
    case 584: vmul_eo(t, op, 1, false, false); return true; /* vmuleuh */
    case 72: vmul_eo(t, op, 1, true, false); return true;   /* vmulouh */
    case 840: vmul_eo(t, op, 1, false, true); return true;  /* vmulesh */
    case 328: vmul_eo(t, op, 1, true, true); return true;   /* vmulosh */
    /* Sums across, saturating */
    case 1544: case 1800: case 1608: { /* vsum4ubs, vsum4sbs, vsum4shs */
        bool sgn = xo != 1544;
        vld(t, 0, VA(op), xo == 1608 ? 1 : 0);
        vld(t, 1, VB(op), 2);
        if (xo != 1608)
            n2(b, true, !sgn, 0, 0x02, 0, 0); /* [su]addlp .8h */
        n2(b, true, !sgn, 1, 0x02, 0, 0);     /* [su]addlp .4s */
        n3(b, !sgn, 2, O_QADD, 3, 0, 1);
        n3(b, 0, 2, O_ADD, 4, 0, 1);
        sat_compare(t, 3, 4);
        vst(t, 3, d, 2);
        return true;
    }
    case 1672: /* vsum2sws: words 1 and 3, each a pair of vA's and vB's */
        vld(t, 0, VA(op), 2);
        vld(t, 1, VB(op), 2);
        n2(b, true, 0, 2, 0x02, 4, 0); /* saddlp .2d */
        vshr(b, true, 3, 5, 1, 32);    /* vB's words 1 and 3 */
        n3(b, 0, 3, O_ADD, 4, 4, 5);
        n2(b, false, 0, 2, 0x14, 3, 4); /* sqxtn */
        vxtl(b, false, true, 2, 6, 3);
        veor(b, 6, 6, 4);
        sat_if_any(t, 6);
        vxtl(b, false, false, 2, 3, 3);
        vshl(b, 3, 3, 3, 32);
        vst(t, 3, d, 2);
        return true;
    case 1928: { /* vsumsws: word 3, all of vA's and vB's word 3 */
        vld(t, 0, VA(op), 2);
        vld(t, 1, VB(op), 2);
        n2(b, true, 0, 2, 0x02, 4, 0); /* saddlp .2d */
        vshr(b, true, 3, 5, 1, 32);
        vzero(b, 7);
        next(b, 5, 5, 7, 8);           /* vB's word 3, then 0 */
        n3(b, 0, 3, O_ADD, 4, 4, 5);
        a64_emit(b, 0x5EF1B800u | 4u << 5 | 4u); /* addp d4, v4.2d */
        a64_emit(b, 0x5EA14800u | 4u << 5 | 3u); /* sqxtn s3, d4 */
        a64_fmov_to_gp(b, true, 9, 4);
        a64_fmov_to_gp(b, false, 10, 3);
        a64_sxtw(b, 10, 10);
        a64_addsub(b, A64_SUBS, true, A64_ZR, 9, 10, 0, 0);
        uint32_t same = a64_here(b);
        a64_bcond(b, A64_EQ, 0);
        set_sat(t);
        a64_patch_here(b, same);
        next(b, 3, 7, 3, 4);
        vst(t, 3, d, 2);
        return true;
    }
    /* The status and control register */
    case 1540: /* mfvscr */
        vzero(b, 3);
        a64_ldst(b, A64_LDRW, 9, HC, VSCROFF);
        nins_s(b, 3, 3, 9);
        vst(t, 3, d, 2);
        return true;
    case 1604: /* mtvscr */
        a64_ldst(b, A64_LDRW, 9, XV, 16u * VB(op) + 12);
        a64_rev(b, 9, 9);
        a64_mov32(b, 10, PPC_VSCR_NJ | PPC_VSCR_SAT);
        a64_log(b, A64_AND, 9, 9, 10);
        a64_ldst(b, A64_STRW, 9, HC, VSCROFF);
        return true;
    default:
        return emit_vfp(t, op, xo);
    }
}

static bool vc_known_jit(int xo)
{
    switch (xo) {
    case 6: case 70: case 134: case 198: case 454: case 518: case 582: case 646:
    case 710: case 774: case 838: case 902: case 966:
        return true;
    default:
        return false;
    }
}

static bool emit_vec4(tctx *t, uint32_t op)
{
    vbase(t);
    if (op & 0x20)
        return emit_va(t, op);
    if (vc_known_jit((int)(op & 0x3FF)))
        return emit_vc(t, op);
    return emit_vx(t, op);
}

/* ------------------------------------------------------------------ */
/* Opcode 31: the vector loads and stores, stream touches */

static bool emit_vec31(tctx *t, uint32_t op)
{
    a64_buf *b = &t->b;
    int xo = (int)XO10(op), s = VD(op);
    if (xo == 342 || xo == 374 || xo == 822) { /* dst(t), dstst(t), dss(all): hints */
        t->keeps_flags = true;
        return true;
    }
    if ((xo == 231 || xo == 487) && g_jit_store_pcs)
        return false; /* (the heap watch: the interpreter's stores name the instruction) */
    ldg0(t, 1, RA(op));
    ldg(t, 2, RB(op));
    a64_add(b, 1, 1, 2);
    switch (xo) {
    case 6: case 38: /* lvsl, lvsr: sh + i, or 16 - sh + i */
        a64_ubfx(b, 1, 1, 0, 4);
        if (xo == 38) {
            a64_movz(b, false, 9, 16, 0);
            a64_sub(b, 1, 9, 1);
        }
        ndup_w(b, 0, 5, 1);
        viota(b, 4);
        n3(b, 0, 0, O_ADD, 3, 4, 5);
        vbase(t);
        vst(t, 3, s, 0);
        t->keeps_flags = true;
        return true;
    case 7: case 39: case 71: case 103: case 359: /* lvebx, lvehx, lvewx, lvx, lvxl: the quadword */
        a64_lsr(b, 1, 1, 4);
        a64_lsl(b, 1, 1, 4);
        nldq_r(b, 0, JR_MEM, 1);
        vbase(t);
        vst(t, 0, s, 0);
        t->keeps_flags = true;
        return true;
    case 135: case 167: case 199: { /* stvebx, stvehx, stvewx: the element at the address */
        int size = xo == 135 ? 1 : xo == 167 ? 2 : 4;
        if (size > 1) {
            a64_lsr(b, 1, 1, size == 2 ? 1 : 2);
            a64_lsl(b, 1, 1, size == 2 ? 1 : 2);
        }
        a64_addsub_imm(b, A64_ADDI, true, XV, HC, VROFF + 16u * (uint32_t)s);
        a64_ubfx(b, 9, 1, 0, 4);
        a64_ldst_r(b, size == 1 ? A64_LDRB_R : size == 2 ? A64_LDRH_R : A64_LDRW_R, 2, XV, 9);
        if (size == 2)
            a64_rev16(b, 2, 2);
        else if (size == 4)
            a64_rev(b, 2, 2);
        store(t, size, false);
        return true;
    }
    case 231: case 487: { /* stvx, stvxl: inline unless watched or onto code */
        a64_lsr(b, 1, 1, 4);
        a64_lsl(b, 1, 1, 4);
        a64_ldpw(b, 9, 10, JR_CTX, (int)JIT_CTX(watch_lo));
        a64_addsub_imm(b, A64_ADDI, false, 11, 1, 15);
        a64_sub(b, 11, 11, 9);
        a64_addsub_imm(b, A64_ADDI, false, 10, 10, 15);
        a64_cmp(b, 11, 10); /* within 15 bytes before the range or in it */
        uint32_t slow1 = a64_here(b);
        a64_bcond(b, A64_LO, 0);
        a64_lsr(b, 9, 1, CODE_MAP_SHIFT);
        a64_ldst_r(b, A64_LDRB_R, 9, JR_MAP, 9);
        uint32_t slow2 = a64_here(b);
        a64_cbz(b, true, 9, 0);
        vbase(t);
        nldq(b, 0, XV, 16u * (uint32_t)s);
        nstq_r(b, 0, JR_MEM, 1);
        uint32_t done = a64_here(b);
        a64_b(b, 0);
        a64_patch_here(b, slow1);
        a64_patch_here(b, slow2);
        execute(t, op);
        a64_patch_here(b, done);
        t->stored = true;
        return true;
    }
    default:
        return false;
    }
}
