/*
 * Motion JPEG B ('mjpb'): baseline JPEG without its markers, one field or
 * two per sample.  Each field starts with a 40-byte header of its own in
 * place of the markers (all big endian, offsets from the field's start):
 *
 *   0  reserved (0)          4  'mjpg'
 *   8  field size           12  padded field size
 *  16  offset to the next field (0: none)
 *  20  quantization tables  24  Huffman tables (0: JPEG's standard ones)
 *  28  start of frame       32  start of scan     36  start of data
 *
 * The table, frame and scan offsets point at what follows those markers in
 * a JPEG (each segment's length, then its body), and the coded data runs to
 * the field size without the 0xFF 0x00 stuffing JPEG needs.  So a field
 * becomes a JPEG again by putting the markers back, stuffing the data and
 * closing it with an end-of-image, and the host's JPEG decoder (the one
 * Photo-JPEG uses, qt_codec.c) does the rest.  Two fields interleave: the
 * sample description's 'fiel' atom says which comes first.
 *
 * The other way, for the compressor (qt_encode.c), a JPEG from the host's
 * encoder loses its markers and stuffing to become a field.
 */
#include <stdlib.h>
#include <string.h>

#include "qt_codec.h"

static uint32_t be16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t be32(const uint8_t *p) { return be16(p) << 16 | be16(p + 2); }

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

/* JPEG's standard Huffman tables (ITU T.81, annex K.3), as one DHT
 * segment's body: luminance DC, chrominance DC, luminance AC, chrominance
 * AC.  A field without tables of its own uses these. */
static const uint8_t standard_dht[] = {
    0x01, 0xA2, /* the segment's length */
    0x00, 0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0,
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11,
    0x01, 0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0,
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11,
    0x10, 0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7D,
    0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07,
    0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xA1, 0x08, 0x23, 0x42, 0xB1, 0xC1, 0x15, 0x52, 0xD1, 0xF0,
    0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0A, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x25, 0x26, 0x27, 0x28,
    0x29, 0x2A, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49,
    0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69,
    0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89,
    0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7,
    0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4, 0xC5,
    0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xE1, 0xE2,
    0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF1, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8,
    0xF9, 0xFA,
    0x11, 0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 0x77,
    0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71,
    0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xA1, 0xB1, 0xC1, 0x09, 0x23, 0x33, 0x52, 0xF0,
    0x15, 0x62, 0x72, 0xD1, 0x0A, 0x16, 0x24, 0x34, 0xE1, 0x25, 0xF1, 0x17, 0x18, 0x19, 0x1A, 0x26,
    0x27, 0x28, 0x29, 0x2A, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48,
    0x49, 0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68,
    0x69, 0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87,
    0x88, 0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3, 0xA4, 0xA5,
    0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3,
    0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA,
    0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8,
    0xF9, 0xFA,
};

/* A segment at offset at of the field: its marker and body (the length
 * first) appended to out; false if it doesn't fit in the field. */
static bool put_segment(uint8_t *out, size_t *n, uint8_t marker, const uint8_t *f, size_t len, uint32_t at)
{
    if (at < 40 || (size_t)at + 2 > len)
        return false;
    size_t sl = be16(f + at);
    if (sl < 2 || at + sl > len)
        return false;
    out[(*n)++] = 0xFF;
    out[(*n)++] = marker;
    memcpy(out + *n, f + at, sl);
    *n += sl;
    return true;
}

