/*
 * AltiVec in the PowerPC JIT: the vector instructions (ppc_vec.c's set)
 * translated to NEON, included by ppc_jit.c (on x86-64, lowered to SSE as
 * the rest is: jit_x64_vec.h).
 *
 * A vector register's home is the ppc_cpu (its 16 bytes in the guest's
 * order).  The guest's elements are big-endian, so for an instruction on
 * halfwords or words the register is byte-reversed within each element
 * (rev16, rev32): a lane then holds the element of the same number.  Byte
 * operations, merges, splats and permutes take the guest's order; the
 * logical ones any, so long as all their operands are in the same.
 *
 * Registers: a block keeps the vector registers it uses in host q
 * registers from their first use to its end (vcache, in tctx), each in
 * an order an instruction wanted (`form`), so a register used as words
 * again and again is reversed once, when it is loaded, and once more when
 * it is stored.  Which order is chosen by looking ahead: a first
 * translation notes what each instruction reads in which orders and what
 * it writes (vc_plan), and a register wanted in another order is
 * reordered in place or into a copy as the code after it wants it.  A
 * block that loops to its own start keeps its registers from round to
 * round ("A loop's registers", below).  The q registers are those of the pinned
 * doubles (jit.h, ppc_jit.c) whose FPRs the block's own floating-point
 * instructions don't name: v8-v31 on arm64; on x86-64 v16-v23, which the
 * lowering keeps in xmm6-xmm13 (the others' homes are 8 bytes of the
 * ppc_cpu, no room for a vector).  A double's q register is borrowed at
 * the first vector register put there, its value stored in the ppc_cpu,
 * and loaded again when the block gives it back.  It gives them all back,
 * storing what it changed, wherever something else may look at the
 * ppc_cpu or expect the pinned registers: at each exit (so chained blocks
 * and the dispatcher see the convention every block keeps), before an
 * instruction the interpreter runs (ppc_execute, vexptefp, vlogefp,
 * mfspr VRSAVE, ...) and before icbi.  A helper called on a path of its
 * own (a store's slow path: the store watch, a store into code; stvx's)
 * gets them back on that path, and they are loaded again after it, so the
 * paths join with the registers where they were.  A store that drops code
 * ahead leaves the block with them given back.  The pinned doubles thus
 * stay exact for everything outside the block's own code, and the
 * interpreter, snapshots and the debuggers see the ppc_cpu exact.  When
 * none is free (a block using every pinned FPR, ppc_jit_vector_registers
 * 0) an instruction loads its operands into v0 (vA), v1 (vB) and v2 (vC)
 * and stores its result, as before.  Each instruction works in v0-v7.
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
/* x12 made &cpu->vr, unless it is already. */
static void vxv(tctx *t)
{
    if (!t->vc.xv)
        vbase(t);
    t->vc.xv = true;
}

/* d <- n made from one order to another (orders as vcache's form). */
static void vreorder(a64_buf *b, int d, int n, unsigned from, unsigned to)
{
    if (from == to) {
        if (d != n)
            vmov(b, d, n);
        return;
    }
    if (from) {
        n2(b, true, from == 2, 0, from == 1 ? 0x01 : 0x00, d, n); /* rev16, rev32 */
        n = d;
    }
    if (to)
        n2(b, true, to == 2, 0, to == 1 ? 0x01 : 0x00, d, n);
}
/* Of the orders in `forms`, `want` if there, else the guest's, else any. */
static unsigned vpick(unsigned forms, unsigned want)
{
    if (forms & (1u << want))
        return want;
    if (forms & 1)
        return 0;
    return forms & 2 ? 1 : 2;
}

/* ---- The vector registers in host registers (vcache) ---- */

/* The FPR whose pinned double is host register h (pinned_fpr's inverse). */
static int vc_fpr(int h) { return h >= 16 ? h - 16 : 24 + (h - 8); }

BB_HOST static int vc_limit = 32;

/* The host registers a block may keep vector registers in: the pinned
 * doubles' (on x86-64 those with xmm homes) but for the FPRs its own
 * floating-point instructions name (all four fields taken as FPRs: loads'
 * and stores' rA too, which costs nothing much).  Those the interpreter
 * runs, and everything else, see the doubles put back first. */
static void vc_start(tctx *t, const uint32_t *ops, const enum kind *kinds, uint32_t n)
{
    memset(t->vc.host, -1, sizeof t->vc.host);
    memset(t->vc.guest, -1, sizeof t->vc.guest);
#if defined(__x86_64__)
    uint32_t pool = 0x00FF0000u; /* v16-v23: xmm6-xmm13 */
#else
    uint32_t pool = 0xFFFFFF00u; /* v8-v31 */
#endif
    for (uint32_t i = 0; i < n; i++) {
        uint32_t op = ops[i], o = OPCD(op);
        bool fp = (o >= 48 && o <= 55) || o == 59 || o == 63;
        if (o == 31)
            switch (XO10(op)) {
            case 535: case 567: case 599: case 631: case 663: case 695: case 727: case 759: case 983:
                fp = true;
                break;
            default:
                break;
            }
        if (!fp || kinds[i] != K_NATIVE)
            continue;
        for (int sh = 6; sh <= 21; sh += 5) {
            int h = pinned_fpr((int)(op >> sh) & 31);
            if (h >= 0)
                pool &= ~(1u << h);
        }
    }
    for (int k = 0, h = 0; h < 32; h++) /* (at most vc_limit of them) */
        if ((pool & (1u << h)) && k++ >= vc_limit)
            pool &= ~(1u << h);
    t->vc_pool = pool;
}

/* An instruction's start: nothing of it held yet. */
static void vc_begin(tctx *t)
{
    t->vc.busy = 0;
    t->vc_nreq = 0;
    t->vc_accept = 0;
}

/* ---- Looking ahead ---- */

enum { VU_WRITE = 0x80, VU_ANY = 7 };

