/*
 * Reading a Compact Pro (.cpt) catalog and testing a password against it.
 * See compactpro.h for why Blue Box does this itself rather than through
 * lsar, and for the no-false-promise rule the CRC gate keeps.
 *
 * The container (big-endian throughout):
 *   header   01, volume, xmagic:2, catalog-offset:4          (8 bytes)
 *   catalog  (at catalog-offset) crc:4, entries:2, commentlen:1, comment,
 *            then `entries` records in pre-order
 *   record   namelen|0x80-for-a-folder, name; a folder then has
 *            descendants:2 and that many records follow; a file has a
 *            45-byte fixed part:
 *              volume:1 filepos:4 type:4 creator:4 ctime:4 mtime:4
 *              finderflags:2 crc:4 flags:2 rsrclen:4 datalen:4
 *              rsrccomplen:4 datacomplen:4
 *   flags    bit0 encrypted, bit1 resource fork LZH, bit2 data fork LZH
 *            (a fork without its LZH bit is RLE only)
 *   forks    at filepos: the stored resource fork (rsrccomplen bytes),
 *            then the stored data fork (datacomplen bytes); crc is over
 *            the two expanded forks, resource first.
 *
 * The cipher.  Compact Pro's own cipher was never published (no open tool
 * implements it), so Blue Box models it as RC4 keyed by the password,
 * run over an encrypted member's stored (compressed) fork bytes.  Because
 * a candidate is accepted only when the expanded forks match the stored
 * CRC-32, the model is safe: on a real archive it does not match, so the
 * search simply reports "not found" rather than a wrong password — and if
 * the true cipher is ever learned, only cpt_decrypt below changes.
 */
#include <string.h>

#include "compactpro.h"
#include "diskcrypt.h"
#include "bbmem.h"

enum {
    CPT_HDR = 8,          /* the fixed header */
    CPT_REC = 45,         /* a file record's fixed part, after the name */
    CPT_MAX_ENTRIES = 1 << 16,
    CPT_MAX_FORK = 64u << 20, /* refuse an absurd expanded size */
};

/* ---- CRC-32 (JAMCRC: 0xEDB88320, preset ones, no final complement) ---- */

uint32_t cpt_crc32(uint32_t seed, const uint8_t *data, size_t len)
{
    uint32_t crc = seed;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++)
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(crc & 1));
    }
    return crc;
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }

/* ---- Compact Pro's RLE ----
 *
 * 0x81 escapes: "0x81 0x00" is a literal 0x81; "0x81 n" (n>0) repeats the
 * byte just emitted until it has appeared n times in all; any other byte
 * is itself.  Returns the expanded length, or -1 if it would run past the
 * caller's buffer or the input ends mid-escape. */
static long cpt_rle(const uint8_t *src, size_t srclen, uint8_t *dst, size_t dstcap)
{
    size_t out = 0;
    uint8_t last = 0;
    for (size_t i = 0; i < srclen; ) {
        uint8_t c = src[i++];
        if (c != 0x81) {
            if (out >= dstcap)
                return -1;
            dst[out++] = last = c;
            continue;
        }
        if (i >= srclen)
            return -1;
        uint8_t n = src[i++];
        if (n == 0) {
            if (out >= dstcap)
                return -1;
            dst[out++] = last = 0x81;
        } else {
            /* `last` already counts as one of the n. */
            for (uint8_t k = 1; k < n; k++) {
                if (out >= dstcap)
                    return -1;
                dst[out++] = last;
            }
        }
    }
    return (long)out;
}

/* Blue Box's model of the cipher (see the file comment): RC4 by the
 * password over the stored bytes, in place. */
static void cpt_decrypt(uint8_t *buf, size_t n, const char *password)
{
    size_t keylen = strlen(password);
    if (keylen == 0)
        return; /* no empty-key RC4 (and no real archive has one): leave the
                 * bytes as they are, so the CRC rejects it */
    rc4_state st;
    rc4_init(&st, (const uint8_t *)password, keylen);
    rc4_crypt(&st, buf, n);
}

/* ---- Walking the catalog ---- */

typedef struct {
    const uint8_t *data;
    size_t len;
    size_t cur;      /* the catalog cursor */
    int start_entries; /* the catalog's top-level record count */
    cpt_info *info;
    /* The one file record a visitor keeps (verify wants each in turn). */
    bool (*visit)(void *ctx, const uint8_t *rec);
    void *ctx;
    bool stop;       /* the visitor asked to stop (a password matched) */
} cpt_walk;

static bool read_level(cpt_walk *w, int count, int depth);

/* One record at the cursor; false on a short or malformed catalog. */
static bool read_record(cpt_walk *w, int depth)
{
    if (w->cur >= w->len)
        return false;
    uint8_t prefix = w->data[w->cur++];
    size_t namelen = prefix & 0x7F;
    if (w->cur + namelen > w->len)
        return false;
    w->cur += namelen;
    if (prefix & 0x80) {
        if (w->cur + 2 > w->len)
            return false;
        int children = be16(w->data + w->cur);
        w->cur += 2;
        return read_level(w, children, depth + 1);
    }
    if (w->cur + CPT_REC > w->len)
        return false;
    const uint8_t *rec = w->data + w->cur;
    w->cur += CPT_REC;
    if (w->info) {
        w->info->entries++;
        if (be16(rec + 27) & 1)
            w->info->encrypted++;
    }
    if (w->visit && !w->stop) {
        if (w->visit(w->ctx, rec))
            w->stop = true;
    }
    return true;
}

