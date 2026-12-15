/*
 * The decompressors disk images use, for data from anywhere: every read
 * and write is bounds-checked, and none writes past the size it is given.
 *
 * Apple's own (KenCode, DART's RLE and LZH) were read from Disk Copy
 * 6.3.2's codec resources ('hdi1' 128 to 130, the driver's chunk types
 * 0x80 to 0x82); zlib is linked; bzip2, LZMA (xz) and LZFSE come from the
 * system's libraries when it has them (libcompression on macOS, the
 * libraries themselves opened at run time elsewhere).
 */
#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#if defined(__APPLE__)
#include <compression.h>
#endif

#include "diskimage.h"

/* ---------------------------------------------------------------------- */
/* KenCode (NDIF chunk type 0x80: PlainTalk's and other Apple floppies) */

/* Bits are read from the top of each byte down. */
typedef struct {
    const uint8_t *p;
    size_t bits, pos;
    bool bad;
} kbits;

static uint32_t kget(kbits *b, unsigned n)
{
    if (!n)
        return 0;
    if (b->pos + n > b->bits) {
        b->bad = true;
        b->pos = b->bits;
        return 0;
    }
    uint32_t v = 0;
    for (unsigned i = 0; i < n; i++, b->pos++)
        v = v << 1 | ((b->p[b->pos >> 3] >> (7 - (b->pos & 7))) & 1);
    return v;
}

/* Ones up to a zero (taken too) or up to max of them (then no zero). */
static unsigned kunary(kbits *b, unsigned max)
{
    unsigned n = 0;
    while (n < max && !b->bad && kget(b, 1))
        n++;
    return n;
}

static unsigned ken_match_length(kbits *b)
{
    static const uint8_t bits[11] = { 0, 0, 0, 3, 3, 5, 6, 7, 8, 9, 10 };
    static const uint16_t base[11] = { 0, 0, 0, 11, 19, 27, 59, 123, 251, 507, 1019 };
    unsigned k = kunary(b, 10);
    switch (k) {
    case 0: return kget(b, 1);
    case 1: return kget(b, 1) ? kget(b, 1) + 3 : 2;
    case 2: return kget(b, 1) ? kget(b, 2) + 7 : kget(b, 1) + 5;
    default: return kget(b, bits[k]) + base[k];
    }
}

static unsigned ken_literal_count(kbits *b)
{
    if (!kget(b, 1))
        return 1;
    switch (kget(b, 2)) {
    case 0: return 2;
    case 1: return 3;
    case 2: return kget(b, 2) + 4;
    default: {
        unsigned d = kget(b, 4);
        if (d <= 7)
            return d + 8;
        if (d <= 11)
            return kget(b, 2) + (d - 8) * 4 + 16;
        return kget(b, 3) + (d - 12) * 8 + 32;
    }
    }
}

/* How many bits a distance's first form has, from how much has been
 * written (no distance reaches further back) and the window. */
static unsigned ken_tier(size_t done, size_t window)
{
    static const uint32_t near[7] = { 10, 20, 40, 80, 160, 0x2A0, 1000 };
    static const uint32_t far[7][2] = { { 0xA80, 0x800 }, { 0x1500, 0x1000 }, { 0x2A00, 0x2000 }, { 0x5400, 0x4000 },
                                         { 0xA800, 0x8000 }, { 0x11170, 0x10000 }, { 0x2A000, 0x20000 } };
    for (unsigned t = 0; t < 7; t++)
        if (done <= near[t])
            return t;
    for (unsigned t = 0; t < 7; t++)
        if (done <= far[t][0] || window <= far[t][1])
            return t + 7;
    return 14;
}

static size_t ken_distance(kbits *b, size_t done, unsigned t)
{
    if (!kget(b, 1))
        return (size_t)kget(b, t) + 1;
    size_t base = (size_t)1 << t;
    if (!kget(b, 1))
        return kget(b, t + 2) + base + 1;
    base = base * 5 + 1;
    size_t lim = base + 1;
    if (done <= lim)
        return kget(b, 1) + base;
    lim += 2;
    if (done <= lim)
        return kget(b, 2) + base;
    size_t step = 4;
    for (unsigned n = 3; n <= t + 4; n++, step <<= 1) {
        lim += step;
        /* Disk Copy's own table has 0x66C where 0x680 falls. */
        if ((lim == 0x680 ? 0x66C : lim) >= done || n == t + 4)
            return kget(b, n) + base;
    }
    return 0;
}