bool qt_mjpb_field_jpeg(const uint8_t *f, size_t len, uint8_t **jpeg, size_t *jpeg_len, size_t *next)
{
    *jpeg = NULL;
    *jpeg_len = 0;
    if (next)
        *next = 0;
    if (len < 40 || memcmp(f + 4, "mjpg", 4))
        return false;
    uint32_t size = be32(f + 8), dqt = be32(f + 20), dht = be32(f + 24), sof = be32(f + 28), sos = be32(f + 32),
             sod = be32(f + 36);
    if (size > len || size < 40)
        size = (uint32_t)len;
    if (next) {
        uint32_t nx = be32(f + 16);
        *next = nx >= 40 && nx < len ? nx : 0;
    }
    if (!sof || !sos || sod < 40 || sod > size)
        return false;
    size_t data = size - sod;
    /* the segments (each under 64K), the data stuffed (twice at most) and
     * the markers around it */
    uint8_t *out = bb_malloc(4 * 65536 + sizeof standard_dht + data * 2 + 8, BB_BYTES);
    if (!out)
        return false;
    size_t n = 0;
    out[n++] = 0xFF;
    out[n++] = 0xD8;
    bool ok = !dqt || put_segment(out, &n, 0xDB, f, size, dqt);
    if (ok && dht) {
        ok = put_segment(out, &n, 0xC4, f, size, dht);
    } else if (ok) {
        out[n++] = 0xFF;
        out[n++] = 0xC4;
        memcpy(out + n, standard_dht, sizeof standard_dht);
        n += sizeof standard_dht;
    }
    ok = ok && put_segment(out, &n, 0xC0, f, size, sof) && put_segment(out, &n, 0xDA, f, size, sos);
    if (!ok) {
        bb_free(out);
        return false;
    }
    const uint8_t *d = f + sod;
    for (size_t i = 0; i < data; i++) {
        out[n++] = d[i];
        if (d[i] == 0xFF)
            out[n++] = 0;
    }
    out[n++] = 0xFF;
    out[n++] = 0xD9;
    *jpeg = out;
    *jpeg_len = n;
    return true;
}

/* ---- A JPEG as a field ---- */

/* The entropy-coded data's bits, read past the stuffing; a marker ends
 * them (marker set, nothing more read until the caller moves on). */
typedef struct {
    const uint8_t *p;
    size_t n, at;
    uint32_t acc;
    int bits;
    bool marker;
} bitreader;

static int read_bit(bitreader *r)
{
    if (!r->bits) {
        if (r->marker || r->at >= r->n)
            return -1;
        uint8_t b = r->p[r->at];
        if (b == 0xFF) {
            if (r->at + 1 < r->n && r->p[r->at + 1] == 0) {
                r->at += 2;
            } else {
                r->marker = true;
                return -1;
            }
        } else {
            r->at++;
        }
        r->acc = b;
        r->bits = 8;
    }
    r->bits--;
    return (int)(r->acc >> r->bits) & 1;
}

static int read_bits(bitreader *r, int n, int32_t *v)
{
    int32_t x = 0;
    for (int i = 0; i < n; i++) {
        int b = read_bit(r);
        if (b < 0)
            return -1;
        x = x << 1 | b;
    }
    *v = x;
    return 0;
}

typedef struct {
    uint8_t *p;
    size_t n;
    uint32_t acc;
    int bits;
} bitwriter;

static void write_bits(bitwriter *w, uint32_t v, int n)
{
    for (int i = n - 1; i >= 0; i--) {
        w->acc = w->acc << 1 | ((v >> i) & 1);
        if (++w->bits == 8) {
            w->p[w->n++] = (uint8_t)w->acc;
            w->acc = 0;
            w->bits = 0;
        }
    }
}

/* A Huffman table: codes by length, as T.81's decoding procedure (F.2.2.3)
 * keeps them, and each value's code for writing. */
typedef struct {
    bool present;
    int32_t maxcode[18], valptr[17], mincode[17];
    uint8_t vals[256];
    uint16_t code[256];
    uint8_t size[256];
} huff;

static bool huff_load(huff *t, const uint8_t *counts, const uint8_t *vals, size_t nvals)
{
    memset(t, 0, sizeof *t);
    int k = 0;
    int32_t code = 0;
    for (int l = 1; l <= 16; l++) {
        t->valptr[l] = k;
        t->mincode[l] = code;
        for (int i = 0; i < counts[l - 1]; i++, k++) {
            if ((size_t)k >= nvals || k >= 256)
                return false;
            t->vals[k] = vals[k];
            t->code[vals[k]] = (uint16_t)code;
            t->size[vals[k]] = (uint8_t)l;
            code++;
        }
        t->maxcode[l] = counts[l - 1] ? code - 1 : -1;
        code <<= 1;
    }
    t->maxcode[17] = 0x7FFFFFFF;
    t->present = true;
    return true;
}

static int huff_decode(huff *t, bitreader *r)
{
    int32_t code = 0;
    for (int l = 1; l <= 16; l++) {
        int b = read_bit(r);
        if (b < 0)
            return -1;
        code = code << 1 | b;
        if (code <= t->maxcode[l])
            return t->vals[t->valptr[l] + code - t->mincode[l]];
    }
    return -1;
}