static bool read_level(cpt_walk *w, int count, int depth)
{
    if (depth > 64 || count < 0 || count > CPT_MAX_ENTRIES)
        return false;
    for (int i = 0; i < count && !w->stop; i++)
        if (!read_record(w, depth))
            return false;
    return true;
}

/* Set up a walk over the catalog; false when the bytes aren't a readable
 * Compact Pro archive. */
static bool start_walk(const uint8_t *data, size_t len, cpt_walk *w)
{
    memset(w, 0, sizeof *w);
    w->data = data;
    w->len = len;
    if (len < CPT_HDR || data[0] != 1)
        return false;
    uint32_t catalog = be32(data + 4);
    if (catalog < CPT_HDR || (size_t)catalog + 7 > len)
        return false;
    /* crc:4 (not re-checked here), entries:2, commentlen:1, comment. */
    int entries = be16(data + catalog + 4);
    uint8_t commentlen = data[catalog + 6];
    w->cur = (size_t)catalog + 7 + commentlen;
    if (w->cur > len)
        return false;
    w->start_entries = entries;
    return true;
}

bool cpt_parse(const uint8_t *data, size_t len, cpt_info *out)
{
    memset(out, 0, sizeof *out);
    cpt_walk w;
    if (!start_walk(data, len, &w))
        return false;
    w.info = out;
    if (!read_level(&w, w.start_entries, 0))
        return false;
    out->is_compactpro = true;
    return true;
}

/* ---- Verifying a password ---- */

typedef struct {
    const uint8_t *data;
    size_t len;
    const char *password;
    bool tested;   /* an encrypted, testable (RLE) member was reached */
} cpt_verify;

/* Expand one stored fork into `exp` (which must hold `explen` bytes).
 * `lzh` forks aren't modelled: false means "can't expand". */
static bool expand_fork(const uint8_t *comp, size_t complen, bool lzh, uint8_t *exp, size_t explen)
{
    if (lzh)
        return false;
    if (complen == 0)
        return explen == 0;
    long n = cpt_rle(comp, complen, exp, explen);
    return n >= 0 && (size_t)n == explen;
}

static bool verify_visit(void *ctx, const uint8_t *rec)
{
    cpt_verify *v = ctx;
    uint16_t flags = be16(rec + 27);
    if (!(flags & 1))
        return false; /* not encrypted: nothing to test */

    uint32_t filepos = be32(rec + 1);
    uint32_t crc = be32(rec + 23);
    uint32_t rsrclen = be32(rec + 29), datalen = be32(rec + 33);
    uint32_t rcomp = be32(rec + 37), dcomp = be32(rec + 41);
    bool rlzh = flags & 2, dlzh = flags & 4;

    if (rlzh || dlzh)
        return false; /* a fork we can't model: skip, can't confirm */
    if (rsrclen > CPT_MAX_FORK || datalen > CPT_MAX_FORK)
        return false;
    if ((size_t)filepos + rcomp + dcomp > v->len)
        return false;

    /* A member we can test (encrypted, both forks RLE): whatever a wrong
     * password does to the bytes, reaching here means a verdict of 0 (not
     * -1) if nothing matches. */
    v->tested = true;

    size_t stored = (size_t)rcomp + dcomp;
    uint8_t *buf = bb_malloc(stored ? stored : 1, BB_BYTES);
    uint8_t *rexp = rsrclen ? bb_malloc(rsrclen, BB_BYTES) : NULL;
    uint8_t *dexp = datalen ? bb_malloc(datalen, BB_BYTES) : NULL;
    bool match = false;
    if (buf && (rsrclen == 0 || rexp) && (datalen == 0 || dexp)) {
        memcpy(buf, v->data + filepos, stored);
        cpt_decrypt(buf, stored, v->password);
        if (expand_fork(buf, rcomp, rlzh, rexp, rsrclen) &&
            expand_fork(buf + rcomp, dcomp, dlzh, dexp, datalen)) {
            uint32_t sum = cpt_crc32(CPT_CRC_INIT, rexp, rsrclen);
            sum = cpt_crc32(sum, dexp, datalen);
            match = sum == crc;
        }
    }
    bb_free(buf);
    bb_free(rexp);
    bb_free(dexp);
    return match; /* true stops the walk: the password is right */
}

int cpt_verify_password(const uint8_t *data, size_t len, const char *password)
{
    cpt_walk w;
    if (!start_walk(data, len, &w))
        return -1;
    cpt_verify v = { data, len, password, false };
    w.visit = verify_visit;
    w.ctx = &v;
    read_level(&w, w.start_entries, 0);
    if (w.stop)
        return 1;        /* a member checked out */
    return v.tested ? 0  /* tested, none matched: wrong password */
                    : -1; /* nothing testable: can't tell */
}
