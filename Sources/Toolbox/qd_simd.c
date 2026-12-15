/*
 * QuickDraw's pixel loops on the host's vector unit: NEON on arm64; on
 * x86-64 SSE2 (every x86-64 has it), SSSE3's byte shuffles and AVX2's
 * wider registers where the processor has them, chosen when first used
 * (target attributes, so the binary still runs on any x86-64), and
 * AVX-512 VBMI's byte permutes when BLUEBOX_QD_SIMD names them.  The plain
 * C loop (the _c forms) is the reference everywhere; tests force each
 * form in turn and compare.
 */
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "qd_internal.h"

#if defined(__aarch64__)
#include <arm_neon.h>
#elif defined(__x86_64__)
#include <immintrin.h>
#define QD_X86 1
#define SSSE3 __attribute__((target("ssse3")))
#define AVX2 __attribute__((target("avx2")))
#define VBMI __attribute__((target("avx512f,avx512bw,avx512vbmi")))
#endif

/* ---- Which forms ---- */

BB_HOST static int qd_level = -1; /* -1: not chosen yet */
BB_HOST static bool qd_named;     /* by BLUEBOX_QD_SIMD or qd_simd_force, not by the processor */

bool qd_simd_has(int level)
{
    switch (level) {
    case QD_SIMD_C:
        return true;
#if defined(__aarch64__)
    case QD_SIMD_NEON:
        return true;
#elif defined(QD_X86)
    case QD_SIMD_SSE2:
        return true;
    case QD_SIMD_SSSE3:
        __builtin_cpu_init();
        return __builtin_cpu_supports("ssse3");
    case QD_SIMD_AVX2:
        __builtin_cpu_init();
        return __builtin_cpu_supports("avx2");
    case QD_SIMD_AVX512:
        __builtin_cpu_init();
        return __builtin_cpu_supports("avx512f") && __builtin_cpu_supports("avx512bw") &&
               __builtin_cpu_supports("avx512vbmi");
#endif
    default:
        return false;
    }
}

const char *qd_simd_name(int level)
{
    static const char *const names[] = { "c", "neon", "sse2", "ssse3", "avx2", "avx512" };
    return level >= 0 && level < QD_SIMD_COUNT ? names[level] : "?";
}

/* The best the processor has, or BLUEBOX_QD_SIMD's (c, neon, sse2, ssse3,
 * avx2, avx512) where it has that.  AVX-512 VBMI only when named: no
 * processor here has it and neither Rosetta nor QEMU emulates it, so its
 * forms are built but have not been run on a processor. */
int qd_simd_level(void)
{
    int l = __atomic_load_n(&qd_level, __ATOMIC_RELAXED);
    if (l >= 0)
        return l;
    l = QD_SIMD_C;
    for (int k = QD_SIMD_COUNT - 1; k > QD_SIMD_C; k--)
        if (k != QD_SIMD_AVX512 && qd_simd_has(k)) {
            l = k;
            break;
        }
    const char *e = getenv("BLUEBOX_QD_SIMD");
    for (int k = 0; e && k < QD_SIMD_COUNT; k++)
        if (!strcmp(e, qd_simd_name(k)) && qd_simd_has(k)) {
            l = k;
            qd_named = true;
        }
    __atomic_store_n(&qd_level, l, __ATOMIC_RELAXED);
    return l;
}

int qd_simd_force(int level)
{
    int was = qd_simd_level();
    if (qd_simd_has(level)) {
        qd_named = true;
        __atomic_store_n(&qd_level, level, __ATOMIC_RELAXED);
    }
    return was;
}

/* ---- Each byte through a table of 256 ---- */

#if defined(__aarch64__)
/* Four lookups of 64 entries each, a quarter of the table each: an index
 * out of a lookup's range leaves what an earlier one found. */
static inline uint8x16_t lookup256_neon(uint8x16_t ix, const uint8x16x4_t t[4])
{
    const uint8x16_t k64 = vdupq_n_u8(64);
    uint8x16_t r = vqtbl4q_u8(t[0], ix);
    ix = vsubq_u8(ix, k64);
    r = vqtbx4q_u8(r, t[1], ix);
    ix = vsubq_u8(ix, k64);
    r = vqtbx4q_u8(r, t[2], ix);
    ix = vsubq_u8(ix, k64);
    return vqtbx4q_u8(r, t[3], ix);
}

static inline void load256_neon(const uint8_t *lut, uint8x16x4_t t[4])
{
    for (int j = 0; j < 4; j++)
        t[j] = vld1q_u8_x4(lut + j * 64);
}
#endif

void qd_map_bytes_c(uint8_t *p, size_t n, const uint8_t lut[256])
{
    for (size_t i = 0; i < n; i++)
        p[i] = lut[p[i]];
}

#if defined(QD_X86)
/* pshufb looks up 16 entries by an index's low four bits, and gives 0
 * where its top bit is set.  Table j is entries 16j..16j+15: an index
 * XORed with j's high nibble is 0..15 where it belongs to table j, 16 or
 * more where not, and 0x70 added with saturation keeps the low nibble of
 * the first and sets the top bit of the rest, so each byte takes its value
 * from one table only. */
SSSE3 static void map_bytes_ssse3(uint8_t *p, size_t n, const uint8_t lut[256])
{
    __m128i t[16];
    for (int j = 0; j < 16; j++)
        t[j] = _mm_loadu_si128((const __m128i *)(const void *)(lut + j * 16));
    const __m128i k70 = _mm_set1_epi8(0x70);
    size_t i = 0;
    for (; i + 16 <= n; i += 16) {
        __m128i x = _mm_loadu_si128((const __m128i *)(void *)(p + i)), r = _mm_setzero_si128();
        for (int j = 0; j < 16; j++) {
            __m128i ix = _mm_adds_epu8(_mm_xor_si128(x, _mm_set1_epi8((char)(j << 4))), k70);
            r = _mm_or_si128(r, _mm_shuffle_epi8(t[j], ix));
        }
        _mm_storeu_si128((__m128i *)(void *)(p + i), r);
    }
    qd_map_bytes_c(p + i, n - i, lut);
}