/* The first translation (vc_plan) notes what the instruction does with r:
 * reads it in the orders m, or writes it (VU_WRITE). */
static void vc_note(tctx *t, int r, unsigned m)
{
    int i = t->at;
    if (!t->vu_dry)
        return;
    if (t->vu_n[i] >= 6) {
        t->vu_full = true;
        return;
    }
    t->vu_r[i][t->vu_n[i]] = (int8_t)r;
    t->vu_m[i][t->vu_n[i]++] = (uint8_t)m;
}

/* The orders the code from instruction `from` on wants r in: those the
 * first instruction reading it in particular orders takes (the logical
 * ones, which take any, passed over); 0 when it is written before that
 * (what it holds now is dead); at the block's end, the order it goes back
 * to the ppc_cpu in, or a loop's head wants.  0 too when nothing is
 * known. */
static unsigned vc_want(tctx *t, int r, int from)
{
    if (!t->vu_known)
        return 0;
    for (int i = from; i < (int)t->ninsn; i++) {
        bool written = false;
        for (int k = 0; k < t->vu_n[i]; k++)
            if (t->vu_r[i][k] == r) {
                unsigned m = t->vu_m[i][k];
                if (m & VU_WRITE)
                    written = true;
                else if (m != VU_ANY)
                    return m;
            }
        if (written)
            return 0;
    }
    if (t->loop && t->vc_head.host[r] >= 0)
        return t->vc_head.form[r];
    return 1;
}

static void vc_used(tctx *t, int h)
{
    t->vc.busy |= 1u << h;
    t->vc.last[h] = (uint16_t)(t->at + 1);
}

/* Register r's ppc_cpu copy made current (the host copy left in the
 * guest's order). */
static void vc_writeback(tctx *t, int r)
{
    vcache *v = &t->vc;
    int h = v->host[r];
    if (!(v->form[r] & 1)) {
        vreorder(&t->b, h, h, vpick(v->form[r], 0), 0);
        v->form[r] = 1;
    }
    vxv(t);
    nstq(&t->b, h, XV, 16u * (uint32_t)r);
    v->dirty[r] = false;
}

static void vc_sync_mem(tctx *t, int r)
{
    vc_note(t, r, 1);
    if (t->vc.host[r] >= 0 && t->vc.dirty[r])
        vc_writeback(t, r);
}

static void vc_drop(tctx *t, int r)
{
    t->vc.guest[t->vc.host[r]] = -1;
    t->vc.host[r] = -1;
}

static void vc_flush(tctx *t)
{
    vcache *v = &t->vc;
    for (int r = 0; r < 32; r++)
        if (v->host[r] >= 0) {
            if (v->dirty[r])
                vc_writeback(t, r);
            vc_drop(t, r);
        }
    for (int h = 0; h < 32; h++)
        if (v->borrowed & (1u << h))
            a64_fldst(&t->b, A64_LDRD, h, HC, FPR(vc_fpr(h)));
    v->borrowed = 0;
}

/* On a path of its own, before a helper call: what vc_flush emits, the
 * record of what is where kept for after it. */
static void vc_spill(void *arg)
{
    tctx *t = arg;
    vcache keep = t->vc;
    vc_flush(t);
    t->vc = keep;
}

/* After that call: the registers loaded again from the ppc_cpu (the
 * call's sync stored the doubles there, so they stay borrowed), each in
 * one order (an instruction the interpreter ran may have changed one
 * that was the same in several). */
static void vc_refill(void *arg)
{
    tctx *t = arg;
    vcache *v = &t->vc;
    v->xv = false;
    for (int r = 0; r < 32; r++)
        if (v->host[r] >= 0) {
            int h = v->host[r];
            unsigned f = vpick(v->form[r], 0);
            vxv(t);
            nldq(&t->b, h, XV, 16u * (uint32_t)r);
            vreorder(&t->b, h, h, 0, f);
            v->form[r] = (uint8_t)(1u << f);
        }
}

/* ---- A loop's registers ---- */

/* A block that branches back to its own start (a loop) keeps some of the
 * vector registers it uses (vc_resident: its most used, as many as there
 * are host registers or most of them) in host registers of their own from
 * one round to the next: they are loaded once when the block is entered,
 * after its budget test, into the orders the head wants (vc_head), and at
 * the branch back the others are given back and these put in those orders
 * again, so each round starts with the same registers where the last
 * started.  Their ppc_cpu copies are stale meanwhile: everything that may
 * look (an instruction the interpreter runs, icbi, a store's slow path)
 * gets them back on its own path around the call (vc_spill, vc_refill),
 * and every way out (the branch not taken, the budget used up, a block
 * dropped, a store over the code ahead) gives them all back first. */

static void vc_loop_enter(tctx *t)
{
    a64_buf *b = &t->b;
    vcache *h = &t->vc_head;
    t->vc = *h;
    for (int r = 0; r < 32; r++)
        if (h->host[r] >= 0) {
            int q = h->host[r];
            a64_fldst(b, A64_STRD, q, HC, FPR(vc_fpr(q)));
            vxv(t);
            nldq(b, q, XV, 16u * (uint32_t)r);
            vreorder(b, q, q, 0, vpick(h->form[r], 0));
        }
    t->vc.xv = false;
}

/* At the branch back: the others given back, the loop's own in the head's
 * orders.  False if one of them has moved (which can't happen: they are
 * never dropped or taken in a loop; the block is then made without). */
