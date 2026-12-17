/* MD5 and RC4; see diskcrypt.h for why. */

#include "diskcrypt.h"

#include <string.h>

/* ---------------------------------------------------------------------- */
/* MD5 (RFC 1321) */

static uint32_t rotl(uint32_t x, int c) { return x << c | x >> (32 - c); }

static void md5_block(uint32_t h[4], const uint8_t block[64])
{
    /* Per-round shift amounts and the integer parts of abs(sin) K table. */
    static const uint8_t s[64] = {
        7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
        5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
        4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
        6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21
    };
    static const uint32_t K[64] = {
        0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
        0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
        0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
        0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
        0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
        0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
        0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
        0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391
    };
    uint32_t m[16];
    for (int i = 0; i < 16; i++)
        m[i] = (uint32_t)block[i * 4] | (uint32_t)block[i * 4 + 1] << 8 | (uint32_t)block[i * 4 + 2] << 16 |
               (uint32_t)block[i * 4 + 3] << 24;
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
    for (int i = 0; i < 64; i++) {
        uint32_t f;
        int g;
        if (i < 16) {
            f = (b & c) | (~b & d);
            g = i;
        } else if (i < 32) {
            f = (d & b) | (~d & c);
            g = (5 * i + 1) & 15;
        } else if (i < 48) {
            f = b ^ c ^ d;
            g = (3 * i + 5) & 15;
        } else {
            f = c ^ (b | ~d);
            g = (7 * i) & 15;
        }
        f += a + K[i] + m[g];
        a = d;
        d = c;
        c = b;
        b += rotl(f, s[i]);
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
}

void md5(const uint8_t *msg, size_t len, uint8_t digest[16])
{
    uint32_t h[4] = { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476 };
    size_t i = 0;
    for (; i + 64 <= len; i += 64)
        md5_block(h, msg + i);
    /* The final block(s): the tail, a 0x80 byte, zeroes, and the 64-bit bit
     * length, little-endian. */
    uint8_t tail[128];
    size_t rem = len - i;
    memcpy(tail, msg + i, rem);
    tail[rem] = 0x80;
    size_t pad = (rem < 56 ? 56 : 120) - rem; /* to 56 mod 64 */
    memset(tail + rem + 1, 0, pad - 1);
    uint64_t bits = (uint64_t)len * 8;
    for (int b = 0; b < 8; b++)
        tail[rem + pad + b] = (uint8_t)(bits >> (8 * b));
    size_t total = rem + pad + 8;
    for (size_t j = 0; j < total; j += 64)
        md5_block(h, tail + j);
    for (int w = 0; w < 4; w++)
        for (int b = 0; b < 4; b++)
            digest[w * 4 + b] = (uint8_t)(h[w] >> (8 * b));
}

/* ---------------------------------------------------------------------- */
/* RC4 */

void rc4_init(rc4_state *st, const uint8_t *key, size_t keylen)
{
    for (int i = 0; i < 256; i++)
        st->s[i] = (uint8_t)i;
    uint8_t j = 0;
    for (int i = 0; i < 256; i++) {
        j = (uint8_t)(j + st->s[i] + key[i % keylen]);
        uint8_t t = st->s[i];
        st->s[i] = st->s[j];
        st->s[j] = t;
    }
    st->i = st->j = 0;
}

static uint8_t rc4_byte(rc4_state *st)
{
    st->i = (uint8_t)(st->i + 1);
    st->j = (uint8_t)(st->j + st->s[st->i]);
    uint8_t t = st->s[st->i];
    st->s[st->i] = st->s[st->j];
    st->s[st->j] = t;
    return st->s[(uint8_t)(st->s[st->i] + st->s[st->j])];
}

void rc4_skip(rc4_state *st, size_t n)
{
    for (size_t k = 0; k < n; k++)
        (void)rc4_byte(st);
}

void rc4_crypt(rc4_state *st, uint8_t *data, size_t len)
{
    for (size_t k = 0; k < len; k++)
        data[k] ^= rc4_byte(st);
}