long kencode_decompress(const uint8_t *in, size_t inlen, uint8_t *out, size_t outlen)
{
    kbits b = { in, inlen * 8, 0, false };
    size_t o = 0;
    bool after_match = true; /* a literal run may come next */
    while (o < outlen) {
        unsigned n = ken_match_length(&b);
        if (n > 0 || !after_match) {
            n += after_match ? 2 : 3;
            after_match = true;
            size_t d = ken_distance(&b, o, ken_tier(o, 0x2800));
            if (b.bad || d == 0 || d > o || n > outlen - o)
                return -1;
            for (unsigned k = 0; k < n; k++, o++) /* may overlap */
                out[o] = out[o - d];
        } else {
            unsigned c = ken_literal_count(&b);
            after_match = c >= 63;
            if (b.bad || c > outlen - o)
                return -1;
            for (unsigned k = 0; k < c; k++)
                out[o++] = (uint8_t)kget(&b, 8);
        }
        if (b.bad)
            return -1;
    }
    return (long)o;
}

/* ---------------------------------------------------------------------- */
/* DART's fast compression: runs of 16-bit words */

long dart_rle_decompress(const uint8_t *in, size_t inlen, uint8_t *out, size_t outlen)
{
    size_t i = 0, o = 0;
    while (o + 2 <= outlen) {
        if (i + 2 > inlen)
            return -1;
        int16_t n = (int16_t)(in[i] << 8 | in[i + 1]);
        i += 2;
        if (n > 0) { /* n words as they are */
            size_t len = (size_t)n * 2;
            if (i + len > inlen || o + len > outlen)
                return -1;
            memcpy(out + o, in + i, len);
            i += len;
            o += len;
        } else if (n < 0) { /* the next word -n times */
            size_t count = (size_t)-(int)n;
            if (i + 2 > inlen || o + count * 2 > outlen)
                return -1;
            for (size_t k = 0; k < count; k++, o += 2) {
                out[o] = in[i];
                out[o + 1] = in[i + 1];
            }
            i += 2;
        } else {
            return -1;
        }
    }
    return (long)o;
}

/* ---------------------------------------------------------------------- */
/* DART's best compression: Okumura's LZHUF (adaptive Huffman over LZSS) */

enum { LZ_N = 4096, LZ_F = 60, LZ_THRESHOLD = 2, LZ_NCHAR = 256 - LZ_THRESHOLD + LZ_F, LZ_T = LZ_NCHAR * 2 - 1,
       LZ_R = LZ_T - 1, LZ_MAXFREQ = 0x8000 };

typedef struct {
    uint16_t freq[LZ_T + 1];
    int16_t prnt[LZ_T + LZ_NCHAR], son[LZ_T];
    const uint8_t *in;
    size_t inlen, i;
    uint16_t getbuf;
    unsigned getlen;
    uint8_t d_code[256], d_len[256];
} lzhuf;

static void lz_fill(lzhuf *z)
{
    while (z->getlen <= 8) {
        unsigned c = z->i < z->inlen ? z->in[z->i] : 0; /* past the end, zeros (as Disk Copy) */
        z->i++;
        z->getbuf |= (uint16_t)(c << (8 - z->getlen));
        z->getlen += 8;
    }
}

static unsigned lz_bit(lzhuf *z)
{
    lz_fill(z);
    unsigned b = z->getbuf >> 15;
    z->getbuf <<= 1;
    z->getlen--;
    return b;
}

static unsigned lz_byte(lzhuf *z)
{
    lz_fill(z);
    unsigned b = z->getbuf >> 8;
    z->getbuf <<= 8;
    z->getlen -= 8;
    return b;
}

