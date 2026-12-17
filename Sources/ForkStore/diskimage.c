#include <dirent.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "diskcrypt.h"
#include "diskcrypt_gpu.h"
#include "diskimage.h"

static uint64_t be64(const uint8_t *p)
{
    uint64_t v = 0;
    for (int i = 0; i < 8; i++)
        v = v << 8 | p[i];
    return v;
}
static uint32_t be32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static uint16_t be16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static uint32_t le32(const uint8_t *p) { return ((uint32_t)p[3] << 24) | ((uint32_t)p[2] << 16) | ((uint32_t)p[1] << 8) | p[0]; }
static uint64_t le64(const uint8_t *p) { return (uint64_t)le32(p + 4) << 32 | le32(p); }

/* The most a decoded disk may be: past this an image's sizes are not
 * believed (a damaged or hostile header asking for terabytes). */
#define DISK_MAX_SECTORS ((uint64_t)1 << 25) /* 16 GB */

/* ---------------------------------------------------------------------- */
/* Apple Data Compression */

long adc_decompress(const uint8_t *in, size_t inlen, uint8_t *out, size_t outlen)
{
    size_t i = 0, o = 0;
    while (i < inlen) {
        uint8_t b = in[i];
        size_t len, dist;
        if (b & 0x80) { /* literal run */
            len = (size_t)(b & 0x7F) + 1;
            if (i + 1 + len > inlen || o + len > outlen)
                return -1;
            memcpy(out + o, in + i + 1, len);
            i += 1 + len;
            o += len;
            continue;
        }
        if (b & 0x40) { /* three-byte code: long distance */
            if (i + 3 > inlen)
                return -1;
            len = (size_t)(b & 0x3F) + 4;
            dist = ((size_t)in[i + 1] << 8 | in[i + 2]) + 1;
            i += 3;
        } else { /* two-byte code */
            if (i + 2 > inlen)
                return -1;
            len = (size_t)((b >> 2) & 0x0F) + 3;
            dist = ((size_t)(b & 3) << 8 | in[i + 1]) + 1;
            i += 2;
        }
        if (dist > o || o + len > outlen)
            return -1;
        for (size_t k = 0; k < len; k++, o++) /* may overlap */
            out[o] = out[o - dist];
    }
    return (long)o;
}

/* ---------------------------------------------------------------------- */
/* Detection */

static const uint8_t *find_resource(const mac_file *f, uint32_t type, size_t *len)
{
    rsrc_index idx;
    char err[64];
    if (!f->rsrc_len || !rsrc_parse(f->rsrc, f->rsrc_len, &idx, err, sizeof err))
        return NULL;
    const uint8_t *found = NULL;
    for (size_t i = 0; i < idx.count; i++) {
        if (idx.entries[i].type == type) {
            found = rsrc_data(f->rsrc, &idx, &idx.entries[i]);
            *len = idx.entries[i].data_len;
            break;
        }
    }
    rsrc_index_free(&idx);
    return found;
}

static bool hfs_sig_at(const uint8_t *d, size_t len, size_t off)
{
    /* 'BD' = HFS, 'H+' = HFS+, 'HX' = HFSX, 0xD2D7 = MFS (hfs.c reads them all) */
    if (len < off + 1024 + 2)
        return false;
    uint16_t sig = be16(d + off + 1024);
    return sig == 0x4244 || sig == 0x482B || sig == 0x4858 || sig == 0xD2D7;
}

static bool apm_at(const uint8_t *d, size_t len)
{
    if (len < 1024 || be16(d + 512) != 0x504D /* 'PM' */)
        return false;
    /* Some CD images (CD7 4.0) have a zeroed driver descriptor block; the
     * map's own first entry still names itself. */
    return be16(d) == 0x4552 /* 'ER' */ || !strncmp((const char *)d + 512 + 48, "Apple_partition_map", 32);
}

static bool gpt_at(const uint8_t *d, size_t len)
{
    return len >= 1024 && !memcmp(d + 512, "EFI PART", 8);
}

bool diskimage_udif_trailer(const uint8_t *d, size_t n)
{
    return n >= 512 && !memcmp(d + n - 512, "koly", 4) && be32(d + n - 512 + 8) == 512;
}

/* DART's header: the compression (0 fast, 1 best, 2 none), the disk's
 * kind (1 Mac, 2 Lisa, 3 Apple II, 0x10 Mac 1440K, 0x11 and 0x12 MS-DOS
 * 720K and 1440K), its size in K, and each 20K block's stored length (in
 * words for fast compression, -1 for a block stored whole), 40 of them for
 * disks up to 800K and 72 above.  Each block is 40 sectors and their tags. */
enum { DART_BLOCK = 20960, DART_BLOCK_DATA = 20480 };

typedef struct {
    unsigned comp, kind, kbytes, blocks, header;
} dart_info;

/* head: the file's first bytes (148 or more, or all of it); n: its length. */
static bool dart_parse(const uint8_t *d, size_t headlen, uint64_t n, bool typed, dart_info *out)
{
    if (headlen < 84 || n < 84 || d[0] > 2)
        return false;
    unsigned kind = d[1], kb = be16(d + 2);
    if (!(kind == 1 || kind == 2 || kind == 3 || kind == 0x10 || kind == 0x11 || kind == 0x12))
        return false;
    if (!(kb == 400 || kb == 800 || kb == 720 || kb == 1440) && !(typed && kb && kb <= 1440 && kb % 20 == 0))
        return false;
    out->comp = d[0];
    out->kind = kind;
    out->kbytes = kb;
    out->header = kb * 2 > 1600 ? 4 + 72 * 2 : 4 + 40 * 2;
    out->blocks = (kb + 19) / 20;
    if (headlen < out->header || n < out->header)
        return false;
    /* The blocks' lengths must add up to the file. */
    uint64_t sum = out->header;
    for (unsigned i = 0; i < out->blocks; i++) {
        uint16_t l = be16(d + 4 + 2 * i);
        if (l == 0)
            break;
        sum += l == 0xFFFF ? DART_BLOCK : out->comp == 0 ? (uint64_t)l * 2 : l;
    }
    return typed ? sum <= n : sum <= n && n - sum < 512;
}

bool diskimage_dart_header(const uint8_t *head, size_t headlen, uint64_t filelen, bool typed)
{
    dart_info di;
    return dart_parse(head, headlen, filelen, typed, &di);
}

/* Disk Copy 5's compressed image ('dCmp'): Disk Copy 4.2's header, its
 * private word 0x0101, then the data's packed length (these 4 bytes
 * counted) and the packed data, then the tags'. */
static bool dc5_at(const uint8_t *d, size_t n)
{
    if (n < 88 || d[0] > 63 || be16(d + 82) != 0x0101)
        return false;
    uint32_t size = be32(d + 64), packed = be32(d + 84);
    return size && size % 512 == 0 && size / 512 <= DISK_MAX_SECTORS && packed >= 4 && packed <= n - 84;
}

bool diskimage_plain_volume(const uint8_t *d, size_t n, size_t *off, size_t *len)
{
    dart_info di;
    if (diskimage_udif_trailer(d, n) || dart_parse(d, n, n, false, &di) || dc5_at(d, n))
        return false;
    if (n >= 84 && d[0] <= 63 && be16(d + 82) == 0x0100 && be32(d + 64) && (size_t)be32(d + 64) + 84 <= n)
        return false; /* Disk Copy 4.2: the tags are after the data */
    return diskimage_locate_raw(d, n, off, len);
}