static bool vc_to_head(tctx *t)
{
    vcache *v = &t->vc, *h = &t->vc_head;
    for (int r = 0; r < 32; r++) {
        if (h->host[r] >= 0 && v->host[r] != h->host[r])
            return false;
        if (v->host[r] >= 0 && h->host[r] < 0) {
            if (v->dirty[r])
                vc_writeback(t, r);
            vc_drop(t, r);
        }
    }
    for (int k = 0; k < 32; k++)
        if (v->borrowed & ~h->borrowed & (1u << k))
            a64_fldst(&t->b, A64_LDRD, k, HC, FPR(vc_fpr(k)));
    v->borrowed = h->borrowed;
    for (int r = 0; r < 32; r++)
        if (h->host[r] >= 0) {
            int q = h->host[r];
            if (!(v->form[r] & h->form[r]))
                vreorder(&t->b, q, q, vpick(v->form[r], 0), vpick(h->form[r], 0));
            v->form[r] = h->form[r];
            v->dirty[r] = h->dirty[r];
        }
    return true;
}

static bool emit(tctx *t, uint32_t op, uint32_t pc);

/* The block translated once for what it does with the vector registers
 * (the code thrown away): each instruction's notes (vu_*), and, for a
 * loop, the state at the branch back. */
static void vc_dry_run(tctx *d, const uint32_t *ops, const enum kind *kinds, uint32_t n)
{
    d->vu_dry = !d->vu_known; /* (the second time, for a loop: the notes kept) */
    if (d->vu_dry)
        memset(d->vu_n, 0, sizeof d->vu_n);
    d->b.n = 0;
    if (d->loop)
        vc_loop_enter(d);
    for (uint32_t i = 0; i < n && kinds[i] != K_BRANCH; i++) {
        uint32_t op = ops[i], ipc = d->pc + 4 * i;
        d->at = (int)i;
        d->last_pc = ipc;
        if (OPCD(op) != 4)
            d->vc.xv = false;
        d->stored = false;
        d->keeps_flags = false;
        d->sets_flags = -1;
        if (!(kinds[i] == K_NATIVE && emit(d, op, ipc))) {
            execute(d, op);
            d->keeps_flags = false;
            d->sets_flags = -1;
        }
        if (d->sets_flags >= 0)
            d->flags_crf = d->sets_flags;
        else if (!d->keeps_flags)
            d->flags_crf = -1;
    }
}

static bool vc_is_vec(uint32_t op)
{
    if (OPCD(op) == 4)
        return true;
    if (OPCD(op) != 31)
        return false;
    switch (XO10(op)) {
    case 6: case 38: case 7: case 39: case 71: case 103: case 359: case 135: case 167: case 199:
    case 231: case 487:
        return true;
    default:
        return false;
    }
}

/* Before the block is translated: what its instructions want of the
 * vector registers, looked ahead at as it is translated; and if it is a
 * loop (`loop`: it ends in a branch back to its start), the registers it
 * keeps from round to round, each where it goes and in the order its
 * first reader wants (or, written before it is read, the order the round
 * leaves it in). */
static void vc_plan(tctx *t, const uint32_t *ops, const enum kind *kinds, uint32_t n, bool loop)
{
    bool vec = false;
    for (uint32_t i = 0; i < n; i++)
        vec |= kinds[i] == K_NATIVE && vc_is_vec(ops[i]);
    if (!vec || !t->vc_pool)
        return;
    tctx d = *t;
    vc_dry_run(&d, ops, kinds, n);
    memcpy(t->vu_n, d.vu_n, sizeof t->vu_n);
    memcpy(t->vu_r, d.vu_r, sizeof t->vu_r);
    memcpy(t->vu_m, d.vu_m, sizeof t->vu_m);
    t->vu_known = true;
    t->vu_full = d.vu_full;
    if (!loop)
        return;

    int uses[32] = { 0 };
    bool written[32] = { false };
    for (uint32_t i = 0; i < n; i++)
        for (int k = 0; k < t->vu_n[i]; k++) {
            uses[t->vu_r[i][k]]++;
            written[t->vu_r[i][k]] |= (t->vu_m[i][k] & VU_WRITE) != 0;
        }
    int nused = 0, npool = __builtin_popcount(t->vc_pool);
    for (int r = 0; r < 32; r++)
        nused += uses[r] > 0;
    /* More than there is room for: some room left for the others.  Many
     * more (the 22 of a loop in eight on x86-64, say): keeping a few gains
     * nothing measurable, the others then crowded into what is left. */
    int nres = nused <= npool ? nused : npool - npool / 4;
    if (nres <= 0 || nused > 2 * npool)
        return;
    vcache *h = &t->vc_head;
    memset(h, 0, sizeof *h);
    memset(h->host, -1, sizeof h->host);
    memset(h->guest, -1, sizeof h->guest);
    uint32_t free_regs = t->vc_pool, later = 0;
    for (int k = 0; k < nres; k++) {
        int r = 0;
        for (int c = 1; c < 32; c++)
            if (uses[c] > uses[r])
                r = c;
        uses[r] = 0;
        int q = __builtin_ctz(free_regs);
        free_regs &= free_regs - 1;
        h->host[r] = (int8_t)q;
        h->guest[q] = (int8_t)r;
        h->borrowed |= 1u << q;
        h->dirty[r] = written[r] || t->vu_full; /* (a note left out may be a write) */
        unsigned m = vc_want(t, r, 0);
        h->form[r] = (uint8_t)(1u << vpick(m ? m : 1, 0));
        if (!m)
            later |= 1u << r;
        t->vc_resident |= 1u << q;
    }
    t->loop = true;
    if (later) { /* written first: in the order the round leaves them in */
        d = *t;
        vc_dry_run(&d, ops, kinds, n);
        for (int r = 0; r < 32; r++)
            if ((later & (1u << r)) && d.vc.host[r] == h->host[r])
                h->form[r] = (uint8_t)(1u << vpick(d.vc.form[r], 0));
    }
}

/* A host register for r (not loaded): a free one already borrowed, one
 * more borrowed, or the one used longest ago (written back first), never
 * one the instruction reads.  -1: none. */
