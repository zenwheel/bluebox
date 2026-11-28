/*
 * vecLib's integer arithmetic: vBasicOps (8- to 128-bit lanes of one
 * vector, taken and returned in vector registers) and vBigNum (256- to
 * 1024-bit numbers through pointers).  Exact integer work, the same on
 * every host, so there is one implementation, in C.
 *
 * The guest is big-endian throughout: a lane's element 0 is the leftmost
 * (lowest address), a 64- or 128-bit lane is its words most significant
 * first, and a vBigNum number is its words from MSW to LSW.  (Mac OS X's
 * vecLib on a little-endian Mac keeps the same numbers with every byte
 * reversed: what the tests compare against.)
 *
 * The PowerPC calls take vectors in v2 on and return one in v2; integer
 * and pointer arguments go in r3 on as if the vectors weren't there.
 * Choices where the headers say nothing: a divisor of 0 gives a quotient
 * of 0 and leaves the numerator as the remainder; signed division
 * truncates towards zero, the remainder taking the numerator's sign, as
 * C's; shifts by the lane's width or more give 0 (or the sign, for an
 * algebraic one), rotates go round modulo the width.
 */
#include <string.h>

#include "machine.h"
#include "ppc_bridge.h"
#include "tb_internal.h"
#include "veclib.h"

#define R(n) (c->gpr[3 + (n)])

/* ---- Numbers as words, most significant first ---- */

enum { MAXW = 64 }; /* a 1024-bit full product's 2048 bits */

static bool neg_of(const uint32_t *a, int w) { return a[0] >> 31; }

static void bn_neg(uint32_t *r, const uint32_t *a, int w)
{
    uint64_t carry = 1;
    for (int i = w - 1; i >= 0; i--) {
        uint64_t s = (uint64_t)(uint32_t)~a[i] + carry;
        r[i] = (uint32_t)s;
        carry = s >> 32;
    }
}

/* r = a + b; the carry out. */
static uint32_t bn_add(uint32_t *r, const uint32_t *a, const uint32_t *b, int w)
{
    uint64_t carry = 0;
    for (int i = w - 1; i >= 0; i--) {
        uint64_t s = (uint64_t)a[i] + b[i] + carry;
        r[i] = (uint32_t)s;
        carry = s >> 32;
    }
    return (uint32_t)carry;
}

/* r = a - b; 1 when it borrowed. */
static uint32_t bn_sub(uint32_t *r, const uint32_t *a, const uint32_t *b, int w)
{
    int64_t borrow = 0;
    for (int i = w - 1; i >= 0; i--) {
        int64_t s = (int64_t)a[i] - b[i] - borrow;
        borrow = s < 0;
        r[i] = (uint32_t)s;
    }
    return (uint32_t)borrow;
}

static int bn_cmp(const uint32_t *a, const uint32_t *b, int w)
{
    for (int i = 0; i < w; i++)
        if (a[i] != b[i])
            return a[i] < b[i] ? -1 : 1;
    return 0;
}

static bool bn_zero(const uint32_t *a, int w)
{
    for (int i = 0; i < w; i++)
        if (a[i])
            return false;
    return true;
}

static void bn_fill(uint32_t *r, int w, uint32_t v)
{
    for (int i = 0; i < w; i++)
        r[i] = v;
}

/* The largest (or, with neg, smallest) signed number. */
static void bn_smax(uint32_t *r, int w, bool neg)
{
    bn_fill(r, w, neg ? 0 : 0xFFFFFFFFu);
    r[0] = neg ? 0x80000000u : 0x7FFFFFFFu;
}

static void add_sat(uint32_t *r, const uint32_t *a, const uint32_t *b, int w, bool sgn)
{
    uint32_t carry = bn_add(r, a, b, w);
    if (!sgn) {
        if (carry)
            bn_fill(r, w, 0xFFFFFFFFu);
    } else if (neg_of(a, w) == neg_of(b, w) && neg_of(r, w) != neg_of(a, w)) {
        bn_smax(r, w, neg_of(a, w));
    }
}