static bool huff_write(huff *t, bitwriter *w, int v)
{
    if (!t->size[v])
        return false;
    write_bits(w, t->code[v], t->size[v]);
    return true;
}

/* The scan's data again without its restart markers: DC predictions run on
 * across what were restarts, so each block's DC difference is coded anew;
 * the rest of every block is copied as it was.  Baseline, Huffman-coded,
 * one to four components; false where it is something else. */
static bool transcode(huff tables[2][4], const uint8_t *dht, size_t dht_len, const uint8_t *sof, const uint8_t *sos,
                      unsigned interval, const uint8_t *data, size_t len, bitwriter *w)
{
    for (size_t at = 2; at + 17 <= dht_len;) {
        int cls = dht[at] >> 4, id = dht[at] & 15;
        size_t total = 0;
        for (int i = 0; i < 16; i++)
            total += dht[at + 1 + i];
        if (cls > 1 || id > 3 || at + 17 + total > dht_len ||
            !huff_load(&tables[cls][id], dht + at + 1, dht + at + 17, total))
            return false;
        at += 17 + total;
    }
    int nf = sof[7], ns = sos[2];
    if (nf < 1 || nf > 4 || ns != nf || be16(sof) < 8 + 3 * (uint32_t)nf || be16(sos) < 6 + 2 * (uint32_t)ns)
        return false;
    int X = (int)be16(sof + 5), Y = (int)be16(sof + 3), hmax = 1, vmax = 1;
    int hs[4], vs[4], dc[4], ac[4];
    for (int c = 0; c < nf; c++) {
        hs[c] = sof[9 + c * 3] >> 4;
        vs[c] = sof[9 + c * 3] & 15;
        if (hs[c] < 1 || vs[c] < 1)
            return false;
        hmax = hs[c] > hmax ? hs[c] : hmax;
        vmax = vs[c] > vmax ? vs[c] : vmax;
        int sel = -1;
        for (int k = 0; k < ns; k++)
            if (sos[3 + k * 2] == sof[8 + c * 3])
                sel = sos[4 + k * 2];
        if (sel < 0)
            return false;
        dc[c] = sel >> 4;
        ac[c] = sel & 15;
        if (dc[c] > 3 || ac[c] > 3 || !tables[0][dc[c]].present || !tables[1][ac[c]].present)
            return false;
    }
    if (nf == 1) /* one component: blocks one at a time, whatever its sampling */
        hs[0] = vs[0] = hmax = vmax = 1;
    long mcus = (long)((X + 8 * hmax - 1) / (8 * hmax)) * ((Y + 8 * vmax - 1) / (8 * vmax));
    bitreader r = { data, len, 0, 0, 0, false };
    int32_t pred_in[4] = { 0 }, pred_out[4] = { 0 };
    for (long m = 0; m < mcus; m++) {
        if (interval && m && m % interval == 0) { /* a restart: to the byte, past its marker */
            r.bits = 0;
            r.marker = false;
            if (r.at + 1 >= r.n || r.p[r.at] != 0xFF || r.p[r.at + 1] < 0xD0 || r.p[r.at + 1] > 0xD7)
                return false;
            r.at += 2;
            memset(pred_in, 0, sizeof pred_in);
        }
        for (int c = 0; c < nf; c++)
            for (int b = 0; b < hs[c] * vs[c]; b++) {
                int s = huff_decode(&tables[0][dc[c]], &r);
                int32_t v = 0;
                if (s < 0 || s > 11 || read_bits(&r, s, &v))
                    return false;
                if (s && v < (1 << (s - 1)))
                    v -= (1 << s) - 1;
                pred_in[c] += v;
                int32_t diff = pred_in[c] - pred_out[c], mag = diff < 0 ? -diff : diff;
                pred_out[c] = pred_in[c];
                int cat = 0;
                while (mag >> cat)
                    cat++;
                if (cat > 11 || !huff_write(&tables[0][dc[c]], w, cat))
                    return false;
                write_bits(w, (uint32_t)(diff < 0 ? diff + (1 << cat) - 1 : diff), cat);
                for (int k = 1; k < 64;) {
                    int rs = huff_decode(&tables[1][ac[c]], &r);
                    if (rs < 0 || !huff_write(&tables[1][ac[c]], w, rs))
                        return false;
                    int run = rs >> 4, size = rs & 15;
                    if (!size) {
                        if (run != 15)
                            break; /* end of block */
                        k += 16;
                        continue;
                    }
                    if (read_bits(&r, size, &v))
                        return false;
                    write_bits(w, (uint32_t)v, size);
                    k += run + 1;
                }
            }
    }
    if (w->bits) /* the last byte filled with ones, as JPEG pads */
        write_bits(w, 0xFF, 8 - w->bits);
    return true;
}