static void lz_start(lzhuf *z)
{
    int i, j;
    for (i = 0; i < LZ_NCHAR; i++) {
        z->freq[i] = 1;
        z->son[i] = (int16_t)(i + LZ_T);
        z->prnt[i + LZ_T] = (int16_t)i;
    }
    for (i = 0, j = LZ_NCHAR; j <= LZ_R; i += 2, j++) {
        z->freq[j] = (uint16_t)(z->freq[i] + z->freq[i + 1]);
        z->son[j] = (int16_t)i;
        z->prnt[i] = z->prnt[i + 1] = (int16_t)j;
    }
    z->freq[LZ_T] = 0xFFFF;
    z->prnt[LZ_R] = 0;
    /* The distance codes' upper six bits and lengths, as Disk Copy makes them. */
    for (i = 0; i < 256; i++) {
        if (i < 32) { z->d_code[i] = 0; z->d_len[i] = 3; }
        else if (i < 80) { z->d_code[i] = (uint8_t)((i - 32) / 16 + 1); z->d_len[i] = 4; }
        else if (i < 144) { z->d_code[i] = (uint8_t)((i - 80) / 8 + 4); z->d_len[i] = 5; }
        else if (i < 192) { z->d_code[i] = (uint8_t)((i - 144) / 4 + 12); z->d_len[i] = 6; }
        else if (i < 240) { z->d_code[i] = (uint8_t)((i - 192) / 2 + 24); z->d_len[i] = 7; }
        else { z->d_code[i] = (uint8_t)(i - 192); z->d_len[i] = 8; }
    }
}

static void lz_reconst(lzhuf *z)
{
    int i, j, k;
    for (i = j = 0; i < LZ_T; i++) {
        if (z->son[i] >= LZ_T) {
            z->freq[j] = (uint16_t)((z->freq[i] + 1) / 2);
            z->son[j] = z->son[i];
            j++;
        }
    }
    for (i = 0, j = LZ_NCHAR; j < LZ_T; i += 2, j++) {
        unsigned f = z->freq[j] = (uint16_t)(z->freq[i] + z->freq[i + 1]);
        for (k = j - 1; k > 0 && f < z->freq[k]; k--)
            ;
        if (f >= z->freq[k])
            k++;
        size_t l = (size_t)(j - k) * sizeof z->freq[0];
        memmove(&z->freq[k + 1], &z->freq[k], l);
        z->freq[k] = (uint16_t)f;
        memmove(&z->son[k + 1], &z->son[k], l);
        z->son[k] = (int16_t)i;
    }
    for (i = 0; i < LZ_T; i++) {
        if ((k = z->son[i]) >= LZ_T)
            z->prnt[k] = (int16_t)i;
        else
            z->prnt[k] = z->prnt[k + 1] = (int16_t)i;
    }
}

static void lz_update(lzhuf *z, int c)
{
    if (z->freq[LZ_R] == LZ_MAXFREQ)
        lz_reconst(z);
    c = z->prnt[c + LZ_T];
    do {
        unsigned k = ++z->freq[c];
        int l = c + 1;
        if (k > z->freq[l]) {
            while (k > z->freq[++l])
                ;
            l--;
            z->freq[c] = z->freq[l];
            z->freq[l] = (uint16_t)k;
            int i = z->son[c];
            z->prnt[i] = (int16_t)l;
            if (i < LZ_T)
                z->prnt[i + 1] = (int16_t)l;
            int j = z->son[l];
            z->son[l] = (int16_t)i;
            z->prnt[j] = (int16_t)c;
            if (j < LZ_T)
                z->prnt[j + 1] = (int16_t)c;
            z->son[c] = (int16_t)j;
            c = l;
        }
    } while ((c = z->prnt[c]) != 0);
}

static int lz_char(lzhuf *z)
{
    int c = z->son[LZ_R];
    while (c < LZ_T) {
        c += (int)lz_bit(z);
        c = z->son[c];
    }
    c -= LZ_T;
    lz_update(z, c);
    return c;
}

static unsigned lz_position(lzhuf *z)
{
    unsigned i = lz_byte(z);
    unsigned c = (unsigned)z->d_code[i] << 6;
    unsigned j = z->d_len[i] - 2u;
    while (j--)
        i = (i << 1) + lz_bit(z);
    return c | (i & 0x3F);
}