disk_kind diskimage_detect(const mac_file *f)
{
    size_t blen;
    if (find_resource(f, 0x6263656D /* 'bcem' */, &blen))
        return DISK_NDIF;
    const uint8_t *d = f->data;
    size_t n = f->data_len;
    if (diskimage_udif_trailer(d, n))
        return DISK_UDIF;
    bool dc42 = n >= 84 && d[0] <= 63 && be16(d + 82) == 0x0100 && be32(d + 64) && (size_t)be32(d + 64) + 84 <= n;
    /* A Disk Copy 4.2 image's sizes add up to its length.  A DART image's
     * header can pass the looser test (its block lengths where the sizes
     * and private word are), so its own lengths, adding up, come next. */
    if (dc42 && (uint64_t)be32(d + 64) + be32(d + 68) + 84 == n)
        return DISK_DC42;
    uint32_t type = mac_file_type(f), creator = mac_file_creator(f);
    if (dc5_at(d, n))
        return DISK_DC5;
    dart_info di;
    if (dart_parse(d, n, n, type == 0x444D6466 /* 'DMdf' */ || creator == 0x44415254 /* 'DART' */, &di))
        return DISK_DART;
    if (dc42)
        return DISK_DC42;
    size_t off, len;
    if (apm_at(d, n) || diskimage_locate_raw(d, n, &off, &len))
        return DISK_RAW;
    return DISK_NONE;
}

/* ---------------------------------------------------------------------- */
/* Decoding */

/* One stored block of a DART image (or an NDIF chunk in DART's codecs)
 * into its 20960 bytes: sectors, then tags. */
static bool dart_block(unsigned comp, const uint8_t *in, size_t len, uint8_t *out, size_t outlen)
{
    long got;
    switch (comp) {
    case 0: got = dart_rle_decompress(in, len, out, outlen); break;
    case 1: got = dart_lzh_decompress(in, len, out, outlen); break;
    default:
        memcpy(out, in, len < outlen ? len : outlen);
        got = (long)outlen;
        break;
    }
    return got >= 0;
}

static bool decode_dart(const mac_file *f, uint8_t **vol, size_t *len, char *err, size_t errlen)
{
    dart_info di;
    uint32_t type = mac_file_type(f), creator = mac_file_creator(f);
    if (!dart_parse(f->data, f->data_len, f->data_len, type == 0x444D6466 || creator == 0x44415254, &di)) {
        snprintf(err, errlen, "DART image with a damaged header");
        return false;
    }
    size_t total = (size_t)di.kbytes * 1024;
    uint8_t *out = bb_calloc(1, total ? total : 1, BB_BYTES);
    uint8_t *block = bb_malloc(DART_BLOCK, BB_BYTES);
    if (!out || !block) {
        bb_free(out);
        bb_free(block);
        snprintf(err, errlen, "out of memory");
        return false;
    }
    size_t at = di.header;
    for (unsigned i = 0; i < di.blocks; i++) {
        uint16_t l = be16(f->data + 4 + 2 * i);
        if (l == 0)
            break;
        unsigned comp = l == 0xFFFF ? 2 : di.comp;
        size_t stored = l == 0xFFFF ? DART_BLOCK : di.comp == 0 ? (size_t)l * 2 : l;
        memset(block, 0, DART_BLOCK);
        if (at + stored > f->data_len || !dart_block(comp, f->data + at, stored, block, DART_BLOCK)) {
            snprintf(err, errlen, "DART block %u is damaged", i);
            bb_free(out);
            bb_free(block);
            return false;
        }
        size_t dst = (size_t)i * DART_BLOCK_DATA;
        if (dst < total)
            memcpy(out + dst, block, total - dst < DART_BLOCK_DATA ? total - dst : DART_BLOCK_DATA);
        at += stored;
    }
    bb_free(block);
    *vol = out;
    *len = total;
    return true;
}

/* An NDIF chunk's bytes into dst (want long). */
static bool ndif_chunk(uint8_t type, const uint8_t *in, size_t clen, uint8_t *dst, size_t want, char *err,
                       size_t errlen, uint32_t i)
{
    switch (type) {
    case 0x00: /* zero-filled */
    case 0x01:
        return true;
    case 0x02: /* stored */
        memcpy(dst, in, clen < want ? clen : want);
        return true;
    case 0x80: /* KenCode */
        if (kencode_decompress(in, clen, dst, want) < 0) {
            snprintf(err, errlen, "NDIF chunk %u: damaged KenCode data", i);
            return false;
        }
        return true;
    case 0x81: /* DART's codecs, as Disk Copy's driver uses them for DART images */
    case 0x82: {
        size_t room = want > DART_BLOCK ? want : DART_BLOCK;
        uint8_t *tmp = bb_calloc(1, room, BB_BYTES);
        if (!tmp || !dart_block(type == 0x81 ? 0 : 1, in, clen, tmp, room)) {
            bb_free(tmp);
            snprintf(err, errlen, "NDIF chunk %u: damaged DART data", i);
            return false;
        }
        memcpy(dst, tmp, want);
        bb_free(tmp);
        return true;
    }
    case 0x83: /* ADC */
        if (adc_decompress(in, clen, dst, want) < 0) {
            snprintf(err, errlen, "NDIF chunk %u: damaged ADC data", i);
            return false;
        }
        return true;
    case 0xE0: /* ShrinkWrap 3's LZS221 ('Dcmp' 224) */
        if (lzs_decompress(in, clen, dst, want) != (long)want) {
            snprintf(err, errlen, "NDIF chunk %u: damaged LZS data", i);
            return false;
        }
        return true;
    case 0xF0: /* ShrinkWrap 3's StuffIt V2 ('Dcmp' 240) */
        if (sitv2_decompress(in, clen, dst, want) != (long)want) {
            snprintf(err, errlen, "NDIF chunk %u: damaged StuffIt V2 data", i);
            return false;
        }
        return true;
    default:
        /* Disk Copy and ShrinkWrap take a chunk type they don't know to the
         * 'Dcmp' resource of that ID, which an image may carry itself. */
        snprintf(err, errlen, "NDIF chunk type 0x%02X ('Dcmp' %u) is not supported", type, type);
        return false;
    }
}

/* How ShrinkWrap's 'RSA Crypt' lays its RC4 keystream over the chunk data.
 * The scheme (a 40-bit key = the first five bytes of MD5(password), RC4 over
 * each chunk's stored/compressed bytes) is confirmed; whether the keystream
 * runs on across the chunks or restarts for each is not, so decode tries
 * both and keeps the one whose volume opens (ndif_framings). */
#define NDIF_FRAMING_RUN 1   /* one keystream, chunk by chunk in map order */
#define NDIF_FRAMING_CHUNK 2 /* the keystream restarts for each chunk */
static const int ndif_framings[] = { NDIF_FRAMING_RUN, NDIF_FRAMING_CHUNK };

/* key is NULL for a plain image, else the five-byte RC4 key; framing says how
 * to lay the keystream when it isn't NULL. */
