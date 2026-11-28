/*
 * ColorSync's image calls (CSScriptingLib, and CarbonLib's copy): the
 * profiles embedded in image files, and an image matched, proofed or
 * linked through profiles into another.  ColorSync did them with its
 * scripting plug-ins, Apple's for JPEG and TIFF; these are those two.
 *
 *  - JPEG: a profile is ICC's APP2 "ICC_PROFILE" segments (in pieces of
 *    at most 65,519 bytes), put after the SOI and the APP0/APP1 that
 *    follow it.  The space is the frame's components (one gray, three
 *    RGB, four CMYK).  Matching decodes it (the host's decoder), runs
 *    the pixels through the color world and encodes it again, as RGB or
 *    gray, which is what the encoder writes.
 *  - TIFF: a profile is tag 34675's bytes.  Embedding or removing one
 *    writes a new first IFD at the end of the file (the old entries, with
 *    or without the tag) and points the header at it; the rest of the
 *    file stays where it was.  The space is PhotometricInterpretation's.
 *    Matching reads uncompressed chunky images of 8 or 16 bits a sample
 *    (any strips) and writes a new uncompressed TIFF of the destination's
 *    space with the profile in it, the resolution kept.
 *
 * A destination FSSpec of NULL means the source file itself; an existing
 * destination is replaced only when repl is set (dupFNErr otherwise).  A
 * new one takes the source's type and creator.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "colorsync.h"
#include "filemgr_internal.h"
#include "qt_codec.h"
#include "tb_internal.h"
#include "hostvideo.h"

enum {
    dupFNErr = -48,
    cmspInvalidImageFile = -4220,
    cmspInvalidImageSpace = -4221,
    cmspInvalidProfileEmbed = -4222,
    cmspInvalidProfileSource = -4223,
    cmspInvalidProfileDest = -4224,
    cmspInvalidProfileProof = -4225,
    cmspInvalidProfileLink = -4226,
};

#define SP_GRAY CS_SIG('G', 'R', 'A', 'Y')
#define SP_RGB CS_SIG('R', 'G', 'B', ' ')
#define SP_CMYK CS_SIG('C', 'M', 'Y', 'K')
#define SP_LAB CS_SIG('L', 'a', 'b', ' ')

enum { IMG_NONE, IMG_JPEG, IMG_TIFF };

typedef struct {
    uint8_t *b;
    size_t n;
    int kind;
    char path[1024];
} image;

/* ---- Files ---- */

static bool spec_host(gaddr spec, char *out, size_t outsize)
{
    return spec && fm_resolve((int16_t)rd16(spec), (int32_t)rd32(spec + 2), spec + 6, out, outsize) == noErr;
}

static int kind_of(const uint8_t *b, size_t n)
{
    if (n >= 4 && b[0] == 0xFF && b[1] == 0xD8 && b[2] == 0xFF)
        return IMG_JPEG;
    if (n >= 8 && ((b[0] == 'I' && b[1] == 'I' && b[2] == 42 && b[3] == 0) || (b[0] == 'M' && b[1] == 'M' && b[2] == 0 && b[3] == 42)))
        return IMG_TIFF;
    return IMG_NONE;
}

static int32_t image_read(gaddr spec, image *im)
{
    memset(im, 0, sizeof *im);
    if (!spec_host(spec, im->path, sizeof im->path))
        return fnfErr;
    FILE *f = fopen(im->path, "rb");
    if (!f)
        return fnfErr;
    long n = fseek(f, 0, SEEK_END) == 0 ? ftell(f) : -1;
    if (n <= 0 || n > 256L << 20 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return cmspInvalidImageFile;
    }
    im->b = bb_malloc((size_t)n, BB_BYTES);
    im->n = fread(im->b, 1, (size_t)n, f);
    fclose(f);
    im->kind = kind_of(im->b, im->n);
    return im->kind == IMG_NONE ? cmspInvalidImageFile : noErr;
}

static void image_free(image *im)
{
    bb_free(im->b);
    im->b = NULL;
}

/* The bytes to the destination: the source itself (into 0), or another
 * file, replaced only when asked. */
static int32_t write_out(const image *src, gaddr into, bool repl, const uint8_t *b, size_t n)
{
    char path[1024];
    if (!into)
        snprintf(path, sizeof path, "%s", src->path);
    else if (!spec_host(into, path, sizeof path))
        return fnfErr;
    struct stat st;
    bool exists = stat(path, &st) == 0;
    if (into && exists && strcmp(path, src->path) && !repl)
        return dupFNErr;
    if (!exists) {
        int16_t e = fm_create_file(path);
        if (e)
            return e;
        fm_info fi;
        if (fm_info_of(src->path, &fi))
            fm_set_info(path, fi.finder_info, NULL, 0, 0);
    }
    FILE *f = fopen(path, "wb");
    if (!f)
        return ioErr;
    bool ok = fwrite(b, 1, n, f) == n;
    ok = fclose(f) == 0 && ok;
    return ok ? noErr : ioErr;
}