static void sub_sat(uint32_t *r, const uint32_t *a, const uint32_t *b, int w, bool sgn)
{
    uint32_t borrow = bn_sub(r, a, b, w);
    if (!sgn) {
        if (borrow)
            bn_fill(r, w, 0);
    } else if (neg_of(a, w) != neg_of(b, w) && neg_of(r, w) != neg_of(a, w)) {
        bn_smax(r, w, neg_of(a, w));
    }
}

/* r (2w words) = a * b, unsigned. */
static void bn_mul_full(uint32_t *r, const uint32_t *a, const uint32_t *b, int w)
{
    uint32_t t[MAXW];
    memset(t, 0, sizeof t[0] * 2 * (size_t)w);
    for (int i = w - 1; i >= 0; i--) {
        uint64_t carry = 0;
        for (int j = w - 1; j >= 0; j--) {
            uint64_t p = (uint64_t)a[i] * b[j] + t[i + j + 1] + carry;
            t[i + j + 1] = (uint32_t)p;
            carry = p >> 32;
        }
        t[i] = (uint32_t)carry;
    }
    memcpy(r, t, sizeof t[0] * 2 * (size_t)w);
}

static void bn_smul_full(uint32_t *r, const uint32_t *a, const uint32_t *b, int w)
{
    uint32_t ua[MAXW / 2], ub[MAXW / 2];
    bool na = neg_of(a, w), nb = neg_of(b, w);
    if (na)
        bn_neg(ua, a, w);
    else
        memcpy(ua, a, 4 * (size_t)w);
    if (nb)
        bn_neg(ub, b, w);
    else
        memcpy(ub, b, 4 * (size_t)w);
    bn_mul_full(r, ua, ub, w);
    if (na != nb)
        bn_neg(r, r, 2 * w);
}

/* The low w words of the product: the same bits signed or not. */
static void bn_mul_half(uint32_t *r, const uint32_t *a, const uint32_t *b, int w)
{
    uint32_t t[MAXW];
    bn_mul_full(t, a, b, w);
    memcpy(r, t + w, 4 * (size_t)w);
}

static void bn_shl1(uint32_t *a, int w, uint32_t in)
{
    for (int i = 0; i < w; i++)
        a[i] = a[i] << 1 | (i + 1 < w ? a[i + 1] >> 31 : in);
}

/* q, r = n / d, unsigned; a divisor of 0 leaves q 0 and r n. */
static void bn_divmod(uint32_t *q, uint32_t *r, const uint32_t *n, const uint32_t *d, int w)
{
    uint32_t qq[MAXW / 2], rr[MAXW / 2];
    if (bn_zero(d, w)) {
        if (q)
            bn_fill(q, w, 0);
        if (r)
            memcpy(r, n, 4 * (size_t)w);
        return;
    }
    bn_fill(qq, w, 0);
    bn_fill(rr, w, 0);
    for (int bit = 0; bit < 32 * w; bit++) {
        uint32_t top = rr[0] >> 31;
        bn_shl1(rr, w, (n[bit / 32] >> (31 - bit % 32)) & 1);
        bn_shl1(qq, w, 0);
        if (top || bn_cmp(rr, d, w) >= 0) {
            bn_sub(rr, rr, d, w);
            qq[w - 1] |= 1;
        }
    }
    if (q)
        memcpy(q, qq, 4 * (size_t)w);
    if (r)
        memcpy(r, rr, 4 * (size_t)w);
}

static void bn_sdivmod(uint32_t *q, uint32_t *r, const uint32_t *n, const uint32_t *d, int w)
{
    uint32_t un[MAXW / 2], ud[MAXW / 2];
    bool nn = neg_of(n, w), nd = neg_of(d, w);
    if (nn)
        bn_neg(un, n, w);
    else
        memcpy(un, n, 4 * (size_t)w);
    if (nd)
        bn_neg(ud, d, w);
    else
        memcpy(ud, d, 4 * (size_t)w);
    if (bn_zero(d, w)) {
        if (q)
            bn_fill(q, w, 0);
        if (r)
            memcpy(r, n, 4 * (size_t)w);
        return;
    }
    bn_divmod(q, r, un, ud, w);
    if (q && nn != nd)
        bn_neg(q, q, w);
    if (r && nn)
        bn_neg(r, r, w);
}

/* Shifts by s bits: kind 0 logical left, 1 logical right, 2 algebraic
 * right, 3 rotate left, 4 rotate right. */