static bool decode_ndif(const mac_file *f, const uint8_t *key, int framing, uint8_t **vol, size_t *len, char *err,
                        size_t errlen)
{
    size_t blen;
    const uint8_t *b = find_resource(f, 0x6263656D, &blen);
    if (!b || blen < 0x80) {
        snprintf(err, errlen, "NDIF image without a usable 'bcem' resource");
        return false;
    }
    uint32_t sectors = be32(b + 0x44);
    uint32_t nchunks = be32(b + 0x7C);
    if (be32(b + 0x74) && !key) { /* ShrinkWrap's 'RSA Crypt' ('Dcmp' 513) */
        snprintf(err, errlen, "the NDIF image is encrypted (give its ShrinkWrap password with --password,"
                              " or search its 40-bit key with --brute-force)");
        return false;
    }
    bool encrypted = be32(b + 0x74) != 0;
    if ((size_t)0x80 + (size_t)nchunks * 12 > blen || sectors == 0 || sectors > (1u << 23)) {
        snprintf(err, errlen, "NDIF chunk table out of range");
        return false;
    }
    size_t total = (size_t)sectors * 512;
    uint8_t *out = bb_calloc(1, total, BB_BYTES);
    if (!out) {
        snprintf(err, errlen, "out of memory");
        return false;
    }
    rc4_state run;
    if (encrypted && framing == NDIF_FRAMING_RUN)
        rc4_init(&run, key, 5);
    uint8_t *dbuf = NULL; /* a chunk's bytes, decrypted */
    size_t dcap = 0;
    for (uint32_t i = 0; i < nchunks; i++) {
        const uint8_t *e = b + 0x80 + i * 12;
        uint32_t start = be32(e) >> 8;
        uint8_t type = e[3];
        uint32_t off = be32(e + 4), clen = be32(e + 8);
        if (type == 0xFF)
            break;
        uint32_t next = i + 1 < nchunks ? be32(e + 12) >> 8 : sectors;
        if (next < start || next > sectors || (uint64_t)off + clen > f->data_len) {
            snprintf(err, errlen, "NDIF chunk %u out of range", i);
            bb_free(dbuf);
            bb_free(out);
            return false;
        }
        const uint8_t *src = f->data + off;
        if (encrypted && clen > 0) {
            if (clen > dcap) {
                uint8_t *n = bb_realloc(dbuf, clen, BB_BYTES);
                if (!n) {
                    snprintf(err, errlen, "out of memory");
                    bb_free(dbuf);
                    bb_free(out);
                    return false;
                }
                dbuf = n;
                dcap = clen;
            }
            memcpy(dbuf, f->data + off, clen);
            if (framing == NDIF_FRAMING_RUN) {
                rc4_crypt(&run, dbuf, clen);
            } else {
                rc4_state pc;
                rc4_init(&pc, key, 5);
                rc4_crypt(&pc, dbuf, clen);
            }
            src = dbuf;
        }
        size_t want = (size_t)(next - start) * 512;
        if (!ndif_chunk(type, src, clen, out + (size_t)start * 512, want, err, errlen, i)) {
            bb_free(dbuf);
            bb_free(out);
            return false;
        }
    }
    bb_free(dbuf);
    *vol = out;
    *len = total;
    return true;
}

/* ---- UDIF (.dmg) ---- */

static int b64(int c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

/* Base64 text (whitespace anywhere) into out, which is at least
 * len * 3 / 4 long; returns the bytes made. */
static size_t base64_decode(const char *s, size_t len, uint8_t *out)
{
    uint32_t acc = 0;
    int bits = 0;
    size_t o = 0;
    for (size_t i = 0; i < len; i++) {
        int v = b64((unsigned char)s[i]);
        if (v < 0)
            continue;
        acc = acc << 6 | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out[o++] = (uint8_t)(acc >> bits);
        }
    }
    return o;
}

static const char *find_text(const char *s, const char *end, const char *what)
{
    size_t n = strlen(what);
    for (; s + n <= end; s++)
        if (*s == *what && !memcmp(s, what, n))
            return s;
    return NULL;
}

/* Each 'mish' block table of an image: the plist's (its resource-fork
 * dictionary's blkx entries, as base64 <data>), or a resource fork's own
 * 'blkx' resources: the one the trailer places in the data fork (images of
 * Disk Copy 6.3.3's and OS X 10.0's time), else the file's. */
typedef bool (*mish_fn)(void *ctx, const uint8_t *m, size_t len);

static bool each_mish(const mac_file *f, const uint8_t *koly, mish_fn fn, void *ctx, int *count)
{
    uint64_t xml_off = be64(koly + 216), xml_len = be64(koly + 224);
    uint64_t rsrc_off = be64(koly + 40), rsrc_len = be64(koly + 48);
    *count = 0;
    if (xml_len && xml_off <= f->data_len && xml_len <= f->data_len - xml_off) {
        const char *s = (const char *)f->data + xml_off, *end = s + xml_len;
        const char *blkx = find_text(s, end, "<key>blkx</key>");
        const char *stop = blkx ? find_text(blkx, end, "</array>") : NULL;
        for (const char *p = blkx; p && p < (stop ? stop : end);) {
            const char *a = find_text(p, end, "<data>");
            if (!a || (stop && a > stop))
                break;
            a += 6;
            const char *z = find_text(a, end, "</data>");
            if (!z)
                break;
            size_t room = (size_t)(z - a) / 4 * 3 + 3;
            uint8_t *m = bb_malloc(room, BB_BYTES);
            if (!m)
                return false;
            size_t got = base64_decode(a, (size_t)(z - a), m);
            bool ok = true;
            if (got >= 204 && !memcmp(m, "mish", 4)) {
                ok = fn(ctx, m, got);
                ++*count;
            }
            bb_free(m);
            if (!ok)
                return false;
            p = z + 7;
        }
        return true;
    }
    const uint8_t *fork = f->rsrc;
    size_t fork_len = f->rsrc_len;
    if (rsrc_len && rsrc_off <= f->data_len - 512 && rsrc_len <= f->data_len - 512 - rsrc_off) {
        fork = f->data + rsrc_off;
        fork_len = (size_t)rsrc_len;
    }
    rsrc_index idx;
    char err[64];
    if (!fork_len || !rsrc_parse(fork, fork_len, &idx, err, sizeof err))
        return true;
    bool ok = true;
    for (size_t i = 0; ok && i < idx.count; i++) {
        if (idx.entries[i].type != 0x626C6B78 /* 'blkx' */)
            continue;
        const uint8_t *m = rsrc_data(fork, &idx, &idx.entries[i]);
        size_t n = idx.entries[i].data_len;
        if (m && n >= 204 && !memcmp(m, "mish", 4)) {
            ok = fn(ctx, m, n);
            ++*count;
        }
    }
    rsrc_index_free(&idx);
    return ok;
}

typedef struct {
    const mac_file *f;
    uint64_t data_off;   /* the koly's data fork offset */
    uint64_t sectors;    /* the disk's */
    uint8_t *out;
    char *err;
    size_t errlen;
} udif_ctx;

static bool udif_extent(void *raw, const uint8_t *m, size_t len)
{
    udif_ctx *c = raw;
    uint64_t sectors = be64(m + 16);
    uint64_t end = be64(m + 8) + sectors;
    if (end > c->sectors)
        c->sectors = end;
    return true;
}

static const char *udif_codec_name(uint32_t type)
{
    switch (type) {
    case 0x80000005: return "zlib";
    case 0x80000006: return "bzip2 (libbz2)";
    case 0x80000007: return "LZFSE (liblzfse)";
    case 0x80000008: return "LZMA (liblzma)";
    default: return "?";
    }
}