static int vc_alloc(tctx *t, int r)
{
    vcache *v = &t->vc;
    uint32_t can = t->vc_pool & ~v->busy;
    int h = -1;
    for (int k = 8; k < 32 && h < 0; k++)
        if ((can & v->borrowed & (1u << k)) && v->guest[k] < 0)
            h = k;
    for (int k = 8; k < 32 && h < 0; k++)
        if (can & ~v->borrowed & (1u << k))
            h = k;
    if (h < 0) /* (all in use; a loop's own registers stay) */
        for (int k = 8; k < 32; k++)
            if ((can & ~t->vc_resident & (1u << k)) && (h < 0 || v->last[k] < v->last[h]))
                h = k;
    if (h < 0)
        return -1;
    if (v->guest[h] >= 0) {
        int o = v->guest[h];
        if (v->dirty[o])
            vc_writeback(t, o);
        vc_drop(t, o);
    }
    if (!(v->borrowed & (1u << h))) {
        a64_fldst(&t->b, A64_STRD, h, HC, FPR(vc_fpr(h)));
        v->borrowed |= 1u << h;
    }
    v->guest[h] = (int8_t)r;
    v->host[r] = (int8_t)h;
    v->dirty[r] = false;
    return h;
}

/* Guest register r for reading, its elements of `size` in the host's
 * order: the host register holding it (made that order), or q (loaded
 * from the ppc_cpu when no host register is free, or a copy reordered
 * when another operand of the instruction is r in another order).  Not
 * to be written. */
static int vin(tctx *t, int q, int r, unsigned size)
{
    vcache *v = &t->vc;
    a64_buf *b = &t->b;
    int h = v->host[r];
    vc_note(t, r, t->vc_accept ? t->vc_accept : 1u << size);
    if (h < 0) {
        h = vc_alloc(t, r);
        vxv(t);
        if (h < 0) {
            nldq(b, q, XV, 16u * (uint32_t)r);
            vrev(b, size, q);
            return q;
        }
        nldq(b, h, XV, 16u * (uint32_t)r);
        vrev(b, size, h);
        v->form[r] = (uint8_t)(1u << size);
    } else if (!(v->form[r] & (1u << size))) {
        /* A copy when another operand is r in another order, or the code
         * after wants it in the order it is in. */
        bool other = false;
        for (int i = 0; i < t->vc_nreq; i++)
            other |= t->vc_req[i] == r;
        unsigned next = vc_want(t, r, t->at + 1);
        if (other || ((next & v->form[r]) && !(next & (1u << size)))) {
            vreorder(b, q, h, vpick(v->form[r], size), size);
            vc_used(t, h);
            return q;
        }
        vreorder(b, h, h, vpick(v->form[r], size), size);
        v->form[r] = (uint8_t)(1u << size);
    }
    vc_used(t, h);
    if (t->vc_nreq < 4)
        t->vc_req[t->vc_nreq++] = (int8_t)r;
    return h;
}

/* The same in q, to be changed. */
static int vcopy(tctx *t, int q, int r, unsigned size)
{
    int h = vin(t, q, r, size);
    if (h != q)
        vmov(&t->b, q, h);
    return q;
}

/* Where to put a result for r in the orders `forms` when it is made by
 * one instruction (which reads its operands before it writes): r's host
 * register, or (none free) q, for vdone to store. */
static int vres(tctx *t, int q, int r, unsigned forms)
{
    vcache *v = &t->vc;
    vc_note(t, r, VU_WRITE);
    int h = v->host[r];
    if (h < 0)
        h = vc_alloc(t, r);
    if (h < 0)
        return q;
    v->form[r] = (uint8_t)forms;
    v->dirty[r] = true;
    vc_used(t, h);
    return h;
}

/* After vres: a result made in q (not r's host register) stored. */
static void vdone(tctx *t, int q, int r, unsigned forms)
{
    if (t->vc.host[r] == q)
        return;
    vreorder(&t->b, q, q, vpick(forms, 0), 0);
    vxv(t);
    nstq(&t->b, q, XV, 16u * (uint32_t)r);
}

/* A result in q (in the orders `forms`) into r. */
static void vst_m(tctx *t, int q, int r, unsigned forms)
{
    int h = vres(t, q, r, forms);
    if (h != q)
        vmov(&t->b, h, q);
    else
        vdone(t, q, r, forms);
}
static void vst(tctx *t, int q, int r, unsigned size) { vst_m(t, q, r, 1u << size); }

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

/* Element-wise on vA and vB of `size`: one instruction (u, opc). */
static void vbin(tctx *t, uint32_t op, unsigned size, unsigned u, unsigned opc)
{
    int a = vin(t, 0, VA(op), size), m = vin(t, 1, VB(op), size);
    int d = vres(t, 3, VD(op), 1u << size);
    n3(&t->b, u, size, opc, d, a, m);
    vdone(t, d, VD(op), 1u << size);
}

/* The order logical operations on registers rs work in, their result
 * going to d: the one costing fewest reorderings, of the operands (those
 * held in another order; those loaded, but in the guest's) and of the
 * result where the code after wants it in another (the guest's when
 * nothing decides). */
static unsigned vlogic_form(tctx *t, const int *rs, int n, int d)
{
    unsigned want = vc_want(t, d, t->at + 1), best = 0;
    int least = 99;
    for (unsigned f = 0; f < 3; f++) {
        int cost = want && !(want & (1u << f));
        for (int i = 0; i < n; i++)
            cost += t->vc.host[rs[i]] >= 0 ? !(t->vc.form[rs[i]] & (1u << f)) : f != 0;
        if (cost < least) {
            least = cost;
            best = f;
        }
    }
    t->vc_accept = VU_ANY;
    return best;
}

/* The logical ones: bytes, whatever the element (`size` selects the
 * operation). */