/* A growing byte buffer. */
typedef struct {
    uint8_t *p;
    size_t n, cap;
} buf;

static void put(buf *o, const void *d, size_t n)
{
    if (o->n + n > o->cap) {
        size_t cap = o->cap ? o->cap * 2 : 4096;
        while (cap < o->n + n)
            cap *= 2;
        o->p = bb_realloc(o->p, cap, BB_BYTES);
        o->cap = cap;
    }
    memcpy(o->p + o->n, d, n);
    o->n += n;
}

static void put8(buf *o, unsigned v) { uint8_t b = (uint8_t)v; put(o, &b, 1); }

/* ---- JPEG ---- */

typedef struct {
    size_t at, len; /* a segment: its marker's offset and its whole length (marker included) */
    uint8_t marker;
} jseg;

/* The segments before the scan, in order; false if it isn't a JPEG. */
static int jpeg_segments(const uint8_t *b, size_t n, jseg *segs, int max, size_t *scan)
{
    size_t p = 2;
    int k = 0;
    while (p + 4 <= n) {
        if (b[p] != 0xFF)
            return -1;
        uint8_t m = b[p + 1];
        if (m == 0xFF) {
            p++;
            continue;
        }
        if (m == 0xD9 || m == 0xDA) { /* end, or the scan: the rest goes as it is */
            *scan = p;
            return k;
        }
        size_t len = (size_t)(b[p + 2] << 8 | b[p + 3]);
        if (len < 2 || p + 2 + len > n)
            return -1;
        if (k < max)
            segs[k++] = (jseg){ p, len + 2, m };
        p += len + 2;
    }
    return -1;
}

static bool is_icc_seg(const uint8_t *b, const jseg *s)
{
    return s->marker == 0xE2 && s->len >= 18 && !memcmp(b + s->at + 4, "ICC_PROFILE", 12);
}

/* The embedded profile, its pieces in order (malloc'd); NULL for none. */
static uint8_t *jpeg_profile(const uint8_t *b, size_t n, uint32_t *size)
{
    jseg segs[256];
    size_t scan;
    int k = jpeg_segments(b, n, segs, 256, &scan);
    buf o = { 0 };
    for (int seq = 1; seq < 256; seq++) {
        bool found = false;
        for (int i = 0; i < k; i++)
            if (is_icc_seg(b, &segs[i]) && b[segs[i].at + 16] == seq) {
                put(&o, b + segs[i].at + 18, segs[i].len - 18);
                found = true;
                break;
            }
        if (!found)
            break;
    }
    *size = (uint32_t)o.n;
    return o.p;
}

static int jpeg_components(const uint8_t *b, size_t n)
{
    jseg segs[256];
    size_t scan;
    int k = jpeg_segments(b, n, segs, 256, &scan);
    for (int i = 0; i < k; i++) {
        uint8_t m = segs[i].marker;
        if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC && segs[i].len >= 10)
            return b[segs[i].at + 9];
    }
    return 0;
}

/* The JPEG with its ICC segments replaced by this profile (none: removed). */
static uint8_t *jpeg_with_profile(const uint8_t *b, size_t n, const uint8_t *prof, uint32_t plen, size_t *outlen)
{
    jseg segs[256];
    size_t scan;
    int k = jpeg_segments(b, n, segs, 256, &scan);
    if (k < 0)
        return NULL;
    buf o = { 0 };
    put(&o, b, 2);
    int i = 0;
    /* JFIF and Exif first, as they must be */
    for (; i < k && (segs[i].marker == 0xE0 || segs[i].marker == 0xE1); i++)
        put(&o, b + segs[i].at, segs[i].len);
    uint32_t pieces = (plen + 65518) / 65519;
    for (uint32_t pc = 0; plen && pc < pieces; pc++) {
        uint32_t off = pc * 65519, len = plen - off < 65519 ? plen - off : 65519;
        put8(&o, 0xFF), put8(&o, 0xE2);
        put8(&o, (len + 16) >> 8), put8(&o, (len + 16) & 0xFF);
        put(&o, "ICC_PROFILE", 12);
        put8(&o, pc + 1), put8(&o, pieces);
        put(&o, prof + off, len);
    }
    for (; i < k; i++)
        if (!is_icc_seg(b, &segs[i]))
            put(&o, b + segs[i].at, segs[i].len);
    put(&o, b + scan, n - scan);
    *outlen = o.n;
    return o.p;
}

