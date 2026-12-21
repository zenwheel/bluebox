#include "forks.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static uint32_t be32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static uint16_t be16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static void put_be32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

/* CRC-16/XMODEM, as used by MacBinary II. */
static uint16_t crc_xmodem(const uint8_t *p, size_t n)
{
    uint16_t crc = 0;
    for (size_t i = 0; i < n; i++) {
        crc ^= (uint16_t)(p[i] << 8);
        for (int b = 0; b < 8; b++)
            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
    }
    return crc;
}

bool macbinary_detect(const uint8_t *b, size_t len)
{
    if (len < 128 || b[0] != 0 || b[74] != 0 || b[1] < 1 || b[1] > 63)
        return false;
    uint32_t dl = be32(b + 83), rl = be32(b + 87);
    if (dl > 0x7FFFFFFF || rl > 0x00FFFFFF)
        return false;
    if (be16(b + 124) == crc_xmodem(b, 124))
        return true; /* MacBinary II/III */
    return b[82] == 0; /* MacBinary I */
}

static size_t round128(size_t n) { return (n + 127) & ~(size_t)127; }

bool macbinary_parse(const uint8_t *b, size_t len, mac_file *out, char *err, size_t errlen)
{
    memset(out, 0, sizeof *out);
    if (!macbinary_detect(b, len)) {
        snprintf(err, errlen, "not a MacBinary file");
        return false;
    }
    uint32_t dl = be32(b + 83), rl = be32(b + 87);
    size_t sec = 0;
    if (be16(b + 124) == crc_xmodem(b, 124))
        sec = round128(be16(b + 120));
    size_t data_at = 128 + sec;
    size_t rsrc_at = data_at + round128(dl);
    if (rsrc_at + rl > len && !(rl == 0 && data_at + dl <= len)) {
        snprintf(err, errlen, "MacBinary file is truncated");
        return false;
    }
    memcpy(out->name, b + 2, b[1]);
    out->name[b[1]] = 0;
    /* FInfo: type, creator, flags (hi from 73, lo from 101), location, folder. */
    memcpy(out->finder_info, b + 65, 8);
    out->finder_info[8] = b[73];
    out->finder_info[9] = b[101];
    memcpy(out->finder_info + 10, b + 75, 6);
    out->finder_info[16 + 8] = b[106]; /* fdScript (MacBinary III) */
    out->finder_info[16 + 9] = b[107]; /* fdXFlags (MacBinary III) */
    out->has_finder_info = true;
    out->create_date = be32(b + 91);
    out->modify_date = be32(b + 95);
    out->data = bb_malloc(dl ? dl : 1, BB_BYTES);
    out->rsrc = bb_malloc(rl ? rl : 1, BB_BYTES);
    if (!out->data || !out->rsrc) {
        mac_file_free(out);
        snprintf(err, errlen, "out of memory");
        return false;
    }
    memcpy(out->data, b + data_at, dl);
    memcpy(out->rsrc, b + rsrc_at, rl);
    out->data_len = dl;
    out->rsrc_len = rl;
    return true;
}

void mac_file_free(mac_file *f)
{
    bb_free(f->data);
    bb_free(f->rsrc);
    f->data = f->rsrc = NULL;
    f->data_len = f->rsrc_len = 0;
}

/* A classic file whole as MacBinary III (the inverse of macbinary_parse),
 * as MacBinary.swift's encode does it: a 128-byte header, the data fork and
 * the resource fork, each padded to 128 bytes.  The name (f->name, MacRoman,
 * at most 63 bytes) is the file's Mac name.  Returns a bb_host_malloc'd buffer
 * the caller frees with bb_host_free, or NULL out of memory. */
/* Read a classic file (its data fork and "._" sidecar, or its own forks)
 * and write it whole as one MacBinary III file at out.  False with err set
 * if the file has no classic side, or could not be read or written: the
 * caller then sends the file as it is. */
bool macbinary_write(const char *src, const char *out, char *err, size_t errlen)
{
    char *side = appledouble_sidecar_path(src);
    struct stat st;
    bool classic = (side && lstat(side, &st) == 0) || appledouble_has_native(src);
    bb_free(side);
    if (!classic) {
        snprintf(err, errlen, "%s has no classic forks", src);
        return false;
    }
    mac_file mf;
    if (!appledouble_read(src, &mf, err, errlen))
        return false;
    if (!mf.name[0]) {
        /* The Mac name, else the host file's own name (MacRoman). */
        const char *slash = strrchr(src, '/');
        utf8_to_macroman(slash ? slash + 1 : src, (uint8_t *)mf.name, sizeof mf.name - 1);
    }
    size_t len = 0;
    uint8_t *buf = macbinary_encode(&mf, &len);
    mac_file_free(&mf);
    if (!buf) {
        snprintf(err, errlen, "out of memory");
        return false;
    }
    FILE *fp = fopen(out, "wb");
    bool ok = fp && fwrite(buf, 1, len, fp) == len;
    if (fp)
        ok = (fclose(fp) == 0) && ok;
    bb_host_free(buf);
    if (!ok)
        snprintf(err, errlen, "%s: %s", out, strerror(errno));
    return ok;
}

uint8_t *macbinary_encode(const mac_file *f, size_t *len_out)
{
    size_t dl = f->data_len, rl = f->rsrc_len;
    size_t total = 128 + round128(dl) + round128(rl);
    uint8_t *b = bb_host_calloc(1, total);
    if (!b)
        return NULL;
    size_t nl = strnlen(f->name, sizeof f->name);
    if (nl > 63)
        nl = 63;
    b[1] = (uint8_t)nl;
    memcpy(b + 2, f->name, nl);
    const uint8_t *fi = f->finder_info;
    memcpy(b + 65, fi, 8);       /* type, creator */
    b[73] = fi[8] & ~0x01;       /* flags' high byte, not "inited" */
    memcpy(b + 75, fi + 10, 6);  /* location, folder */
    put_be32(b + 83, (uint32_t)dl);
    put_be32(b + 87, (uint32_t)rl);
    put_be32(b + 91, f->create_date);
    put_be32(b + 95, f->modify_date);
    b[101] = fi[9];              /* flags' low byte */
    memcpy(b + 102, "mBIN", 4);
    b[106] = fi[16 + 8];         /* FXInfo.fdScript (MacBinary III) */
    b[107] = fi[16 + 9];         /* FXInfo.fdXFlags */
    b[122] = 130;                /* MacBinary III */
    b[123] = 129;                /* readable as MacBinary II */
    uint16_t c = crc_xmodem(b, 124);
    b[124] = (uint8_t)(c >> 8);
    b[125] = (uint8_t)(c & 0xFF);
    memcpy(b + 128, f->data, dl);
    memcpy(b + 128 + round128(dl), f->rsrc, rl);
    *len_out = total;
    return b;
}

bool read_file(const char *path, uint8_t **buf, size_t *len)
{
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return false;
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return false;
    }
    long n = ftell(fp);
    rewind(fp);
    if (n < 0) {
        fclose(fp);
        return false;
    }
    uint8_t *p = bb_malloc((size_t)n + 1, BB_BYTES);
    if (!p) {
        fclose(fp);
        return false;
    }
    if (fread(p, 1, (size_t)n, fp) != (size_t)n) {
        bb_free(p);
        fclose(fp);
        return false;
    }
    fclose(fp);
    *buf = p;
    *len = (size_t)n;
    return true;
}