long dart_lzh_decompress(const uint8_t *in, size_t inlen, uint8_t *out, size_t outlen)
{
    lzhuf *z = bb_calloc(1, sizeof *z, BB_BYTES);
    uint8_t *text = bb_calloc(1, LZ_N, BB_BYTES); /* Disk Copy starts it zeroed */
    if (!z || !text) {
        bb_free(z);
        bb_free(text);
        return -1;
    }
    z->in = in;
    z->inlen = inlen;
    lz_start(z);
    size_t o = 0;
    unsigned r = LZ_N - LZ_F;
    /* A little past the input's end is the coder's last bits; a stream
     * that keeps going past that is not data. */
    while (o < outlen && z->i <= inlen + 2) {
        int c = lz_char(z);
        if (c < 256) {
            out[o++] = (uint8_t)c;
            text[r++] = (uint8_t)c;
            r &= LZ_N - 1;
        } else {
            unsigned at = (r - lz_position(z) - 1) & (LZ_N - 1);
            unsigned n = (unsigned)c - 255 + LZ_THRESHOLD;
            for (unsigned k = 0; k < n && o < outlen; k++) {
                uint8_t ch = text[(at + k) & (LZ_N - 1)];
                out[o++] = ch;
                text[r++] = ch;
                r &= LZ_N - 1;
            }
        }
    }
    bb_free(z);
    bb_free(text);
    return (long)o;
}

/* ---------------------------------------------------------------------- */
/* ShrinkWrap's "StuffIt V2" (NDIF chunk type 0xF0), read from ShrinkWrap
 * 3's 'Dcmp' 240.  A chunk is blocks, each a header (its length, header
 * included, and the bytes it makes, little-endian, then 8 bytes unused),
 * two Huffman codes' lengths (literals and 20 match lengths; 16 distance
 * classes) and the LZ77 stream, its bits taken from the bottom of each
 * byte up. */

enum { SIT2_LITLEN = 256 + 20, SIT2_DIST = 16 };

typedef struct {
    const uint8_t *p;
    size_t len, at;   /* the next byte */
    uint32_t buf;     /* bits not yet used, the next at the bottom */
    unsigned n;       /* how many */
    size_t over;      /* bytes read past the end (as zeros) */
} sit2_bits;

static void sit2_fill(sit2_bits *b, unsigned want)
{
    while (b->n < want) {
        uint32_t c = 0;
        if (b->at < b->len)
            c = b->p[b->at];
        else
            b->over++;
        b->at++;
        b->buf |= c << b->n;
        b->n += 8;
    }
}

static uint32_t sit2_get(sit2_bits *b, unsigned n)
{
    if (!n)
        return 0;
    sit2_fill(b, n);
    uint32_t v = b->buf & (n >= 32 ? 0xFFFFFFFFu : (1u << n) - 1);
    b->buf = n >= 32 ? 0 : b->buf >> n;
    b->n -= n;
    return v;
}

/* Symbols in order of their code lengths, as ShrinkWrap's own quicksort
 * leaves those of one length (the codes depend on it). */
static void sit2_sort(uint8_t *len, uint16_t *sym, unsigned lo, unsigned hi, unsigned depth)
{
    while (hi - lo > 1 && depth < 64) {
        unsigned i = lo, j = hi;
        uint8_t pivot = len[lo], t8;
        uint16_t t16;
        for (;;) {
            do
                i++;
            while (i < hi && len[i] < pivot);
            do
                j--;
            while (j > lo && len[j] > pivot);
            if (i >= j)
                break;
            t8 = len[i], len[i] = len[j], len[j] = t8;
            t16 = sym[i], sym[i] = sym[j], sym[j] = t16;
        }
        if (j == lo) {
            lo++;
            continue;
        }
        t8 = len[lo], len[lo] = len[j], len[j] = t8;
        t16 = sym[lo], sym[lo] = sym[j], sym[j] = t16;
        if (j - lo < hi - (j + 1)) {
            sit2_sort(len, sym, lo, j, depth + 1);
            lo = j + 1;
        } else {
            sit2_sort(len, sym, j + 1, hi, depth + 1);
            hi = j;
        }
    }
}

/* A Huffman code as a tree: node k's children are tree[k] and tree[k + 1];
 * a value of 2n or more is the leaf of symbol value - 2n.  look (if any)
 * takes the next 8 bits at once to a node or leaf, looklen saying how
 * many of them that was. */
typedef struct {
    unsigned n;
    uint16_t tree[2 * SIT2_LITLEN];
    uint16_t look[256];
    uint8_t looklen[256];
} sit2_code;

