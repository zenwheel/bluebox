/*
 * What the decoders took from libavutil and the rest of libavcodec,
 * written again as the little they use of it.
 *
 * This file is part of Blue Box's FFDecoders target, which is licensed
 * under the GNU Lesser General Public License 2.1 or later (see
 * COPYING.LGPLv2.1).
 */
#ifndef FFDECODERS_COMPAT_H
#define FFDECODERS_COMPAT_H

#include <errno.h>
#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define CONFIG_SAFE_BITSTREAM_READER 1
#define CONFIG_HARDCODED_TABLES 0
#define HAVE_FAST_64BIT 1
/* Bytes past a packet's end the bit reader may read (each decoder's
 * input is copied into a buffer this much longer, zeroed). */
#define AV_INPUT_BUFFER_PADDING_SIZE 64

#define av_cold
#define av_always_inline inline __attribute__((always_inline))
#define av_unused __attribute__((unused))
#define av_builtin_constant_p __builtin_constant_p
#define DECLARE_ALIGNED(n, t, v) t __attribute__((aligned(n))) v

/* Assertions are left out: damaged input must not stop the program. */
#define av_assert0(cond) ((void)0)
#define av_assert1(cond) ((void)0)
#define av_assert2(cond) ((void)0)

/* Nothing is logged. */
enum { AV_LOG_ERROR = 16, AV_LOG_WARNING = 24, AV_LOG_INFO = 32, AV_LOG_DEBUG = 48 };
static inline void av_log(void *ctx, int level, const char *fmt, ...)
{
    (void)ctx, (void)level, (void)fmt;
}
#define ff_dlog(ctx, ...) do { if (0) av_log(ctx, AV_LOG_DEBUG, __VA_ARGS__); } while (0)
#define avpriv_request_sample(ctx, ...) do { if (0) av_log(ctx, AV_LOG_DEBUG, __VA_ARGS__); } while (0)

#define MKTAG(a, b, c, d) ((unsigned)(a) | ((unsigned)(b) << 8) | ((unsigned)(c) << 16) | ((unsigned)(d) << 24))
#define MKBETAG(a, b, c, d) ((unsigned)(d) | ((unsigned)(c) << 8) | ((unsigned)(b) << 16) | ((unsigned)(a) << 24))
#define FFERRTAG(a, b, c, d) (-(int)MKTAG(a, b, c, d))
#define AVERROR(e) (-(e))
#define AVERROR_INVALIDDATA FFERRTAG('I', 'N', 'D', 'A')
#define AVERROR_PATCHWELCOME FFERRTAG('P', 'A', 'W', 'E')

#define FFMIN(a, b) ((a) > (b) ? (b) : (a))
#define FFMAX(a, b) ((a) > (b) ? (a) : (b))
#define FFALIGN(x, a) (((x) + (a) - 1) & ~((a) - 1))
#define FF_ARRAY_ELEMS(a) (sizeof(a) / sizeof((a)[0]))

static inline int av_clip(int a, int amin, int amax)
{
    return a < amin ? amin : a > amax ? amax : a;
}
static inline float av_clipf(float a, float amin, float amax)
{
    return a < amin ? amin : a > amax ? amax : a;
}
static inline int av_log2(unsigned v)
{
    return 31 - __builtin_clz(v | 1);
}
static inline int sign_extend(int val, unsigned bits)
{
    unsigned shift = 8 * sizeof(int) - bits;
    union { unsigned u; int s; } v = { (unsigned)val << shift };
    return v.s >> shift;
}
static inline int64_t sign_extend64(int64_t val, unsigned bits)
{
    unsigned shift = 8 * sizeof(int64_t) - bits;
    union { uint64_t u; int64_t s; } v = { (uint64_t)val << shift };
    return v.s >> shift;
}
static inline unsigned zero_extend(unsigned val, unsigned bits)
{
    return (val << ((8 * sizeof(int) - bits) & 31)) >> ((8 * sizeof(int) - bits) & 31);
}
#define NEG_SSR32(a, s) ((((int32_t)(a)) >> ((32 - (s)) & 31)))
#define NEG_USR32(a, s) (((uint32_t)(a)) >> ((32 - (s)) & 31))
static inline int mid_pred(int a, int b, int c)
{
    if (a > b) {
        if (c > b) {
            if (c > a)
                b = a;
            else
                b = c;
        }
    } else {
        if (b > c) {
            if (c > a)
                b = c;
            else
                b = a;
        }
    }
    return b;
}
static inline uint16_t av_bswap16(uint16_t x) { return (uint16_t)(x >> 8 | x << 8); }

