/*
 * QuickDraw's pixel loops on the host's vector unit (NEON on arm64), with
 * the plain C loop as the reference everywhere else; tests compare them.
 */
#include <string.h>

#include "qd_internal.h"

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

/* Each byte through a table of 256. */
void qd_map_bytes_c(uint8_t *p, size_t n, const uint8_t lut[256])
{
    for (size_t i = 0; i < n; i++)
        p[i] = lut[p[i]];
}

void qd_map_bytes(uint8_t *p, size_t n, const uint8_t lut[256])
{
#if defined(__aarch64__)
    if (n >= 32) {
        /* Four lookups of 64 entries each, a quarter of the table each:
         * an index out of a lookup's range leaves what an earlier one
         * found. */
        uint8x16x4_t t0 = vld1q_u8_x4(lut), t1 = vld1q_u8_x4(lut + 64), t2 = vld1q_u8_x4(lut + 128),
                     t3 = vld1q_u8_x4(lut + 192);
        uint8x16_t k64 = vdupq_n_u8(64);
        size_t i = 0;
        for (; i + 16 <= n; i += 16) {
            uint8x16_t ix = vld1q_u8(p + i);
            uint8x16_t r = vqtbl4q_u8(t0, ix);
            ix = vsubq_u8(ix, k64);
            r = vqtbx4q_u8(r, t1, ix);
            ix = vsubq_u8(ix, k64);
            r = vqtbx4q_u8(r, t2, ix);
            ix = vsubq_u8(ix, k64);
            r = vqtbx4q_u8(r, t3, ix);
            vst1q_u8(p + i, r);
        }
        qd_map_bytes_c(p + i, n - i, lut);
        return;
    }
#endif
    qd_map_bytes_c(p, n, lut);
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
    for (int c = c0; c < c1; c += ROW_CHUNK) {
        int n = c1 - c < ROW_CHUNK ? c1 - c : ROW_CHUNK;
        const uint32_t *p = v + (c - c0);
        switch (d->depth) {
        case 8:
            for (int i = 0; i < n; i++)
                buf[i] = (uint8_t)p[i];
            gput(rowp + (uint32_t)c, buf, (uint32_t)n);
            break;
        case 16:
            for (int i = 0; i < n; i++) {
                buf[i * 2] = (uint8_t)(p[i] >> 8);
                buf[i * 2 + 1] = (uint8_t)p[i];
            }
            gput(rowp + (uint32_t)c * 2, buf, (uint32_t)n * 2);
            break;
        default:
            for (int i = 0; i < n; i++) {
                buf[i * 4] = 0;
                buf[i * 4 + 1] = (uint8_t)(p[i] >> 16);
                buf[i * 4 + 2] = (uint8_t)(p[i] >> 8);
                buf[i * 4 + 3] = (uint8_t)p[i];
            }
            gput(rowp + (uint32_t)c * 4, buf, (uint32_t)n * 4);
            break;
        }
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
    switch (d->depth) {
    case 8:
        p += c0;
        for (int i = 0; i < n; i++)
            v[i] = p[i];
        break;
    case 16:
        p += (size_t)c0 * 2;
        for (int i = 0; i < n; i++)
            v[i] = (uint32_t)p[i * 2] << 8 | p[i * 2 + 1];
        break;
    case 32:
        p += (size_t)c0 * 4;
        for (int i = 0; i < n; i++)
            v[i] = (uint32_t)p[i * 4 + 1] << 16 | (uint32_t)p[i * 4 + 2] << 8 | p[i * 4 + 3];
        break;
    default: { /* 1, 2, 4: as get_px */
        int depth = d->depth;
        uint32_t mask = (1u << depth) - 1;
        for (int i = 0; i < n; i++) {
            int bit = (c0 + i) * depth;
            v[i] = (uint32_t)(p[bit >> 3] >> (8 - depth - (bit & 7))) & mask;
        }
        break;
    }
    }
}