static bool drop_restarts(const uint8_t *dht, size_t dht_len, const uint8_t *sof, const uint8_t *sos,
                          unsigned interval, const uint8_t *data, size_t len, bitwriter *w)
{
    huff(*tables)[4] = bb_calloc(2, sizeof *tables, BB_BYTES); /* DC, AC */
    bool ok = tables && transcode(tables, dht, dht_len, sof, sos, interval, data, len, w);
    bb_free(tables);
    return ok;
}

uint8_t *qt_mjpb_from_jpeg(const uint8_t *j, size_t len, size_t *field_len)
{
    *field_len = 0;
    if (len < 4 || j[0] != 0xFF || j[1] != 0xD8)
        return NULL;
    /* the segments a field keeps: every quantization and Huffman table
     * (each kind joined into one segment, as a field points at one), the
     * frame and the scan; and the restart interval, which it can't keep */
    uint8_t *out = bb_malloc(40 + 2 * 65536 + 2 * len, BB_BYTES);
    uint8_t *dqt = bb_malloc(65536, BB_BYTES), *dht = bb_malloc(65536, BB_BYTES);
    size_t nq = 2, nh = 2, at = 2;
    const uint8_t *sof = NULL, *sos = NULL;
    unsigned interval = 0;
    if (!out || !dqt || !dht)
        goto bad;
    while (at + 4 <= len && !sos) {
        if (j[at] != 0xFF) {
            at++;
            continue;
        }
        uint8_t m = j[at + 1];
        if (m == 0xFF || m == 0xD8 || (m >= 0xD0 && m <= 0xD7)) {
            at += m == 0xFF ? 1 : 2;
            continue;
        }
        size_t sl = be16(j + at + 2);
        if (sl < 2 || at + 2 + sl > len)
            goto bad;
        const uint8_t *seg = j + at + 2;
        if (m == 0xDB || m == 0xC4) {
            uint8_t *into = m == 0xDB ? dqt : dht;
            size_t *n = m == 0xDB ? &nq : &nh;
            if (*n + sl - 2 > 0xFFFF)
                goto bad;
            memcpy(into + *n, seg + 2, sl - 2);
            *n += sl - 2;
        } else if (m == 0xC0 || m == 0xC1) {
            sof = seg;
        } else if (m == 0xDD && sl >= 4) {
            interval = be16(seg + 2);
        } else if (m == 0xDA) {
            sos = seg;
        } else if ((m & 0xF0) == 0xC0 && m != 0xC4 && m != 0xC8 && m != 0xCC) {
            goto bad; /* progressive, lossless or arithmetic: no field holds them */
        }
        at += 2 + sl;
    }
    if (!sof || !sos)
        goto bad;
    dqt[0] = (uint8_t)(nq >> 8);
    dqt[1] = (uint8_t)nq;
    dht[0] = (uint8_t)(nh >> 8);
    dht[1] = (uint8_t)nh;
    memset(out, 0, 40);
    memcpy(out + 4, "mjpg", 4);
    size_t n = 40;
    uint32_t offs[4] = { 0 };
    if (nq > 2) {
        offs[0] = (uint32_t)n;
        memcpy(out + n, dqt, nq);
        n += nq;
    }
    if (nh > 2) {
        offs[1] = (uint32_t)n;
        memcpy(out + n, dht, nh);
        n += nh;
    }
    offs[2] = (uint32_t)n;
    memcpy(out + n, sof, be16(sof));
    n += be16(sof);
    offs[3] = (uint32_t)n;
    memcpy(out + n, sos, be16(sos));
    n += be16(sos);
    uint32_t sod = (uint32_t)n;
    if (interval) {
        if (nh <= 2)
            goto bad;
        bitwriter w = { out + n, 0, 0, 0 };
        if (!drop_restarts(dht, nh, sof, sos, interval, j + at, len - at, &w))
            goto bad;
        n += w.n;
    } else { /* the data as it is, its stuffing taken out, to the end-of-image */
        for (; at < len; at++) {
            if (j[at] == 0xFF && at + 1 < len) {
                if (j[at + 1] != 0)
                    break;
                at++; /* the 0xFF kept, its stuffed 0 not */
                out[n++] = 0xFF;
                continue;
            }
            out[n++] = j[at];
        }
    }
    put32(out + 8, (uint32_t)n);
    put32(out + 12, (uint32_t)n);
    put32(out + 20, offs[0]);
    put32(out + 24, offs[1]);
    put32(out + 28, offs[2]);
    put32(out + 32, offs[3]);
    put32(out + 36, sod);
    bb_free(dqt);
    bb_free(dht);
    *field_len = n;
    return out;
bad:
    bb_free(out);
    bb_free(dqt);
    bb_free(dht);
    return NULL;
}