static void bn_shift(uint32_t *r, const uint32_t *a, int w, uint32_t s, int kind)
{
    uint32_t bits = 32 * (uint32_t)w, t[MAXW / 2];
    if (kind >= 3) {
        s %= bits;
        if (kind == 4)
            s = (bits - s) % bits;
    } else if (s >= bits) {
        bn_fill(r, w, kind == 2 && neg_of(a, w) ? 0xFFFFFFFFu : 0);
        return;
    }
    uint32_t fill = kind == 2 && neg_of(a, w) ? 0xFFFFFFFFu : 0;
    for (uint32_t i = 0; i < bits; i++) {
        /* bit i of the result, counted from the most significant */
        int64_t from;
        uint32_t b;
        if (kind == 0) {
            from = (int64_t)i + s;
            b = from < bits ? a[from / 32] >> (31 - from % 32) & 1 : 0;
        } else if (kind >= 3) {
            from = ((int64_t)i + s) % bits;
            b = a[from / 32] >> (31 - from % 32) & 1;
        } else {
            from = (int64_t)i - s;
            b = from >= 0 ? a[from / 32] >> (31 - from % 32) & 1 : fill & 1;
        }
        if (i % 32 == 0)
            t[i / 32] = 0;
        t[i / 32] |= b << (31 - i % 32);
    }
    memcpy(r, t, 4 * (size_t)w);
}

/* ---- vBigNum: numbers through pointers ---- */

static void rdn(gaddr p, uint32_t *a, int w)
{
    for (int i = 0; i < w; i++)
        a[i] = rd32(p + 4 * (gaddr)i);
}

static void wrn(gaddr p, const uint32_t *a, int w)
{
    if (!p)
        return;
    for (int i = 0; i < w; i++)
        wr32(p + 4 * (gaddr)i, a[i]);
}

#define DONE do { c->pc = c->lr; } while (0)

static void big_binary(ppc_cpu *c, int w, int op, bool sgn)
{
    uint32_t a[MAXW], b[MAXW], r[MAXW];
    rdn(R(0), a, w);
    rdn(R(1), b, w);
    switch (op) {
    case 0: bn_add(r, a, b, w); break;
    case 1: add_sat(r, a, b, w, sgn); break;
    case 2: bn_sub(r, a, b, w); break;
    case 3: sub_sat(r, a, b, w, sgn); break;
    case 4: bn_mul_half(r, a, b, w); break;
    case 5: /* full multiply: twice as wide */
        if (sgn)
            bn_smul_full(r, a, b, w);
        else
            bn_mul_full(r, a, b, w);
        wrn(R(2), r, 2 * w);
        DONE;
        return;
    }
    wrn(R(2), r, w);
    DONE;
}

/* Divide(numerator, divisor, result, remainder) and Mod(numerator,
 * divisor, remainder). */
static void big_divide(ppc_cpu *c, int w, bool sgn, bool mod)
{
    uint32_t n[MAXW], d[MAXW], q[MAXW], r[MAXW];
    rdn(R(0), n, w);
    rdn(R(1), d, w);
    if (sgn)
        bn_sdivmod(q, r, n, d, w);
    else
        bn_divmod(q, r, n, d, w);
    if (mod) {
        wrn(R(2), r, w);
    } else {
        wrn(R(2), q, w);
        wrn(R(3), r, w);
    }
    DONE;
}

static void big_neg(ppc_cpu *c, int w)
{
    uint32_t a[MAXW];
    rdn(R(0), a, w);
    bn_neg(a, a, w);
    wrn(R(1), a, w);
    DONE;
}

static void big_shift(ppc_cpu *c, int w, int kind)
{
    uint32_t a[MAXW];
    rdn(R(0), a, w);
    bn_shift(a, a, w, R(1), kind);
    wrn(R(2), a, w);
    DONE;
}