static bool udif_blocks(void *raw, const uint8_t *m, size_t len)
{
    udif_ctx *c = raw;
    uint64_t first = be64(m + 8);
    uint64_t pack = be64(m + 24); /* the table's data offset */
    uint32_t count = be32(m + 200);
    if ((uint64_t)count * 40 > len - 204) {
        snprintf(c->err, c->errlen, "UDIF block table out of range");
        return false;
    }
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *e = m + 204 + (size_t)i * 40;
        uint32_t type = be32(e);
        uint64_t sector = first + be64(e + 8), nsec = be64(e + 16);
        uint64_t off = c->data_off + pack + be64(e + 24), clen = be64(e + 32);
        if (type == 0xFFFFFFFF)
            break;
        if (type == 0x7FFFFFFE || type == 0 || type == 2 || nsec == 0) /* comment, zeros, nothing stored */
            continue;
        if (sector > c->sectors || nsec > c->sectors - sector || off > c->f->data_len || clen > c->f->data_len - off) {
            snprintf(c->err, c->errlen, "UDIF chunk %u out of range", i);
            return false;
        }
        uint8_t *dst = c->out + sector * 512;
        size_t want = (size_t)nsec * 512;
        const uint8_t *in = c->f->data + off;
        long got;
        switch (type) {
        case 1: /* stored */
            memcpy(dst, in, clen < want ? clen : want);
            continue;
        case 0x80000004: got = adc_decompress(in, clen, dst, want); break;
        case 0x80000005: got = zlib_decompress(in, clen, dst, want); break;
        case 0x80000006: got = bzip2_decompress(in, clen, dst, want); break;
        case 0x80000007: got = lzfse_decompress(in, clen, dst, want); break;
        case 0x80000008: got = lzma_decompress(in, clen, dst, want); break;
        default:
            snprintf(c->err, c->errlen, "UDIF chunk type 0x%08X is not supported", type);
            return false;
        }
        if (got == DISK_CODEC_UNAVAILABLE) {
            snprintf(c->err, c->errlen, "the image is compressed with %s, which this system doesn't have",
                     udif_codec_name(type));
            return false;
        }
        if (got < 0) {
            snprintf(c->err, c->errlen, "UDIF chunk %u: damaged %s data", i,
                     type == 0x80000004 ? "ADC" : udif_codec_name(type));
            return false;
        }
    }
    return true;
}

static bool decode_udif(const mac_file *f, uint8_t **vol, size_t *len, char *err, size_t errlen)
{
    const uint8_t *k = f->data + f->data_len - 512;
    if (be32(k + 60) > 1) {
        snprintf(err, errlen, "segment %u of %u of a segmented .dmg: join the segments first", be32(k + 56),
                 be32(k + 60));
        return false;
    }
    udif_ctx c = { f, be64(k + 24), be64(k + 492), NULL, err, errlen };
    int count;
    each_mish(f, k, udif_extent, &c, &count);
    if (!count) {
        snprintf(err, errlen, "UDIF image without its block tables");
        return false;
    }
    if (c.sectors == 0 || c.sectors > DISK_MAX_SECTORS) {
        snprintf(err, errlen, "UDIF image of %llu sectors", (unsigned long long)c.sectors);
        return false;
    }
    c.out = bb_calloc(1, (size_t)c.sectors * 512, BB_BYTES);
    if (!c.out) {
        snprintf(err, errlen, "out of memory");
        return false;
    }
    if (!each_mish(f, k, udif_blocks, &c, &count)) {
        bb_free(c.out);
        return false;
    }
    *vol = c.out;
    *len = (size_t)c.sectors * 512;
    return true;
}

/* ---- Finding the volume in a disk ---- */

/* The first HFS (or HFS+/HFSX) partition of an Apple partition map. */
static bool apm_hfs(const uint8_t *d, size_t n, size_t *off, size_t *plen)
{
    uint32_t count = be32(d + 512 + 4);
    for (uint32_t i = 1; i <= count && (size_t)(i + 1) * 512 <= n; i++) {
        const uint8_t *p = d + (size_t)i * 512;
        if (be16(p) != 0x504D)
            break;
        if (!strncmp((const char *)p + 48, "Apple_HFS", 32) || !strncmp((const char *)p + 48, "Apple_HFSX", 32)) {
            *off = (size_t)be32(p + 8) * 512;
            *plen = (size_t)be32(p + 12) * 512;
            return *off < n;
        }
    }
    return false;
}

/* The first HFS+ partition of a GUID partition table (a later .dmg's). */
static bool gpt_hfs(const uint8_t *d, size_t n, size_t *off, size_t *plen)
{
    static const uint8_t hfs_guid[16] = { 0x00, 0x53, 0x46, 0x48, 0x00, 0x00, 0xAA, 0x11,
                                          0xAA, 0x11, 0x00, 0x30, 0x65, 0x43, 0xEC, 0xAC };
    const uint8_t *h = d + 512;
    uint64_t table = le64(h + 72);
    uint32_t count = le32(h + 80), size = le32(h + 84);
    if (size < 128 || size > 4096 || count > 1024 || table > n / 512)
        return false;
    for (uint32_t i = 0; i < count; i++) {
        uint64_t at = table * 512 + (uint64_t)i * size;
        if (at + 128 > n)
            break;
        const uint8_t *e = d + at;
        if (!memcmp(e, hfs_guid, 16)) {
            uint64_t first = le64(e + 32), last = le64(e + 40);
            if (first > n / 512 || last < first)
                return false;
            *off = (size_t)first * 512;
            *plen = (size_t)(last - first + 1) * 512;
            return true;
        }
    }
    return false;
}

/* An HFS master directory block (or HFS+ header) that looks like one,
 * for finding a volume where it isn't expected. */
static bool sane_volume_at(const uint8_t *d, size_t n, size_t off)
{
    if (!hfs_sig_at(d, n, off))
        return false;
    const uint8_t *m = d + off + 1024;
    switch (be16(m)) {
    case 0x4244: { /* HFS: allocation blocks of a multiple of 512, a name */
        uint32_t ab = be32(m + 20);
        return ab && ab % 512 == 0 && be16(m + 18) && m[36] >= 1 && m[36] <= 27;
    }
    case 0xD2D7: /* MFS */
        return be32(m + 20) && be32(m + 20) % 512 == 0 && m[36] >= 1 && m[36] <= 27;
    default: { /* HFS+: version 4 or 5, a power-of-two block size */
        uint32_t bs = be32(m + 40);
        return (be16(m + 2) == 4 || be16(m + 2) == 5) && bs >= 512 && !(bs & (bs - 1));
    }
    }
}

bool diskimage_locate_raw(const uint8_t *d, size_t n, size_t *off, size_t *len)
{
    *off = 0;
    *len = n;
    if (hfs_sig_at(d, n, 0))
        return true;
    if (apm_at(d, n) && apm_hfs(d, n, off, len)) {
        if (*off + *len > n)
            *len = n - *off;
        return true;
    }
    if (gpt_at(d, n) && gpt_hfs(d, n, off, len)) {
        if (*off + *len > n)
            *len = n - *off;
        return true;
    }
    /* A volume behind something else: a header of 84 (Disk Copy 4.2's,
     * damaged) or 128 bytes (MacBinary's), or a few sectors in. */
    static const size_t shifts[] = { 84, 128, 512, 1024, 1536, 2048, 4096, 8192, 16384, 32768 };
    for (size_t i = 0; i < sizeof shifts / sizeof shifts[0]; i++) {
        if (sane_volume_at(d, n, shifts[i])) {
            *off = shifts[i];
            *len = n - shifts[i];
            return true;
        }
    }
    *off = 0;
    *len = n;
    return false;
}

/* ---- Segmented images ---- */