static inline uint32_t AV_RB32(const void *p)
{
    const uint8_t *b = p;
    return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
}
static inline uint32_t AV_RL32(const void *p)
{
    const uint8_t *b = p;
    return (uint32_t)b[3] << 24 | (uint32_t)b[2] << 16 | (uint32_t)b[1] << 8 | b[0];
}
static inline uint64_t AV_RB64(const void *p)
{
    const uint8_t *b = p;
    return (uint64_t)AV_RB32(b) << 32 | AV_RB32(b + 4);
}
static inline uint64_t AV_RL64(const void *p)
{
    const uint8_t *b = p;
    return (uint64_t)AV_RL32(b + 4) << 32 | AV_RL32(b);
}
#define AV_COPY64(d, s) memcpy(d, s, 8)
static inline void AV_WL32(void *p, uint32_t v)
{
    uint8_t *b = p;
    b[0] = (uint8_t)v, b[1] = (uint8_t)(v >> 8), b[2] = (uint8_t)(v >> 16), b[3] = (uint8_t)(v >> 24);
}
/* Native-order reads and writes: unaligned (memcpy), and aligned (the
 * decoders' own types punned, as FFmpeg has them: the target is built
 * with -fno-strict-aliasing). */
static inline uint16_t AV_RN16(const void *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static inline uint32_t AV_RN32(const void *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static inline void AV_WN16(void *p, uint16_t v) { memcpy(p, &v, 2); }
static inline void AV_WN32(void *p, uint32_t v) { memcpy(p, &v, 4); }
#define AV_RN32A(p) (*(const uint32_t *)(const void *)(p))
#define AV_WN32A(p, v) (*(uint32_t *)(void *)(p) = (uint32_t)(v))
#define AV_COPY32(d, s) memcpy(d, s, 4)
#define AV_ZERO32(d) memset(d, 0, 4)
#define AV_ZERO128(d) memset(d, 0, 16)

static inline uint8_t av_clip_uint8(int a) { return a < 0 ? 0 : a > 255 ? 255 : (uint8_t)a; }
#define FFSWAP(type, a, b) do { type SWAP_tmp = b; b = a; a = SWAP_tmp; } while (0)
#define avpriv_report_missing_feature(ctx, ...) do { if (0) av_log(ctx, AV_LOG_DEBUG, __VA_ARGS__); } while (0)

static inline void *av_malloc(size_t n) { return malloc(n ? n : 1); }
static inline void *av_mallocz(size_t n) { return calloc(1, n ? n : 1); }
static inline void *av_malloc_array(size_t n, size_t size) { return n && size > SIZE_MAX / n ? NULL : av_malloc(n * size); }
static inline void *av_realloc_f(void *p, size_t n, size_t size)
{
    void *r = n && size > SIZE_MAX / n ? NULL : realloc(p, n * size ? n * size : 1);
    if (!r)
        free(p);
    return r;
}
static inline void *av_calloc(size_t n, size_t size) { return calloc(n ? n : 1, size ? size : 1); }
static inline void av_free(void *p) { free(p); }
static inline void av_freep(void *pp)
{
    void **p = pp;
    free(*p);
    *p = NULL;
}

typedef pthread_once_t AVOnce;
#define AV_ONCE_INIT PTHREAD_ONCE_INIT
#define ff_thread_once(once, fn) pthread_once(once, fn)

typedef struct AVComplexFloat {
    float re, im;
} AVComplexFloat;

/* A byte reader (bytestream.h's, big-endian reads only). */
typedef struct GetByteContext {
    const uint8_t *buffer, *buffer_end, *buffer_start;
} GetByteContext;

static inline void bytestream2_init(GetByteContext *g, const uint8_t *buf, int size)
{
    g->buffer = g->buffer_start = buf;
    g->buffer_end = buf + (size > 0 ? size : 0);
}
static inline int bytestream2_get_bytes_left(const GetByteContext *g) { return (int)(g->buffer_end - g->buffer); }
static inline void bytestream2_skip(GetByteContext *g, unsigned n)
{
    g->buffer += FFMIN((unsigned)(g->buffer_end - g->buffer), n);
}
static inline void bytestream2_skipu(GetByteContext *g, unsigned n) { bytestream2_skip(g, n); }
static inline uint32_t bytestream2_get_be32(GetByteContext *g)
{
    if (g->buffer_end - g->buffer < 4) {
        g->buffer = g->buffer_end;
        return 0;
    }
    uint32_t v = AV_RB32(g->buffer);
    g->buffer += 4;
    return v;
}
static inline uint32_t bytestream2_get_be32u(GetByteContext *g) { return bytestream2_get_be32(g); }
static inline uint64_t bytestream2_peek_be64(const GetByteContext *g)
{
    return g->buffer_end - g->buffer < 8 ? 0 : AV_RB64(g->buffer);
}

/* The FFTs the decoders use (tx.c): a complex inverse FFT of 1 << order
 * points, unscaled, and a complex-to-real inverse transform of 1 << order
 * real points from (1 << order) / 2 + 1 complex ones, scaled (libavutil's
 * AV_TX_FLOAT_FFT and AV_TX_FLOAT_RDFT, inverse).  The output and input
 * are separate arrays; the real transform's input is overwritten. */
typedef struct ff_tx ff_tx;
ff_tx *ff_tx_new(int order, int real, float scale);
void ff_tx_run(ff_tx *t, void *out, void *in);
void ff_tx_free(ff_tx **t);

#endif