#define BIG_WIDTH(bits, w)                                                                           \
    static void vU##bits##Add(ppc_cpu *c) { big_binary(c, w, 0, false); }                            \
    static void vS##bits##Add(ppc_cpu *c) { big_binary(c, w, 0, true); }                             \
    static void vU##bits##AddS(ppc_cpu *c) { big_binary(c, w, 1, false); }                           \
    static void vS##bits##AddS(ppc_cpu *c) { big_binary(c, w, 1, true); }                            \
    static void vU##bits##Sub(ppc_cpu *c) { big_binary(c, w, 2, false); }                            \
    static void vS##bits##Sub(ppc_cpu *c) { big_binary(c, w, 2, true); }                             \
    static void vU##bits##SubS(ppc_cpu *c) { big_binary(c, w, 3, false); }                           \
    static void vS##bits##SubS(ppc_cpu *c) { big_binary(c, w, 3, true); }                            \
    static void vU##bits##HalfMultiply(ppc_cpu *c) { big_binary(c, w, 4, false); }                   \
    static void vS##bits##HalfMultiply(ppc_cpu *c) { big_binary(c, w, 4, true); }                    \
    static void vU##bits##Divide(ppc_cpu *c) { big_divide(c, w, false, false); }                     \
    static void vS##bits##Divide(ppc_cpu *c) { big_divide(c, w, true, false); }                      \
    static void vU##bits##Mod(ppc_cpu *c) { big_divide(c, w, false, true); }                         \
    static void vS##bits##Mod(ppc_cpu *c) { big_divide(c, w, true, true); }                          \
    static void vU##bits##Neg(ppc_cpu *c) { big_neg(c, w); }                                         \
    static void vS##bits##Neg(ppc_cpu *c) { big_neg(c, w); }                                         \
    static void vLL##bits##Shift(ppc_cpu *c) { big_shift(c, w, 0); }                                 \
    static void vLR##bits##Shift(ppc_cpu *c) { big_shift(c, w, 1); }                                 \
    static void vA##bits##Shift(ppc_cpu *c) { big_shift(c, w, 2); }                                  \
    static void vL##bits##Rotate(ppc_cpu *c) { big_shift(c, w, 3); }                                 \
    static void vR##bits##Rotate(ppc_cpu *c) { big_shift(c, w, 4); }

BIG_WIDTH(256, 8)
BIG_WIDTH(512, 16)
BIG_WIDTH(1024, 32)

static void vU128FullMultiply(ppc_cpu *c) { big_binary(c, 4, 5, false); }
static void vS128FullMultiply(ppc_cpu *c) { big_binary(c, 4, 5, true); }
static void vU256FullMultiply(ppc_cpu *c) { big_binary(c, 8, 5, false); }
static void vS256FullMultiply(ppc_cpu *c) { big_binary(c, 8, 5, true); }
static void vU512FullMultiply(ppc_cpu *c) { big_binary(c, 16, 5, false); }
static void vS512FullMultiply(ppc_cpu *c) { big_binary(c, 16, 5, true); }

/* ---- vBasicOps: lanes of one vector ---- */

static void vin(const ppc_cpu *c, int n, uint32_t w[4])
{
    for (int i = 0; i < 4; i++)
        w[i] = (uint32_t)c->vr[2 + n][4 * i] << 24 | (uint32_t)c->vr[2 + n][4 * i + 1] << 16 |
               (uint32_t)c->vr[2 + n][4 * i + 2] << 8 | c->vr[2 + n][4 * i + 3];
}

static void vout(ppc_cpu *c, const uint32_t w[4])
{
    for (int i = 0; i < 4; i++) {
        c->vr[2][4 * i] = (uint8_t)(w[i] >> 24);
        c->vr[2][4 * i + 1] = (uint8_t)(w[i] >> 16);
        c->vr[2][4 * i + 2] = (uint8_t)(w[i] >> 8);
        c->vr[2][4 * i + 3] = (uint8_t)w[i];
    }
    c->pc = c->lr;
}

static void vstore(gaddr p, const uint32_t w[4])
{
    if (p)
        for (int i = 0; i < 4; i++)
            wr32(p + 4 * (gaddr)i, w[i]);
}

/* A lane of 8, 16 or 32 bits out of the four words, and back. */
static uint32_t lane_get(const uint32_t w[4], int bits, int i)
{
    int per = 32 / bits;
    uint32_t v = w[i / per] >> (32 - bits * (i % per + 1));
    return bits == 32 ? v : v & ((1u << bits) - 1);
}