AVX2 static void map_bytes_avx2(uint8_t *p, size_t n, const uint8_t lut[256])
{
    __m256i t[16];
    for (int j = 0; j < 16; j++)
        t[j] = _mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i *)(const void *)(lut + j * 16)));
    const __m256i k70 = _mm256_set1_epi8(0x70);
    size_t i = 0;
    for (; i + 32 <= n; i += 32) {
        __m256i x = _mm256_loadu_si256((const __m256i *)(void *)(p + i)), r = _mm256_setzero_si256();
        for (int j = 0; j < 16; j++) {
            __m256i ix = _mm256_adds_epu8(_mm256_xor_si256(x, _mm256_set1_epi8((char)(j << 4))), k70);
            r = _mm256_or_si256(r, _mm256_shuffle_epi8(t[j], ix));
        }
        _mm256_storeu_si256((__m256i *)(void *)(p + i), r);
    }
    map_bytes_ssse3(p + i, n - i, lut);
}
#endif

#if defined(QD_X86)
/* ---- AVX-512 VBMI: 256-entry byte tables in four registers ---- */

/* vpermi2b looks up 128 entries (two registers) by an index's low seven
 * bits; the top bit picks which half of the table. */
VBMI static inline __m512i lookup256_vbmi(__m512i x, const __m512i t[4])
{
    __m512i lo = _mm512_permutex2var_epi8(t[0], x, t[1]), hi = _mm512_permutex2var_epi8(t[2], x, t[3]);
    return _mm512_mask_blend_epi8(_mm512_movepi8_mask(x), lo, hi);
}

VBMI static inline void load256_vbmi(const uint8_t *lut, __m512i t[4])
{
    for (int j = 0; j < 4; j++)
        t[j] = _mm512_loadu_si512((const void *)(lut + j * 64));
}

/* The first k of 64 lanes (k <= 64). */
static inline uint64_t first_lanes(size_t k) { return k >= 64 ? ~0ull : (1ull << k) - 1; }

/* 64 bytes a step, the last step's loads and stores masked to the row. */
VBMI static void map_bytes_vbmi(uint8_t *p, size_t n, const uint8_t lut[256])
{
    __m512i t[4];
    load256_vbmi(lut, t);
    for (size_t i = 0; i < n; i += 64) {
        __mmask64 m = first_lanes(n - i);
        __m512i x = _mm512_maskz_loadu_epi8(m, p + i);
        _mm512_mask_storeu_epi8(p + i, m, lookup256_vbmi(x, t));
    }
}

/* 64 pixels a step: R, G and B looked up 64 at a time from the table of
 * words taken apart into three of bytes, then interleaved (RG and BA
 * pairs by vpermi2b, the pairs by vpermi2w) into four registers of RGBA. */
VBMI static void index_to_rgba_vbmi(const uint8_t *p, uint8_t *o, size_t n, const uint32_t tab[256])
{
    uint8_t planes[3][256];
    for (int k = 0; k < 3; k++)
        for (int j = 0; j < 16; j++)
            _mm_storeu_si128((__m128i *)(void *)(planes[k] + j * 16),
                             _mm512_cvtepi32_epi8(_mm512_srli_epi32(_mm512_loadu_si512((const void *)(tab + j * 16)),
                                                                    (unsigned)(k * 8))));
    __m512i tr[4], tg[4], tb[4];
    load256_vbmi(planes[0], tr);
    load256_vbmi(planes[1], tg);
    load256_vbmi(planes[2], tb);
    uint8_t ib[2][64];
    uint16_t iw[2][32];
    for (int i = 0; i < 32; i++) {
        ib[0][i * 2] = (uint8_t)i, ib[0][i * 2 + 1] = (uint8_t)(64 + i);
        ib[1][i * 2] = (uint8_t)(32 + i), ib[1][i * 2 + 1] = (uint8_t)(96 + i);
    }
    for (int i = 0; i < 16; i++) {
        iw[0][i * 2] = (uint16_t)i, iw[0][i * 2 + 1] = (uint16_t)(32 + i);
        iw[1][i * 2] = (uint16_t)(16 + i), iw[1][i * 2 + 1] = (uint16_t)(48 + i);
    }
    const __m512i pair_lo = _mm512_loadu_si512((const void *)ib[0]), pair_hi = _mm512_loadu_si512((const void *)ib[1]);
    const __m512i quad_lo = _mm512_loadu_si512((const void *)iw[0]), quad_hi = _mm512_loadu_si512((const void *)iw[1]);
    const __m512i a = _mm512_set1_epi8(-1);
    for (size_t i = 0; i < n; i += 64) {
        __m512i x = _mm512_maskz_loadu_epi8(first_lanes(n - i), p + i);
        __m512i r = lookup256_vbmi(x, tr), g = lookup256_vbmi(x, tg), b = lookup256_vbmi(x, tb);
        __m512i rg[2] = { _mm512_permutex2var_epi8(r, pair_lo, g), _mm512_permutex2var_epi8(r, pair_hi, g) };
        __m512i ba[2] = { _mm512_permutex2var_epi8(b, pair_lo, a), _mm512_permutex2var_epi8(b, pair_hi, a) };
        for (int j = 0; j < 4; j++) {
            size_t done = i * 4 + (size_t)j * 64;
            if (done >= n * 4)
                break;
            __m512i px = _mm512_permutex2var_epi16(rg[j / 2], j & 1 ? quad_hi : quad_lo, ba[j / 2]);
            _mm512_mask_storeu_epi8(o + done, first_lanes(n * 4 - done), px);
        }
    }
}

/* Sixteen RGBA pixels (in a register's bytes 4i..4i+3) with R, G and B
 * each through its own table, alpha from a. */