static bool sit2_build(sit2_code *c, const uint8_t *lens, unsigned n, bool lookup)
{
    uint8_t sorted[SIT2_LITLEN];
    uint16_t sym[SIT2_LITLEN];
    uint32_t codes[SIT2_LITLEN];
    memcpy(sorted, lens, n);
    for (unsigned i = 0; i < n; i++)
        sym[i] = (uint16_t)i, codes[i] = 0;
    sit2_sort(sorted, sym, 0, n, 0);
    /* Canonical codes, shortest first, each stored bit-reversed (the
     * stream's first bit at the bottom). */
    unsigned i = 0;
    while (i < n && !sorted[i])
        i++;
    uint32_t code = 0;
    for (; i < n; i++) {
        if (sorted[i] > 32)
            return false;
        if (i)
            code <<= sorted[i] - sorted[i - 1];
        uint32_t rev = 0, v = code;
        for (unsigned k = 0; k < sorted[i]; k++, v >>= 1)
            rev = rev << 1 | (v & 1);
        codes[sym[i]] = rev;
        code++;
    }
    c->n = n;
    memset(c->tree, 0, sizeof c->tree);
    memset(c->look, 0, sizeof c->look);
    memset(c->looklen, 0, sizeof c->looklen);
    unsigned next = 2, leaves = 2 * n;
    for (unsigned s = 0; s < n; s++) {
        unsigned len = lens[s], node = 0;
        uint32_t v = codes[s];
        for (unsigned k = 0; k < len; k++, v >>= 1) {
            node += v & 1;
            if (node >= leaves)
                return false;
            if (k + 1 < len) {
                if (!c->tree[node]) {
                    if (next >= leaves)
                        return false;
                    c->tree[node] = (uint16_t)next;
                    next += 2;
                }
                node = c->tree[node];
                if (node >= leaves)
                    return false; /* a code that goes on past another's end */
                if (k + 1 == 8 && lookup) {
                    c->look[codes[s] & 0xFF] = (uint16_t)node;
                    c->looklen[codes[s] & 0xFF] = 8;
                }
            } else {
                c->tree[node] = (uint16_t)(s + leaves);
                if (k + 1 == 8 && lookup) {
                    c->look[codes[s] & 0xFF] = (uint16_t)(s + leaves);
                    c->looklen[codes[s] & 0xFF] = 8;
                }
            }
        }
        if (len && len < 8 && lookup) {
            for (unsigned d = 0; d < 1u << (8 - len); d++) {
                unsigned at = ((d << len) | codes[s]) & 0xFF;
                c->look[at] = c->tree[node];
                c->looklen[at] = (uint8_t)len;
            }
        }
    }
    return true;
}

/* The next symbol, or -1. */
static int sit2_symbol(const sit2_code *c, sit2_bits *b, bool lookup)
{
    unsigned leaves = 2 * c->n, node = 0;
    if (lookup) {
        sit2_fill(b, 8);
        unsigned at = b->buf & 0xFF;
        node = c->look[at];
        sit2_get(b, c->looklen[at]);
    }
    for (unsigned steps = 0; node < leaves; steps++) {
        if (steps > 40)
            return -1; /* no code is that long: a tree with holes, or not data */
        node = c->tree[node + sit2_get(b, 1)];
    }
    return node - leaves < c->n ? (int)(node - leaves) : -1;
}

/* A code's lengths: a byte saying how they are written (each a value of
 * 2 to 5 bits, plus 1 to 8, or a Huffman code for those values whose own
 * lengths come next), the top value a repeat of the last length 3 or more
 * times, the one under it (if the byte says so) a length of 0.  Returns
 * the bytes used, or -1. */
static long sit2_lengths(const uint8_t *in, size_t inlen, unsigned n, uint8_t *lens, unsigned depth)
{
    if (!inlen || depth > 3)
        return -1;
    unsigned head = in[0];
    unsigned base = ((head >> 3) & 7) + 1, width = ((head >> 1) & 3) + 2;
    unsigned values = 1u << width, repeat = values - 1;
    int zero = head & 1 ? (int)values - 2 : -1;
    bool huff = head & 0x40;
    sit2_bits b = { in, inlen, 1, 0, 0, 0 };
    sit2_code *meta = NULL;
    if (huff) {
        uint8_t mlens[32];
        long used = sit2_lengths(in + 1, inlen - 1, values, mlens, depth + 1);
        meta = bb_malloc(sizeof *meta, BB_BYTES);
        if (used < 0 || !meta || !sit2_build(meta, mlens, values, false)) {
            bb_free(meta);
            return -1;
        }
        b.at += (size_t)used;
    }
    unsigned i = 0;
    bool ok = true;
    while (ok && i < n) {
        int v = huff ? sit2_symbol(meta, &b, false) : (int)sit2_get(&b, width);
        if (v < 0) {
            ok = false;
        } else if (v == zero) {
            lens[i++] = 0;
        } else if ((unsigned)v == repeat) {
            int count = huff ? sit2_symbol(meta, &b, false) : (int)sit2_get(&b, width);
            if (count < 0 || i == 0) {
                ok = false;
                break;
            }
            for (count += 3; count-- && i < n; i++)
                lens[i] = lens[i - 1];
        } else {
            lens[i++] = (uint8_t)(base + (unsigned)v);
        }
        if (b.over)
            ok = false;
    }
    bb_free(meta);
    /* Whole bytes: the bits left in the last one are not used. */
    size_t used = b.at - b.n / 8;
    return ok ? (long)used : -1;
}