static void lane_put(uint32_t w[4], int bits, int i, uint32_t v)
{
    int per = 32 / bits, sh = 32 - bits * (i % per + 1);
    uint32_t mask = bits == 32 ? 0xFFFFFFFFu : ((1u << bits) - 1) << sh;
    w[i / per] = (w[i / per] & ~mask) | ((v << sh) & mask);
}

static int32_t sext(uint32_t v, int bits) { return bits == 32 ? (int32_t)v : (int32_t)(v << (32 - bits)) >> (32 - bits); }

/* Divide of 8, 16 or 32-bit lanes; 64 and 128 are numbers of 2 and 4
 * words. */
static void small_divide(ppc_cpu *c, int bits, bool sgn)
{
    uint32_t n[4], d[4], q[4] = { 0 }, r[4] = { 0 };
    vin(c, 0, n);
    vin(c, 1, d);
    if (bits >= 64) {
        int w = bits / 32;
        for (int i = 0; i < 4; i += w) {
            if (sgn)
                bn_sdivmod(q + i, r + i, n + i, d + i, w);
            else
                bn_divmod(q + i, r + i, n + i, d + i, w);
        }
    } else {
        for (int i = 0; i < 128 / bits; i++) {
            uint32_t a = lane_get(n, bits, i), b = lane_get(d, bits, i), qq, rr;
            if (!b) {
                qq = 0, rr = a;
            } else if (sgn) {
                int64_t sa = sext(a, bits), sb = sext(b, bits);
                qq = (uint32_t)(sa / sb), rr = (uint32_t)(sa % sb);
            } else {
                qq = a / b, rr = a % b;
            }
            lane_put(q, bits, i, qq);
            lane_put(r, bits, i, rr);
        }
    }
    vstore(R(0), r);
    vout(c, q);
}

static void small_half_multiply(ppc_cpu *c, int bits)
{
    uint32_t a[4], b[4], r[4] = { 0 };
    vin(c, 0, a);
    vin(c, 1, b);
    if (bits >= 64) {
        int w = bits / 32;
        for (int i = 0; i < 4; i += w)
            bn_mul_half(r + i, a + i, b + i, w);
    } else {
        for (int i = 0; i < 128 / bits; i++)
            lane_put(r, bits, i, lane_get(a, bits, i) * lane_get(b, bits, i));
    }
    vout(c, r);
}

/* Full multiplies of the even (0, 2) or odd (1, 3) 32-bit elements into
 * two 64-bit lanes, or of the even or odd 64-bit one into 128 bits. */
static void full_mul(ppc_cpu *c, int bits, bool sgn, int odd)
{
    uint32_t a[4], b[4], r[4];
    vin(c, 0, a);
    vin(c, 1, b);
    if (bits == 32) {
        for (int k = 0; k < 2; k++) {
            int i = 2 * k + odd;
            uint64_t p = sgn ? (uint64_t)((int64_t)(int32_t)a[i] * (int32_t)b[i]) : (uint64_t)a[i] * b[i];
            r[2 * k] = (uint32_t)(p >> 32);
            r[2 * k + 1] = (uint32_t)p;
        }
    } else if (sgn) {
        bn_smul_full(r, a + 2 * odd, b + 2 * odd, 2);
    } else {
        bn_mul_full(r, a + 2 * odd, b + 2 * odd, 2);
    }
    vout(c, r);
}

/* Add, AddS, Sub, SubS on 64- or 128-bit lanes. */
static void wide_arith(ppc_cpu *c, int bits, int op, bool sgn)
{
    uint32_t a[4], b[4], r[4];
    vin(c, 0, a);
    vin(c, 1, b);
    int w = bits / 32;
    for (int i = 0; i < 4; i += w) {
        switch (op) {
        case 0: bn_add(r + i, a + i, b + i, w); break;
        case 1: add_sat(r + i, a + i, b + i, w, sgn); break;
        case 2: bn_sub(r + i, a + i, b + i, w); break;
        default: sub_sat(r + i, a + i, b + i, w, sgn); break;
        }
    }
    vout(c, r);
}

/* Shifts and rotates of 64- or 128-bit lanes by the factor's low bits:
 * one factor (the last byte, as the vector unit's own shifts take it),
 * or with "2" one each, the last byte of each 64-bit half. */