VBMI static inline __m512i rgba_lookup_vbmi(__m512i x, __m512i a, const __m512i t[3][4])
{
    __mmask64 up = _mm512_movepi8_mask(x);
    for (int k = 0; k < 3; k++) {
        __mmask64 at = 0x1111111111111111ull << k;
        a = _mm512_mask_blend_epi8(at & ~up, a, _mm512_permutex2var_epi8(t[k][0], x, t[k][1]));
        a = _mm512_mask_blend_epi8(at & up, a, _mm512_permutex2var_epi8(t[k][2], x, t[k][3]));
    }
    return a;
}

VBMI static void xrgb_lut_to_rgba_vbmi(const uint8_t *p, uint8_t *o, size_t n, const uint8_t t[3][256])
{
    __m512i tt[3][4];
    for (int k = 0; k < 3; k++)
        load256_vbmi(t[k], tt[k]);
    const __m512i a = _mm512_set1_epi32((int)0xFF000000u);
    for (size_t i = 0; i < n; i += 16) {
        __mmask16 m = (__mmask16)first_lanes(n - i);
        /* (Shifted down a byte, xRGB's R G B are where RGBA's go.) */
        __m512i x = _mm512_srli_epi32(_mm512_maskz_loadu_epi32(m, p + i * 4), 8);
        _mm512_mask_storeu_epi32(o + i * 4, m, rgba_lookup_vbmi(x, a, tt));
    }
}

VBMI static void rgba_lut_vbmi(uint8_t *o, size_t n, const uint8_t t[3][256])
{
    __m512i tt[3][4];
    for (int k = 0; k < 3; k++)
        load256_vbmi(t[k], tt[k]);
    for (size_t i = 0; i < n; i += 16) {
        __mmask16 m = (__mmask16)first_lanes(n - i);
        __m512i x = _mm512_maskz_loadu_epi32(m, o + i * 4);
        _mm512_mask_storeu_epi32(o + i * 4, m, rgba_lookup_vbmi(x, x, tt));
    }
}
/* ---- (end of AVX-512 VBMI) ---- */
#endif

#if defined(QD_X86)
static uint64_t ns_now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

/* The lookups' form when the processor chose: sixteen shuffles and their
 * index arithmetic a step against a load and a store a byte, which wins
 * depends on the shuffle units (two a cycle on recent Intel and AMD, one
 * on older; Rosetta's are slower than its C), so the two are timed once
 * on a few kilobytes and the faster kept (the bytes are the same). */
static int map_bytes_level(int l)
{
    BB_HOST static int chosen = -1;
    if (qd_named || l < QD_SIMD_SSSE3)
        return l;
    int c = __atomic_load_n(&chosen, __ATOMIC_RELAXED);
    if (c >= 0)
        return c;
    uint8_t lut[256], buf[4096];
    for (int i = 0; i < 256; i++)
        lut[i] = (uint8_t)(i * 167 + 13);
    for (size_t i = 0; i < sizeof buf; i++)
        buf[i] = (uint8_t)(i * 31);
    uint64_t best_c = UINT64_MAX, best_v = UINT64_MAX;
    for (int round = 0; round < 5; round++) {
        uint64_t t0 = ns_now();
        qd_map_bytes_c(buf, sizeof buf, lut);
        uint64_t t1 = ns_now();
        if (l == QD_SIMD_AVX512)
            map_bytes_vbmi(buf, sizeof buf, lut);
        else if (l == QD_SIMD_AVX2)
            map_bytes_avx2(buf, sizeof buf, lut);
        else
            map_bytes_ssse3(buf, sizeof buf, lut);
        uint64_t t2 = ns_now();
        best_c = t1 - t0 < best_c ? t1 - t0 : best_c;
        best_v = t2 - t1 < best_v ? t2 - t1 : best_v;
    }
    c = best_v < best_c ? l : QD_SIMD_C;
    __atomic_store_n(&chosen, c, __ATOMIC_RELAXED);
    return c;
}
#endif

void qd_map_bytes(uint8_t *p, size_t n, const uint8_t lut[256])
{
    int l = qd_simd_level();
    (void)l;
#if defined(__aarch64__)
    if (n >= 32 && l == QD_SIMD_NEON) {
        uint8x16x4_t t[4];
        load256_neon(lut, t);
        size_t i = 0;
        for (; i + 16 <= n; i += 16)
            vst1q_u8(p + i, lookup256_neon(vld1q_u8(p + i), t));
        qd_map_bytes_c(p + i, n - i, lut);
        return;
    }
#elif defined(QD_X86)
    /* (SSE2 has no byte shuffle: the C loop.) */
    if (n >= 32)
        l = map_bytes_level(l);
    if (n >= 32 && l == QD_SIMD_AVX512) {
        map_bytes_vbmi(p, n, lut);
        return;
    }
    if (n >= 64 && l >= QD_SIMD_AVX2) {
        map_bytes_avx2(p, n, lut);
        return;
    }
    if (n >= 32 && l >= QD_SIMD_SSSE3) {
        map_bytes_ssse3(p, n, lut);
        return;
    }
#endif
    qd_map_bytes_c(p, n, lut);
}

/* ---- The screen's rows as RGBA (machine_screen_rgba) ---- */

/* 32 bits, xRGB in memory. */
void qd_xrgb_to_rgba_c(const uint8_t *p, uint8_t *o, size_t n)
{
    for (size_t c = 0; c < n; c++, o += 4, p += 4)
        o[0] = p[1], o[1] = p[2], o[2] = p[3], o[3] = 255;
}

/* 16 bits, big-endian x1555, each 5 bits widened as (v << 3 | v >> 2). */
void qd_x1555_to_rgba_c(const uint8_t *p, uint8_t *o, size_t n)
{
    for (size_t c = 0; c < n; c++, o += 4, p += 2) {
        uint32_t v = (uint32_t)p[0] << 8 | p[1];
        uint8_t r5 = (v >> 10) & 31, g5 = (v >> 5) & 31, b5 = v & 31;
        o[0] = (uint8_t)(r5 << 3 | r5 >> 2);
        o[1] = (uint8_t)(g5 << 3 | g5 >> 2);
        o[2] = (uint8_t)(b5 << 3 | b5 >> 2);
        o[3] = 255;
    }
}