/* One block: its codes and stream (in), making exactly outlen bytes. */
static bool sit2_block(const uint8_t *in, size_t inlen, uint8_t *out, size_t outlen, sit2_code *lit, sit2_code *dist)
{
    /* Match lengths 4 to 1027 and distances 1 to 65535, each a class and
     * extra bits, as ShrinkWrap's tables have them. */
    uint8_t lenbits[20];
    uint16_t lenbase[20];
    unsigned sum = 0;
    for (unsigned i = 0; i < 20; i++) {
        lenbits[i] = (uint8_t)(i < 2 ? 0 : (i - 2) >> 1);
        lenbase[i] = (uint16_t)(sum + 4);
        sum += 1u << lenbits[i];
    }
    uint8_t lens[SIT2_LITLEN];
    long used = sit2_lengths(in, inlen, SIT2_LITLEN, lens, 0);
    if (used < 0 || !sit2_build(lit, lens, SIT2_LITLEN, true))
        return false;
    size_t at = (size_t)used;
    used = sit2_lengths(in + at, inlen - at, SIT2_DIST, lens, 0);
    if (used < 0 || !sit2_build(dist, lens, SIT2_DIST, true))
        return false;
    at += (size_t)used;
    sit2_bits b = { in, inlen, at, 0, 0, 0 };
    size_t o = 0;
    while (o < outlen) {
        int s = sit2_symbol(lit, &b, true);
        if (s < 0 || b.over > 4)
            return false;
        if (s < 256) {
            out[o++] = (uint8_t)s;
            continue;
        }
        s -= 256;
        size_t len = lenbase[s] + sit2_get(&b, lenbits[s]);
        int d = sit2_symbol(dist, &b, true);
        if (d < 0)
            return false;
        size_t back = ((size_t)1 << d) + sit2_get(&b, (unsigned)d);
        if (back > o || len > outlen - o)
            return false;
        for (size_t k = 0; k < len; k++, o++) /* may overlap */
            out[o] = out[o - back];
    }
    return b.over <= 4;
}