static void wide_shift(ppc_cpu *c, int bits, int kind, bool two)
{
    uint32_t a[4], r[4];
    vin(c, 0, a);
    const uint8_t *f = c->vr[3];
    int w = bits / 32;
    for (int i = 0; i < 4; i += w) {
        uint32_t s = two ? f[i * 4 + 7] : f[15];
        s &= (uint32_t)bits - 1;
        bn_shift(r + i, a + i, w, s, kind);
    }
    vout(c, r);
}

#define SMALL(bits)                                                                         \
    static void vU##bits##Divide(ppc_cpu *c) { small_divide(c, bits, false); }               \
    static void vS##bits##Divide(ppc_cpu *c) { small_divide(c, bits, true); }                \
    static void vU##bits##HalfMultiply(ppc_cpu *c) { small_half_multiply(c, bits); }         \
    static void vS##bits##HalfMultiply(ppc_cpu *c) { small_half_multiply(c, bits); }

SMALL(8)
SMALL(16)
SMALL(32)
SMALL(64)
SMALL(128)

static void vU32FullMulEven(ppc_cpu *c) { full_mul(c, 32, false, 0); }
static void vU32FullMulOdd(ppc_cpu *c) { full_mul(c, 32, false, 1); }
static void vS32FullMulEven(ppc_cpu *c) { full_mul(c, 32, true, 0); }
static void vS32FullMulOdd(ppc_cpu *c) { full_mul(c, 32, true, 1); }
static void vU64FullMulEven(ppc_cpu *c) { full_mul(c, 64, false, 0); }
static void vU64FullMulOdd(ppc_cpu *c) { full_mul(c, 64, false, 1); }
static void vS64FullMulEven(ppc_cpu *c) { full_mul(c, 64, true, 0); }
static void vS64FullMulOdd(ppc_cpu *c) { full_mul(c, 64, true, 1); }

#define WIDE(bits)                                                                          \
    static void vU##bits##Add(ppc_cpu *c) { wide_arith(c, bits, 0, false); }                 \
    static void vU##bits##AddS(ppc_cpu *c) { wide_arith(c, bits, 1, false); }                \
    static void vU##bits##Sub(ppc_cpu *c) { wide_arith(c, bits, 2, false); }                 \
    static void vU##bits##SubS(ppc_cpu *c) { wide_arith(c, bits, 3, false); }                \
    static void vS##bits##Add(ppc_cpu *c) { wide_arith(c, bits, 0, true); }                  \
    static void vS##bits##AddS(ppc_cpu *c) { wide_arith(c, bits, 1, true); }                 \
    static void vS##bits##Sub(ppc_cpu *c) { wide_arith(c, bits, 2, true); }                  \
    static void vS##bits##SubS(ppc_cpu *c) { wide_arith(c, bits, 3, true); }

WIDE(64)
WIDE(128)

static void vLL64Shift(ppc_cpu *c) { wide_shift(c, 64, 0, false); }
static void vLR64Shift(ppc_cpu *c) { wide_shift(c, 64, 1, false); }
static void vA64Shift(ppc_cpu *c) { wide_shift(c, 64, 2, false); }
static void vLL64Shift2(ppc_cpu *c) { wide_shift(c, 64, 0, true); }
static void vLR64Shift2(ppc_cpu *c) { wide_shift(c, 64, 1, true); }
static void vA64Shift2(ppc_cpu *c) { wide_shift(c, 64, 2, true); }
static void vA128Shift(ppc_cpu *c) { wide_shift(c, 128, 2, false); }
static void vL64Rotate(ppc_cpu *c) { wide_shift(c, 64, 3, false); }
static void vR64Rotate(ppc_cpu *c) { wide_shift(c, 64, 4, false); }
static void vL64Rotate2(ppc_cpu *c) { wide_shift(c, 64, 3, true); }
static void vR64Rotate2(ppc_cpu *c) { wide_shift(c, 64, 4, true); }
static void vL128Rotate(ppc_cpu *c) { wide_shift(c, 128, 3, false); }
static void vR128Rotate(ppc_cpu *c) { wide_shift(c, 128, 4, false); }