/* 8 bits or fewer a byte, through the colour table. */
void qd_index_to_rgba_c(const uint8_t *p, uint8_t *o, size_t n, const uint8_t clut[256][3])
{
    for (size_t c = 0; c < n; c++, o += 4, p++)
        o[0] = clut[*p][0], o[1] = clut[*p][1], o[2] = clut[*p][2], o[3] = 255;
}

/* The colour table as whole RGBA pixels, each channel through the video
 * output's table (NULL: none), for qd_index_to_rgba. */
void qd_index_rgba_table(const uint8_t clut[256][3], const uint8_t (*lut)[256], uint32_t tab[256])
{
    for (int i = 0; i < 256; i++) {
        uint8_t px[4] = { clut[i][0], clut[i][1], clut[i][2], 255 };
        for (int k = 0; lut && k < 3; k++)
            px[k] = lut[k][px[k]];
        memcpy(&tab[i], px, 4);
    }
}

/* A word a pixel from the table made once: one load and one store a pixel
 * against three of each, and the video output's table already in it.  (A
 * gather is no faster than this; AVX-512 VBMI's permutes are.) */
void qd_index_to_rgba(const uint8_t *p, uint8_t *o, size_t n, const uint32_t tab[256])
{
#if defined(QD_X86)
    if (n >= 64 && qd_simd_level() == QD_SIMD_AVX512) {
        index_to_rgba_vbmi(p, o, n, tab);
        return;
    }
#endif
    for (size_t c = 0; c < n; c++, o += 4)
        memcpy(o, &tab[p[c]], 4);
}

/* Each 16-bit channel's 32 values widened and through the video output's
 * table (NULL: none), for qd_x1555_to_rgba. */
void qd_x1555_tables(const uint8_t (*lut)[256], uint8_t t[3][32])
{
    for (int k = 0; k < 3; k++)
        for (int v = 0; v < 32; v++) {
            uint8_t e = (uint8_t)(v << 3 | v >> 2);
            t[k][v] = lut ? lut[k][e] : e;
        }
}

/* 16 bits, big-endian x1555, each channel through its table of 32. */
void qd_x1555_lut_to_rgba_c(const uint8_t *p, uint8_t *o, size_t n, const uint8_t t[3][32])
{
    for (size_t c = 0; c < n; c++, o += 4, p += 2) {
        uint32_t v = (uint32_t)p[0] << 8 | p[1];
        o[0] = t[0][(v >> 10) & 31];
        o[1] = t[1][(v >> 5) & 31];
        o[2] = t[2][v & 31];
        o[3] = 255;
    }
}

#if defined(QD_X86)
/* In a little-endian word an xRGB pixel is B G R x from the top: shifted
 * down a byte it is 0 B G R, R first in memory, and alpha goes on top. */
static void xrgb_to_rgba_sse2(const uint8_t *p, uint8_t *o, size_t n)
{
    const __m128i a = _mm_set1_epi32((int)0xFF000000u);
    size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        __m128i v = _mm_loadu_si128((const __m128i *)(const void *)(p + i * 4));
        _mm_storeu_si128((__m128i *)(void *)(o + i * 4), _mm_or_si128(_mm_srli_epi32(v, 8), a));
    }
    qd_xrgb_to_rgba_c(p + i * 4, o + i * 4, n - i);
}

AVX2 static void xrgb_to_rgba_avx2(const uint8_t *p, uint8_t *o, size_t n)
{
    const __m256i a = _mm256_set1_epi32((int)0xFF000000u);
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        __m256i v = _mm256_loadu_si256((const __m256i *)(const void *)(p + i * 4));
        _mm256_storeu_si256((__m256i *)(void *)(o + i * 4), _mm256_or_si256(_mm256_srli_epi32(v, 8), a));
    }
    xrgb_to_rgba_sse2(p + i * 4, o + i * 4, n - i);
}

/* Sixteen 5-bit values (bytes 0-31) through a table of 32: the shuffle
 * looks up in each half by the low four bits, the value's bit 4 picks. */
SSSE3 static inline __m128i lookup32_ssse3(__m128i x, __m128i lo, __m128i hi)
{
    __m128i up = _mm_cmpgt_epi8(x, _mm_set1_epi8(15));
    return _mm_or_si128(_mm_andnot_si128(up, _mm_shuffle_epi8(lo, x)), _mm_and_si128(up, _mm_shuffle_epi8(hi, x)));
}

/* Sixteen pixels a step: the channels as bytes (from 16-bit lanes in the
 * host's order), looked up, and interleaved into R G B A. */