/* The parts of a set say which set they are of (an ID) and their place in
 * it.  A .dmg's: its trailer (part, count and a 16-byte ID at 56), each
 * part a 'koly' of its own, the data forks pieces of one data fork (each
 * part's own place in it at 16).  Disk Copy 6's (NDIF): a 'bcm#' 128
 * resource in each (part and count, 16-bit, and the ID), the first part
 * the image with its 'bcem', the others type 'dseg', the data forks
 * joined in order.  Parts are found by what they say, in the folder of
 * the first, whatever their names (hdiutil's "Name.002.dmgpart", Disk
 * Copy's own). */
typedef struct {
    bool udif;
    uint32_t num, count;
    uint8_t id[16];
} seg_info;

enum { SEG_MAX = 999 };

static bool seg_of_udif(const uint8_t *koly, seg_info *s)
{
    if (memcmp(koly, "koly", 4) || be32(koly + 60) < 2)
        return false;
    s->udif = true;
    s->num = be32(koly + 56);
    s->count = be32(koly + 60);
    memcpy(s->id, koly + 64, 16);
    return true;
}

static bool seg_of_ndif(const mac_file *f, seg_info *s)
{
    size_t len;
    const uint8_t *b = find_resource(f, 0x62636D23 /* 'bcm#' */, &len);
    if (!b || len < 20 || be16(b + 2) < 2)
        return false;
    s->udif = false;
    s->num = be16(b);
    s->count = be16(b + 2);
    memcpy(s->id, b + 4, 16);
    return true;
}

static bool seg_of(const mac_file *f, seg_info *s)
{
    if (diskimage_udif_trailer(f->data, f->data_len))
        return seg_of_udif(f->data + f->data_len - 512, s);
    return seg_of_ndif(f, s);
}

/* What another file in the folder is, read no more than it takes. */
static bool seg_probe(const char *path, bool udif, seg_info *s)
{
    if (udif) {
        uint8_t k[512];
        FILE *fp = fopen(path, "rb");
        if (!fp)
            return false;
        bool ok = !fseek(fp, -512, SEEK_END) && fread(k, 1, 512, fp) == 512;
        fclose(fp);
        return ok && be32(k + 8) == 512 && seg_of_udif(k, s);
    }
    mac_file m;
    if (!appledouble_read_meta(path, &m))
        return false;
    bool ok = seg_of_ndif(&m, s);
    mac_file_free(&m);
    return ok;
}

/* The paths are the host's (the caller frees them with
 * diskimage_segments_free), never a program's state. */
static char *host_strdup(const char *s, size_t n)
{
    char *p = bb_host_malloc(n + 1);
    if (p) {
        memcpy(p, s, n);
        p[n] = 0;
    }
    return p;
}