/* ---- TIFF ---- */

typedef struct {
    const uint8_t *b;
    size_t n;
    bool little;
    uint32_t ifd; /* the first IFD's offset */
} tiff;

static uint32_t t16(const tiff *t, size_t at)
{
    if (at + 2 > t->n)
        return 0;
    return t->little ? (uint32_t)(t->b[at] | t->b[at + 1] << 8) : (uint32_t)(t->b[at] << 8 | t->b[at + 1]);
}

static uint32_t t32(const tiff *t, size_t at)
{
    if (at + 4 > t->n)
        return 0;
    const uint8_t *p = t->b + at;
    return t->little ? (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24
                     : (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static bool tiff_open(const uint8_t *b, size_t n, tiff *t)
{
    *t = (tiff){ b, n, b[0] == 'I', 0 };
    t->ifd = t32(t, 4);
    return t->ifd >= 8 && t->ifd + 2 <= n && t->ifd + 2 + 12 * t16(t, t->ifd) + 4 <= n;
}

static int type_size(uint32_t type)
{
    switch (type) {
    case 1: case 2: case 6: case 7: return 1;
    case 3: case 8: return 2;
    case 4: case 9: case 11: case 13: return 4;
    case 5: case 10: case 12: return 8;
    default: return 0;
    }
}

/* An entry of the first IFD by tag; its offset in the file or 0. */
static size_t tiff_entry(const tiff *t, uint32_t tag)
{
    uint32_t count = t16(t, t->ifd);
    for (uint32_t i = 0; i < count; i++) {
        size_t e = t->ifd + 2 + 12 * (size_t)i;
        if (t16(t, e) == tag)
            return e;
    }
    return 0;
}

/* Value i of an entry (SHORT or LONG); dflt when it isn't there. */
static uint32_t tiff_value(const tiff *t, uint32_t tag, uint32_t i, uint32_t dflt)
{
    size_t e = tiff_entry(t, tag);
    if (!e)
        return dflt;
    uint32_t type = t16(t, e + 2), count = t32(t, e + 4);
    int size = type_size(type);
    if (i >= count || (size != 2 && size != 4 && size != 1))
        return dflt;
    size_t at = (size_t)size * count <= 4 ? e + 8 : t32(t, e + 8);
    at += (size_t)size * i;
    return size == 2 ? t16(t, at) : size == 4 ? t32(t, at) : (at < t->n ? t->b[at] : dflt);
}

static uint8_t *tiff_profile(const tiff *t, uint32_t *size)
{
    size_t e = tiff_entry(t, 34675);
    if (!e)
        return NULL;
    uint32_t count = t32(t, e + 4), at = count <= 4 ? (uint32_t)(e + 8) : t32(t, e + 8);
    if (!count || (size_t)at + count > t->n)
        return NULL;
    uint8_t *p = bb_malloc(count, BB_BYTES);
    memcpy(p, t->b + at, count);
    *size = count;
    return p;
}

static uint32_t tiff_space(const tiff *t)
{
    switch (tiff_value(t, 262, 0, 99)) {
    case 0: case 1: return SP_GRAY;
    case 2: return SP_RGB;
    case 5: return tiff_value(t, 277, 0, 4) == 4 ? SP_CMYK : 0;
    case 8: return SP_LAB;
    default: return 0;
    }
}

static void w16(buf *o, bool little, uint32_t v)
{
    uint8_t b[2] = { little ? (uint8_t)v : (uint8_t)(v >> 8), little ? (uint8_t)(v >> 8) : (uint8_t)v };
    put(o, b, 2);
}

static void w32(buf *o, bool little, uint32_t v)
{
    uint8_t b[4];
    for (int i = 0; i < 4; i++)
        b[i] = (uint8_t)(little ? v >> (8 * i) : v >> (24 - 8 * i));
    put(o, b, 4);
}

/* The file with a new first IFD at its end: the old one's entries, its
 * profile entry replaced by this profile's (none: left out). */
static uint8_t *tiff_with_profile(const tiff *t, const uint8_t *prof, uint32_t plen, size_t *outlen)
{
    buf o = { 0 };
    put(&o, t->b, t->n);
    if (o.n & 1)
        put8(&o, 0);
    uint32_t prof_at = (uint32_t)o.n;
    if (plen) {
        put(&o, prof, plen);
        if (o.n & 1)
            put8(&o, 0);
    }
    uint32_t ifd_at = (uint32_t)o.n, count = t16(t, t->ifd), kept = 0;
    for (uint32_t i = 0; i < count; i++)
        kept += t16(t, t->ifd + 2 + 12 * (size_t)i) != 34675;
    w16(&o, t->little, kept + (plen ? 1 : 0));
    bool placed = false;
    for (uint32_t i = 0; i <= count; i++) {
        size_t e = t->ifd + 2 + 12 * (size_t)i;
        uint32_t tag = i < count ? t16(t, e) : 0x10000;
        if (plen && !placed && tag > 34675) { /* in tag order */
            w16(&o, t->little, 34675);
            w16(&o, t->little, 7); /* UNDEFINED */
            w32(&o, t->little, plen);
            w32(&o, t->little, prof_at);
            placed = true;
        }
        if (i < count && tag != 34675)
            put(&o, t->b + e, 12);
    }
    w32(&o, t->little, t32(t, t->ifd + 2 + 12 * (size_t)count)); /* the next IFD, as it was */
    /* the header points at the new IFD */
    uint8_t *h = o.p + 4;
    for (int i = 0; i < 4; i++)
        h[i] = (uint8_t)(t->little ? ifd_at >> (8 * i) : ifd_at >> (24 - 8 * i));
    *outlen = o.n;
    return o.p;
}

/* ---- The profile layer ---- */

/* The embedded profile's bytes (malloc'd), or NULL. */
static uint8_t *embedded(const image *im, uint32_t *n)
{
    *n = 0;
    if (im->kind == IMG_JPEG)
        return jpeg_profile(im->b, im->n, n);
    tiff t;
    return tiff_open(im->b, im->n, &t) ? tiff_profile(&t, n) : NULL;
}

static uint32_t image_space(const image *im)
{
    if (im->kind == IMG_JPEG) {
        int c = jpeg_components(im->b, im->n);
        return c == 1 ? SP_GRAY : c == 3 ? SP_RGB : c == 4 ? SP_CMYK : 0;
    }
    tiff t;
    return tiff_open(im->b, im->n, &t) ? tiff_space(&t) : 0;
}

/* The image with this profile in it (plen 0: none), to the destination. */
static int32_t rewrite(const image *im, gaddr into, bool repl, const uint8_t *prof, uint32_t plen)
{
    size_t n = 0;
    uint8_t *out = NULL;
    if (im->kind == IMG_JPEG) {
        out = jpeg_with_profile(im->b, im->n, prof, plen, &n);
    } else {
        tiff t;
        if (tiff_open(im->b, im->n, &t))
            out = tiff_with_profile(&t, prof, plen, &n);
    }
    if (!out)
        return cmspInvalidImageFile;
    int32_t e = write_out(im, into, repl, out, n);
    bb_free(out);
    return e;
}

/* A profile reference's bytes (host copy) and their space; NULL if it isn't one. */
static uint8_t *profile_bytes(gaddr prof, uint32_t *n, uint32_t *space)
{
    gaddr h = cs_profile_handle(prof);
    if (!h || !rd32(h))
        return NULL;
    *n = (uint32_t)tb_GetHandleSize(h);
    if (*n < 128)
        return NULL;
    uint8_t *p = bb_malloc(*n, BB_BYTES);
    gget(p, rd32(h), *n);
    if (space)
        *space = cs_be32(p + 16);
    return p;
}

int32_t tb_CMValidImage(gaddr spec)
{
    image im;
    int32_t e = image_read(spec, &im);
    if (!e && !image_space(&im))
        e = cmspInvalidImageFile;
    image_free(&im);
    return e;
}

int32_t tb_CMGetImageSpace(gaddr spec, gaddr space)
{
    image im;
    int32_t e = image_read(spec, &im);
    uint32_t sp = e ? 0 : image_space(&im);
    image_free(&im);
    if (!e && !sp)
        e = cmspInvalidImageFile;
    if (!e && space)
        wr32(space, sp);
    return e;
}

int32_t tb_CMCountImageProfiles(gaddr spec, gaddr count)
{
    image im;
    int32_t e = image_read(spec, &im);
    uint32_t n = 0;
    uint8_t *p = e ? NULL : embedded(&im, &n);
    image_free(&im);
    if (!e && count)
        wr32(count, p ? 1 : 0);
    bb_free(p);
    return e;
}

int32_t tb_CMGetIndImageProfile(gaddr spec, uint32_t index, gaddr prof)
{
    if (!prof)
        return paramErr;
    wr32(prof, 0);
    image im;
    int32_t e = image_read(spec, &im);
    uint32_t n = 0;
    uint8_t *p = e ? NULL : embedded(&im, &n);
    image_free(&im);
    if (e)
        return e;
    if (!p || index != 1) {
        bb_free(p);
        return cmIndexRangeErr;
    }
    gaddr r = cs_profile_from_bytes(p, n);
    bb_free(p);
    if (!r)
        return memFullErr;
    wr32(prof, r);
    return noErr;
}

static int32_t embed(gaddr from, gaddr into, bool repl, gaddr prof)
{
    uint32_t n = 0, space = 0;
    uint8_t *p = profile_bytes(prof, &n, &space);
    if (!p)
        return cmspInvalidProfileEmbed;
    image im;
    int32_t e = image_read(from, &im);
    uint32_t isp = e ? 0 : image_space(&im);
    if (!e && (!isp || isp != space))
        e = isp ? cmspInvalidProfileEmbed : cmspInvalidImageFile;
    if (!e)
        e = rewrite(&im, into, repl, p, n);
    image_free(&im);
    bb_free(p);
    return e;
}

int32_t tb_CMEmbedImage(gaddr specFrom, gaddr specInto, int8_t repl, gaddr embProf)
{
    return embed(specFrom, specInto, repl != 0, embProf);
}

int32_t tb_CMSetIndImageProfile(gaddr specFrom, gaddr specInto, int8_t repl, uint32_t index, gaddr prof)
{
    if (index != 1)
        return cmIndexRangeErr;
    return embed(specFrom, specInto, repl != 0, prof);
}

int32_t tb_CMUnembedImage(gaddr specFrom, gaddr specInto, int8_t repl)
{
    image im;
    int32_t e = image_read(specFrom, &im);
    if (!e)
        e = rewrite(&im, specInto, repl != 0, NULL, 0);
    image_free(&im);
    return e;
}

/* ---- Matching ---- */

/* An image's pixels, chunky, in a space of n channels of 8 or 16 bits (big-endian). */
typedef struct {
    uint8_t *px;
    int w, h, ch, bits;
    uint32_t space;
    uint32_t xres[2], yres[2], unit; /* resolution, kept */
} pixels;

static int channels_of(uint32_t space) { return space == SP_GRAY ? 1 : space == SP_CMYK ? 4 : 3; }

static bool tiff_pixels(const image *im, pixels *pm)
{
    tiff t;
    if (!tiff_open(im->b, im->n, &t))
        return false;
    uint32_t w = tiff_value(&t, 256, 0, 0), h = tiff_value(&t, 257, 0, 0), bits = tiff_value(&t, 258, 0, 1);
    uint32_t spp = tiff_value(&t, 277, 0, 1), comp = tiff_value(&t, 259, 0, 1), planar = tiff_value(&t, 284, 0, 1);
    uint32_t photo = tiff_value(&t, 262, 0, 99), rps = tiff_value(&t, 278, 0, h);
    pm->space = tiff_space(&t);
    if (!pm->space || comp != 1 || planar != 1 || (bits != 8 && bits != 16) || !w || !h || w > 32768 || h > 32768)
        return false;
    int ch = channels_of(pm->space);
    if (spp < (uint32_t)ch || !rps)
        return false;
    size_t row = (size_t)w * spp * bits / 8, out_row = (size_t)w * (size_t)ch * bits / 8;
    pm->px = bb_malloc(out_row * h, BB_BYTES);
    for (uint32_t y = 0; y < h; y++) {
        uint32_t strip = y / rps, at = tiff_value(&t, 273, strip, 0);
        size_t src = (size_t)at + (size_t)(y % rps) * row;
        if (!at || src + row > im->n) {
            bb_free(pm->px);
            pm->px = NULL;
            return false;
        }
        uint8_t *d = pm->px + (size_t)y * out_row;
        for (uint32_t x = 0; x < w; x++)
            for (int c = 0; c < ch; c++) {
                const uint8_t *s = im->b + src + ((size_t)x * spp + (size_t)c) * bits / 8;
                if (bits == 8) {
                    d[(size_t)x * ch + c] = photo == 0 ? (uint8_t)(255 - s[0]) : s[0]; /* white is zero */
                } else {
                    uint32_t v = t.little ? (uint32_t)(s[0] | s[1] << 8) : (uint32_t)(s[0] << 8 | s[1]);
                    if (photo == 0)
                        v = 65535 - v;
                    d[((size_t)x * ch + c) * 2] = (uint8_t)(v >> 8);
                    d[((size_t)x * ch + c) * 2 + 1] = (uint8_t)v;
                }
            }
    }
    pm->w = (int)w, pm->h = (int)h, pm->ch = ch, pm->bits = (int)bits;
    size_t e;
    if ((e = tiff_entry(&t, 282)))
        pm->xres[0] = t32(&t, t32(&t, e + 8)), pm->xres[1] = t32(&t, t32(&t, e + 8) + 4);
    if ((e = tiff_entry(&t, 283)))
        pm->yres[0] = t32(&t, t32(&t, e + 8)), pm->yres[1] = t32(&t, t32(&t, e + 8) + 4);
    pm->unit = tiff_value(&t, 296, 0, 2);
    return true;
}

static bool jpeg_pixels(const image *im, pixels *pm)
{
    uint8_t *rgba = NULL;
    int w = 0, h = 0;
    uint32_t space = image_space(im);
    if ((space != SP_RGB && space != SP_GRAY) || !qt_decode_image(im->b, im->n, &rgba, &w, &h) || !rgba)
        return false;
    pm->space = space;
    pm->ch = channels_of(space);
    pm->bits = 8;
    pm->w = w, pm->h = h;
    pm->px = bb_malloc((size_t)w * h * (size_t)pm->ch, BB_BYTES);
    for (size_t i = 0; i < (size_t)w * h; i++)
        for (int c = 0; c < pm->ch; c++)
            pm->px[i * (size_t)pm->ch + c] = rgba[i * 4 + c];
    bb_free(rgba);
    pm->xres[0] = pm->yres[0] = 72, pm->xres[1] = pm->yres[1] = 1, pm->unit = 2;
    return true;
}

/* A CMBitmap of a space with no packing: 8 or 16 bits a channel. */
static uint32_t bitmap_space(uint32_t space)
{
    return space == SP_GRAY ? 10 : space == SP_CMYK ? 2 : space == SP_LAB ? 8 : 1;
}

static gaddr make_bitmap(gaddr image, int w, int h, int ch, int bits, uint32_t space)
{
    gaddr b = tb_NewPtr(24, false, true);
    if (!b)
        return 0;
    wr32(b, image);
    wr32(b + 4, (uint32_t)w);
    wr32(b + 8, (uint32_t)h);
    wr32(b + 12, (uint32_t)(w * ch * bits / 8));
    wr32(b + 16, (uint32_t)(ch * bits));
    wr32(b + 20, bitmap_space(space));
    return b;
}

typedef struct {
    uint16_t tag, type;
    uint32_t count, value; /* a SHORT value inline is in the high half */
} tiff_entry_out;

/* A new baseline TIFF: uncompressed, chunky, one strip, its profile in it. */
static uint8_t *tiff_write(const pixels *pm, const uint8_t *prof, uint32_t plen, size_t *outlen)
{
    buf o = { 0 };
    size_t data_len = (size_t)pm->w * pm->h * (size_t)pm->ch * (size_t)pm->bits / 8;
    put(&o, "MM\0*", 4);
    w32(&o, false, 8);
    tiff_entry_out ent[16];
    int n = 0;
    uint32_t photo = pm->space == SP_GRAY ? 1 : pm->space == SP_CMYK ? 5 : pm->space == SP_LAB ? 8 : 2;
    int nents = 13 + (plen ? 1 : 0);
    uint32_t after = 8 + 2 + 12 * (uint32_t)nents + 4; /* the extra data after the IFD */
    uint32_t bps_at = after, xres_at = bps_at + 2 * (uint32_t)pm->ch, yres_at = xres_at + 8, prof_at = yres_at + 8;
    uint32_t data_at = prof_at + plen + (plen & 1);
    ent[n++] = (tiff_entry_out){ 256, 4, 1, (uint32_t)pm->w };
    ent[n++] = (tiff_entry_out){ 257, 4, 1, (uint32_t)pm->h };
    ent[n++] = (tiff_entry_out){ 258, 3, (uint32_t)pm->ch, pm->ch == 1 ? (uint32_t)pm->bits << 16 : bps_at };
    ent[n++] = (tiff_entry_out){ 259, 3, 1, 1u << 16 };
    ent[n++] = (tiff_entry_out){ 262, 3, 1, photo << 16 };
    ent[n++] = (tiff_entry_out){ 273, 4, 1, data_at };
    ent[n++] = (tiff_entry_out){ 277, 3, 1, (uint32_t)pm->ch << 16 };
    ent[n++] = (tiff_entry_out){ 278, 4, 1, (uint32_t)pm->h };
    ent[n++] = (tiff_entry_out){ 279, 4, 1, (uint32_t)data_len };
    ent[n++] = (tiff_entry_out){ 282, 5, 1, xres_at };
    ent[n++] = (tiff_entry_out){ 283, 5, 1, yres_at };
    ent[n++] = (tiff_entry_out){ 284, 3, 1, 1u << 16 };
    ent[n++] = (tiff_entry_out){ 296, 3, 1, (pm->unit ? pm->unit : 2) << 16 };
    if (plen)
        ent[n++] = (tiff_entry_out){ 34675, 7, plen, prof_at };
    w16(&o, false, (uint32_t)n);
    for (int i = 0; i < n; i++) {
        w16(&o, false, ent[i].tag);
        w16(&o, false, ent[i].type);
        w32(&o, false, ent[i].count);
        w32(&o, false, ent[i].value);
    }
    w32(&o, false, 0);
    for (int c = 0; c < pm->ch; c++)
        w16(&o, false, (uint32_t)pm->bits);
    w32(&o, false, pm->xres[0] ? pm->xres[0] : 72), w32(&o, false, pm->xres[1] ? pm->xres[1] : 1);
    w32(&o, false, pm->yres[0] ? pm->yres[0] : 72), w32(&o, false, pm->yres[1] ? pm->yres[1] : 1);
    if (plen) {
        put(&o, prof, plen);
        if (plen & 1)
            put8(&o, 0);
    }
    put(&o, pm->px, data_len);
    *outlen = o.n;
    return o.p;
}

/* One image through a world made of these profiles (NCMConcatProfileSet's
 * specs: intent, how, profile), into the destination with the last
 * profile embedded. */
static int32_t match(gaddr from, gaddr into, bool repl, const uint32_t (*specs)[3], int nspecs, gaddr out_prof)
{
    image im;
    int32_t e = image_read(from, &im);
    if (e)
        return e;
    pixels pm = { 0 };
    bool ok = im.kind == IMG_TIFF ? tiff_pixels(&im, &pm) : jpeg_pixels(&im, &pm);
    if (!ok) {
        image_free(&im);
        return cmspInvalidImageFile;
    }
    uint32_t plen = 0, out_space = 0;
    uint8_t *prof = profile_bytes(out_prof, &plen, &out_space);
    uint32_t out_class = prof ? cs_be32(prof + 12) : 0;
    if (out_class == CS_SIG('l', 'i', 'n', 'k')) { /* a device link: its output space, and no profile to embed */
        out_space = cs_be32(prof + 20);
        bb_free(prof);
        prof = NULL;
        plen = 0;
    }
    if (!out_space || (out_space != SP_RGB && out_space != SP_GRAY && out_space != SP_CMYK && out_space != SP_LAB) ||
        (im.kind == IMG_JPEG && out_space != SP_RGB && out_space != SP_GRAY)) {
        bb_free(prof);
        bb_free(pm.px);
        image_free(&im);
        return cmspInvalidImageSpace;
    }
    /* the world */
    gaddr set = tb_NewPtr(16 + 12 * nspecs, false, true), cw = tb_NewPtr(4, false, true);
    wr32(set + 12, (uint32_t)nspecs);
    for (int i = 0; i < nspecs; i++) {
        wr32(set + 16 + 12 * (uint32_t)i, specs[i][0]);
        wr32(set + 20 + 12 * (uint32_t)i, specs[i][1]);
        wr32(set + 24 + 12 * (uint32_t)i, specs[i][2]);
    }
    e = tb_NCWConcatColorWorld(cw, set, 0, 0);
    tb_DisposePtr(set);
    pixels out = pm;
    out.ch = channels_of(out_space);
    out.space = out_space;
    out.px = NULL;
    if (!e) {
        size_t in_len = (size_t)pm.w * pm.h * (size_t)pm.ch * (size_t)pm.bits / 8;
        size_t out_len = (size_t)out.w * out.h * (size_t)out.ch * (size_t)out.bits / 8;
        gaddr gin = tb_NewPtr((int32_t)in_len, false, false), gout = tb_NewPtr((int32_t)out_len, false, true);
        gaddr sb = gin ? make_bitmap(gin, pm.w, pm.h, pm.ch, pm.bits, pm.space) : 0;
        gaddr db = gout ? make_bitmap(gout, out.w, out.h, out.ch, out.bits, out.space) : 0;
        if (!sb || !db) {
            e = memFullErr;
        } else {
            gput(gin, pm.px, (uint32_t)in_len);
            e = tb_CWMatchBitmap(rd32(cw), sb, 0, 0, db);
            if (!e) {
                out.px = bb_malloc(out_len, BB_BYTES);
                gget(out.px, gout, (uint32_t)out_len);
            }
        }
        tb_CWDisposeColorWorld(rd32(cw));
        const gaddr made[] = { gin, gout, sb, db };
        for (int i = 0; i < 4; i++)
            if (made[i])
                tb_DisposePtr(made[i]);
    }
    tb_DisposePtr(cw);
    if (!e) {
        size_t n = 0;
        uint8_t *file = NULL;
        if (im.kind == IMG_TIFF) {
            file = tiff_write(&out, prof, plen, &n);
        } else {
            uint8_t *rgba = bb_malloc((size_t)out.w * out.h * 4, BB_BYTES), *enc = NULL;
            for (size_t i = 0; i < (size_t)out.w * out.h; i++)
                for (int c = 0; c < 3; c++)
                    rgba[i * 4 + c] = out.px[i * (size_t)out.ch + (out.ch == 1 ? 0 : c)];
            size_t elen = 0;
            if (hostimage_encode(CS_SIG('J', 'P', 'E', 'G'), rgba, out.w, out.h, 0.9, 72, &enc, &elen) && enc) {
                file = jpeg_with_profile(enc, elen, prof, plen, &n);
                bb_host_free(enc);
            }
            bb_free(rgba);
        }
        e = file ? write_out(&im, into, repl, file, n) : cmspInvalidImageSpace;
        bb_free(file);
    }
    bb_free(out.px);
    bb_free(pm.px);
    bb_free(prof);
    image_free(&im);
    return e;
}

/* The source profile: the one given, else the image's own, else the
 * default for its space. */
static gaddr source_profile(gaddr from, gaddr given, bool *opened)
{
    *opened = false;
    if (given)
        return given;
    gaddr p = tb_NewPtr(4, false, true);
    gaddr r = 0;
    if (tb_CMGetIndImageProfile(from, 1, p) == noErr) {
        r = rd32(p);
    } else {
        uint32_t sp = 0;
        gaddr s = tb_NewPtr(4, false, true);
        if (tb_CMGetImageSpace(from, s) == noErr)
            sp = rd32(s);
        tb_DisposePtr(s);
        if (sp && tb_CMGetDefaultProfileBySpace((int32_t)sp, p) == noErr)
            r = rd32(p);
    }
    tb_DisposePtr(p);
    *opened = r != 0;
    return r;
}

int32_t tb_CMMatchImage(gaddr specFrom, gaddr specInto, int8_t repl, uint32_t qual, gaddr srcProf, uint32_t srcIntent,
                        gaddr dstProf)
{
    (void)qual;
    bool opened;
    gaddr src = source_profile(specFrom, srcProf, &opened);
    if (!src || !cs_profile_handle(src))
        return cmspInvalidProfileSource;
    if (!cs_profile_handle(dstProf)) {
        if (opened)
            tb_CMCloseProfile(src);
        return cmspInvalidProfileDest;
    }
    const uint32_t specs[2][3] = { { srcIntent, 1, src }, { srcIntent, 2, dstProf } };
    int32_t e = match(specFrom, specInto, repl != 0, specs, 2, dstProf);
    if (opened)
        tb_CMCloseProfile(src);
    return e;
}

int32_t tb_CMProofImage(gaddr specFrom, gaddr specInto, int8_t repl, uint32_t qual, gaddr srcProf, uint32_t srcIntent,
                        gaddr dstProf, gaddr prfProf)
{
    (void)qual;
    bool opened;
    gaddr src = source_profile(specFrom, srcProf, &opened);
    int32_t e = !src || !cs_profile_handle(src) ? cmspInvalidProfileSource
                : !cs_profile_handle(dstProf)    ? cmspInvalidProfileDest
                : !cs_profile_handle(prfProf)    ? cmspInvalidProfileProof
                                                 : noErr;
    if (!e) {
        /* to the proofing device and back, then to the destination */
        const uint32_t specs[3][3] = { { srcIntent, 1, src }, { srcIntent, 3, prfProf }, { srcIntent, 2, dstProf } };
        e = match(specFrom, specInto, repl != 0, specs, 3, dstProf);
    }
    if (opened)
        tb_CMCloseProfile(src);
    return e;
}

int32_t tb_CMLinkImage(gaddr specFrom, gaddr specInto, int8_t repl, uint32_t qual, gaddr lnkProf, uint32_t lnkIntent)
{
    (void)qual;
    gaddr h = cs_profile_handle(lnkProf);
    if (!h || tb_GetHandleSize(h) < 128 || rd32(rd32(h) + 12) != CS_SIG('l', 'i', 'n', 'k'))
        return cmspInvalidProfileLink;
    const uint32_t specs[1][3] = { { lnkIntent, 1, lnkProf } };
    return match(specFrom, specInto, repl != 0, specs, 1, lnkProf);
}