SSSE3 static void x1555_lut_to_rgba_ssse3(const uint8_t *p, uint8_t *o, size_t n, const uint8_t t[3][32])
{
    __m128i tl[3], th[3];
    for (int k = 0; k < 3; k++) {
        tl[k] = _mm_loadu_si128((const __m128i *)(const void *)t[k]);
        th[k] = _mm_loadu_si128((const __m128i *)(const void *)(t[k] + 16));
    }
    const __m128i m5 = _mm_set1_epi16(31), a = _mm_set1_epi8(-1);
    /* (A byte swap in each 16-bit lane.) */
    const __m128i sw = _mm_setr_epi8(1, 0, 3, 2, 5, 4, 7, 6, 9, 8, 11, 10, 13, 12, 15, 14);
    size_t i = 0;
    for (; i + 16 <= n; i += 16) {
        __m128i w0 = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i *)(const void *)(p + i * 2)), sw);
        __m128i w1 = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i *)(const void *)(p + i * 2 + 16)), sw);
        __m128i r = _mm_packus_epi16(_mm_and_si128(_mm_srli_epi16(w0, 10), m5), _mm_and_si128(_mm_srli_epi16(w1, 10), m5));
        __m128i g = _mm_packus_epi16(_mm_and_si128(_mm_srli_epi16(w0, 5), m5), _mm_and_si128(_mm_srli_epi16(w1, 5), m5));
        __m128i b = _mm_packus_epi16(_mm_and_si128(w0, m5), _mm_and_si128(w1, m5));
        r = lookup32_ssse3(r, tl[0], th[0]);
        g = lookup32_ssse3(g, tl[1], th[1]);
        b = lookup32_ssse3(b, tl[2], th[2]);
        __m128i rg0 = _mm_unpacklo_epi8(r, g), rg1 = _mm_unpackhi_epi8(r, g);
        __m128i ba0 = _mm_unpacklo_epi8(b, a), ba1 = _mm_unpackhi_epi8(b, a);
        _mm_storeu_si128((__m128i *)(void *)(o + i * 4), _mm_unpacklo_epi16(rg0, ba0));
        _mm_storeu_si128((__m128i *)(void *)(o + i * 4 + 16), _mm_unpackhi_epi16(rg0, ba0));
        _mm_storeu_si128((__m128i *)(void *)(o + i * 4 + 32), _mm_unpacklo_epi16(rg1, ba1));
        _mm_storeu_si128((__m128i *)(void *)(o + i * 4 + 48), _mm_unpackhi_epi16(rg1, ba1));
    }
    qd_x1555_lut_to_rgba_c(p + i * 2, o + i * 4, n - i, t);
}
#endif

void qd_xrgb_to_rgba(const uint8_t *p, uint8_t *o, size_t n)
{
#if defined(QD_X86)
    int l = qd_simd_level();
    if (l >= QD_SIMD_AVX2) {
        xrgb_to_rgba_avx2(p, o, n);
        return;
    }
    if (l >= QD_SIMD_SSE2) {
        xrgb_to_rgba_sse2(p, o, n);
        return;
    }
#endif
    qd_xrgb_to_rgba_c(p, o, n);
}

void qd_x1555_to_rgba(const uint8_t *p, uint8_t *o, size_t n, const uint8_t t[3][32])
{
    int l = qd_simd_level();
    (void)l;
#if defined(__aarch64__)
    if (l == QD_SIMD_NEON) {
        /* Sixteen pixels a step, their high and low bytes apart. */
        uint8x16x2_t tr = vld1q_u8_x2(t[0]), tg = vld1q_u8_x2(t[1]), tb = vld1q_u8_x2(t[2]);
        uint8x16_t m5 = vdupq_n_u8(31), m2 = vdupq_n_u8(3);
        size_t i = 0;
        for (; i + 16 <= n; i += 16) {
            uint8x16x2_t w = vld2q_u8(p + i * 2);
            uint8x16x4_t px;
            px.val[0] = vqtbl2q_u8(tr, vandq_u8(vshrq_n_u8(w.val[0], 2), m5));
            px.val[1] = vqtbl2q_u8(tg, vorrq_u8(vshlq_n_u8(vandq_u8(w.val[0], m2), 3), vshrq_n_u8(w.val[1], 5)));
            px.val[2] = vqtbl2q_u8(tb, vandq_u8(w.val[1], m5));
            px.val[3] = vdupq_n_u8(255);
            vst4q_u8(o + i * 4, px);
        }
        qd_x1555_lut_to_rgba_c(p + i * 2, o + i * 4, n - i, t);
        return;
    }
#elif defined(QD_X86)
    /* (SSE2 has no shuffle to look up with: the C loop.  AVX2's would work
     * within 128-bit halves, whose putting back in order costs what the
     * width gains.) */
    if (l >= QD_SIMD_SSSE3) {
        x1555_lut_to_rgba_ssse3(p, o, n, t);
        return;
    }
#endif
    qd_x1555_lut_to_rgba_c(p, o, n, t);
}

/* ---- The video output's table and the dimmed screen over RGBA ---- */

const uint8_t (*qd_output_tables(const uint8_t (*lut)[256], int brightness, uint8_t t[3][256]))[256]
{
    if (!lut && brightness == 255)
        return NULL;
    for (int k = 0; k < 3; k++)
        for (int v = 0; v < 256; v++) {
            int x = lut ? lut[k][v] : v;
            t[k][v] = (uint8_t)(brightness == 255 ? x : x * brightness / 255);
        }
    return (const uint8_t(*)[256])t;
}

void qd_xrgb_lut_to_rgba_c(const uint8_t *p, uint8_t *o, size_t n, const uint8_t t[3][256])
{
    for (size_t c = 0; c < n; c++, o += 4, p += 4)
        o[0] = t[0][p[1]], o[1] = t[1][p[2]], o[2] = t[2][p[3]], o[3] = 255;
}

void qd_rgba_lut_c(uint8_t *o, size_t n, const uint8_t t[3][256])
{
    for (size_t c = 0; c < n; c++, o += 4)
        o[0] = t[0][o[0]], o[1] = t[1][o[1]], o[2] = t[2][o[2]];
}

/* (After Dark's brightness, as a monitor's gamma dimmed it.) */
void qd_rgba_dim_c(uint8_t *o, size_t n, int brightness)
{
    for (size_t c = 0; c < n; c++, o += 4)
        for (int k = 0; k < 3; k++)
            o[k] = (uint8_t)(o[k] * brightness / 255);
}

/* x * b / 255 for bytes, exactly, is (x*b + 1 + (x*b >> 8)) >> 8 (every
 * product checked): a multiply, two adds and two shifts in 16-bit lanes
 * where the C loop divides. */