#define BIGNAMES(bits)                                                                                       \
    { "vU" #bits "Add", vU##bits##Add }, { "vS" #bits "Add", vS##bits##Add },                                \
    { "vU" #bits "AddS", vU##bits##AddS }, { "vS" #bits "AddS", vS##bits##AddS },                            \
    { "vU" #bits "Sub", vU##bits##Sub }, { "vS" #bits "Sub", vS##bits##Sub },                                \
    { "vU" #bits "SubS", vU##bits##SubS }, { "vS" #bits "SubS", vS##bits##SubS },                            \
    { "vU" #bits "HalfMultiply", vU##bits##HalfMultiply }, { "vS" #bits "HalfMultiply", vS##bits##HalfMultiply }, \
    { "vU" #bits "Divide", vU##bits##Divide }, { "vS" #bits "Divide", vS##bits##Divide },                    \
    { "vU" #bits "Mod", vU##bits##Mod }, { "vS" #bits "Mod", vS##bits##Mod },                                \
    { "vU" #bits "Neg", vU##bits##Neg }, { "vS" #bits "Neg", vS##bits##Neg },                                \
    { "vLL" #bits "Shift", vLL##bits##Shift }, { "vLR" #bits "Shift", vLR##bits##Shift },                    \
    { "vA" #bits "Shift", vA##bits##Shift }, { "vL" #bits "Rotate", vL##bits##Rotate },                      \
    { "vR" #bits "Rotate", vR##bits##Rotate }

#define SMALLNAMES(bits)                                                                                     \
    { "vU" #bits "Divide", vU##bits##Divide }, { "vS" #bits "Divide", vS##bits##Divide },                    \
    { "vU" #bits "HalfMultiply", vU##bits##HalfMultiply }, { "vS" #bits "HalfMultiply", vS##bits##HalfMultiply }

#define WIDENAMES(bits)                                                                                      \
    { "vU" #bits "Add", vU##bits##Add }, { "vU" #bits "AddS", vU##bits##AddS },                              \
    { "vU" #bits "Sub", vU##bits##Sub }, { "vU" #bits "SubS", vU##bits##SubS },                              \
    { "vS" #bits "Add", vS##bits##Add }, { "vS" #bits "AddS", vS##bits##AddS },                              \
    { "vS" #bits "Sub", vS##bits##Sub }, { "vS" #bits "SubS", vS##bits##SubS }

const ppc_export veclib_int_exports[] = {
    BIGNAMES(256), BIGNAMES(512), BIGNAMES(1024),
    { "vU128FullMultiply", vU128FullMultiply }, { "vS128FullMultiply", vS128FullMultiply },
    { "vU256FullMultiply", vU256FullMultiply }, { "vS256FullMultiply", vS256FullMultiply },
    { "vU512FullMultiply", vU512FullMultiply }, { "vS512FullMultiply", vS512FullMultiply },
    SMALLNAMES(8), SMALLNAMES(16), SMALLNAMES(32), SMALLNAMES(64), SMALLNAMES(128),
    { "vU32FullMulEven", vU32FullMulEven }, { "vU32FullMulOdd", vU32FullMulOdd },
    { "vS32FullMulEven", vS32FullMulEven }, { "vS32FullMulOdd", vS32FullMulOdd },
    { "vU64FullMulEven", vU64FullMulEven }, { "vU64FullMulOdd", vU64FullMulOdd },
    { "vS64FullMulEven", vS64FullMulEven }, { "vS64FullMulOdd", vS64FullMulOdd },
    WIDENAMES(64), WIDENAMES(128),
    { "vLL64Shift", vLL64Shift }, { "vLR64Shift", vLR64Shift }, { "vA64Shift", vA64Shift },
    { "vLL64Shift2", vLL64Shift2 }, { "vLR64Shift2", vLR64Shift2 }, { "vA64Shift2", vA64Shift2 },
    { "vA128Shift", vA128Shift },
    { "vL64Rotate", vL64Rotate }, { "vR64Rotate", vR64Rotate }, { "vL64Rotate2", vL64Rotate2 },
    { "vR64Rotate2", vR64Rotate2 }, { "vL128Rotate", vL128Rotate }, { "vR128Rotate", vR128Rotate },
};
const unsigned veclib_int_export_count = sizeof veclib_int_exports / sizeof veclib_int_exports[0];