static uint32_t le32_at(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

long sitv2_decompress(const uint8_t *in, size_t inlen, uint8_t *out, size_t outlen)
{
    sit2_code *codes = bb_malloc(2 * sizeof *codes, BB_BYTES);
    if (!codes)
        return -1;
    size_t i = 0, o = 0;
    bool ok = true;
    while (ok && i < inlen && o < outlen) {
        if (inlen - i < 16) {
            ok = false;
            break;
        }
        size_t blen = le32_at(in + i), bout = le32_at(in + i + 4);
        if (blen < 16 || blen > inlen - i || bout > outlen - o) {
            ok = false;
            break;
        }
        ok = sit2_block(in + i + 16, blen - 16, out + o, bout, &codes[0], &codes[1]);
        i += blen;
        o += bout;
    }
    bb_free(codes);
    return ok ? (long)o : -1;
}

/* ---------------------------------------------------------------------- */
/* Disk Copy 5's compressed images (type 'dCmp'), read from its
 * self-extractor's code ('dExt' 2): a count of bytes stored and the
 * bytes, then a count and the byte it repeats, and so on.  A count is a
 * byte under 0x80, or 0x80 + its high 7 bits and a byte, or 0xFF and 4
 * bytes. */

static bool dc5_count(const uint8_t *in, size_t inlen, size_t *i, size_t *n)
{
    if (*i >= inlen)
        return false;
    unsigned b = in[(*i)++];
    if (b < 0x80) {
        *n = b;
    } else if (b == 0xFF) {
        if (inlen - *i < 4)
            return false;
        *n = (size_t)in[*i] << 24 | (size_t)in[*i + 1] << 16 | (size_t)in[*i + 2] << 8 | in[*i + 3];
        *i += 4;
    } else {
        if (*i >= inlen)
            return false;
        *n = (size_t)(b & 0x7F) << 8 | in[(*i)++];
    }
    return true;
}

long dc5_decompress(const uint8_t *in, size_t inlen, uint8_t *out, size_t outlen)
{
    size_t i = 0, o = 0, n;
    while (o < outlen) {
        if (!dc5_count(in, inlen, &i, &n) || n > inlen - i)
            return -1;
        if (n > outlen - o)
            n = outlen - o;
        memcpy(out + o, in + i, n);
        i += n;
        o += n;
        if (o == outlen)
            break;
        if (!dc5_count(in, inlen, &i, &n) || i >= inlen)
            return -1;
        uint8_t c = in[i++];
        if (n > outlen - o)
            n = outlen - o;
        memset(out + o, c, n);
        o += n;
    }
    return (long)o;
}

/* ---------------------------------------------------------------------- */
/* Stac's LZS (ANSI X3.241), ShrinkWrap's "LZS221" (NDIF chunk type 0xE0,
 * 'Dcmp' 224): its bits from the top of each byte down, a literal or a
 * 7- or 11-bit distance and a length; a 7-bit distance of 0 ends a stream,
 * the next starting at the next byte. */

typedef struct {
    const uint8_t *p;
    size_t bits, pos;
    bool bad;
} lzs_bits;

static unsigned lzs_get(lzs_bits *b, unsigned n)
{
    if (b->pos + n > b->bits) {
        b->bad = true;
        b->pos = b->bits;
        return 0;
    }
    unsigned v = 0;
    for (unsigned i = 0; i < n; i++, b->pos++)
        v = v << 1 | ((b->p[b->pos >> 3] >> (7 - (b->pos & 7))) & 1);
    return v;
}

long lzs_decompress(const uint8_t *in, size_t inlen, uint8_t *out, size_t outlen)
{
    lzs_bits b = { in, inlen * 8, 0, false };
    size_t o = 0;
    while (o < outlen && b.pos < b.bits) {
        for (;;) {
            if (!lzs_get(&b, 1)) {
                unsigned c = lzs_get(&b, 8);
                if (b.bad || o >= outlen)
                    return -1;
                out[o++] = (uint8_t)c;
                continue;
            }
            size_t back;
            if (lzs_get(&b, 1)) {
                back = lzs_get(&b, 7);
                if (!back && !b.bad) {
                    b.pos = (b.pos + 7) & ~(size_t)7;
                    break;
                }
            } else {
                back = lzs_get(&b, 11);
            }
            size_t len;
            unsigned v = lzs_get(&b, 2);
            if (v < 3) {
                len = 2 + v;
            } else if ((v = lzs_get(&b, 2)) < 3) {
                len = 5 + v;
            } else {
                len = 8;
                while ((v = lzs_get(&b, 4)) == 15 && !b.bad)
                    len += 15;
                len += v;
            }
            if (b.bad || !back || back > o || len > outlen - o)
                return -1;
            for (size_t k = 0; k < len; k++, o++) /* may overlap */
                out[o] = out[o - back];
        }
    }
    return (long)o;
}

/* ---------------------------------------------------------------------- */
/* zlib, bzip2, LZMA (xz) and LZFSE */

long zlib_decompress(const uint8_t *in, size_t inlen, uint8_t *out, size_t outlen)
{
    z_stream s;
    memset(&s, 0, sizeof s);
    if (inflateInit(&s) != Z_OK)
        return -1;
    long got = -1;
    size_t i = 0, o = 0;
    for (;;) {
        /* zlib counts in uInt; feed and drain in pieces it can count. */
        size_t inchunk = inlen - i > 0x40000000 ? 0x40000000 : inlen - i;
        size_t outchunk = outlen - o > 0x40000000 ? 0x40000000 : outlen - o;
        s.next_in = (Bytef *)(uintptr_t)(in + i);
        s.avail_in = (uInt)inchunk;
        s.next_out = out + o;
        s.avail_out = (uInt)outchunk;
        int rc = inflate(&s, Z_NO_FLUSH);
        i += inchunk - s.avail_in;
        o += outchunk - s.avail_out;
        if (rc == Z_STREAM_END || (rc == Z_BUF_ERROR && o == outlen) || (rc == Z_OK && o == outlen)) {
            got = (long)o;
            break;
        }
        if (rc != Z_OK || (i == inlen && s.avail_in == 0 && outchunk - s.avail_out == 0))
            break;
    }
    inflateEnd(&s);
    return got;
}

/* A function of a system library, looked up once, on first use (NULL if
 * the library isn't there).  Only the function is kept: a library's handle
 * can be any number (dyld's are scrambled) and so can look like a pointer
 * into the machine's memory to the snapshot's scan, which a function in a
 * library never does. */
static void *library_symbol(void **sym, bool *tried, const char *const *names, const char *symbol)
{
    if (!*tried) {
        *tried = true;
        for (; *names && !*sym; names++) {
            void *h = dlopen(*names, RTLD_NOW | RTLD_LOCAL);
            if (h)
                *sym = dlsym(h, symbol); /* the library stays open for it */
        }
    }
    return *sym;
}

long bzip2_decompress(const uint8_t *in, size_t inlen, uint8_t *out, size_t outlen)
{
    BB_HOST static void *lib; /* the library's function: the process's own */
    BB_HOST static bool tried;
    static const char *const names[] = { "libbz2.so.1.0", "libbz2.so.1", "libbz2.so", "/usr/lib/libbz2.1.0.dylib",
                                         "libbz2.dylib", NULL };
    typedef int (*fn)(char *, unsigned int *, char *, unsigned int, int, int);
    fn decode = (fn)library_symbol(&lib, &tried, names, "BZ2_bzBuffToBuffDecompress");
    if (!decode)
        return DISK_CODEC_UNAVAILABLE;
    if (inlen > 0xFFFFFFFFu || outlen > 0xFFFFFFFFu)
        return -1;
    unsigned int n = (unsigned int)outlen;
    int rc = decode((char *)out, &n, (char *)(uintptr_t)in, (unsigned int)inlen, 0, 0);
    return rc == 0 || rc == -8 /* BZ_OUTBUFF_FULL: the chunk's data, and more */ ? (long)n : -1;
}

long lzma_decompress(const uint8_t *in, size_t inlen, uint8_t *out, size_t outlen)
{
#if defined(__APPLE__)
    size_t n = compression_decode_buffer(out, outlen, in, inlen, NULL, COMPRESSION_LZMA);
    return n ? (long)n : -1;
#else
    BB_HOST static void *lib; /* the library's function: the process's own */
    BB_HOST static bool tried;
    static const char *const names[] = { "liblzma.so.5", "liblzma.so", NULL };
    typedef int (*fn)(uint64_t *, uint32_t, const void *, const uint8_t *, size_t *, size_t, uint8_t *, size_t *,
                      size_t);
    fn decode = (fn)library_symbol(&lib, &tried, names, "lzma_stream_buffer_decode");
    if (!decode)
        return DISK_CODEC_UNAVAILABLE;
    uint64_t limit = 256u << 20;
    size_t ip = 0, op = 0;
    int rc = decode(&limit, 0, NULL, in, &ip, inlen, out, &op, outlen);
    /* LZMA_OK, or LZMA_BUF_ERROR when the output is full before the end */
    return rc == 0 || (rc == 10 && op == outlen) ? (long)op : -1;
#endif
}

long lzfse_decompress(const uint8_t *in, size_t inlen, uint8_t *out, size_t outlen)
{
#if defined(__APPLE__)
    size_t n = compression_decode_buffer(out, outlen, in, inlen, NULL, COMPRESSION_LZFSE);
    return n ? (long)n : -1;
#else
    BB_HOST static void *lib; /* the library's function: the process's own */
    BB_HOST static bool tried;
    static const char *const names[] = { "liblzfse.so.1", "liblzfse.so", NULL };
    typedef size_t (*fn)(uint8_t *, size_t, const uint8_t *, size_t, void *);
    fn decode = (fn)library_symbol(&lib, &tried, names, "lzfse_decode_buffer");
    if (!decode)
        return DISK_CODEC_UNAVAILABLE;
    size_t n = decode(out, outlen, in, inlen, NULL);
    return n ? (long)n : -1;
#endif
}