#if defined(QD_X86)
static void rgba_dim_sse2(uint8_t *o, size_t n, int brightness)
{
    const __m128i z = _mm_setzero_si128(), b = _mm_set1_epi16((short)brightness), one = _mm_set1_epi16(1);
    const __m128i am = _mm_set1_epi32((int)0xFF000000u);
    size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        __m128i x = _mm_loadu_si128((const __m128i *)(const void *)(o + i * 4));
        __m128i lo = _mm_mullo_epi16(_mm_unpacklo_epi8(x, z), b), hi = _mm_mullo_epi16(_mm_unpackhi_epi8(x, z), b);
        lo = _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(lo, _mm_srli_epi16(lo, 8)), one), 8);
        hi = _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(hi, _mm_srli_epi16(hi, 8)), one), 8);
        __m128i r = _mm_or_si128(_mm_and_si128(am, x), _mm_andnot_si128(am, _mm_packus_epi16(lo, hi)));
        _mm_storeu_si128((__m128i *)(void *)(o + i * 4), r);
    }
    qd_rgba_dim_c(o + i * 4, n - i, brightness);
}
#endif

void qd_rgba_dim(uint8_t *o, size_t n, int brightness)
{
    int l = qd_simd_level();
    (void)l;
#if defined(__aarch64__)
    if (l == QD_SIMD_NEON) {
        const uint8x16_t b = vdupq_n_u8((uint8_t)brightness);
        const uint16x8_t one = vdupq_n_u16(1);
        const uint8x16_t am = vreinterpretq_u8_u32(vdupq_n_u32(0xFF000000u));
        size_t i = 0;
        for (; i + 4 <= n; i += 4) {
            uint8x16_t x = vld1q_u8(o + i * 4);
            uint16x8_t lo = vmull_u8(vget_low_u8(x), vget_low_u8(b)), hi = vmull_high_u8(x, b);
            lo = vsraq_n_u16(lo, lo, 8);
            hi = vsraq_n_u16(hi, hi, 8);
            uint8x16_t r = vcombine_u8(vaddhn_u16(lo, one), vaddhn_u16(hi, one));
            vst1q_u8(o + i * 4, vbslq_u8(am, x, r));
        }
        qd_rgba_dim_c(o + i * 4, n - i, brightness);
        return;
    }
#elif defined(QD_X86)
    /* (AVX2's twice the width measured slower than SSE2 under Rosetta, a
     * pass that is mostly memory: SSE2's at every level.) */
    if (l >= QD_SIMD_SSE2) {
        rgba_dim_sse2(o, n, brightness);
        return;
    }
#endif
    qd_rgba_dim_c(o, n, brightness);
}

/* Three tables of 256 are twelve of NEON's 32 registers apiece, so the
 * lookups keep one at a time: a chunk's channels taken apart into rows of
 * their own, each row looked up, and put back together. */
#if defined(__aarch64__)
enum { PLANE_CHUNK = 256 };

static void rgba_lut_neon(const uint8_t *p, uint8_t *o, size_t n, const uint8_t t[3][256], bool xrgb)
{
    uint8_t pl[3][PLANE_CHUNK], al[PLANE_CHUNK];
    size_t i = 0;
    for (; i + 16 <= n; i += PLANE_CHUNK) {
        size_t m = n - i < PLANE_CHUNK ? (n - i) & ~(size_t)15 : PLANE_CHUNK;
        for (size_t c = 0; c < m; c += 16) {
            uint8x16x4_t px = vld4q_u8(p + (i + c) * 4);
            for (int k = 0; k < 3; k++)
                vst1q_u8(pl[k] + c, px.val[xrgb ? k + 1 : k]);
            vst1q_u8(al + c, xrgb ? vdupq_n_u8(255) : px.val[3]);
        }
        for (int k = 0; k < 3; k++) {
            uint8x16x4_t tt[4];
            load256_neon(t[k], tt);
            for (size_t c = 0; c < m; c += 16)
                vst1q_u8(pl[k] + c, lookup256_neon(vld1q_u8(pl[k] + c), tt));
        }
        for (size_t c = 0; c < m; c += 16) {
            uint8x16x4_t px = { { vld1q_u8(pl[0] + c), vld1q_u8(pl[1] + c), vld1q_u8(pl[2] + c), vld1q_u8(al + c) } };
            vst4q_u8(o + (i + c) * 4, px);
        }
        if (m < PLANE_CHUNK) {
            i += m;
            break;
        }
    }
    if (i < n) {
        if (xrgb)
            qd_xrgb_lut_to_rgba_c(p + i * 4, o + i * 4, n - i, t);
        else
            qd_rgba_lut_c(o + i * 4, n - i, t);
    }
}
#endif

/* x86-64 below AVX-512 has no lookup that beats a load a byte (pshufb's
 * sixteen steps a table, three tables), so the C loop, one pass where the
 * C path takes up to three. */
void qd_xrgb_lut_to_rgba(const uint8_t *p, uint8_t *o, size_t n, const uint8_t t[3][256])
{
    int l = qd_simd_level();
    (void)l;
#if defined(__aarch64__)
    if (l == QD_SIMD_NEON) {
        rgba_lut_neon(p, o, n, t, true);
        return;
    }
#elif defined(QD_X86)
    if (l == QD_SIMD_AVX512) {
        xrgb_lut_to_rgba_vbmi(p, o, n, t);
        return;
    }
#endif
    qd_xrgb_lut_to_rgba_c(p, o, n, t);
}

void qd_rgba_lut(uint8_t *o, size_t n, const uint8_t t[3][256])
{
    int l = qd_simd_level();
    (void)l;
#if defined(__aarch64__)
    if (l == QD_SIMD_NEON) {
        rgba_lut_neon(o, o, n, t, false);
        return;
    }
#elif defined(QD_X86)
    if (l == QD_SIMD_AVX512) {
        rgba_lut_vbmi(o, n, t);
        return;
    }
#endif
    qd_rgba_lut_c(o, n, t);
}

/* ---- Rows of raw pixel values to and from memory (qd_put_row, qd_get_row) ---- */