/* ---- The decoder ---- */

typedef struct {
    bool bottom_first; /* the 'fiel' atom's order */
} mjpb_state;

static bool mjpb_supports(int depth) { return qt_has_image_decoder() && (depth == 24 || depth == 32 || depth == 40); }

/* The 'fiel' atom among the description's extensions: its count and
 * detail bytes; detail 6 and 14 put the bottom field first. */
static bool desc_bottom_first(const uint8_t *d, uint32_t n)
{
    for (uint32_t at = 86; d && at + 10 <= n;) {
        uint32_t sz = be32(d + at);
        if (sz < 8 || at + sz > n)
            break;
        if (!memcmp(d + at + 4, "fiel", 4) && sz >= 10)
            return d[at + 8] == 2 && (d[at + 9] == 6 || d[at + 9] == 14);
        at += sz;
    }
    return false;
}

static void *mjpb_open(const qt_video_format *f)
{
    mjpb_state *s = bb_calloc(1, sizeof *s, BB_BYTES);
    if (s)
        s->bottom_first = desc_bottom_first(f->desc, f->desc_len);
    return s;
}

static void mjpb_close(void *s) { bb_free(s); }

/* One field's picture into every step-th row of the frame from row first. */
static bool field_into(const uint8_t *f, size_t len, uint8_t *frame, int w, int h, int first, int step, size_t *next,
                       int *rows)
{
    uint8_t *jpeg = NULL, *rgba = NULL;
    size_t jl;
    int iw = 0, ih = 0;
    if (!qt_mjpb_field_jpeg(f, len, &jpeg, &jl, next))
        return false;
    bool ok = qt_decode_image(jpeg, jl, &rgba, &iw, &ih);
    bb_free(jpeg);
    if (!ok)
        return false;
    int cw = iw < w ? iw : w;
    for (int y = 0; y < ih; y++) {
        int row = first + y * step;
        if (row >= h)
            break;
        memcpy(frame + (size_t)row * (size_t)w * 4, rgba + (size_t)y * (size_t)iw * 4, (size_t)cw * 4);
    }
    bb_free(rgba);
    *rows = ih;
    return true;
}

static bool mjpb_decode(void *st, const qt_video_format *f, const uint32_t *palette, const uint8_t *data, size_t len,
                        uint8_t *frame)
{
    (void)palette;
    mjpb_state *s = st;
    int rows = 0, w = f->width, h = f->height;
    size_t rb = (size_t)w * 4, second = len >= 40 ? be32(data + 16) : 0;
    if (second < 40 || second >= len) { /* one field */
        size_t next;
        if (!field_into(data, len, frame, w, h, 0, 1, &next, &rows))
            return false;
        if (rows * 2 <= h) /* half the frame's height: each row twice */
            for (int y = h - 1; y >= 0; y--)
                memmove(frame + (size_t)y * rb, frame + (size_t)(y / 2) * rb, rb);
        return true;
    }
    int first = s->bottom_first ? 1 : 0;
    size_t next;
    if (!field_into(data, second, frame, w, h, first, 2, &next, &rows))
        return false;
    if (!field_into(data + second, len - second, frame, w, h, 1 - first, 2, &next, &rows))
        for (int y = 1 - first; y < h; y += 2) /* the second field damaged: the first's rows in its place */
            memcpy(frame + (size_t)y * rb, frame + (size_t)(y > 0 ? y - 1 : y + 1) * rb, rb);
    return true;
}

const qt_video_codec qt_codec_mjpb = { 0x6D6A7062, mjpb_supports, mjpb_open, mjpb_decode, mjpb_close };