static void vlogic(tctx *t, uint32_t op, unsigned u, unsigned size)
{
    int rs[2] = { (int)VA(op), (int)VB(op) };
    unsigned f = vlogic_form(t, rs, 2, VD(op));
    int a = vin(t, 0, VA(op), f), m = vin(t, 1, VB(op), f);
    int d = vres(t, 3, VD(op), 1u << f);
    n3(&t->b, u, size, O_LOGIC, d, a, m);
    vdone(t, d, VD(op), 1u << f);
}

/* The saturating ones, also made modular (add, or sub) for SAT. */
static void vbin_sat(tctx *t, uint32_t op, unsigned size, unsigned u, unsigned opc, bool sub)
{
    int a = vin(t, 0, VA(op), size), m = vin(t, 1, VB(op), size);
    n3(&t->b, sub, size, O_ADD, 4, a, m);
    int d = vres(t, 3, VD(op), 1u << size);
    n3(&t->b, u, size, opc, d, a, m);
    sat_compare(t, d, 4);
    vdone(t, d, VD(op), 1u << size);
}

/* vrl*, vsl*, vsr*, vsra*: each element by the low bits of vB's. */
static void vshift(tctx *t, uint32_t op, unsigned size, int kind /* 0 rotate, 1 left, 2 right, 3 algebraic */)
{
    a64_buf *b = &t->b;
    unsigned bits = 8u << size;
    int a = vin(t, 0, VA(op), size), m = vin(t, 1, VB(op), size);
    if (size == 0)
        vmovi8(b, 4, bits - 1);
    else if (size == 1)
        vmovi16(b, 4, bits - 1);
    else
        vmovi32(b, 4, bits - 1, 0);
    vand(b, 5, m, 4); /* n */
    switch (kind) {
    case 0:
        n3(b, 1, size, O_SHL, 3, a, 5);
        if (size == 0)
            vmovi8(b, 4, bits);
        else if (size == 1)
            vmovi16(b, 4, bits);
        else
            vmovi32(b, 4, bits, 0);
        n3(b, 1, size, O_ADD, 5, 5, 4); /* n - bits: a right shift by bits - n */
        n3(b, 1, size, O_SHL, 6, a, 5);
        vorr(b, 3, 3, 6);
        break;
    case 1:
        n3(b, 1, size, O_SHL, 3, a, 5);
        break;
    default:
        vneg(b, size, 5, 5);
        n3(b, kind == 2, size, O_SHL, 3, a, 5);
        break;
    }
    vst(t, 3, VD(op), size);
}

/* The saturating packs: vA's elements then vB's narrowed (from `size`),
 * sgn_in whether they are signed, sgn_out whether the result is. */
static void vpack_sat(tctx *t, uint32_t op, unsigned size, bool sgn_in, bool sgn_out)
{
    a64_buf *b = &t->b;
    int a = vin(t, 0, VA(op), size), m = vin(t, 1, VB(op), size);
    unsigned u = sgn_in ? !sgn_out : 1, opc = sgn_in && !sgn_out ? 0x12 : 0x14; /* sqxtun / uqxtn, sqxtn */
    n2(b, false, u, size - 1, opc, 3, a);
    n2(b, true, u, size - 1, opc, 3, m);
    vxtl(b, false, sgn_out, size - 1, 4, 3);
    vxtl(b, true, sgn_out, size - 1, 5, 3);
    veor(b, 4, 4, a);
    veor(b, 5, 5, m);
    vorr(b, 4, 4, 5);
    sat_if_any(t, 4);
    vst(t, 3, VD(op), size - 1);
}

/* vmule*, vmulo*: even or odd elements of `size`, multiplied to twice it. */
static void vmul_eo(tctx *t, uint32_t op, unsigned size, bool odd, bool sgn)
{
    a64_buf *b = &t->b;
    unsigned w = size + 1, e = 8u << size;
    int src[2] = { vin(t, 0, VA(op), size), vin(t, 1, VB(op), size) };
    for (int q = 0; q < 2; q++) {
        int from = src[q];
        if (!odd) {
            vshl(b, w, 4 + q, from, e);
            from = 4 + q;
        }
        vshr(b, sgn, w, 4 + q, from, e);
    }
    n3(b, 0, w, O_MUL, 3, 4, 5);
    vst(t, 3, VD(op), w);
}