/* n values as 8-, 16- (big-endian) or 32-bit (0RGB) pixels. */
void qd_pack_row_c(const uint32_t *v, uint8_t *b, size_t n, int depth)
{
    switch (depth) {
    case 8:
        for (size_t i = 0; i < n; i++)
            b[i] = (uint8_t)v[i];
        break;
    case 16:
        for (size_t i = 0; i < n; i++) {
            b[i * 2] = (uint8_t)(v[i] >> 8);
            b[i * 2 + 1] = (uint8_t)v[i];
        }
        break;
    default:
        for (size_t i = 0; i < n; i++) {
            b[i * 4] = 0;
            b[i * 4 + 1] = (uint8_t)(v[i] >> 16);
            b[i * 4 + 2] = (uint8_t)(v[i] >> 8);
            b[i * 4 + 3] = (uint8_t)v[i];
        }
        break;
    }
}

void qd_unpack_row_c(const uint8_t *p, uint32_t *v, size_t n, int depth)
{
    switch (depth) {
    case 8:
        for (size_t i = 0; i < n; i++)
            v[i] = p[i];
        break;
    case 16:
        for (size_t i = 0; i < n; i++)
            v[i] = (uint32_t)p[i * 2] << 8 | p[i * 2 + 1];
        break;
    default:
        for (size_t i = 0; i < n; i++)
            v[i] = (uint32_t)p[i * 4 + 1] << 16 | (uint32_t)p[i * 4 + 2] << 8 | p[i * 4 + 3];
        break;
    }
}

#if defined(QD_X86)
#define LD(a) _mm_loadu_si128((const __m128i *)(const void *)(a))
#define ST(a, x) _mm_storeu_si128((__m128i *)(void *)(a), x)

/* A 16-bit lane's bytes swapped. */
static inline __m128i swap16(__m128i x) { return _mm_or_si128(_mm_slli_epi16(x, 8), _mm_srli_epi16(x, 8)); }

/* Four values' low halves in 16-bit lanes that packs_epi32 keeps whole:
 * sign-extended from bit 15, so its signed saturation never bites. */
static inline __m128i low16(__m128i x) { return _mm_srai_epi32(_mm_slli_epi32(x, 16), 16); }

static void pack_row_sse2(const uint32_t *v, uint8_t *b, size_t n, int depth)
{
    size_t i = 0;
    switch (depth) {
    case 8: {
        const __m128i m = _mm_set1_epi32(0xFF);
        for (; i + 16 <= n; i += 16) {
            __m128i a = _mm_packs_epi32(_mm_and_si128(LD(v + i), m), _mm_and_si128(LD(v + i + 4), m));
            __m128i c = _mm_packs_epi32(_mm_and_si128(LD(v + i + 8), m), _mm_and_si128(LD(v + i + 12), m));
            ST(b + i, _mm_packus_epi16(a, c));
        }
        break;
    }
    case 16:
        for (; i + 8 <= n; i += 8)
            ST(b + i * 2, swap16(_mm_packs_epi32(low16(LD(v + i)), low16(LD(v + i + 4)))));
        break;
    default: {
        /* 0 R G B in memory is the low three bytes byte-reversed. */
        const __m128i m8 = _mm_set1_epi32(0xFF00), m16 = _mm_set1_epi32(0xFF0000);
        for (; i + 4 <= n; i += 4) {
            __m128i x = LD(v + i);
            __m128i r = _mm_or_si128(_mm_slli_epi32(x, 24), _mm_and_si128(_mm_slli_epi32(x, 8), m16));
            ST(b + i * 4, _mm_or_si128(r, _mm_and_si128(_mm_srli_epi32(x, 8), m8)));
        }
        break;
    }
    }
    qd_pack_row_c(v + i, b + i * (size_t)(depth / 8), n - i, depth);
}

static void unpack_row_sse2(const uint8_t *p, uint32_t *v, size_t n, int depth)
{
    size_t i = 0;
    const __m128i z = _mm_setzero_si128();
    switch (depth) {
    case 8:
        for (; i + 16 <= n; i += 16) {
            __m128i x = LD(p + i), lo = _mm_unpacklo_epi8(x, z), hi = _mm_unpackhi_epi8(x, z);
            ST(v + i, _mm_unpacklo_epi16(lo, z));
            ST(v + i + 4, _mm_unpackhi_epi16(lo, z));
            ST(v + i + 8, _mm_unpacklo_epi16(hi, z));
            ST(v + i + 12, _mm_unpackhi_epi16(hi, z));
        }
        break;
    case 16:
        for (; i + 8 <= n; i += 8) {
            __m128i x = swap16(LD(p + i * 2));
            ST(v + i, _mm_unpacklo_epi16(x, z));
            ST(v + i + 4, _mm_unpackhi_epi16(x, z));
        }
        break;
    default: {
        const __m128i m8 = _mm_set1_epi32(0xFF00), m16 = _mm_set1_epi32(0xFF0000);
        for (; i + 4 <= n; i += 4) {
            __m128i x = LD(p + i * 4);
            __m128i r = _mm_or_si128(_mm_srli_epi32(x, 24), _mm_and_si128(_mm_srli_epi32(x, 8), m8));
            ST(v + i, _mm_or_si128(r, _mm_and_si128(_mm_slli_epi32(x, 8), m16)));
        }
        break;
    }
    }
    qd_unpack_row_c(p + i * (size_t)(depth / 8), v + i, n - i, depth);
}

/* At 32 bits SSSE3's shuffle reverses the bytes and clears the top one in
 * one step; the rest as SSE2. */
SSSE3 static void pack_row_ssse3(const uint32_t *v, uint8_t *b, size_t n, int depth)
{
    if (depth != 32) {
        pack_row_sse2(v, b, n, depth);
        return;
    }
    const __m128i s = _mm_setr_epi8(-1, 2, 1, 0, -1, 6, 5, 4, -1, 10, 9, 8, -1, 14, 13, 12);
    size_t i = 0;
    for (; i + 4 <= n; i += 4)
        ST(b + i * 4, _mm_shuffle_epi8(LD(v + i), s));
    qd_pack_row_c(v + i, b + i * 4, n - i, depth);
}