static const char *base_name(const char *path)
{
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

void diskimage_segments_free(char **paths, uint32_t count)
{
    if (!paths)
        return;
    for (uint32_t i = 0; i < count; i++)
        bb_host_free(paths[i]);
    bb_host_free(paths);
}

static int find_segments(const char *path, seg_info me, char ***paths, uint32_t *num, uint32_t *count, char *err,
                         size_t errlen)
{
    if (me.num < 1 || me.num > me.count || me.count > SEG_MAX) {
        snprintf(err, errlen, "a segmented image's part with damaged segment numbers (%u of %u)", me.num, me.count);
        return -1;
    }
    char **found = bb_host_calloc(me.count, sizeof *found);
    if (!found) {
        snprintf(err, errlen, "out of memory");
        return -1;
    }
    found[me.num - 1] = host_strdup(path, strlen(path));
    const char *slash = strrchr(path, '/');
    size_t dirlen = slash ? (size_t)(slash - path) : 1;
    char *dir = slash ? host_strdup(path, dirlen ? dirlen : 1) : host_strdup(".", 1);
    DIR *d = dir ? opendir(dir) : NULL;
    struct dirent *de;
    while (d && (de = readdir(d))) {
        if (de->d_name[0] == '.')
            continue; /* ., .., sidecars and the library's own */
        size_t n = strlen(dir) + strlen(de->d_name) + 2;
        char *other = bb_host_malloc(n);
        if (!other)
            break;
        snprintf(other, n, "%s/%s", dir, de->d_name);
        struct stat st;
        seg_info s;
        if (strcmp(base_name(other), base_name(path)) && !stat(other, &st) && S_ISREG(st.st_mode) &&
            seg_probe(other, me.udif, &s) && s.count == me.count && !memcmp(s.id, me.id, 16) && s.num >= 1 &&
            s.num <= me.count && !found[s.num - 1]) {
            found[s.num - 1] = other;
            other = NULL;
        }
        bb_host_free(other);
    }
    if (d)
        closedir(d);
    bb_host_free(dir);
    /* The parts that are not there, named by number. */
    char missing[160] = "";
    uint32_t lost = 0;
    for (uint32_t i = 0; i < me.count; i++) {
        if (found[i])
            continue;
        size_t at = strlen(missing);
        if (lost < 12 && at < sizeof missing - 16)
            snprintf(missing + at, sizeof missing - at, "%s%u", lost ? ", " : "", i + 1);
        lost++;
    }
    if (lost) {
        snprintf(err, errlen, "a segmented image in %u parts, part%s %s%s missing (the parts are looked for beside %s)",
                 me.count, lost > 1 ? "s" : "", missing, lost > 12 ? "..." : "", base_name(path));
        diskimage_segments_free(found, me.count);
        return -1;
    }
    *paths = found;
    *num = me.num;
    *count = me.count;
    return 1;
}

int diskimage_segments(const char *path, const mac_file *f, char ***paths, uint32_t *num, uint32_t *count,
                       char *err, size_t errlen)
{
    seg_info me;
    *paths = NULL;
    *num = *count = 0;
    if (err && errlen)
        err[0] = 0;
    return seg_of(f, &me) ? find_segments(path, me, paths, num, count, err, errlen) : 0;
}

int diskimage_segment_paths(const char *path, char ***paths, uint32_t *num, uint32_t *count, char *err,
                            size_t errlen)
{
    seg_info me;
    *paths = NULL;
    *num = *count = 0;
    if (err && errlen)
        err[0] = 0;
    if (!seg_probe(path, true, &me) && !seg_probe(path, false, &me))
        return 0;
    return find_segments(path, me, paths, num, count, err, errlen);
}

/* The parts' data forks as one, in f (whose data is part 1's). */
static bool join_udif(mac_file *f, char **paths, uint32_t count, char *err, size_t errlen)
{
    const uint8_t *k0 = f->data + f->data_len - 512;
    uint64_t total = 0;
    uint64_t xml_off = be64(k0 + 216), xml_len = be64(k0 + 224);
    uint64_t rsrc_off = be64(k0 + 40), rsrc_len = be64(k0 + 48);
    if (xml_off > f->data_len || xml_len > f->data_len - xml_off)
        xml_len = 0;
    if (rsrc_off > f->data_len || rsrc_len > f->data_len - rsrc_off)
        rsrc_len = 0;
    mac_file *parts = bb_host_calloc(count, sizeof *parts);
    if (!parts) {
        snprintf(err, errlen, "out of memory");
        return false;
    }
    bool ok = true;
    for (uint32_t i = 0; ok && i < count; i++) {
        char e[128];
        if (i == 0) {
            parts[0].data = f->data, parts[0].data_len = f->data_len;
        } else if (!appledouble_read(paths[i], &parts[i], e, sizeof e) ||
                   !diskimage_udif_trailer(parts[i].data, parts[i].data_len)) {
            snprintf(err, errlen, "part %u of the segmented image (%s) can't be read", i + 1, base_name(paths[i]));
            ok = false;
            break;
        }
        const uint8_t *k = parts[i].data + parts[i].data_len - 512;
        uint64_t at = be64(k + 16), off = be64(k + 24), len = be64(k + 32);
        if (off > parts[i].data_len - 512 || len > parts[i].data_len - 512 - off || at + len > DISK_MAX_SECTORS * 512) {
            snprintf(err, errlen, "part %u of the segmented image (%s) is damaged", i + 1, base_name(paths[i]));
            ok = false;
        } else if (at + len > total) {
            total = at + len;
        }
    }
    uint8_t *joined = ok ? bb_calloc(1, (size_t)(total + xml_len + rsrc_len + 512), BB_BYTES) : NULL;
    if (ok && !joined) {
        snprintf(err, errlen, "out of memory");
        ok = false;
    }
    if (ok) {
        for (uint32_t i = 0; i < count; i++) {
            const uint8_t *k = parts[i].data + parts[i].data_len - 512;
            memcpy(joined + be64(k + 16), parts[i].data + be64(k + 24), (size_t)be64(k + 32));
        }
        /* Part 1's tables after the data, and its trailer as one whole
         * image's: one part, the data at 0. */
        uint8_t *p = joined + total;
        memcpy(p, f->data + xml_off, (size_t)xml_len);
        memcpy(p + xml_len, f->data + rsrc_off, (size_t)rsrc_len);
        uint8_t *k = joined + total + xml_len + rsrc_len;
        memcpy(k, k0, 512);
        for (int b = 0; b < 8; b++) {
            k[16 + b] = 0;
            k[24 + b] = 0;
            k[32 + b] = (uint8_t)(total >> (56 - 8 * b));
            k[40 + b] = (uint8_t)((rsrc_len ? total + xml_len : 0) >> (56 - 8 * b));
            k[216 + b] = (uint8_t)((xml_len ? total : 0) >> (56 - 8 * b));
        }
        memset(k + 56, 0, 8);
        k[59] = 1;
        k[63] = 1;
    }
    for (uint32_t i = 1; i < count; i++)
        mac_file_free(&parts[i]);
    bb_host_free(parts);
    if (!ok)
        return false;
    bb_free(f->data);
    f->data = joined;
    f->data_len = (size_t)(total + xml_len + rsrc_len + 512);
    return true;
}

static bool join_ndif(mac_file *f, char **paths, uint32_t count, char *err, size_t errlen)
{
    size_t total = f->data_len;
    uint8_t *joined = NULL;
    for (uint32_t i = 1; i < count; i++) {
        uint8_t *buf;
        size_t len;
        if (!read_file(paths[i], &buf, &len)) {
            snprintf(err, errlen, "part %u of the segmented image (%s) can't be read", i + 1, base_name(paths[i]));
            bb_free(joined);
            return false;
        }
        uint8_t *grown = total + len > total ? bb_malloc(total + len ? total + len : 1, BB_BYTES) : NULL;
        if (!grown) {
            bb_free(buf);
            bb_free(joined);
            snprintf(err, errlen, "out of memory");
            return false;
        }
        memcpy(grown, joined ? joined : f->data, total);
        memcpy(grown + total, buf, len);
        bb_free(buf);
        bb_free(joined);
        joined = grown;
        total += len;
    }
    if (joined) {
        bb_free(f->data);
        f->data = joined;
        f->data_len = total;
    }
    return true;
}

int diskimage_join_segments(const char *path, mac_file *f, char *err, size_t errlen)
{
    char **paths;
    uint32_t num, count;
    int got = diskimage_segments(path, f, &paths, &num, &count, err, errlen);
    if (got <= 0)
        return got;
    int result = 1;
    if (num != 1) {
        snprintf(err, errlen, "part %u of %u of a segmented image, read with its first part (%s)", num, count,
                 base_name(paths[0]));
        result = 2;
    } else if (!(diskimage_udif_trailer(f->data, f->data_len) ? join_udif : join_ndif)(f, paths, count, err,
                                                                                         errlen)) {
        result = -1;
    }
    diskimage_segments_free(paths, count);
    return result;
}

bool diskimage_is_ndif(const char *path)
{
    mac_file f;
    if (!appledouble_read_meta(path, &f))
        return false;
    size_t n;
    bool ndif = find_resource(&f, 0x6263656D /* 'bcem' */, &n) != NULL;
    mac_file_free(&f);
    return ndif;
}

/* A decoded disk's volume moved to the front of its buffer, if it is
 * behind a partition map or elsewhere. */
static void volume_to_front(uint8_t **vol, size_t *len)
{
    size_t off, plen;
    if (diskimage_locate_raw(*vol, *len, &off, &plen) && off) {
        memmove(*vol, *vol + off, plen);
        *len = plen;
    }
}

bool diskimage_decode(const mac_file *f, uint8_t **vol, size_t *len, char *err, size_t errlen)
{
    const uint8_t *d = f->data;
    size_t n = f->data_len, off = 0, plen = n;
    switch (diskimage_detect(f)) {
    case DISK_NDIF:
        if (!decode_ndif(f, NULL, 0, vol, len, err, errlen))
            return false;
        volume_to_front(vol, len);
        return true;
    case DISK_UDIF:
        if (!decode_udif(f, vol, len, err, errlen))
            return false;
        volume_to_front(vol, len);
        return true;
    case DISK_DART:
        if (!decode_dart(f, vol, len, err, errlen))
            return false;
        volume_to_front(vol, len);
        return true;
    case DISK_DC5: {
        size_t size = be32(d + 64), packed = be32(d + 84) - 4;
        uint8_t *out = bb_malloc(size, BB_BYTES);
        if (!out) {
            snprintf(err, errlen, "out of memory");
            return false;
        }
        if (dc5_decompress(d + 88, packed, out, size) != (long)size) {
            bb_free(out);
            snprintf(err, errlen, "Disk Copy 5 image with damaged data");
            return false;
        }
        *vol = out;
        *len = size;
        volume_to_front(vol, len);
        return true;
    }
    case DISK_DC42:
        off = 84;
        plen = be32(d + 64);
        if (!hfs_sig_at(d, n, off)) { /* a volume further in */
            size_t at, l;
            if (diskimage_locate_raw(d + 84, plen <= n - 84 ? plen : n - 84, &at, &l)) {
                off += at;
                plen = l;
            }
        }
        break;
    case DISK_RAW:
        if (!diskimage_locate_raw(d, n, &off, &plen)) {
            snprintf(err, errlen, "partition map without an HFS partition");
            return false;
        }
        break;
    default:
        snprintf(err, errlen, "not a recognised disk image");
        return false;
    }
    if (off + plen > n)
        plen = n - off;
    *vol = bb_malloc(plen ? plen : 1, BB_BYTES);
    if (!*vol) {
        snprintf(err, errlen, "out of memory");
        return false;
    }
    memcpy(*vol, d + off, plen);
    *len = plen;
    return true;
}

/* ---------------------------------------------------------------------- */
/* ShrinkWrap "RSA Crypt" (40-bit RC4): decryption with a password, and a
 * key search for a forgotten one.  See diskimage.h for the policy. */

bool diskimage_ndif_encrypted(const mac_file *f)
{
    size_t blen;
    const uint8_t *b = find_resource(f, 0x6263656D, &blen);
    return b && blen >= 0x80 && be32(b + 0x74) != 0;
}

void diskimage_ndif_key(const char *password, uint8_t key[5])
{
    uint8_t digest[16];
    md5((const uint8_t *)password, password ? strlen(password) : 0, digest);
    memcpy(key, digest, 5); /* the 40-bit key is the first five bytes */
}

/* Whether a decoded volume opens as a Mac one: the sure test that a key (and
 * a framing) is right. */
static bool volume_opens(const uint8_t *v, size_t len)
{
    char e[64];
    hfs_volume *hv = hfs_open(v, len, e, sizeof e);
    if (hv)
        hfs_close(hv);
    return hv != NULL;
}

/* An allocation block size: a non-zero multiple of 512, not absurdly large. */
static bool alblksz_ok(uint32_t v) { return v != 0 && v % 512 == 0 && v <= 0x01000000; }
/* A block size that is a power of two, 512 or more (HFS+). */
static bool pow2_block(uint32_t v) { return v >= 512 && v <= 0x00100000 && (v & (v - 1)) == 0; }

/* A cheap but very selective filter for a candidate key, before the full
 * decode: the volume's master directory block (volume offset 0x400),
 * decrypted, checked for an HFS, MFS or HFS+ signature and enough sane fields
 * that a wrong key almost never passes (so the full confirm stays rare over
 * the 2^40 space).  mdb[0..0x200) is the decrypted bytes at 0x400. */
static bool mdb_plausible(const uint8_t *mdb)
{
    uint16_t sig = be16(mdb);
    if (sig == 0x4244) { /* HFS: the volume bitmap is block 3, the allocation */
        uint16_t vbm = be16(mdb + 0x0E);      /* block size a multiple of 512, */
        uint32_t albksz = be32(mdb + 0x14);   /* and at least one allocation block */
        uint16_t nmalblks = be16(mdb + 0x12);
        return vbm == 3 && alblksz_ok(albksz) && nmalblks != 0;
    }
    if (sig == 0xD2D7) { /* MFS: a small directory start, a sane block size */
        uint16_t dirst = be16(mdb + 0x0E);
        uint32_t albksz = be32(mdb + 0x14);
        uint16_t nmalblks = be16(mdb + 0x12);
        return dirst >= 1 && dirst <= 64 && alblksz_ok(albksz) && nmalblks != 0;
    }
    if (sig == 0x482B || sig == 0x4858) { /* HFS+/HFSX: version 4/5, a power-of-two block */
        uint16_t version = be16(mdb + 0x02);
        uint32_t blksz = be32(mdb + 0x28);
        return (version == 4 || version == 5) && pow2_block(blksz);
    }
    return false;
}

bool diskimage_decode_key(const mac_file *f, const uint8_t *key, uint8_t **vol, size_t *len, char *err, size_t errlen)
{
    if (diskimage_detect(f) != DISK_NDIF || !key || !diskimage_ndif_encrypted(f)) {
        /* Not an encrypted NDIF image: the ordinary path (which fails for an
         * encrypted image with no key, as before). */
        if (!diskimage_decode(f, vol, len, err, errlen))
            return false;
        return true;
    }
    for (size_t k = 0; k < sizeof ndif_framings / sizeof ndif_framings[0]; k++) {
        uint8_t *v = NULL;
        size_t l = 0;
        if (decode_ndif(f, key, ndif_framings[k], &v, &l, err, errlen) && volume_opens(v, l)) {
            volume_to_front(&v, &l);
            *vol = v;
            *len = l;
            return true;
        }
        bb_free(v);
    }
    snprintf(err, errlen, "the password did not decrypt the NDIF image (wrong password, or an unsupported encryption)");
    return false;
}

/* The first encrypted chunk (map order): where its keystream starts at zero,
 * so a candidate key can be tried against the master directory block without
 * regard to the framing.  Returns false when the image has no usable 'bcem'. */
typedef struct {
    const uint8_t *data; /* f->data */
    size_t data_len;
    uint32_t off, clen;  /* the first chunk's ciphertext */
    uint8_t type;
    size_t mdb_pos;      /* keystream position of volume offset 0x400 */
    bool stored;         /* the chunk is stored (0x02): a fast byte probe works */
    size_t want;         /* the chunk's decompressed length (for the slow probe) */
} ndif_probe;

static bool ndif_find_probe(const mac_file *f, ndif_probe *p, char *err, size_t errlen)
{
    size_t blen;
    const uint8_t *b = find_resource(f, 0x6263656D, &blen);
    if (!b || blen < 0x80) {
        snprintf(err, errlen, "NDIF image without a usable 'bcem' resource");
        return false;
    }
    uint32_t sectors = be32(b + 0x44), nchunks = be32(b + 0x7C);
    if ((size_t)0x80 + (size_t)nchunks * 12 > blen || sectors == 0) {
        snprintf(err, errlen, "NDIF chunk table out of range");
        return false;
    }
    for (uint32_t i = 0; i < nchunks; i++) {
        const uint8_t *e = b + 0x80 + i * 12;
        uint32_t start = be32(e) >> 8;
        uint8_t type = e[3];
        uint32_t off = be32(e + 4), clen = be32(e + 8);
        if (type == 0xFF)
            break;
        if (clen == 0)
            continue; /* a zero-fill chunk holds no keystream */
        uint32_t next = i + 1 < nchunks ? be32(e + 12) >> 8 : sectors;
        if (next < start || (uint64_t)off + clen > f->data_len)
            break;
        /* The first chunk that carries volume offset 0x400 (the MDB). */
        size_t vstart = (size_t)start * 512, vend = (size_t)next * 512;
        if (vstart > 0x400 || vend < 0x600)
            return false; /* the MDB is not in the first encrypted chunk: no fast probe */
        p->data = f->data;
        p->data_len = f->data_len;
        p->off = off;
        p->clen = clen;
        p->type = type;
        p->want = vend - vstart;
        p->stored = (type == 0x02);
        p->mdb_pos = 0x400 - vstart; /* keystream offset within the chunk */
        return true;
    }
    snprintf(err, errlen, "the NDIF image has no encrypted data to search");
    return false;
}

/* Try one key against the probe; true if it is plausible (confirm with a
 * full decode afterwards). */
static bool ndif_probe_key(const ndif_probe *p, const uint8_t key[5])
{
    if (p->stored) {
        /* Decrypt the 0x200 bytes at the MDB and look at them directly. */
        if (p->mdb_pos + 0x200 > p->clen)
            return false;
        uint8_t mdb[0x200];
        memcpy(mdb, p->data + p->off + p->mdb_pos, 0x200);
        rc4_state st;
        rc4_init(&st, key, 5);
        rc4_skip(&st, p->mdb_pos);
        rc4_crypt(&st, mdb, 0x200);
        return mdb_plausible(mdb);
    }
    /* A compressed first chunk: decrypt it whole, decompress, read the MDB.
     * Much slower, so this path is only taken when the image needs it. */
    uint8_t *cipher = bb_malloc(p->clen, BB_BYTES);
    uint8_t *out = bb_calloc(1, p->want, BB_BYTES);
    if (!cipher || !out) {
        bb_free(cipher);
        bb_free(out);
        return false;
    }
    memcpy(cipher, p->data + p->off, p->clen);
    rc4_state st;
    rc4_init(&st, key, 5);
    rc4_crypt(&st, cipher, p->clen);
    char e[64];
    bool ok = ndif_chunk(p->type, cipher, p->clen, out, p->want, e, sizeof e, 0) && p->want >= 0x600 &&
              mdb_plausible(out + 0x400);
    bb_free(cipher);
    bb_free(out);
    return ok;
}

/* The key search, spread over threads: each tries keys counter, counter +
 * stride, counter + 2*stride ... (stride = the thread count) up to 2^40 or
 * max_keys, checking the shared cancel/found flags now and then. */
typedef struct {
    const mac_file *f; /* the image, to confirm a candidate with a full decode */
    const ndif_probe *probe;
    uint64_t start;  /* this thread's first counter */
    uint64_t stride; /* the thread count */
    uint64_t limit;  /* one past the last counter any thread tries */
    volatile sig_atomic_t *cancel;
    volatile sig_atomic_t *found;
    uint8_t *found_key; /* written under found_lock when a key is found */
    pthread_mutex_t *found_lock;
    void (*progress)(void *ctx, unsigned long long tried); /* matches diskimage_brute.progress */
    void *ctx;
    uint64_t tried; /* this thread's count, reported back */
} brute_thread;

static void counter_key(uint64_t c, uint8_t key[5])
{
    for (int i = 0; i < 5; i++)
        key[i] = (uint8_t)(c >> (8 * i));
}

static void *brute_worker(void *arg)
{
    brute_thread *t = arg;
    uint64_t local = 0;
    for (uint64_t c = t->start; c < t->limit; c += t->stride) {
        if ((local & 0x3FFFF) == 0) { /* every ~256K keys: flags and progress */
            if ((t->cancel && *t->cancel) || *t->found)
                break;
            if (t->progress)
                t->progress(t->ctx, local);
        }
        uint8_t key[5];
        counter_key(c, key);
        /* The cheap filter passes the real key and, very rarely, a wrong one.
         * Confirm with a full decode so a false positive does not stop the
         * search; only a key whose volume opens ends it. */
        if (ndif_probe_key(t->probe, key)) {
            uint8_t *v = NULL;
            size_t l = 0;
            char e[64];
            if (diskimage_decode_key(t->f, key, &v, &l, e, sizeof e)) {
                bb_free(v);
                pthread_mutex_lock(t->found_lock);
                if (!*t->found) {
                    memcpy(t->found_key, key, 5);
                    *t->found = 1;
                }
                pthread_mutex_unlock(t->found_lock);
                break;
            }
        }
        local++;
    }
    t->tried = local;
    return NULL;
}

/* The CPU key search over [lo, hi), spread across nthreads: true (and
 * found_key set) when a worker found and confirmed a key. */
static bool cpu_keysearch(const mac_file *f, const ndif_probe *probe, uint64_t lo, uint64_t hi, int nthreads,
                          const diskimage_brute *bp, uint8_t found_key[5])
{
    volatile sig_atomic_t found = 0;
    pthread_mutex_t found_lock = PTHREAD_MUTEX_INITIALIZER;
    pthread_t *tids = bb_calloc((size_t)nthreads, sizeof(pthread_t), BB_BYTES);
    brute_thread *th = bb_calloc((size_t)nthreads, sizeof(brute_thread), BB_BYTES);
    if (!tids || !th) {
        bb_free(tids);
        bb_free(th);
        return false;
    }
    for (int i = 0; i < nthreads; i++) {
        th[i] = (brute_thread){ .f = f,
                                .probe = probe,
                                .start = lo + (uint64_t)i,
                                .stride = (uint64_t)nthreads,
                                .limit = hi,
                                .cancel = bp->cancel,
                                .found = &found,
                                .found_key = found_key,
                                .found_lock = &found_lock,
                                .progress = bp->progress,
                                .ctx = bp->ctx };
        if (pthread_create(&tids[i], NULL, brute_worker, &th[i]) != 0) {
            brute_worker(&th[i]); /* run this slice on the calling thread */
            tids[i] = 0;
        }
    }
    for (int i = 0; i < nthreads; i++)
        if (tids[i])
            pthread_join(tids[i], NULL);
    bb_free(tids);
    bb_free(th);
    return found != 0;
}

int diskimage_bruteforce_ndif(const mac_file *f, const diskimage_brute *bp, uint8_t key[5], uint8_t **vol, size_t *len,
                              char *err, size_t errlen)
{
    if (diskimage_detect(f) != DISK_NDIF || !diskimage_ndif_encrypted(f)) {
        snprintf(err, errlen, "not an encrypted NDIF (ShrinkWrap) image");
        return -1;
    }
    ndif_probe probe;
    if (!ndif_find_probe(f, &probe, err, errlen))
        return -1;
    int nthreads = bp->threads > 0 ? bp->threads : (int)sysconf(_SC_NPROCESSORS_ONLN);
    if (nthreads < 1)
        nthreads = 1;
    if (nthreads > 256)
        nthreads = 256;
    uint64_t space = (uint64_t)1 << 40;
    uint64_t limit = bp->max_keys && bp->max_keys < space ? bp->max_keys : space;
    uint8_t found_key[5] = { 0 };

    /* The GPU runs the cheap filter branch-free and massively parallel; the
     * CPU confirms each candidate it flags (a false positive does not stop
     * the search) and takes over if no GPU is present or one fails mid-run.
     * Only the fast stored-chunk probe has GPU code. */
    uint64_t cpu_from = 0;
    if (probe.stored && diskcrypt_gpu_available()) {
        const uint8_t *pbytes = f->data + probe.off + probe.mdb_pos;
        uint64_t batch = (uint64_t)1 << 24; /* 16M keys a dispatch */
        uint64_t done = 0;
        bool gpu_err = false;
        while (done < limit) {
            if (bp->cancel && *bp->cancel)
                return 2;
            uint64_t n = limit - done < batch ? limit - done : batch;
            uint8_t cand[16 * 5];
            int got = diskcrypt_gpu_search(pbytes, DISKCRYPT_GPU_PROBE_LEN, (uint32_t)probe.mdb_pos, done, n, cand, 16);
            if (got < 0) { /* GPU failed here: finish the rest on the CPU */
                gpu_err = true;
                cpu_from = done;
                break;
            }
            for (int c = 0; c < got; c++)
                if (diskimage_decode_key(f, cand + c * 5, vol, len, err, errlen)) {
                    memcpy(key, cand + c * 5, 5);
                    return 1;
                }
            done += n;
            if (bp->progress)
                bp->progress(bp->ctx, n);
        }
        if (!gpu_err)
            return bp->cancel && *bp->cancel ? 2 : 0;
    }

    if (cpu_keysearch(f, &probe, cpu_from, limit, nthreads, bp, found_key) &&
        diskimage_decode_key(f, found_key, vol, len, err, errlen)) {
        memcpy(key, found_key, 5);
        return 1;
    }
    if (bp->cancel && *bp->cancel)
        return 2;
    return 0;
}

const char *diskimage_other_volume(const uint8_t *d, size_t n)
{
    if (n >= 512 && d[510] == 0x55 && d[511] == 0xAA && (d[0] == 0xEB || d[0] == 0xE9) &&
        (d[11] | d[12] << 8) == 512)
        return "an MS-DOS (FAT) disk";
    if (n >= 32774 && !memcmp(d + 32769, "CD001", 5))
        return "an ISO 9660 CD";
    if (n >= 1024 + 43 && d[1024] == 0 && d[1025] == 0 && (d[1028] >> 4) == 0xF && (d[1028] & 0x0F) &&
        d[1024 + 0x23] == 0x27 && d[1024 + 0x24] == 0x0D)
        return "a ProDOS (Apple II) disk";
    if (n == 143360 && d[0x11000 + 1] == 17 && d[0x11000 + 3] == 3)
        return "an Apple II DOS 3.3 disk";
    if (n >= 512 && d[0] == 0x01 && d[1] == 0x38 && d[2] == 0xB0)
        return "an Apple II disk";
    return NULL;
}