/* vmhaddshs, vmhraddshs: (a*b [+ 0x4000]) >> 15, plus c, saturated. */
static void vmhadd(tctx *t, uint32_t op, bool round)
{
    a64_buf *b = &t->b;
    int a = vin(t, 0, VA(op), 1), m = vin(t, 1, VB(op), 1), c = vin(t, 2, VC(op), 1);
    n3l(b, false, 0, 1, 0xC, 4, a, m); /* smull */
    n3l(b, true, 0, 1, 0xC, 5, a, m);  /* smull2 */
    if (round) {
        vmovi32(b, 6, 0x40, 8);
        n3(b, 0, 2, O_ADD, 4, 4, 6);
        n3(b, 0, 2, O_ADD, 5, 5, 6);
    }
    vshr(b, true, 2, 4, 4, 15);
    vshr(b, true, 2, 5, 5, 15);
    vxtl(b, false, true, 1, 6, c);
    vxtl(b, true, true, 1, 7, c);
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
    case 34: { /* vmladduhm */
        int a = vin(t, 0, VA(op), 1), m = vin(t, 1, VB(op), 1);
        int c = vcopy(t, 2, VC(op), 1);
        n3(b, 0, 1, O_MLA, c, a, m);
        vst(t, c, d, 1);
        return true;
    }
    case 36: /* vmsumubm */
    case 37: { /* vmsummbm (signed bytes of vA by unsigned of vB) */
        int a = vin(t, 0, VA(op), 0), m = vin(t, 1, VB(op), 0), c = vin(t, 2, VC(op), 2);
        if ((op & 0x3F) == 36) {
            n3l(b, false, 1, 0, 0xC, 4, a, m); /* umull */
            n3l(b, true, 1, 0, 0xC, 5, a, m);
            n2(b, true, 1, 1, 0x02, 4, 4); /* uaddlp */
            n2(b, true, 1, 1, 0x02, 5, 5);
        } else {
            vxtl(b, false, true, 0, 4, a);
            vxtl(b, false, false, 0, 6, m);
            n3(b, 0, 1, O_MUL, 4, 4, 6);
            vxtl(b, true, true, 0, 5, a);
            vxtl(b, true, false, 0, 6, m);
            n3(b, 0, 1, O_MUL, 5, 5, 6);
            n2(b, true, 0, 1, 0x02, 4, 4); /* saddlp */
            n2(b, true, 0, 1, 0x02, 5, 5);
        }
        n3(b, 0, 2, O_ADDP, 3, 4, 5);
        n3(b, 0, 2, O_ADD, 3, 3, c);
        vst(t, 3, d, 2);
        return true;
    }
    case 38: /* vmsumuhm */
    case 40: { /* vmsumshm */
        int a = vin(t, 0, VA(op), 1), m = vin(t, 1, VB(op), 1), c = vin(t, 2, VC(op), 2);
        n3l(b, false, (op & 0x3F) == 38, 1, 0xC, 4, a, m);
        n3l(b, true, (op & 0x3F) == 38, 1, 0xC, 5, a, m);
        n3(b, 0, 2, O_ADDP, 3, 4, 5);
        n3(b, 0, 2, O_ADD, 3, 3, c);
        vst(t, 3, d, 2);
        return true;
    }
    case 42: { /* vsel */
        int rs[3] = { (int)VA(op), (int)VB(op), (int)VC(op) };
        unsigned f = vlogic_form(t, rs, 3, (int)VD(op));
        int a = vin(t, 0, VA(op), f), m = vin(t, 1, VB(op), f);
        int c = vcopy(t, 2, VC(op), f);
        n3(b, 1, 1, O_LOGIC, c, m, a); /* bsl: vC's ones from vB, zeros from vA */
        vst_m(t, c, d, 1u << f);
        return true;
    }
    case 43: { /* vperm: tbl of two consecutive registers */
        int a = vin(t, 0, VA(op), 0), m = vin(t, 1, VB(op), 0), c = vin(t, 2, VC(op), 0);
        if (a < 8 || m != a + 1) {
            if (a != 0)
                vmov(b, 0, a);
            if (m != 1)
                vmov(b, 1, m);
            a = 0;
        }
        vmovi8(b, 4, 0x1F);
        vand(b, 4, c, 4);
        ntbl(b, 3, a, 1, 4);
        vst(t, 3, d, 0);
        return true;
    }
    case 44: { /* vsldoi */
        int a = vin(t, 0, VA(op), 0), m = vin(t, 1, VB(op), 0);
        int o = vres(t, 3, d, 1);
        next(b, o, a, m, (op >> 6) & 15);
        vdone(t, o, d, 1);
        return true;
    }
    case 46: /* vmaddfp: vA*vC + vB, rounded once */
    case 47: { /* vnmsubfp: -(vA*vC - vB) */
        vcopy(t, 0, VA(op), 2);
        vcopy(t, 1, VB(op), 2);
        vcopy(t, 2, VC(op), 2);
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
        int a = vin(t, 0, VA(op), 1), m = vin(t, 1, VB(op), 1), c = vin(t, 2, VC(op), 2);
        n3l(b, false, !sgn, 1, 0xC, 4, a, m); /* [us]mull */
        n3l(b, true, !sgn, 1, 0xC, 5, a, m);
        n2(b, true, !sgn, 2, 0x02, 4, 4);     /* [us]addlp .2d */
        n2(b, true, !sgn, 2, 0x02, 5, 5);
        vxtl(b, false, sgn, 2, 6, c);
        vxtl(b, true, sgn, 2, 7, c);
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
    /* All ones or zeros in each element: the same in the orders that
     * reverse within elements of its size or smaller. */
    unsigned forms = fp || size == 2 ? 7 : size == 1 ? 3 : 1;
    int a, m;
    if (fp) {
        static const int ops[] = { 0, 1 };
        a = vcopy(t, 0, VA(op), 2);
        m = vcopy(t, 1, VB(op), 2);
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
    } else {
        a = vin(t, 0, VA(op), size);
        m = vin(t, 1, VB(op), size);
    }
    int d = vres(t, 3, VD(op), forms);
    n3(b, u, size, fp ? O_FCM : opc, d, a, m);
    if (op & 0x400)
        vcr6(t, d, false);
    vdone(t, d, VD(op), forms);
    return true;
}

/* vctuxs, vctsxs: toward zero after scaling by 2^uimm, saturating. */
static void vconvert_out(tctx *t, uint32_t op, bool sgn)
{
    a64_buf *b = &t->b;
    unsigned uimm = UIMM5(op);
    int m = vin(t, 1, VB(op), 2);
    if (uimm)
        nsh(b, true, !sgn, 64 - uimm, 0x1F, 3, m); /* fcvtz[su] #fbits */
    else
        n2(b, true, !sgn, 2, 0x1B, 3, m);
    /* SAT where the scaled value truncated is out of range: unsigned,
     * vB <= -2^-uimm or vB >= 2^(32-uimm); signed, vB < -2^(31-uimm) or
     * vB >= 2^(31-uimm) (a NaN neither; it gives 0). */
    if (sgn) {
        vdup32(b, 4, 0x80000000u | (127u + 31 - uimm) << 23);
        n3(b, 1, 2, O_FCM, 4, 4, m); /* fcmgt: lo > vB */
        vdup32(b, 5, (127u + 31 - uimm) << 23);
    } else {
        vdup32(b, 4, 0x80000000u | (127u - uimm) << 23);
        n3(b, 1, 0, O_FCM, 4, 4, m); /* fcmge: lo >= vB */
        vdup32(b, 5, (127u + 32 - uimm) << 23);
    }
    n3(b, 1, 0, O_FCM, 5, m, 5); /* vB >= hi */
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
        vcopy(t, 0, VA(op), 2);
        vcopy(t, 1, VB(op), 2);
        nj_in(t, ab, 2);
        n3(b, 0, xo == 74 || xo == 1098 ? 2 : 0, xo < 1000 ? O_FADD : O_FMAX, 3, 0, 1);
        fp_result(t, 3, d, ab, 2);
        return true;
    case 266: /* vrefp: 1/x, rounded once (the interpreter's in double, then single: the same) */
        vcopy(t, 1, VB(op), 2);
        nj_in(t, bonly, 1);
        nmovi(b, 0, 0xF, 0x70, 4); /* fmov v4.4s, #1.0 */
        n3(b, 1, 0, O_FDIV, 3, 4, 1);
        fp_result(t, 3, d, bonly, 1);
        return true;
    case 330: /* vrsqrtefp: 1/sqrt(x) in double, then single */
        vcopy(t, 1, VB(op), 2);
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
        vcopy(t, 1, VB(op), 2);
        nj_in(t, bonly, 1);
        unsigned size = xo == 522 || xo == 714 ? 0 : 2, opc = xo == 522 || xo == 650 ? 0x18 : 0x19;
        n2(b, true, 0, size, opc, 3, 1);
        fp_result(t, 3, d, bonly, 1);
        return true;
    }
    case 778: case 842: { /* vcfux, vcfsx: integers over 2^uimm */
        unsigned uimm = UIMM5(op);
        bool u = xo == 778;
        int m = vin(t, 1, VB(op), 2);
        int o = vres(t, 3, d, 4);
        if (uimm)
            nsh(b, true, u, 64 - uimm, 0x1C, o, m);
        else
            n2(b, true, u, 0, 0x1D, o, m);
        vdone(t, o, d, 4);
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
    case 1408: { /* vsubcuw: 1 where no borrow */
        int a = vin(t, 0, VA(op), 2), m = vin(t, 1, VB(op), 2);
        if (xo == 384) {
            n3(b, 0, 2, O_ADD, 4, a, m);
            n3(b, 1, 2, O_CMGT, 3, a, 4); /* cmhi: the sum wrapped */
        } else {
            n3(b, 1, 2, O_CMGE, 3, a, m); /* cmhs */
        }
        vshr(b, false, 2, 3, 3, 31);
        vst(t, 3, d, 2);
        return true;
    }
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
    case 1284: { /* vnor */
        int rs[2] = { (int)VA(op), (int)VB(op) };
        unsigned f = vlogic_form(t, rs, 2, d);
        int a = vin(t, 0, VA(op), f), m = vin(t, 1, VB(op), f);
        vorr(b, 3, a, m);
        vnot(b, 3, 3);
        vst_m(t, 3, d, 1u << f);
        return true;
    }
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
    case 452: case 708: case 1036: case 1100: {
        int a = vin(t, 0, VA(op), 0), m = vin(t, 1, VB(op), 0);
        ndup_elem(b, 0, 5, m, 15);
        if (xo == 452 || xo == 708) {
            vmovi8(b, 4, 7);
            vand(b, 5, 5, 4);  /* n */
            vzero(b, 7);
            vmovi8(b, 4, 8);
            if (xo == 452) {   /* vsl: a << n | the next byte >> (8 - n) */
                next(b, 6, a, 7, 1);
                n3(b, 1, 0, O_ADD, 4, 5, 4); /* n - 8 */
                n3(b, 1, 0, O_SHL, 3, a, 5);
            } else {           /* vsr: a >> n | the one before << (8 - n) */
                next(b, 6, 7, a, 15);
                n3(b, 1, 0, O_ADD, 4, 4, 5); /* 8 - n */
                vneg(b, 0, 5, 5);
                n3(b, 1, 0, O_SHL, 3, a, 5);
            }
            n3(b, 1, 0, O_SHL, 6, 6, 4);
            vorr(b, 3, 3, 6);
        } else {
            vshr(b, false, 0, 5, 5, 3);
            vmovi8(b, 4, 15);
            vand(b, 5, 5, 4);  /* n */
            viota(b, 4);
            n3(b, xo == 1100, 0, O_ADD, 4, 4, 5); /* i + n, or i - n (out of range: 0) */
            ntbl(b, 3, a, 0, 4);
        }
        vst(t, 3, d, 0);
        return true;
    }
    /* Merges */
    case 12: case 268: case 76: case 332: case 140: case 396: {
        unsigned size = xo == 12 || xo == 268 ? 0 : xo == 76 || xo == 332 ? 1 : 2;
        int a = vin(t, 0, VA(op), 0), m = vin(t, 1, VB(op), 0);
        int o = vres(t, 3, d, 1);
        nperm(b, size, xo == 12 || xo == 76 || xo == 140 ? 3 : 7, o, a, m);
        vdone(t, o, d, 1);
        return true;
    }
    /* Splats (of halfwords or words in their order too, if vB is) */
    case 524: case 588: case 652: {
        unsigned size = xo == 524 ? 0 : xo == 588 ? 1 : 2;
        int r = VB(op);
        unsigned f = t->vc.host[r] >= 0 ? (t->vc.form[r] & (1u << size) ? size : 0)
                                        : (vc_want(t, d, t->at + 1) & (1u << size) ? size : 0);
        t->vc_accept = (uint8_t)(1u | 1u << size);
        int m = vin(t, 1, r, f);
        int o = vres(t, 3, d, 1u << f);
        ndup_elem(b, size, o, m, UIMM5(op) & (15u >> size));
        vdone(t, o, d, 1u << f);
        return true;
    }
    case 780: { /* vspltisb: the same in every order */
        int o = vres(t, 3, d, 7);
        vmovi8(b, o, (uint32_t)SIMM5(op) & 0xFF);
        vdone(t, o, d, 7);
        return true;
    }
    case 844: { /* vspltish: as halfwords, or as words */
        int o = vres(t, 3, d, 6);
        vdup16(b, o, (uint32_t)SIMM5(op));
        vdone(t, o, d, 6);
        return true;
    }
    case 908: { /* vspltisw */
        int o = vres(t, 3, d, 4);
        vdup32(b, o, (uint32_t)SIMM5(op));
        vdone(t, o, d, 4);
        return true;
    }
    /* Packs */
    case 14: case 78: { /* vpkuhum, vpkuwum: the low halves, which are the odd ones */
        int a = vin(t, 0, VA(op), 0), m = vin(t, 1, VB(op), 0);
        int o = vres(t, 3, d, 1);
        nperm(b, xo == 14 ? 0 : 1, 5, o, a, m);
        vdone(t, o, d, 1);
        return true;
    }
    case 142: vpack_sat(t, op, 1, false, false); return true; /* vpkuhus */
    case 270: vpack_sat(t, op, 1, true, false); return true;  /* vpkshus */
    case 398: vpack_sat(t, op, 1, true, true); return true;   /* vpkshss */
    case 206: vpack_sat(t, op, 2, false, false); return true; /* vpkuwus */
    case 334: vpack_sat(t, op, 2, true, false); return true;  /* vpkswus */
    case 462: vpack_sat(t, op, 2, true, true); return true;   /* vpkswss */
    /* Unpacks, sign-extended */
    case 526: case 654: case 590: case 718: { /* vupkhsb, vupklsb, vupkhsh, vupklsh */
        unsigned size = xo == 526 || xo == 654 ? 0 : 1;
        int m = vin(t, 1, VB(op), size);
        int o = vres(t, 3, d, 2u << size);
        vxtl(b, xo == 654 || xo == 718, true, size, o, m);
        vdone(t, o, d, 2u << size);
        return true;
    }
    case 846: case 974: { /* vupkhpx, vupklpx: 1:5:5:5 to 8:8:8:8 */
        int m = vin(t, 1, VB(op), 1);
        vxtl(b, xo == 974, false, 1, 4, m);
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
    }
    case 782: /* vpkpx: 8:8:8:8 to 1:5:5:5 */
        vcopy(t, 0, VA(op), 2);
        vcopy(t, 1, VB(op), 2);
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
        vcopy(t, 0, VA(op), xo == 1608 ? 1 : 0);
        int m = vin(t, 1, VB(op), 2);
        if (xo != 1608)
            n2(b, true, !sgn, 0, 0x02, 0, 0); /* [su]addlp .8h */
        n2(b, true, !sgn, 1, 0x02, 0, 0);     /* [su]addlp .4s */
        n3(b, !sgn, 2, O_QADD, 3, 0, m);
        n3(b, 0, 2, O_ADD, 4, 0, m);
        sat_compare(t, 3, 4);
        vst(t, 3, d, 2);
        return true;
    }
    case 1672: { /* vsum2sws: words 1 and 3, each a pair of vA's and vB's */
        int a = vin(t, 0, VA(op), 2), m = vin(t, 1, VB(op), 2);
        n2(b, true, 0, 2, 0x02, 4, a); /* saddlp .2d */
        vshr(b, true, 3, 5, m, 32);    /* vB's words 1 and 3 */
        n3(b, 0, 3, O_ADD, 4, 4, 5);
        n2(b, false, 0, 2, 0x14, 3, 4); /* sqxtn */
        vxtl(b, false, true, 2, 6, 3);
        veor(b, 6, 6, 4);
        sat_if_any(t, 6);
        vxtl(b, false, false, 2, 3, 3);
        vshl(b, 3, 3, 3, 32);
        vst(t, 3, d, 2);
        return true;
    }
    case 1928: { /* vsumsws: word 3, all of vA's and vB's word 3 */
        int a = vin(t, 0, VA(op), 2), m = vin(t, 1, VB(op), 2);
        n2(b, true, 0, 2, 0x02, 4, a); /* saddlp .2d */
        vshr(b, true, 3, 5, m, 32);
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
    case 1604: /* mtvscr: vB's last word, from the ppc_cpu */
        vc_sync_mem(t, VB(op));
        vxv(t);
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
    vc_begin(t);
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
    vc_begin(t);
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
        vst(t, 3, s, 0);
        t->keeps_flags = true;
        return true;
    case 7: case 39: case 71: case 103: case 359: { /* lvebx, lvehx, lvewx, lvx, lvxl: the quadword */
        a64_lsr(b, 1, 1, 4);
        a64_lsl(b, 1, 1, 4);
        int o = vres(t, 0, s, 1);
        nldq_r(b, o, JR_MEM, 1);
        vdone(t, o, s, 1);
        t->keeps_flags = true;
        return true;
    }
    case 135: case 167: case 199: { /* stvebx, stvehx, stvewx: the element at the address */
        int size = xo == 135 ? 1 : xo == 167 ? 2 : 4;
        vc_sync_mem(t, s);
        if (size > 1) {
            a64_lsr(b, 1, 1, size == 2 ? 1 : 2);
            a64_lsl(b, 1, 1, size == 2 ? 1 : 2);
        }
        a64_addsub_imm(b, A64_ADDI, true, XV, HC, VROFF + 16u * (uint32_t)s);
        t->vc.xv = false;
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
        int q = vin(t, 0, s, 0);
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
        nstq_r(b, q, JR_MEM, 1);
        uint32_t done = a64_here(b);
        a64_b(b, 0);
        a64_patch_here(b, slow1);
        a64_patch_here(b, slow2);
        vc_spill(t);
        execute_call(t, op);
        vc_refill(t);
        a64_patch_here(b, done);
        t->vc.xv = false;
        t->stored = true;
        return true;
    }
    default:
        return false;
    }
}