SSSE3 static void unpack_row_ssse3(const uint8_t *p, uint32_t *v, size_t n, int depth)
{
    if (depth != 32) {
        unpack_row_sse2(p, v, n, depth);
        return;
    }
    const __m128i s = _mm_setr_epi8(3, 2, 1, -1, 7, 6, 5, -1, 11, 10, 9, -1, 15, 14, 13, -1);
    size_t i = 0;
    for (; i + 4 <= n; i += 4)
        ST(v + i, _mm_shuffle_epi8(LD(p + i * 4), s));
    qd_unpack_row_c(p + i * 4, v + i, n - i, depth);
}

AVX2 static void pack_row_avx2(const uint32_t *v, uint8_t *b, size_t n, int depth)
{
    if (depth != 32) {
        pack_row_sse2(v, b, n, depth);
        return;
    }
    const __m256i s = _mm256_setr_epi8(-1, 2, 1, 0, -1, 6, 5, 4, -1, 10, 9, 8, -1, 14, 13, 12, -1, 2, 1, 0, -1, 6, 5,
                                       4, -1, 10, 9, 8, -1, 14, 13, 12);
    size_t i = 0;
    for (; i + 8 <= n; i += 8)
        _mm256_storeu_si256((__m256i *)(void *)(b + i * 4),
                            _mm256_shuffle_epi8(_mm256_loadu_si256((const __m256i *)(const void *)(v + i)), s));
    pack_row_ssse3(v + i, b + i * 4, n - i, depth);
}

AVX2 static void unpack_row_avx2(const uint8_t *p, uint32_t *v, size_t n, int depth)
{
    size_t i = 0;
    if (depth == 32) {
        const __m256i s = _mm256_setr_epi8(3, 2, 1, -1, 7, 6, 5, -1, 11, 10, 9, -1, 15, 14, 13, -1, 3, 2, 1, -1, 7, 6,
                                           5, -1, 11, 10, 9, -1, 15, 14, 13, -1);
        for (; i + 8 <= n; i += 8)
            _mm256_storeu_si256((__m256i *)(void *)(v + i),
                                _mm256_shuffle_epi8(_mm256_loadu_si256((const __m256i *)(const void *)(p + i * 4)), s));
    }
    unpack_row_ssse3(p + i * (size_t)(depth / 8), v + i, n - i, depth);
}
#undef LD
#undef ST
#endif

void qd_pack_row(const uint32_t *v, uint8_t *b, size_t n, int depth)
{
#if defined(QD_X86)
    switch (qd_simd_level()) {
    case QD_SIMD_AVX512:
    case QD_SIMD_AVX2:
        pack_row_avx2(v, b, n, depth);
        return;
    case QD_SIMD_SSSE3:
        pack_row_ssse3(v, b, n, depth);
        return;
    case QD_SIMD_SSE2:
        pack_row_sse2(v, b, n, depth);
        return;
    }
#endif
    qd_pack_row_c(v, b, n, depth);
}

void qd_unpack_row(const uint8_t *p, uint32_t *v, size_t n, int depth)
{
#if defined(QD_X86)
    switch (qd_simd_level()) {
    case QD_SIMD_AVX512:
    case QD_SIMD_AVX2:
        unpack_row_avx2(p, v, n, depth);
        return;
    case QD_SIMD_SSSE3:
        unpack_row_ssse3(p, v, n, depth);
        return;
    case QD_SIMD_SSE2:
        unpack_row_sse2(p, v, n, depth);
        return;
    }
#endif
    qd_unpack_row_c(p, v, n, depth);
}

/* A run of a row's pixels [c0, c1) to and from raw values, a chunk at a
 * time: at 8, 16 and 32 bits the run's bytes in one copy (one check of
 * the code map, one note for the watch), else a pixel at a time. */
enum { ROW_CHUNK = 512 };

void qd_put_row(const pixdst *d, int c0, int c1, int row, const uint32_t *v)
{
    if (c1 <= c0)
        return;
    if (d->depth != 8 && d->depth != 16 && d->depth != 32) {
        for (int c = c0; c < c1; c++)
            put_px(d, c, row, v[c - c0]);
        return;
    }
    if (__builtin_expect(g_qd_drawn_watch, 0))
        qd_drawn(d, c0, row, c1, row + 1);
    gaddr rowp = d->base + (uint32_t)row * d->row_bytes;
    uint8_t buf[ROW_CHUNK * 4];
    int bytes = d->depth / 8;
    for (int c = c0; c < c1; c += ROW_CHUNK) {
        int n = c1 - c < ROW_CHUNK ? c1 - c : ROW_CHUNK;
        qd_pack_row(v + (c - c0), buf, (size_t)n, d->depth);
        gput(rowp + (uint32_t)c * (uint32_t)bytes, buf, (uint32_t)(n * bytes));
    }
}

void qd_get_row(const pixdst *d, int c0, int c1, int row, uint32_t *v)
{
    if (c1 <= c0)
        return;
    gaddr rowp = d->base + (uint32_t)row * d->row_bytes;
    uint32_t b0 = (uint32_t)c0 * (uint32_t)d->depth / 8, b1 = ((uint32_t)c1 * (uint32_t)d->depth + 7) / 8;
    if (mem_below_top(rowp + b0, b1 - b0) != b1 - b0 || (d->depth != 1 && d->depth != 2 && d->depth != 4 &&
                                                         d->depth != 8 && d->depth != 16 && d->depth != 32)) {
        for (int c = c0; c < c1; c++)
            v[c - c0] = get_px(d, c, row);
        return;
    }
    const uint8_t *p = gptr(rowp);
    int n = c1 - c0;
    if (d->depth >= 8) {
        qd_unpack_row(p + (size_t)c0 * (size_t)(d->depth / 8), v, (size_t)n, d->depth);
        return;
    }
    /* 1, 2, 4: as get_px */
    int depth = d->depth;
    uint32_t mask = (1u << depth) - 1;
    for (int i = 0; i < n; i++) {
        int bit = (c0 + i) * depth;
        v[i] = (uint32_t)(p[bit >> 3] >> (8 - depth - (bit & 7))) & mask;
    }
}
