/*
 * The rest of the Image Compression Manager: image description extensions
 * and colour tables, similarity, trimming and converting images,
 * transcoders, picture files, thumbnails, StdPix and compressed pixel
 * maps, pixel format information, QuadToQuadMatrix, and the sequences'
 * remaining calls: their memory, data sources and information.
 *
 * Effects: a decompression sequence for an effect type ('dslv', 'smpt',
 * 'blur', ...) has no codec; each frame is made from its data sources
 * ('srcA', 'srcB': an image description and data each) at the point the
 * frame time gives in the effect (its virtual start and duration), as
 * QuickTime 3's effects components did.  Filters take one source,
 * transitions two, generators (fire, clouds) none: they are the size of
 * the sequence's image description.  Their parameters (the frame's atom
 * container) are taken at their defaults, but chroma key's colour and a
 * gradient wipe's matte (a source 'srcC' or the default gradient).  The
 * generators are drawn from fractal noise moving with the effect's time,
 * so a frame depends on its time alone.
 *
 * Image fields (ImageFieldSequence*) need a codec that splits fields, which
 * none of ours does: they answer noCodecErr, as QuickTime did for codecs
 * other than Motion JPEG's.
 */
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "qd_internal.h"
#include "qt_atoms.h"
#include "qt_codec.h"
#include "qt_comp.h"
#include "qt_errors.h"
#include "forks.h"
#include "qt_movie_internal.h"
#include "tb_internal.h"
#include "trap.h"

enum { codecExtensionNotFound = -8971 };

/* Guest bytes moved (the ranges may overlap). */
static void gmemmove(gaddr dst, gaddr src, uint32_t n)
{
    uint8_t *b = bb_malloc(n ? n : 1, BB_BYTES);
    if (!b)
        return;
    gget(b, src, n);
    gput(dst, b, n);
    bb_free(b);
}

/* A handle's size set; false if it couldn't be. */
static bool resize(gaddr h, uint32_t n)
{
    tb_SetHandleSize(h, (int32_t)n);
    return (uint32_t)tb_GetHandleSize(h) == n;
}

static gaddr desc_ptr(int32_t h) { return h && rd32((gaddr)h) ? rd32((gaddr)h) : 0; }
static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

/* ---- Pixels in and out of GWorlds ---- */

/* A 32-bit GWorld of the pixels; 0 if it can't be made. */
static gaddr gworld_of(const uint8_t *rgba, int w, int h)
{
    gaddr out = tb_NewPtr(4, false, true), r = tb_NewPtr(8, false, true);
    qrect_put(r, (qrect){ 0, 0, (int16_t)h, (int16_t)w });
    gaddr gw = tb_NewGWorld(out, 32, r, 0, 0, 0) == noErr ? rd32(out) : 0;
    if (gw && rgba) {
        gaddr pm = rd32(tb_GetGWorldPixMap(gw));
        tb_LockPixels(tb_GetGWorldPixMap(gw));
        qt_codec_frame_to_pixmap(rgba, w, h, pm, (qrect){ 0, 0, (int16_t)h, (int16_t)w });
    }
    tb_DisposePtr(out);
    tb_DisposePtr(r);
    return gw;
}

/* A picture drawn at w by h (RGBA, malloc'd). */
uint8_t *icm_picture_rgba(gaddr pic, int w, int h)
{
    gaddr gw = gworld_of(NULL, w, h);
    if (!gw)
        return NULL;
    gaddr saved = tb_NewPtr(8, false, true), r = tb_NewPtr(8, false, true);
    tb_GetGWorld(saved, saved + 4);
    tb_SetGWorld(gw, 0);
    qrect_put(r, (qrect){ 0, 0, (int16_t)h, (int16_t)w });
    tb_EraseRect(r);
    tb_DrawPicture(pic, r);
    tb_SetGWorld(rd32(saved), rd32(saved + 4));
    uint8_t *rgba = qt_codec_pixmap_to_rgba(rd32(tb_GetGWorldPixMap(gw)), (qrect){ 0, 0, (int16_t)h, (int16_t)w });
    tb_DisposeGWorld(gw);
    tb_DisposePtr(saved);
    tb_DisposePtr(r);
    return rgba;
}

/* Pixels compressed with a codec into a description and data (the
 * description handle given, or a new one in *descOut). */
static int16_t compress_rgba(const uint8_t *rgba, int w, int h, int16_t depth, gaddr ctable, int32_t quality,
                             uint32_t type, uint32_t codec, gaddr desc, gaddr data)
{
    gaddr gw = gworld_of(rgba, w, h);
    if (!gw)
        return memFullErr;
    gaddr r = tb_NewPtr(8, false, true);
    qrect_put(r, (qrect){ 0, 0, (int16_t)h, (int16_t)w });
    int16_t err = tb_FCompressImage((int32_t)tb_GetGWorldPixMap(gw), r, depth, quality, (int32_t)type, (int32_t)codec,
                                    (int32_t)ctable, 0, 0, 0, 0, (int32_t)desc, (int32_t)data);
    tb_DisposePtr(r);
    tb_DisposeGWorld(gw);
    return err;
}

/* The most bytes a w by h image takes in a codec. */
static int32_t max_size(uint32_t type, int w, int h, int16_t depth)
{
    qt_venc_format f = { type, w, h, depth ? depth : 24, 0x200 };
    size_t n = qt_venc_supported(type, f.depth) ? qt_venc_max_size(&f) : 0;
    return n ? (int32_t)n : w * h * 4 + 1024;
}

/* ---- Image descriptions ---- */

/* The offset of a description's extensions: after the colour table, if any. */
static uint32_t ext_start(gaddr d)
{
    int depth = (int16_t)rd16(d + 82);
    if ((int16_t)rd16(d + 84) == 0 && depth >= 1 && depth <= 8 && rd32(d) >= 94)
        return 86 + 8 + ((uint32_t)rd16(d + 86 + 6) + 1) * 8;
    return 86;
}

/* The index'th (1-based) extension of a type (0: any): its offset, or 0. */
static uint32_t find_ext(gaddr d, uint32_t type, int index)
{
    uint32_t n = rd32(d), at = ext_start(d);
    int k = 0;
    while (at + 8 <= n) {
        uint32_t sz = rd32(d + at);
        if (sz < 8 || at + sz > n)
            break;
        if ((!type || rd32(d + at + 4) == type) && ++k == index)
            return at;
        at += sz;
    }
    return 0;
}

int16_t tb_GetImageDescriptionExtension(int32_t desc, gaddr extension, int32_t idType, int32_t index)
{
    gaddr d = desc_ptr(desc);
    if (!d || !extension)
        return paramErr;
    wr32(extension, 0);
    uint32_t at = find_ext(d, (uint32_t)idType, index ? index : 1);
    if (!at)
        return codecExtensionNotFound;
    uint32_t n = rd32(d + at) - 8;
    gaddr h = tb_NewHandle((int32_t)n, false, false);
    if (!h)
        return memFullErr;
    gmemmove(rd32(h), rd32((gaddr)desc) + at + 8, n);
    wr32(extension, h);
    return noErr;
}

int16_t tb_AddImageDescriptionExtension(int32_t desc, int32_t extension, int32_t idType)
{
    gaddr h = (gaddr)desc;
    if (!desc_ptr(desc) || !extension || !rd32((gaddr)extension))
        return paramErr;
    uint32_t n = rd32(rd32(h)), add = (uint32_t)tb_GetHandleSize((gaddr)extension);
    if (!resize(h, n + 8 + add))
        return memFullErr;
    gaddr d = rd32(h);
    wr32(d + n, 8 + add);
    wr32(d + n + 4, (uint32_t)idType);
    gmemmove(d + n + 8, rd32((gaddr)extension), add);
    wr32(d, n + 8 + add);
    return noErr;
}

int16_t tb_RemoveImageDescriptionExtension(int32_t desc, int32_t idType, int32_t index)
{
    gaddr h = (gaddr)desc;
    if (!desc_ptr(desc))
        return paramErr;
    bool any = false;
    for (;;) { /* index 0: every one of the type */
        gaddr d = rd32(h);
        uint32_t at = find_ext(d, (uint32_t)idType, index ? index : 1);
        if (!at)
            break;
        uint32_t n = rd32(d), sz = rd32(d + at);
        gmemmove(d + at, d + at + sz, n - at - sz);
        wr32(d, n - sz);
        tb_SetHandleSize(h, (int32_t)(n - sz));
        any = true;
        if (index)
            break;
    }
    return any ? noErr : codecExtensionNotFound;
}

int16_t tb_CountImageDescriptionExtensionType(int32_t desc, int32_t idType, gaddr count)
{
    gaddr d = desc_ptr(desc);
    if (!d || !count)
        return paramErr;
    int k = 0;
    while (find_ext(d, (uint32_t)idType, k + 1))
        k++;
    wr32(count, (uint32_t)k);
    return noErr;
}

/* The type of the extension after the first of *idType (0: the first). */
int16_t tb_GetNextImageDescriptionExtensionType(int32_t desc, gaddr idType)
{
    gaddr d = desc_ptr(desc);
    if (!d || !idType)
        return paramErr;
    uint32_t want = rd32(idType), at = want ? find_ext(d, want, 1) : 0;
    uint32_t next = at ? at + rd32(d + at) : ext_start(d);
    wr32(idType, next + 8 <= rd32(d) ? rd32(d + next + 4) : 0);
    return noErr;
}

/* A colour table put in (or taken out of) a description, its extensions kept. */
int16_t tb_SetImageDescriptionCTable(int32_t desc, int32_t ctable)
{
    gaddr h = (gaddr)desc, d = desc_ptr(desc);
    if (!d)
        return paramErr;
    uint32_t n = rd32(d), start = ext_start(d), extn = n > start ? n - start : 0;
    uint8_t *ext = bb_malloc(extn ? extn : 1, BB_BYTES);
    gget(ext, d + start, extn);
    uint32_t ctn = 0;
    gaddr ct = ctable ? rd32((gaddr)ctable) : 0;
    if (ct)
        ctn = 8 + ((uint32_t)rd16(ct + 6) + 1) * 8;
    uint32_t total = 86 + ctn + extn;
    if (!resize(h, total)) {
        bb_free(ext);
        return memFullErr;
    }
    d = rd32(h);
    if (ct)
        gmemmove(d + 86, ct, ctn);
    gput(d + 86 + ctn, ext, extn);
    bb_free(ext);
    wr32(d, total);
    wr16(d + 84, ct ? 0 : 0xFFFF);
    return noErr;
}

/* ---- Images ---- */

int16_t tb_GetSimilarity(int32_t src, gaddr srcRect, int32_t desc, int32_t data, gaddr similarity)
{
    if (!src || !rd32((gaddr)src) || !similarity)
        return paramErr;
    int w, h;
    int16_t err;
    uint8_t *img = icm_decode(desc_ptr(desc), (gaddr)data, 0, &w, &h, &err);
    if (!img)
        return err;
    gaddr pm = rd32((gaddr)src);
    qrect r = srcRect ? qrect_get(srcRect) : qrect_get(pm + 6);
    uint8_t *s = qt_codec_pixmap_to_rgba(pm, r);
    int sw = r.right - r.left, sh = r.bottom - r.top;
    double diff = 0;
    long n = 0;
    for (int y = 0; s && y < sh; y++)
        for (int x = 0; x < sw; x++) {
            const uint8_t *a = s + ((size_t)y * (size_t)sw + (size_t)x) * 4;
            const uint8_t *b = img + ((size_t)(y * h / sh) * (size_t)w + (size_t)(x * w / sw)) * 4;
            diff += abs(a[0] - b[0]) + abs(a[1] - b[1]) + abs(a[2] - b[2]);
            n += 3;
        }
    bb_free(s);
    bb_free(img);
    /* Fixed: 1 the same, 0 nothing alike */
    wr32(similarity, (uint32_t)(n ? (1.0 - diff / (n * 255.0)) * 65536.0 : 0));
    return noErr;
}

/* An image trimmed to a rectangle (its own coordinates) and compressed
 * again with its codec; the rectangle given back is what was kept. */
int16_t tb_TrimImage(int32_t desc, int32_t inData, int32_t inBufferSize, int32_t dataProc, int32_t outData,
                     int32_t outBufferSize, int32_t flushProc, gaddr trimRect, int32_t progressProc)
{
    gaddr d = desc_ptr(desc);
    if (!d || !inData || !outData || !trimRect)
        return paramErr;
    uint32_t type = rd32(d + 4);
    if (!qt_venc_supported(type, 24) && !qt_venc_supported(type, (int16_t)rd16(d + 82)))
        return codecUnimpErr;
    int w, h;
    int16_t err;
    uint8_t *img = icm_decode(d, (gaddr)inData, inBufferSize, &w, &h, &err);
    if (!img)
        return err;
    qrect r = qrect_get(trimRect);
    r.left = (int16_t)clampi(r.left, 0, w);
    r.right = (int16_t)clampi(r.right, r.left, w);
    r.top = (int16_t)clampi(r.top, 0, h);
    r.bottom = (int16_t)clampi(r.bottom, r.top, h);
    int tw = r.right - r.left, th = r.bottom - r.top;
    if (tw <= 0 || th <= 0) {
        bb_free(img);
        return paramErr;
    }
    uint8_t *part = bb_malloc((size_t)tw * (size_t)th * 4, BB_BYTES);
    for (int y = 0; y < th; y++)
        memcpy(part + (size_t)y * (size_t)tw * 4, img + ((size_t)(r.top + y) * (size_t)w + (size_t)r.left) * 4,
               (size_t)tw * 4);
    bb_free(img);
    gaddr buf = tb_NewPtr(max_size(type, tw, th, 32), false, false);
    gaddr tmp = tb_NewHandle(0, false, false);
    err = buf && tmp ? compress_rgba(part, tw, th, (int16_t)rd16(d + 82), 0, (int32_t)rd32(d + 28), type, 0, tmp, buf)
                     : memFullErr;
    bb_free(part);
    if (!err) {
        uint32_t n = rd32(rd32(tmp) + 44);
        if (outBufferSize > 0 && n > (uint32_t)outBufferSize) {
            err = codecSizeErr;
        } else {
            gmemmove((gaddr)outData, buf, n);
            d = desc_ptr(desc);
            wr16(d + 32, (uint16_t)tw);
            wr16(d + 34, (uint16_t)th);
            wr32(d + 44, n);
            qrect_put(trimRect, r);
        }
    }
    if (buf)
        tb_DisposePtr(buf);
    if (tmp)
        tb_DisposeHandle(tmp);
    return err;
}

/* An image in one codec made into another (the destination description
 * filled in, its data at dstData). */
int16_t tb_ConvertImage(int32_t srcDD, int32_t srcData, int16_t colorDepth, int32_t ctable, int32_t accuracy,
                        int32_t quality, int32_t cType, int32_t codec, int32_t dstDD, int32_t dstData)
{
    if (!desc_ptr(srcDD) || !srcData || !dstDD || !dstData)
        return paramErr;
    int w, h;
    int16_t err;
    uint8_t *img = icm_decode(desc_ptr(srcDD), (gaddr)srcData, 0, &w, &h, &err);
    if (!img)
        return err;
    err = compress_rgba(img, w, h, colorDepth, (gaddr)ctable, quality, (uint32_t)cType, (uint32_t)codec,
                        (gaddr)dstDD, (gaddr)dstData);
    bb_free(img);
    return err;
}

/* ---- Transcoders: an image sequence from one codec to another ---- */

#define MAX_TRANSCODERS 8
static struct {
    bool used;
    gaddr src_desc, dst_desc; /* copies of the source's, and ours */
    uint32_t dst_type;
} transcoders[MAX_TRANSCODERS];

int16_t tb_ImageTranscodeSequenceBegin(gaddr its, int32_t srcDesc, int32_t destType, gaddr dstDesc, gaddr data,
                                       int32_t dataSize)
{
    if (!its || !desc_ptr(srcDesc))
        return paramErr;
    wr32(its, 0);
    gaddr s = desc_ptr(srcDesc);
    uint32_t st = rd32(s + 4);
    if (!qt_codec_decodes(st) || !qt_venc_supported((uint32_t)destType, 24))
        return noCodecErr; /* no transcoder between these */
    int i = 0;
    while (i < MAX_TRANSCODERS && transcoders[i].used)
        i++;
    if (i == MAX_TRANSCODERS)
        return memFullErr;
    gaddr copy = tb_NewHandle((int32_t)rd32(s), false, false), out = tb_NewHandle(86, false, true);
    if (!copy || !out)
        return memFullErr;
    gmemmove(rd32(copy), s, rd32(s));
    /* the destination's description: the frame size, made right by the first frame */
    gaddr o = rd32(out);
    wr32(o, 86);
    wr32(o + 4, (uint32_t)destType);
    wr32(o + 20, fourcc("appl"));
    gmemmove(o + 32, s + 32, 4);
    wr32(o + 36, 72u << 16);
    wr32(o + 40, 72u << 16);
    wr16(o + 48, 1);
    wr16(o + 82, 24);
    wr16(o + 84, 0xFFFF);
    transcoders[i].used = true;
    transcoders[i].src_desc = copy;
    transcoders[i].dst_desc = out;
    transcoders[i].dst_type = (uint32_t)destType;
    if (dstDesc)
        wr32(dstDesc, out);
    wr32(its, 0x54430001u + (uint32_t)i); /* 'TC' and the slot */
    return noErr;
}

static int transcoder(int32_t its)
{
    uint32_t i = (uint32_t)its - 0x54430001u;
    return i < MAX_TRANSCODERS && transcoders[i].used ? (int)i : -1;
}

int16_t tb_ImageTranscodeFrame(int32_t its, gaddr srcData, int32_t srcDataSize, gaddr dstData, gaddr dstDataSize)
{
    int i = transcoder(its);
    if (i < 0 || !srcData || !dstData)
        return paramErr;
    int w, h;
    int16_t err;
    uint8_t *img = icm_decode(rd32(transcoders[i].src_desc), srcData, srcDataSize, &w, &h, &err);
    if (!img)
        return err;
    gaddr buf = tb_NewPtr(max_size(transcoders[i].dst_type, w, h, 24), false, false);
    err = buf ? compress_rgba(img, w, h, 0, 0, 0x200, transcoders[i].dst_type, 0, transcoders[i].dst_desc, buf)
              : memFullErr;
    bb_free(img);
    if (err) {
        if (buf)
            tb_DisposePtr(buf);
        return err;
    }
    wr32(dstData, buf);
    if (dstDataSize)
        wr32(dstDataSize, rd32(rd32(transcoders[i].dst_desc) + 44));
    return noErr;
}

int16_t tb_ImageTranscodeDisposeFrameData(int32_t its, gaddr dstData)
{
    if (transcoder(its) < 0)
        return paramErr;
    if (dstData)
        tb_DisposePtr(dstData);
    return noErr;
}

int16_t tb_ImageTranscodeSequenceEnd(int32_t its)
{
    int i = transcoder(its);
    if (i < 0)
        return paramErr;
    tb_DisposeHandle(transcoders[i].src_desc);
    transcoders[i].used = false; /* the destination description is the caller's */
    return noErr;
}

/* Field operations: no codec of ours splits fields. */
int16_t tb_ImageFieldSequenceBegin(gaddr ifs, int32_t desc1, int32_t desc2, int32_t descOut)
{
    if (ifs)
        wr32(ifs, 0);
    return noCodecErr;
}
int16_t tb_ImageFieldSequenceExtractCombine(int32_t ifs, int32_t fieldFlags, gaddr data1, int32_t dataSize1,
                                            gaddr data2, int32_t dataSize2, gaddr outputData, gaddr outDataSize)
{
    return paramErr;
}
int16_t tb_ImageFieldSequenceEnd(int32_t ifs) { return paramErr; }

/* ---- Picture files ---- */

/* A file's data fork from offset 512 (a PICT file's picture) in a handle. */
static gaddr read_picture_file(int16_t ref)
{
    gaddr pb = tb_NewPtr(80, false, true);
    wr16(pb + 24, (uint16_t)ref);
    gaddr h = 0;
    if (tb_PBGetEOF(pb, false) == noErr) {
        int32_t eof = (int32_t)rd32(pb + 28);
        if (eof > 512 + 10) {
            h = tb_NewHandle(eof - 512, false, false);
            if (h) {
                wr16(pb + 24, (uint16_t)ref);
                wr32(pb + 32, rd32(h));
                wr32(pb + 36, (uint32_t)(eof - 512));
                wr16(pb + 44, 1); /* fsFromStart */
                wr32(pb + 46, 512);
                if (tb_PBRead(pb, false) != noErr && (int32_t)rd32(pb + 40) != eof - 512) {
                    tb_DisposeHandle(h);
                    h = 0;
                }
            }
        }
    }
    tb_DisposePtr(pb);
    return h;
}

/* A picture written as a PICT file: 512 bytes of zeros, then the picture. */
static int16_t write_picture_file(int16_t ref, gaddr pic)
{
    uint32_t n = (uint32_t)tb_GetHandleSize(pic);
    gaddr pb = tb_NewPtr(80, false, true), zeros = tb_NewPtr(512, false, true);
    wr16(pb + 24, (uint16_t)ref);
    wr32(pb + 28, 0);
    tb_PBSetEOF(pb, false);
    wr32(pb + 32, zeros);
    wr32(pb + 36, 512);
    wr16(pb + 44, 1);
    wr32(pb + 46, 0);
    int16_t err = tb_PBWrite(pb, false);
    if (!err) {
        tb_HLock(pic);
        wr32(pb + 32, rd32(pic));
        wr32(pb + 36, n);
        wr16(pb + 44, 1);
        wr32(pb + 46, 512);
        err = tb_PBWrite(pb, false);
        tb_HUnlock(pic);
    }
    tb_DisposePtr(pb);
    tb_DisposePtr(zeros);
    return err;
}

int16_t tb_FCompressPictureFile(int16_t srcRefNum, int16_t dstRefNum, int16_t colorDepth, int32_t ctable,
                                int32_t quality, int16_t doDither, int16_t compressAgain, int32_t progressProc,
                                int32_t cType, int32_t codec)
{
    gaddr src = read_picture_file(srcRefNum);
    if (!src)
        return paramErr;
    gaddr dst = tb_NewHandle(0, false, false);
    int16_t err = tb_FCompressPicture((int32_t)src, (int32_t)dst, colorDepth, ctable, quality, doDither, compressAgain,
                                      progressProc, cType, codec);
    if (!err)
        err = write_picture_file(dstRefNum, dst);
    tb_DisposeHandle(src);
    tb_DisposeHandle(dst);
    return err;
}

int16_t tb_CompressPictureFile(int16_t srcRefNum, int16_t dstRefNum, int32_t quality, int32_t cType)
{
    return tb_FCompressPictureFile(srcRefNum, dstRefNum, 0, 0, quality, 0, 0, 0, cType, 0);
}

/* OpenCPicParams: srcRect, hRes, vRes, version, reserved1, reserved2. */
int16_t tb_GetPictureFileHeader(int16_t refNum, gaddr frame, gaddr header)
{
    gaddr pic = read_picture_file(refNum);
    if (!pic)
        return paramErr;
    gaddr p = rd32(pic);
    if (frame)
        gmemmove(frame, p + 2, 8);
    if (header) {
        gmemset(header, 0, 24);
        gmemmove(header, p + 2, 8);
        wr32(header + 8, 72u << 16);
        wr32(header + 12, 72u << 16);
        bool v2 = rd16(p + 10) == 0x0011 && rd16(p + 12) == 0x02FF;
        wr16(header + 16, v2 ? 0xFFFE : 1);
        if (v2 && rd16(p + 14) == 0x0C00 && (int16_t)rd16(p + 16) == -2) { /* the extended header's resolution */
            wr32(header + 8, rd32(p + 20));
            wr32(header + 12, rd32(p + 24));
            gmemmove(header, p + 28, 8);
        }
    }
    tb_DisposeHandle(pic);
    return noErr;
}

int16_t tb_DrawTrimmedPicture(int32_t srcPicture, gaddr frame, int32_t trimMask, int16_t doDither,
                              int32_t progressProc)
{
    if (!srcPicture || !frame)
        return paramErr;
    gaddr saved = 0;
    if (trimMask) { /* the mask as part of the clip */
        saved = tb_NewRgn();
        tb_GetClip(saved);
        gaddr clip = tb_NewRgn();
        tb_SectRgn(saved, (gaddr)trimMask, clip);
        tb_SetClip(clip);
        tb_DisposeRgn(clip);
    }
    tb_DrawPicture((gaddr)srcPicture, frame);
    if (saved) {
        tb_SetClip(saved);
        tb_DisposeRgn(saved);
    }
    return noErr;
}

int16_t tb_DrawTrimmedPictureFile(int16_t srcRefnum, gaddr frame, int32_t trimMask, int16_t doDither,
                                  int32_t progressProc)
{
    gaddr pic = read_picture_file(srcRefnum);
    if (!pic)
        return paramErr;
    gaddr r = frame;
    if (!r) {
        r = tb_NewPtr(8, false, false);
        gmemmove(r, rd32(pic) + 2, 8);
    }
    int16_t err = tb_DrawTrimmedPicture((int32_t)pic, r, trimMask, doDither, progressProc);
    if (r != frame)
        tb_DisposePtr(r);
    tb_DisposeHandle(pic);
    return err;
}

int16_t tb_DrawPictureFile(int16_t refNum, gaddr frame, int32_t progressProc)
{
    return tb_DrawTrimmedPictureFile(refNum, frame, 0, 0, progressProc);
}

/* ---- Thumbnails: 80 by 80 at most, the aspect kept ---- */

static int16_t thumbnail_of(const uint8_t *rgba, int w, int h, int16_t depth, int32_t thumbnail)
{
    if (!thumbnail)
        return paramErr;
    int tw = 80, th = 80;
    if (w > h)
        th = clampi(80 * h / w, 1, 80);
    else
        tw = clampi(80 * w / h, 1, 80);
    uint8_t *small = bb_malloc((size_t)tw * (size_t)th * 4, BB_BYTES);
    if (!small)
        return memFullErr;
    for (int y = 0; y < th; y++) /* averaging the pixels each covers */
        for (int x = 0; x < tw; x++) {
            int x0 = x * w / tw, x1 = (x + 1) * w / tw, y0 = y * h / th, y1 = (y + 1) * h / th;
            if (x1 <= x0)
                x1 = x0 + 1;
            if (y1 <= y0)
                y1 = y0 + 1;
            unsigned sum[3] = { 0 }, n = 0;
            for (int yy = y0; yy < y1 && yy < h; yy++)
                for (int xx = x0; xx < x1 && xx < w; xx++, n++)
                    for (int c = 0; c < 3; c++)
                        sum[c] += rgba[((size_t)yy * (size_t)w + (size_t)xx) * 4 + (size_t)c];
            uint8_t *o = small + ((size_t)y * (size_t)tw + (size_t)x) * 4;
            for (int c = 0; c < 3; c++)
                o[c] = (uint8_t)(n ? sum[c] / n : 0);
            o[3] = 255;
        }
    gaddr pic = qt_picture_of_rgba(small, tw, th);
    bb_free(small);
    if (!pic)
        return memFullErr;
    (void)depth; /* drawn at the depth of the port it goes to */
    int32_t n = tb_GetHandleSize(pic);
    if (!resize((gaddr)thumbnail, (uint32_t)n)) {
        tb_KillPicture(pic);
        return memFullErr;
    }
    gmemmove(rd32((gaddr)thumbnail), rd32(pic), (uint32_t)n);
    tb_KillPicture(pic);
    return noErr;
}

static int16_t thumbnail_of_picture(gaddr pic, int16_t depth, int32_t thumbnail)
{
    qrect f = qrect_get(rd32(pic) + 2);
    int w = f.right - f.left, h = f.bottom - f.top;
    if (w <= 0 || h <= 0)
        return paramErr;
    /* drawn no bigger than needed for the thumbnail's averaging */
    int dw = w > 320 ? 320 : w, dh = w > 320 ? h * 320 / w : h;
    uint8_t *rgba = icm_picture_rgba(pic, dw, dh > 0 ? dh : 1);
    if (!rgba)
        return memFullErr;
    int16_t err = thumbnail_of(rgba, dw, dh > 0 ? dh : 1, depth, thumbnail);
    bb_free(rgba);
    return err;
}

int16_t tb_MakeThumbnailFromPicture(int32_t picture, int16_t colorDepth, int32_t thumbnail, int32_t progressProc)
{
    if (!picture || !rd32((gaddr)picture))
        return paramErr;
    return thumbnail_of_picture((gaddr)picture, colorDepth, thumbnail);
}

int16_t tb_MakeThumbnailFromPictureFile(int16_t refNum, int16_t colorDepth, int32_t thumbnail, int32_t progressProc)
{
    gaddr pic = read_picture_file(refNum);
    if (!pic)
        return paramErr;
    int16_t err = thumbnail_of_picture(pic, colorDepth, thumbnail);
    tb_DisposeHandle(pic);
    return err;
}

int16_t tb_MakeThumbnailFromPixMap(int32_t src, gaddr srcRect, int16_t colorDepth, int32_t thumbnail,
                                   int32_t progressProc)
{
    if (!src || !rd32((gaddr)src))
        return paramErr;
    gaddr pm = rd32((gaddr)src);
    qrect r = srcRect ? qrect_get(srcRect) : qrect_get(pm + 6);
    uint8_t *rgba = qt_codec_pixmap_to_rgba(pm, r);
    if (!rgba)
        return paramErr;
    int16_t err = thumbnail_of(rgba, r.right - r.left, r.bottom - r.top, colorDepth, thumbnail);
    bb_free(rgba);
    return err;
}

/* ---- Compressed pixel maps and StdPix ---- */

#define MAX_CPIX 16
static struct {
    gaddr pix;
    int32_t desc, data, size, data_proc, progress_proc;
} cpix[MAX_CPIX];

int16_t tb_SetCompressedPixMapInfo(int32_t pix, int32_t desc, int32_t data, int32_t bufferSize, int32_t dataProc,
                                   int32_t progressProc)
{
    if (!pix)
        return paramErr;
    int free_slot = -1;
    for (int i = 0; i < MAX_CPIX; i++) {
        if (cpix[i].pix == (gaddr)pix) {
            free_slot = i;
            break;
        }
        if (!cpix[i].pix && free_slot < 0)
            free_slot = i;
    }
    if (free_slot < 0)
        return memFullErr;
    cpix[free_slot].pix = (gaddr)pix;
    cpix[free_slot].desc = desc;
    cpix[free_slot].data = data;
    cpix[free_slot].size = bufferSize;
    cpix[free_slot].data_proc = dataProc;
    cpix[free_slot].progress_proc = progressProc;
    return noErr;
}

int16_t tb_GetCompressedPixMapInfo(int32_t pix, gaddr desc, gaddr data, gaddr bufferSize, gaddr dataProc,
                                   gaddr progressProc)
{
    for (int i = 0; i < MAX_CPIX; i++)
        if (pix && cpix[i].pix == (gaddr)pix) {
            if (desc)
                wr32(desc, (uint32_t)cpix[i].desc);
            if (data)
                wr32(data, (uint32_t)cpix[i].data);
            if (bufferSize)
                wr32(bufferSize, (uint32_t)cpix[i].size);
            if (dataProc)
                gmemset(dataProc, 0, 8);
            if (progressProc)
                gmemset(progressProc, 0, 8);
            return noErr;
        }
    return paramErr;
}

/* The pixel map (compressed, if SetCompressedPixMapInfo said so) drawn
 * through the matrix into the current port. */
void tb_StdPix(int32_t src, gaddr srcRect, int32_t matrix, int16_t mode, int32_t mask, int32_t matte,
               gaddr matteRect, int16_t flags)
{
    if (!src)
        return;
    uint8_t *rgba = NULL;
    int w = 0, h = 0;
    qrect r = { 0 };
    for (int i = 0; i < MAX_CPIX && !rgba; i++)
        if (cpix[i].pix == (gaddr)src) {
            int16_t err;
            rgba = icm_decode(desc_ptr(cpix[i].desc), (gaddr)cpix[i].data, cpix[i].size, &w, &h, &err);
            r = (qrect){ 0, 0, (int16_t)h, (int16_t)w };
        }
    if (!rgba) {
        r = srcRect ? qrect_get(srcRect) : qrect_get((gaddr)src + 6);
        rgba = qt_codec_pixmap_to_rgba((gaddr)src, r);
        w = r.right - r.left;
        h = r.bottom - r.top;
        r = (qrect){ 0, 0, (int16_t)h, (int16_t)w };
    }
    if (!rgba)
        return;
    qrect dst = r;
    if (matrix) {
        gaddr m = (gaddr)matrix;
        double sx = (int32_t)rd32(m) / 65536.0, sy = (int32_t)rd32(m + 16) / 65536.0;
        double tx = (int32_t)rd32(m + 24) / 65536.0, ty = (int32_t)rd32(m + 28) / 65536.0;
        dst = (qrect){ (int16_t)(r.top * sy + ty), (int16_t)(r.left * sx + tx), (int16_t)(r.bottom * sy + ty),
                       (int16_t)(r.right * sx + tx) };
    }
    gaddr saved = 0;
    if (mask) {
        saved = tb_NewRgn();
        tb_GetClip(saved);
        gaddr clip = tb_NewRgn();
        tb_SectRgn(saved, (gaddr)mask, clip);
        tb_SetClip(clip);
        tb_DisposeRgn(clip);
    }
    qd_draw_rgba(rgba, w, h, dst);
    if (saved) {
        tb_SetClip(saved);
        tb_DisposeRgn(saved);
    }
    bb_free(rgba);
}

/* A region through a matrix's scale and translation. */
int16_t tb_TransformRgn(int32_t matrix, int32_t rgn)
{
    if (!rgn)
        return paramErr;
    if (!matrix)
        return noErr;
    gaddr m = (gaddr)matrix;
    if (rd32(m + 4) || rd32(m + 12)) /* rotation and skew: not a region's shape any more */
        return codecUnimpErr;
    double sx = (int32_t)rd32(m) / 65536.0, sy = (int32_t)rd32(m + 16) / 65536.0;
    double tx = (int32_t)rd32(m + 24) / 65536.0, ty = (int32_t)rd32(m + 28) / 65536.0;
    if (sx != 1.0 || sy != 1.0) {
        gaddr a = tb_NewPtr(8, false, true), b = tb_NewPtr(8, false, true);
        qrect_put(a, (qrect){ 0, 0, 1000, 1000 });
        qrect_put(b, (qrect){ 0, 0, (int16_t)(1000 * sy), (int16_t)(1000 * sx) });
        tb_MapRgn((gaddr)rgn, a, b);
        tb_DisposePtr(a);
        tb_DisposePtr(b);
    }
    tb_OffsetRgn((gaddr)rgn, (int16_t)lround(tx), (int16_t)lround(ty));
    return noErr;
}

int32_t tb_DragAlignedGrayRgn(int32_t theRgn, int32_t startPt, gaddr boundsRect, gaddr slopRect, int16_t axis,
                              int32_t actionProc, gaddr alignmentRect, int32_t alignmentProc)
{
    /* every place draws as fast here: no alignment to make */
    return tb_DragGrayRgn((gaddr)theRgn, (uint32_t)startPt, boundsRect, slopRect, axis, (gaddr)actionProc);
}

/* The main screen's rectangle less the menu bar. */
int16_t tb_GetBestDeviceRect(gaddr gdh, gaddr rp)
{
    gaddr dev = tb_GetMainDevice();
    if (gdh)
        wr32(gdh, dev);
    if (rp && dev) {
        qrect r = qrect_get(rd32(dev) + 34); /* gdRect */
        r.top += (int16_t)rd16(0x0BAA);      /* MBarHeight */
        qrect_put(rp, r);
    }
    return dev ? noErr : paramErr;
}

/* ---- Pixel formats ---- */

#define MAX_PIXFMT 16
static struct {
    uint32_t format;
    uint8_t info[48];
} pixfmts[MAX_PIXFMT];

/* ICMPixelFormatInfo: size 0, formatFlags 4, bitsPerPixel[14] 8, defaultGammaLevel 36. */
int16_t tb_ICMGetPixelFormatInfo(int32_t PixelFormat, int32_t theInfo)
{
    gaddr info = (gaddr)theInfo;
    if (!info)
        return paramErr;
    uint32_t size = rd32(info), f = (uint32_t)PixelFormat;
    if (size < 36)
        return paramErr;
    for (int i = 0; i < MAX_PIXFMT; i++)
        if (pixfmts[i].format == f && f) {
            gput(info + 4, pixfmts[i].info + 4, (size > 40 ? 40 : size) - 4);
            return noErr;
        }
    int bits = 0;
    uint32_t flags = 0;
    switch (f) {
    case 1: case 2: case 4: case 8: case 16: case 24: case 32: bits = (int)f; break;
    case 33: case 34: case 36: case 40: bits = (int)f - 32; break;
    case 0x62313667: /* 'b16g' */ case 0x6231364C: /* 'b16L' */ case 0x62353635: bits = 16; break;
    case 0x62323467: /* 'b24g' */ bits = 24; break;
    case 0x62333261: /* 'b32a' */ case 0x41424752: /* 'ABGR' */ case 0x42475241: /* 'BGRA' */
    case 0x52474241: /* 'RGBA' */ case 0x72343038: /* 'r408' */ case 0x76343038: /* 'v408' */ bits = 32; break;
    case 0x32767579: /* '2vuy' */ case 0x79757673: /* 'yuvs' */ case 0x79757632: /* 'yuv2' */ case 0x79757975:
        bits = 16;
        break;
    case 0x79343230: /* 'y420' */
        flags = 1; /* kICMPixelFormatIsPlanarMask: three planes */
        gmemset(info + 4, 0, 32);
        wr32(info + 4, flags);
        wr16(info + 8, 8);
        wr16(info + 10, 2);
        wr16(info + 12, 2);
        return noErr;
    default: return paramErr;
    }
    gmemset(info + 4, 0, 32);
    wr32(info + 4, flags);
    wr16(info + 8, (uint16_t)bits);
    if (size >= 40)
        wr32(info + 36, 0);
    return noErr;
}

int16_t tb_ICMSetPixelFormatInfo(int32_t PixelFormat, int32_t theInfo)
{
    gaddr info = (gaddr)theInfo;
    if (!info || rd32(info) < 36)
        return paramErr;
    int slot = -1;
    for (int i = 0; i < MAX_PIXFMT; i++)
        if (pixfmts[i].format == (uint32_t)PixelFormat || (!pixfmts[i].format && slot < 0))
            slot = i;
    if (slot < 0)
        return memFullErr;
    pixfmts[slot].format = (uint32_t)PixelFormat;
    memset(pixfmts[slot].info, 0, sizeof pixfmts[slot].info);
    gget(pixfmts[slot].info, info, rd32(info) > 40 ? 40 : rd32(info));
    return noErr;
}

/* ---- QuadToQuadMatrix: the projective map of one quadrilateral onto another ---- */

/* The map of the unit square onto a quadrilateral (Heckbert's). */
static void square_to_quad(const double q[4][2], double m[3][3])
{
    double x0 = q[0][0], y0 = q[0][1], x1 = q[1][0], y1 = q[1][1], x2 = q[2][0], y2 = q[2][1], x3 = q[3][0],
           y3 = q[3][1];
    double sx = x0 - x1 + x2 - x3, sy = y0 - y1 + y2 - y3;
    double g = 0, h = 0;
    if (fabs(sx) > 1e-12 || fabs(sy) > 1e-12) {
        double dx1 = x1 - x2, dx2 = x3 - x2, dy1 = y1 - y2, dy2 = y3 - y2, den = dx1 * dy2 - dx2 * dy1;
        g = (sx * dy2 - dx2 * sy) / den;
        h = (dx1 * sy - sx * dy1) / den;
    }
    /* row vectors: [x y 1] * m, as QuickTime's matrices */
    m[0][0] = x1 - x0 + g * x1; m[0][1] = y1 - y0 + g * y1; m[0][2] = g;
    m[1][0] = x3 - x0 + h * x3; m[1][1] = y3 - y0 + h * y3; m[1][2] = h;
    m[2][0] = x0;               m[2][1] = y0;               m[2][2] = 1;
}

static bool invert3(const double a[3][3], double o[3][3])
{
    double det = a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
                 a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
    if (fabs(det) < 1e-12)
        return false;
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) {
            int r0 = (j + 1) % 3, r1 = (j + 2) % 3, c0 = (i + 1) % 3, c1 = (i + 2) % 3;
            o[i][j] = (a[r0][c0] * a[r1][c1] - a[r0][c1] * a[r1][c0]) / det;
        }
    return true;
}

bool icm_quad_map(const double s[4][2], const double d[4][2], double m[3][3])
{
    double a[3][3], b[3][3], ai[3][3];
    square_to_quad(s, a);
    square_to_quad(d, b);
    if (!invert3(a, ai))
        return false;
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            m[i][j] = ai[i][0] * b[0][j] + ai[i][1] * b[1][j] + ai[i][2] * b[2][j];
    double norm = m[2][2] != 0 ? m[2][2] : 1;
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            m[i][j] /= norm;
    return true;
}

int16_t tb_QuadToQuadMatrix(gaddr source, gaddr dest, gaddr map)
{
    if (!source || !dest || !map)
        return paramErr;
    double s[4][2], d[4][2];
    for (int i = 0; i < 4; i++)
        for (int k = 0; k < 2; k++) {
            s[i][k] = (int32_t)rd32(source + (uint32_t)(i * 8 + k * 4)) / 65536.0;
            d[i][k] = (int32_t)rd32(dest + (uint32_t)(i * 8 + k * 4)) / 65536.0;
        }
    double m[3][3];
    if (!icm_quad_map(s, d, m))
        return paramErr;
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) /* the last column is Fract (2.30), the rest Fixed */
            wr32(map + (uint32_t)(i * 12 + j * 4), (uint32_t)(int32_t)lround(m[i][j] * (j == 2 ? 1073741824.0 : 65536.0)));
    return noErr;
}

/* ---- Sequences: information, memory, completions ---- */

static bool any_seq(int32_t id) { return icm_dseq_exists(id) || icm_csequence_exists(id); }

int16_t tb_ICMSequenceGetInfo(int32_t seqID, int32_t which, gaddr data)
{
    if (!any_seq(seqID) || !data)
        return paramErr;
    wr32(data, 0); /* task weight and name: none */
    return noErr;
}

int16_t tb_ICMSequenceSetInfo(int32_t seqID, int32_t which, gaddr data, int32_t dataSize)
{
    return any_seq(seqID) ? noErr : paramErr;
}

/* We draw straight into the destination: no image or screen buffer. */
int16_t tb_GetDSequenceImageBuffer(int32_t seqID, gaddr gworld)
{
    if (gworld)
        wr32(gworld, 0);
    return icm_dseq_exists(seqID) ? noErr : paramErr;
}

int16_t tb_GetDSequenceScreenBuffer(int32_t seqID, gaddr gworld) { return tb_GetDSequenceImageBuffer(seqID, gworld); }

static bool same_image(const qt_video_format *f, gaddr d)
{
    return d && f && rd32(d + 4) == f->format && (int16_t)rd16(d + 32) == f->width &&
           (int16_t)rd16(d + 34) == f->height && (int16_t)rd16(d + 82) == f->depth;
}

int16_t tb_CDSequenceEquivalentImageDescription(int32_t seqID, int32_t newDesc, gaddr equivalent)
{
    const qt_video_format *f = icm_dseq_format(seqID);
    if (!f)
        return paramErr;
    if (equivalent)
        wr8(equivalent, same_image(f, desc_ptr(newDesc)));
    return noErr;
}

int16_t tb_CDSequenceEquivalentImageDescriptionS(int32_t seqID, int32_t newDesc, gaddr equivalent, gaddr canSwitch)
{
    const qt_video_format *f = icm_dseq_format(seqID);
    if (!f)
        return paramErr;
    gaddr d = desc_ptr(newDesc);
    if (equivalent)
        wr8(equivalent, same_image(f, d));
    if (canSwitch) /* any codec we decode */
        wr8(canSwitch, d && (qt_codec_decodes(rd32(d + 4)) || icm_is_effect(rd32(d + 4))));
    return noErr;
}

int16_t tb_ReplaceDSequenceImageDescription(int32_t seqID, int32_t newDesc)
{
    return icm_dseq_replace(seqID, desc_ptr(newDesc));
}

int16_t tb_SetSequenceProgressProc(int32_t seqID, gaddr progressProc) { return any_seq(seqID) ? noErr : paramErr; }
int16_t tb_ICMShieldSequenceCursor(int32_t seqID) { return any_seq(seqID) ? noErr : paramErr; }
int16_t tb_ICMSequenceLockBits(int32_t seqID, int32_t dst, int32_t flags) { return any_seq(seqID) ? noErr : paramErr; }
int16_t tb_ICMSequenceUnlockBits(int32_t seqID, int32_t flags) { return any_seq(seqID) ? noErr : paramErr; }
int16_t tb_SetDSequenceTimeCode(int32_t seqID, gaddr timeCodeFormat, gaddr timeCodeTime)
{
    return icm_dseq_exists(seqID) ? noErr : paramErr;
}
int16_t tb_CDSequenceInvalidate(int32_t seqID, int32_t invalRgn) { return any_seq(seqID) ? noErr : paramErr; }
int16_t tb_CDSequenceSetTimeBase(int32_t seqID, gaddr base) { return any_seq(seqID) ? noErr : paramErr; }

/* No chains of sequences here: a sequence is its own only member. */
int16_t tb_ICMSequenceGetChainMember(int32_t seqID, gaddr retSeqID, int32_t flags)
{
    if (retSeqID)
        wr32(retSeqID, 0);
    return any_seq(seqID) ? noErr : paramErr;
}

/* Our codecs don't hit-test their images (only sprites' did). */
int16_t tb_PtInDSequenceData(int32_t seqID, gaddr data, int32_t dataSize, int32_t where, gaddr hit)
{
    if (hit)
        wr8(hit, 0);
    return icm_dseq_exists(seqID) ? noErr : paramErr;
}

int16_t tb_HitTestDSequenceData(int32_t seqID, gaddr data, int32_t dataSize, int32_t where, gaddr hit, int32_t hitFlags)
{
    if (hit)
        wr32(hit, 0);
    return icm_dseq_exists(seqID) ? noErr : paramErr;
}

int16_t tb_CDSequenceNewMemory(int32_t seqID, gaddr data, int32_t dataSize, int32_t dataUse, int32_t memoryGoneProc,
                               gaddr refCon)
{
    if (!data)
        return paramErr;
    gaddr p = tb_NewPtr(dataSize, false, true);
    wr32(data, p);
    return p ? noErr : memFullErr;
}

int16_t tb_CDSequenceDisposeMemory(int32_t seqID, int32_t data)
{
    if (data)
        tb_DisposePtr((gaddr)data);
    return noErr;
}

/* ICMCompletionProcRecord: proc, refcon; the proc is
 * pascal void (OSErr result, short flags, long refcon). */
static void complete(int16_t err, int16_t flag, gaddr rec)
{
    if (!rec || !rd32(rec))
        return;
    cpu68k *c = g_cpu;
    gaddr sp0 = c->a[7];
    cpu_push16(c, (uint16_t)err);
    cpu_push16(c, (uint16_t)flag);
    cpu_push32(c, rd32(rec + 4));
    guest_call(rd32(rec));
    guest_result(sp0, 0);
}

void tb_ICMDecompressComplete(int32_t seqID, int16_t err, int16_t flag, int32_t completionRtn)
{
    complete(err, flag, (gaddr)completionRtn);
}

int16_t tb_ICMDecompressCompleteS(int32_t seqID, int16_t err, int16_t flag, int32_t completionRtn)
{
    complete(err, flag, (gaddr)completionRtn);
    return noErr;
}

/* ---- Data sources ---- */

/* CDSequenceDataSource: recordSize 0, next 4, seqID 8, sourceID 12,
 * sourceType 16, sourceInputNumber 20, dataPtr 24, dataDescription 28,
 * changeSeed 32, transferProc 36, transferRefcon 40, dataSize 44,
 * dataQueue 48, originalDataPtr 52, originalDataSize 56,
 * originalDataDescription 60, originalDataDescriptionSeed 64. */
#define MAX_SOURCES 32
static gaddr sources[MAX_SOURCES];

static int source_slot(int32_t id)
{
    for (int i = 0; i < MAX_SOURCES; i++)
        if (sources[i] && sources[i] == (gaddr)id)
            return i;
    return -1;
}

int16_t tb_CDSequenceNewDataSource(int32_t seqID, gaddr sourceID, int32_t sourceType, int32_t sourceInputNumber,
                                   int32_t dataDescription, int32_t transferProc, gaddr refCon)
{
    if (!sourceID || !any_seq(seqID))
        return paramErr;
    wr32(sourceID, 0);
    int i = 0;
    while (i < MAX_SOURCES && sources[i])
        i++;
    if (i == MAX_SOURCES)
        return memFullErr;
    gaddr r = tb_NewPtr(68, true, true);
    if (!r)
        return memFullErr;
    wr32(r, 68);
    wr32(r + 8, (uint32_t)seqID);
    wr32(r + 12, r);
    wr32(r + 16, (uint32_t)sourceType);
    wr32(r + 20, (uint32_t)sourceInputNumber);
    wr32(r + 28, (uint32_t)dataDescription);
    wr32(r + 36, (uint32_t)transferProc);
    wr32(r + 40, refCon);
    wr32(r + 60, (uint32_t)dataDescription);
    sources[i] = r;
    wr32(sourceID, r);
    return noErr;
}

int16_t tb_CDSequenceDisposeDataSource(int32_t sourceID)
{
    int i = source_slot(sourceID);
    if (i < 0)
        return paramErr;
    tb_DisposePtr(sources[i]);
    sources[i] = 0;
    return noErr;
}

int16_t tb_CDSequenceSetSourceData(int32_t sourceID, gaddr data, int32_t dataSize)
{
    int i = source_slot(sourceID);
    if (i < 0)
        return paramErr;
    gaddr r = sources[i];
    wr32(r + 24, data);
    wr32(r + 44, (uint32_t)dataSize);
    wr32(r + 52, data);
    wr32(r + 56, (uint32_t)dataSize);
    wr32(r + 32, rd32(r + 32) + 1);
    return noErr;
}

int16_t tb_CDSequenceChangedSourceData(int32_t sourceID)
{
    int i = source_slot(sourceID);
    if (i < 0)
        return paramErr;
    wr32(sources[i] + 32, rd32(sources[i] + 32) + 1);
    return noErr;
}

int16_t tb_CDSequenceSetSourceDataQueue(int32_t sourceID, int32_t dataQueue)
{
    int i = source_slot(sourceID);
    if (i < 0)
        return paramErr;
    wr32(sources[i] + 48, (uint32_t)dataQueue);
    return noErr;
}

int16_t tb_CDSequenceGetDataSource(int32_t seqID, gaddr sourceID, int32_t sourceType, int32_t sourceInputNumber)
{
    if (!sourceID)
        return paramErr;
    wr32(sourceID, 0);
    for (int i = 0; i < MAX_SOURCES; i++) {
        gaddr r = sources[i];
        if (r && (int32_t)rd32(r + 8) == seqID && (int32_t)rd32(r + 16) == sourceType &&
            (int32_t)rd32(r + 20) == sourceInputNumber) {
            wr32(sourceID, r);
            return noErr;
        }
    }
    return paramErr;
}

void icm_sources_drop(int32_t seq)
{
    for (int i = 0; i < MAX_SOURCES; i++)
        if (sources[i] && (int32_t)rd32(sources[i] + 8) == seq) {
            tb_DisposePtr(sources[i]);
            sources[i] = 0;
        }
}

void icm_more_reset(void)
{
    qt_effect_dialogs_reset();
    memset(sources, 0, sizeof sources);
    memset(transcoders, 0, sizeof transcoders);
    memset(cpix, 0, sizeof cpix);
    memset(pixfmts, 0, sizeof pixfmts);
}

/* ---- Effects ---- */

static const struct {
    uint32_t type;
    const char *name;
    int sources;
} effects[] = {
    { 0x64736C76, "Cross Fade", 2 },    /* 'dslv' */
    { 0x626C6E64, "Alpha Compositor", 2 }, /* 'blnd' */
    { 0x736D7074, "Wipe", 2 },          /* 'smpt' */
    { 0x736D7032, "Iris", 2 },          /* 'smp2' */
    { 0x736D7033, "Radial", 2 },        /* 'smp3' */
    { 0x736D7034, "Matrix Wipe", 2 },   /* 'smp4' */
    { 0x70757368, "Push", 2 },          /* 'push' */
    { 0x736C6964, "Slide", 2 },         /* 'slid' */
    { 0x7A6F6F6D, "Zoom", 2 },          /* 'zoom' */
    { 0x626C7572, "Blur", 1 },          /* 'blur' */
    { 0x73687270, "Sharpen", 1 },       /* 'shrp' */
    { 0x65646765, "Edge Detection", 1 }, /* 'edge' */
    { 0x656D6273, "Emboss", 1 },        /* 'embs' */
    { 0x74696E74, "Color Tint", 1 },    /* 'tint' */
    { 0x736F6C72, "Solarize", 1 },      /* 'solr' */
    { 0x666D6E73, "Film Noise", 1 },    /* 'fmns' */
    { 0x6272636F, "Brightness and Contrast", 1 }, /* 'brco' */
    { 0x6761696E, "Alpha Gain", 1 },    /* 'gain' */
    { 0x72676262, "RGB Balance", 1 },   /* 'rgbb' */
    { 0x68736C62, "HSL Balance", 1 },   /* 'hslb' */
    { 0x7269706C, "Ripple", 1 },        /* 'ripl' */
    { 0x66697265, "Fire", 0 },          /* 'fire' */
    { 0x636C6F75, "Clouds", 0 },        /* 'clou' */
    { 0x636B6579, "Chroma Key", 2 },    /* 'ckey' */
    { 0x6D706C6F, "Implode", 2 },       /* 'mplo' */
    { 0x78706C6F, "Explode", 2 },       /* 'xplo' */
    { 0x6D617474, "Gradient Wipe", 2 }, /* 'matt' */
    { 0x74726176, "Travelling Matte", 3 }, /* 'trav' */
};
#define NEFFECTS (sizeof effects / sizeof effects[0])

static int effect_index(uint32_t type)
{
    for (size_t i = 0; i < NEFFECTS; i++)
        if (effects[i].type == type)
            return (int)i;
    return -1;
}

bool icm_is_effect(uint32_t type) { return effect_index(type) >= 0; }

bool icm_effect_name(uint32_t type, char *out, size_t n)
{
    int k = effect_index(type);
    if (k < 0 || !n)
        return false;
    snprintf(out, n, "%s", effects[k].name);
    return true;
}

int16_t tb_MakeImageDescriptionForEffect(int32_t effectType, gaddr idh)
{
    if (!idh)
        return paramErr;
    wr32(idh, 0);
    gaddr h = tb_NewHandle(86, false, true);
    if (!h)
        return memFullErr;
    gaddr d = rd32(h);
    wr32(d, 86);
    wr32(d + 4, (uint32_t)effectType);
    wr32(d + 20, fourcc("appl"));
    wr32(d + 36, 72u << 16);
    wr32(d + 40, 72u << 16);
    wr16(d + 48, 1);
    int k = effect_index((uint32_t)effectType);
    const char *name = k >= 0 ? effects[k].name : "";
    wr8(d + 50, (uint8_t)strlen(name));
    gput(d + 51, name, (uint32_t)strlen(name));
    wr16(d + 82, 24);
    wr16(d + 84, 0xFFFF);
    wr32(idh, h);
    return noErr;
}

/* QTGetEffectsList: an atom container of 'name' (C strings) and 'type'
 * atoms, ID 1 on, the effects with sources in the range asked. */
int16_t tb_QTGetEffectsList(gaddr returnedList, int32_t minSources, int32_t maxSources, int32_t getOptions)
{
    if (!returnedList)
        return paramErr;
    icm_extension_effects_register();
    gaddr c = qt_atoms_new();
    if (!c)
        return memFullErr;
    uint32_t id = 1;
    int16_t err = noErr;
    for (size_t i = 0; i < NEFFECTS && !err; i++) {
        if (effects[i].sources < minSources || (maxSources >= 0 && effects[i].sources > maxSources))
            continue;
        qt_atoms_insert(c, 0, fourcc("name"), id, 0, effects[i].name, (uint32_t)strlen(effects[i].name) + 1, &err);
        uint8_t t[4] = { (uint8_t)(effects[i].type >> 24), (uint8_t)(effects[i].type >> 16),
                         (uint8_t)(effects[i].type >> 8), (uint8_t)effects[i].type };
        if (!err)
            qt_atoms_insert(c, 0, fourcc("type"), id, 0, t, 4, &err);
        id++;
    }
    /* other effects: 'eff ' components not ours, which take their sources (two, say, unknown) */
    for (uint32_t cid = 0; !err && (cid = components_find_next(cid, 0x65666620 /* 'eff ' */, 0, 0)) != 0;) {
        uint32_t ty, sub, man;
        char name[64];
        if (!components_describe(cid, &ty, &sub, &man) || effect_index(sub) >= 0 || minSources > 2)
            continue;
        if (!components_name(cid, name, sizeof name) || !name[0])
            snprintf(name, sizeof name, "%c%c%c%c", (char)(sub >> 24), (char)(sub >> 16), (char)(sub >> 8), (char)sub);
        qt_atoms_insert(c, 0, fourcc("name"), id, 0, name, (uint32_t)strlen(name) + 1, &err);
        uint8_t t[4] = { (uint8_t)(sub >> 24), (uint8_t)(sub >> 16), (uint8_t)(sub >> 8), (uint8_t)sub };
        if (!err)
            qt_atoms_insert(c, 0, fourcc("type"), id, 0, t, 4, &err);
        id++;
    }
    wr32(returnedList, err ? 0 : c);
    if (err)
        tb_DisposeHandle(c);
    return err;
}

int16_t tb_QTGetEffectsListExtended(gaddr returnedList, int32_t minSources, int32_t maxSources, int32_t getOptions,
                                    int32_t majorClass, int32_t minorClass, int32_t filterProc, gaddr filterRefCon)
{
    return tb_QTGetEffectsList(returnedList, minSources, maxSources, getOptions);
}

/* ---- The effects as 'eff ' components ----
 *
 * QuickTime 3 found its effects as components of type 'eff ', the
 * effect's type the subtype, which programs list and open for their
 * names and parameter descriptions (qt_effect_params.c), and render
 * through the decompression sequences. */

static int32_t eff_call(qtc_call *k)
{
    if (!k->call)
        return qtcBadSelector;
    int e = effect_index(k->cls->subtype);
    switch (k->what) {
    case 0x0000: { /* ImageCodecGetCodecInfo(info) */
        gaddr info = k->a[0];
        if (!info || e < 0)
            return paramErr;
        gmemset(info, 0, 72);
        size_t n = strlen(effects[e].name);
        wr8(info, (uint8_t)n);
        gput(info + 1, effects[e].name, (uint32_t)n);
        wr16(info + 32, 1);              /* version */
        wr16(info + 34, 1);              /* revision level */
        wr32(info + 36, 0x6170706C);     /* 'appl' */
        wr32(info + 40, 0x20);           /* codecInfoDoes32 */
        wr32(info + 48, 0x60);           /* codecInfoDepth24 | codecInfoDepth32 */
        wr8(info + 53, 128);             /* decompress speed */
        wr16(info + 60, 1);
        wr16(info + 62, 1);
        return noErr;
    }
    case 0x001B: /* ImageCodecGetParameterListHandle(Handle *): the description as an 'atms' resource */
        return qt_effect_parameter_list(k->cls->subtype, k->a[0], true);
    case 0x001C: /* ImageCodecGetParameterList(QTAtomContainer *) */
        return qt_effect_parameter_list(k->cls->subtype, k->a[0], false);
    case 0x001D: case 0x001E: case 0x001F: case 0x0020: /* the standard parameter dialog */
        return qt_effect_codec_dialog(k->cls->subtype, (uint32_t)k->what, k->a);
    case 0x0024: /* ImageCodecValidateParameters(parameters, flags, *valid) */
        if (k->a[2])
            wr8(k->a[2], 1);
        return noErr;
    }
    return qtcBadSelector;
}

static qtc_class eff_classes[NEFFECTS];

/* ---- Third-party effects in the Extensions folder ----
 * QuickTime registered every component file in the Extensions folder at
 * start-up; the effects among them ('eff ' components: Buena Software's
 * Effects Pack, say) are registered here, once a run, when a program
 * enters QuickTime or asks for the effects, so QTGetEffectsList and the
 * standard parameter dialog list them without the program registering
 * them.  A file whose 'thng' resources hold none stays closed. */
static bool extension_effects_done;

static void effect_file(const char *path)
{
    mac_file mf;
    if (!appledouble_read_meta(path, &mf))
        return;
    bool thng = false;
    rsrc_index idx;
    char err[128];
    if (mf.rsrc && rsrc_parse(mf.rsrc, mf.rsrc_len, &idx, err, sizeof err)) {
        for (size_t i = 0; i < idx.count && !thng; i++)
            thng = idx.entries[i].type == 0x74686E67u && idx.entries[i].data_len >= 12 && /* 'thng' */
                   !memcmp(rsrc_data(mf.rsrc, &idx, &idx.entries[i]), "eff ", 4);
        rsrc_index_free(&idx);
    }
    mac_file_free(&mf);
    if (!thng)
        return;
    char e[128];
    if (!appledouble_read(path, &mf, e, sizeof e))
        return;
    int16_t saved = tb_CurResFile();
    int16_t rn = mf.rsrc_len ? rm_open_host_file(path, mf.rsrc, (uint32_t)mf.rsrc_len, true) : -1;
    mac_file_free(&mf);
    if (rn < 0)
        return;
    int n = components_register_file(rn, 0x65666620 /* 'eff ' */);
    if (n <= 0)
        tb_CloseResFile(rn);
    tb_UseResFile(saved);
    LOGF(LOG_TRAPS, "QuickTime: %d effect%s from %s\n", n, n == 1 ? "" : "s", path);
}

static void effects_dir(const char *dir, int depth)
{
    DIR *d = opendir(dir);
    if (!d)
        return;
    struct dirent *e;
    while ((e = readdir(d))) {
        char path[1024];
        struct stat st;
        /* a "._" sidecar alone: a file of only a resource fork */
        if (e->d_name[0] == '.' && e->d_name[1] == '_' && e->d_name[2]) {
            snprintf(path, sizeof path, "%s/%s", dir, e->d_name + 2);
            if (lstat(path, &st))
                effect_file(path);
            continue;
        }
        if (e->d_name[0] == '.')
            continue;
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        if (stat(path, &st))
            continue;
        if (S_ISDIR(st.st_mode)) {
            if (depth > 0)
                effects_dir(path, depth - 1);
            continue;
        }
        effect_file(path);
    }
    closedir(d);
}

void icm_extension_effects_register(void)
{
    if (extension_effects_done || !g_mem)
        return;
    extension_effects_done = true;
    const char *sys = fm_system_folder_host();
    if (!sys || !*sys)
        return;
    char dir[1100];
    snprintf(dir, sizeof dir, "%s/Extensions", sys);
    effects_dir(dir, 2);
}

void icm_effect_components_register(void)
{
    extension_effects_done = false; /* a new run: its Extensions folder looked at again */
    for (size_t i = 0; i < NEFFECTS; i++) {
        eff_classes[i] = (qtc_class){ 0x65666620 /* 'eff ' */, effects[i].type, 0x6170706C, 0, effects[i].name,
                                      effects[i].name, 0x00010001, { "ImageCodec" }, 4, eff_call, 0 };
        qtc_register(&eff_classes[i]);
    }
}

/* Our effects all render in real time. */
int16_t tb_QTGetEffectSpeed(int32_t parameters, gaddr pFPS)
{
    if (pFPS)
        wr32(pFPS, 0); /* effectIsRealtime */
    return noErr;
}

/* A source's image at w by h (*w, *h 0: its own size). */
static uint8_t *source_image(int32_t seq, uint32_t type, int *w, int *h)
{
    for (int i = 0; i < MAX_SOURCES; i++) {
        gaddr r = sources[i];
        if (!r || (int32_t)rd32(r + 8) != seq || rd32(r + 16) != type || !rd32(r + 24))
            continue;
        int iw, ih;
        int16_t err;
        uint8_t *img = icm_decode(desc_ptr((int32_t)rd32(r + 28)), rd32(r + 24), (int32_t)rd32(r + 44), &iw, &ih, &err);
        if (!img)
            return NULL;
        if (*w <= 0 || *h <= 0 || (iw == *w && ih == *h)) {
            *w = iw;
            *h = ih;
            return img;
        }
        uint8_t *s = bb_malloc((size_t)*w * (size_t)*h * 4, BB_BYTES);
        for (int y = 0; s && y < *h; y++)
            for (int x = 0; x < *w; x++)
                memcpy(s + ((size_t)y * (size_t)*w + (size_t)x) * 4,
                       img + ((size_t)(y * ih / *h) * (size_t)iw + (size_t)(x * iw / *w)) * 4, 4);
        bb_free(img);
        return s;
    }
    return NULL;
}

static const uint8_t *px(const uint8_t *img, int w, int h, int x, int y)
{
    x = clampi(x, 0, w - 1);
    y = clampi(y, 0, h - 1);
    return img + ((size_t)y * (size_t)w + (size_t)x) * 4;
}

/* A 3x3 kernel (sum div, plus bias) over the image. */
static void convolve(const uint8_t *a, uint8_t *o, int w, int h, const int k[9], int div, int bias)
{
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            for (int c = 0; c < 3; c++) {
                int s = 0;
                for (int j = 0; j < 9; j++)
                    s += k[j] * px(a, w, h, x + j % 3 - 1, y + j / 3 - 1)[c];
                o[((size_t)y * (size_t)w + (size_t)x) * 4 + (size_t)c] = (uint8_t)clampi(s / div + bias, 0, 255);
            }
            o[((size_t)y * (size_t)w + (size_t)x) * 4 + 3] = 255;
        }
}

/* Value noise: a lattice of hashed values, smoothly interpolated, in [0, 1]. */
static double lattice(int x, int y, uint32_t seed)
{
    uint32_t v = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u + seed * 2246822519u;
    v = (v ^ (v >> 13)) * 1274126177u;
    return (double)((v ^ (v >> 16)) & 0xFFFF) / 65535.0;
}

static double noise(double x, double y, uint32_t seed)
{
    int x0 = (int)floor(x), y0 = (int)floor(y);
    double fx = x - x0, fy = y - y0;
    fx = fx * fx * (3 - 2 * fx), fy = fy * fy * (3 - 2 * fy);
    double a = lattice(x0, y0, seed), b = lattice(x0 + 1, y0, seed);
    double c = lattice(x0, y0 + 1, seed), d = lattice(x0 + 1, y0 + 1, seed);
    return (a + (b - a) * fx) * (1 - fy) + (c + (d - c) * fx) * fy;
}

/* Four octaves of it. */
static double fractal(double x, double y, uint32_t seed)
{
    double v = 0, amp = 0.5, f = 1;
    for (int i = 0; i < 4; i++, amp /= 2, f *= 2)
        v += amp * noise(x * f, y * f, seed + (uint32_t)i);
    return v / 0.9375;
}

/* An effect parameter's data (ID 1) in the frame's atom container. */
static const uint8_t *effect_param(const uint8_t *c, size_t n, uint32_t name, uint32_t *len)
{
    *len = 0;
    uint32_t a = c ? qta_find(c, n, 0, name, 1) : 0;
    return a ? qta_data(c, n, a, len) : NULL;
}

uint8_t *icm_effect_render(int32_t seq, uint32_t type, gaddr params, int32_t size, gaddr frameTime, int *w, int *h)
{
    int k = effect_index(type);
    if (k < 0)
        return NULL;
    /* the point in the effect: the frame's time within its virtual span */
    double t = 0;
    if (frameTime) {
        int64_t value = (int64_t)((uint64_t)rd32(frameTime) << 32 | rd32(frameTime + 4));
        int32_t rsize = (int32_t)rd32(frameTime + 20), vdur = rsize >= 48 ? (int32_t)rd32(frameTime + 44) : 0;
        int64_t vstart = rsize >= 48 ? (int64_t)((uint64_t)rd32(frameTime + 36) << 32 | rd32(frameTime + 40)) : 0;
        int32_t dur = (int32_t)rd32(frameTime + 12);
        if (vdur > 0)
            t = (double)(value - vstart) / vdur;
        else if (dur > 0)
            t = (double)value / dur;
    }
    uint8_t *a = effects[k].sources ? source_image(seq, fourcc("srcA"), w, h) : NULL;
    if ((effects[k].sources && !a) || *w <= 0 || *h <= 0) {
        bb_free(a);
        return NULL;
    }
    uint8_t *b = effects[k].sources > 1 ? source_image(seq, fourcc("srcB"), w, h) : NULL;
    int mw = *w, mh = *h;
    uint8_t *c = source_image(seq, fourcc("srcC"), &mw, &mh);
    if (c && (mw != *w || mh != *h)) {
        bb_free(c);
        c = NULL;
    }
    /* the parameters, as host bytes */
    uint8_t *pc = NULL;
    size_t pn = params && size > 0 && size < (1 << 20) ? (size_t)size : 0;
    if (pn) {
        pc = bb_malloc(pn, BB_BYTES);
        gget(pc, params, (uint32_t)pn);
    }
    const uint8_t *src[3] = { a, b, c };
    uint8_t *o = icm_effect_apply(type, pc, pn, t, src, *w, *h);
    bb_free(a);
    bb_free(b);
    bb_free(c);
    bb_free(pc);
    return o;
}

int icm_effect_sources(uint32_t type)
{
    int k = effect_index(type);
    return k < 0 ? -1 : effects[k].sources;
}

uint8_t *icm_effect_apply(uint32_t type, const uint8_t *pc, size_t pn, double t, const uint8_t *const src[3], int W, int H)
{
    int k = effect_index(type);
    if (k < 0 || W <= 0 || H <= 0 || (effects[k].sources && !src[0]) || (effects[k].sources > 1 && !src[1]))
        return NULL;
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    size_t n = (size_t)W * (size_t)H;
    const uint8_t *a = src[0], *b = src[1];
    uint8_t *blank = a ? NULL : bb_calloc(n, 4, BB_BYTES);
    if (!a)
        a = blank;
    uint8_t *o = bb_malloc(n * 4, BB_BYTES);
    if (!o || !a) {
        bb_free(blank);
        bb_free(o);
        return NULL;
    }
    memcpy(o, a, n * 4);
    double cx = W / 2.0, cy = H / 2.0;
#define NUM(t4, d) qt_effect_number(pc, pn, fourcc(t4), t, d, false)
#define FIX(t4, d) qt_effect_number(pc, pn, fourcc(t4), t, d, true)
    switch (type) {
    case 0x64736C76: /* cross fade */
    case 0x626C6E64: /* the compositor: B over A, as far as the effect has gone */
        for (size_t i = 0; i < n * 4; i++)
            o[i] = (uint8_t)(a[i] + (b[i] - a[i]) * t + 0.5);
        break;
    case 0x736D7074: /* the SMPTE wipes, iris, radial and matrix: B where the shape has reached */
    case 0x736D7032:
    case 0x736D7033:
    case 0x736D7034: {
        int code = (int)NUM("wpID", type == 0x736D7074 ? 1 : type == 0x736D7032 ? 119 : type == 0x736D7033 ? 201 : 301);
        double soft = NUM("soft", 0) / 100.0 * 0.25, border = NUM("bord", 0);
        uint16_t bc[3] = { 0, 0, 0 };
        qt_effect_color(pc, pn, fourcc("bclr"), t, bc);
        double maxr = sqrt(cx * cx + cy * cy);
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                double fx = (x + 0.5) / W, fy = (y + 0.5) / H, v; /* v: where in the effect B reaches here, 0-1 */
                switch (code) {
                case 2: v = fy; break;
                case 3: v = fmax(fx, fy); break;
                case 4: v = fmax(1 - fx, fy); break;
                case 5: v = fmax(1 - fx, 1 - fy); break;
                case 6: v = fmax(fx, 1 - fy); break;
                case 21: v = fabs(fx - 0.5) * 2; break;
                case 22: v = fabs(fy - 0.5) * 2; break;
                case 101: v = fmax(fabs(fx - 0.5), fabs(fy - 0.5)) * 2; break;
                case 102: v = fabs(fx - 0.5) + fabs(fy - 0.5); break;
                case 119: v = sqrt((x + 0.5 - cx) * (x + 0.5 - cx) + (y + 0.5 - cy) * (y + 0.5 - cy)) / maxr; break;
                case 201: case 202: {
                    double ang = atan2(x + 0.5 - cx, cy - (y + 0.5));
                    if (code == 202)
                        ang = -ang;
                    v = (ang < 0 ? ang + 2 * M_PI : ang) / (2 * M_PI);
                    break;
                }
                case 301: v = ((y * 8 / H) * 8 + x * 8 / W + 0.5) / 64; break;
                case 302: v = ((x * 8 / W) * 8 + y * 8 / H + 0.5) / 64; break;
                default: v = fx;
                }
                double reach = t * (1 + soft) - v; /* past the edge by */
                uint8_t *d = o + ((size_t)y * W + x) * 4;
                const uint8_t *sb = b + ((size_t)y * W + x) * 4;
                double k = soft > 0 ? reach / soft : reach >= 0;
                k = k < 0 ? 0 : k > 1 ? 1 : k;
                for (int c = 0; c < 4; c++)
                    d[c] = (uint8_t)(d[c] + (sb[c] - d[c]) * k + 0.5);
                if (border > 0 && t > 0 && t < 1 && reach < 0 && reach >= -border / (W > H ? W : H)) /* the border ahead of B */
                    for (int c = 0; c < 3; c++)
                        d[c] = (uint8_t)(bc[c] >> 8);
            }
        break;
    }
    case 0x70757368: /* push: B pushes A out */
    case 0x736C6964: { /* slide: B slides in over A */
        int from = (int)NUM("from", 1); /* 0 left, 1 right, 2 top, 3 bottom */
        bool horiz = from < 2;
        int size = horiz ? W : H, off = (int)(size * t);
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                uint8_t *d = o + ((size_t)y * W + x) * 4;
                int p = horiz ? x : y, bp = from == 1 || from == 3 ? p - (size - off) : p + (size - off);
                if (bp >= 0 && bp < size)
                    memcpy(d, b + (horiz ? (size_t)y * W + bp : (size_t)bp * W + x) * 4, 4);
                else if (type == 0x70757368) {
                    int ap = from == 1 || from == 3 ? p + off : p - off;
                    if (ap >= 0 && ap < size)
                        memcpy(d, a + (horiz ? (size_t)y * W + ap : (size_t)ap * W + x) * 4, 4);
                }
            }
        break;
    }
    case 0x7A6F6F6D: { /* zoom: B grows from the centre */
        int zw = (int)(W * t), zh = (int)(H * t);
        int x0 = (W - zw) / 2, y0 = (H - zh) / 2;
        for (int y = 0; y < zh; y++)
            for (int x = 0; x < zw; x++)
                memcpy(o + ((size_t)(y0 + y) * W + x0 + x) * 4, px(b, W, H, x * W / zw, y * H / zh), 4);
        break;
    }
    case 0x626C7572: /* blur, sharpen: passes of a kernel */
    case 0x73687270: {
        static const int kb[9] = { 1, 2, 1, 2, 4, 2, 1, 2, 1 }, ks[9] = { 0, -1, 0, -1, 5, -1, 0, -1, 0 };
        int passes = clampi((int)NUM(type == 0x626C7572 ? "blur" : "shrp", 1), 1, 10);
        uint8_t *tmp = bb_malloc(n * 4, BB_BYTES);
        for (int k2 = 0; k2 < passes && tmp; k2++) {
            memcpy(tmp, o, n * 4);
            convolve(tmp, o, W, H, type == 0x626C7572 ? kb : ks, type == 0x626C7572 ? 16 : 1, 0);
        }
        bb_free(tmp);
        break;
    }
    case 0x65646765: { /* edges: light lines on black */
        static const int ke[9] = { -1, -1, -1, -1, 8, -1, -1, -1, -1 };
        convolve(a, o, W, H, ke, 1, 0);
        break;
    }
    case 0x656D6273: { /* emboss: grey, lit from the top left */
        static const int km[9] = { -2, -1, 0, -1, 1, 1, 0, 1, 2 };
        convolve(a, o, W, H, km, 1, 0);
        for (size_t i = 0; i < n; i++) {
            int g = (o[i * 4] * 30 + o[i * 4 + 1] * 59 + o[i * 4 + 2] * 11) / 100;
            o[i * 4] = o[i * 4 + 1] = o[i * 4 + 2] = (uint8_t)g;
        }
        break;
    }
    case 0x74696E74: { /* tint: the brightness from the dark colour to the light */
        uint16_t lt[3] = { 65535, 60395, 55255 }, dk[3] = { 10280, 5140, 0 };
        qt_effect_color(pc, pn, fourcc("fore"), t, lt);
        qt_effect_color(pc, pn, fourcc("back"), t, dk);
        for (size_t i = 0; i < n; i++) {
            double g = (a[i * 4] * 30 + a[i * 4 + 1] * 59 + a[i * 4 + 2] * 11) / 25500.0;
            for (int c = 0; c < 3; c++)
                o[i * 4 + (size_t)c] = (uint8_t)((dk[c] + (lt[c] - dk[c]) * g) / 257);
        }
        break;
    }
    case 0x736F6C72: { /* solarize: what is brighter than the threshold inverted */
        int th = (int)NUM("solr", 128);
        for (size_t i = 0; i < n * 4; i++)
            if ((i & 3) != 3 && a[i] > th)
                o[i] = (uint8_t)(255 - a[i]);
        break;
    }
    case 0x666D6E73: { /* film noise: dust, hairs, and fading to sepia */
        uint32_t seed = (uint32_t)(t * 1000) * 2654435761u + 1;
        int dust = (int)NUM("dust", 20), hairs = (int)NUM("hair", 0);
        double fade = NUM("fade", 0) / 100.0;
        for (size_t i = 0; i < n; i++) {
            seed = seed * 1103515245u + 12345u;
            if (fade > 0) {
                int g = (o[i * 4] * 30 + o[i * 4 + 1] * 59 + o[i * 4 + 2] * 11) / 100;
                int sep[3] = { clampi(g + 40, 0, 255), clampi(g + 20, 0, 255), g };
                for (int c = 0; c < 3; c++)
                    o[i * 4 + (size_t)c] = (uint8_t)(o[i * 4 + (size_t)c] + (sep[c] - o[i * 4 + (size_t)c]) * fade);
            }
            if (dust > 0 && (seed >> 16) % (uint32_t)(10000 / dust) == 0)
                o[i * 4] = o[i * 4 + 1] = o[i * 4 + 2] = (uint8_t)((seed >> 8) & 1 ? 0 : 255);
        }
        for (int k2 = 0; k2 < hairs / 10 && H > 4; k2++) { /* a few short dark curls */
            seed = seed * 1103515245u + 12345u;
            int hx = (int)((seed >> 8) % (uint32_t)W), hy = (int)((seed >> 4) % (uint32_t)H);
            for (int j = 0; j < H / 4 && hy + j < H; j++) {
                int xx = clampi(hx + (int)(3 * sin(j / 3.0)), 0, W - 1);
                memset(o + ((size_t)(hy + j) * W + xx) * 4, 0, 3);
            }
        }
        break;
    }
    case 0x6272636F: { /* brightness and contrast */
        double br = NUM("brig", 0), ct = NUM("cont", 0), k = (128 + ct) / 128;
        for (size_t i = 0; i < n * 4; i++)
            if ((i & 3) != 3)
                o[i] = (uint8_t)clampi((int)lround((a[i] - 128) * k + 128 + br), 0, 255);
        break;
    }
    case 0x6761696E: { /* alpha gain: alpha times the gain, plus the offset */
        double g = FIX("gain", 1), off = FIX("offs", 0);
        for (size_t i = 0; i < n; i++)
            o[i * 4 + 3] = (uint8_t)clampi((int)lround(a[i * 4 + 3] * g + off * 255), 0, 255);
        break;
    }
    case 0x72676262: { /* RGB balance: each channel in percent */
        double k[3] = { NUM("rbal", 100) / 100, NUM("gbal", 100) / 100, NUM("bbal", 100) / 100 };
        for (size_t i = 0; i < n; i++)
            for (int c = 0; c < 3; c++)
                o[i * 4 + (size_t)c] = (uint8_t)clampi((int)lround(a[i * 4 + (size_t)c] * k[c]), 0, 255);
        break;
    }
    case 0x68736C62: { /* HSL balance: the hue turned, saturation and lightness in percent */
        double hs = NUM("hmul", 0) / 360.0, sm = NUM("smul", 100) / 100, lm = NUM("vmul", 100) / 100;
        for (size_t i = 0; i < n; i++) {
            double r = a[i * 4] / 255.0, g = a[i * 4 + 1] / 255.0, bl = a[i * 4 + 2] / 255.0;
            double mx = fmax(r, fmax(g, bl)), mn = fmin(r, fmin(g, bl)), l = (mx + mn) / 2, h = 0, s = 0;
            if (mx > mn) {
                double dd = mx - mn;
                s = l > 0.5 ? dd / (2 - mx - mn) : dd / (mx + mn);
                h = mx == r ? (g - bl) / dd + (g < bl ? 6 : 0) : mx == g ? (bl - r) / dd + 2 : (r - g) / dd + 4;
                h /= 6;
            }
            h = fmod(h + hs + 1, 1);
            s = fmin(1, s * sm);
            l = fmin(1, l * lm);
            double q = l < 0.5 ? l * (1 + s) : l + s - l * s, p2 = 2 * l - q, rgb[3];
            for (int c = 0; c < 3; c++) {
                double tc = fmod(h + (1 - c) / 3.0 + 1, 1);
                rgb[c] = tc < 1 / 6.0 ? p2 + (q - p2) * 6 * tc : tc < 0.5 ? q : tc < 2 / 3.0 ? p2 + (q - p2) * (2 / 3.0 - tc) * 6 : p2;
                o[i * 4 + (size_t)c] = (uint8_t)clampi((int)lround(rgb[c] * 255), 0, 255);
            }
        }
        break;
    }
    case 0x7269706C: { /* ripple: rings from the centre, moving out with the time */
        double maxr = sqrt(cx * cx + cy * cy), amp0 = NUM("ampl", 4);
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                double dx = x + 0.5 - cx, dy = y + 0.5 - cy, r = sqrt(dx * dx + dy * dy);
                double amp = amp0 * (1 - r / (maxr + 1)), d = amp * sin(r / 6 - t * 4 * M_PI);
                int sx = (int)lround(x + (r > 0 ? dx / r * d : 0)), sy = (int)lround(y + (r > 0 ? dy / r * d : 0));
                memcpy(o + ((size_t)y * W + x) * 4, px(a, W, H, sx, sy), 4);
            }
        break;
    }
    case 0x66697265: { /* fire: flames rising (the direction), hottest at their base */
        double spread = NUM("sprd", 128) / 128.0, decay = NUM("decy", 8) / 8.0, water = NUM("watr", 0) / 255.0;
        double dir = NUM("rotc", 90) * M_PI / 180, ux = cos(dir), uy = sin(dir);
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                /* the distance from the base, along the flames */
                double along = ((x + 0.5 - cx) * ux - (y + 0.5 - cy) * uy) / (fabs(ux) * W + fabs(uy) * H) + 0.5;
                double across = ((x + 0.5 - cx) * uy + (y + 0.5 - cy) * ux) / (24.0 * (spread > 0.1 ? spread : 0.1));
                double v = fractal(across, along * H / 24.0 - t * 12, 7) * 1.4 - along * 1.1 * decay;
                v -= water * fractal(across * 2, along * 4, 13);
                v = v < 0 ? 0 : v > 1 ? 1 : v;
                uint8_t *d = o + ((size_t)y * W + x) * 4;
                d[0] = (uint8_t)clampi((int)(v * 3 * 255), 0, 255);
                d[1] = (uint8_t)clampi((int)((v * 3 - 1) * 255), 0, 255);
                d[2] = (uint8_t)clampi((int)((v * 3 - 2) * 255), 0, 255);
                d[3] = 255;
            }
        break;
    }
    case 0x636C6F75: { /* clouds: the cloud colour on the sky's, drifting the direction */
        uint16_t fg[3] = { 65535, 65535, 65535 }, bg[3] = { 17920, 30720, 56320 };
        qt_effect_color(pc, pn, fourcc("fgdc"), t, fg);
        qt_effect_color(pc, pn, fourcc("bckc"), t, bg);
        double dir = NUM("rotc", 0) * M_PI / 180;
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                double v = fractal(x / 48.0 + t * 3 * cos(dir), y / 48.0 - t * 3 * sin(dir), 11);
                v = v < 0.45 ? 0 : (v - 0.45) / 0.55;
                uint8_t *d = o + ((size_t)y * W + x) * 4;
                for (int c = 0; c < 3; c++)
                    d[c] = (uint8_t)((bg[c] + (fg[c] - bg[c]) * v) / 257);
                d[3] = 255;
            }
        break;
    }
    case 0x636B6579: { /* chroma key: A's pixels of the key colour show B (blue unless 'colr' says) */
        uint16_t key[3] = { 0, 0, 65535 };
        qt_effect_color(pc, pn, fourcc("colr"), t, key);
        int kr = key[0] >> 8, kg = key[1] >> 8, kb = key[2] >> 8;
        for (size_t i = 0; i < n; i++) {
            int dr = a[i * 4] - kr, dg = a[i * 4 + 1] - kg, db = a[i * 4 + 2] - kb;
            if (dr * dr + dg * dg + db * db < 48 * 48)
                memcpy(o + i * 4, b + i * 4, 4);
        }
        break;
    }
    case 0x6D706C6F: /* implode: A drawn in to the centre, B behind it */
    case 0x78706C6F: { /* explode: A blown out from the centre, fading, B behind it */
        bool in = type == 0x6D706C6F;
        double scale = in ? 1 - t : 1 + 3 * t, fade = in ? 1 : 1 - t;
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                uint8_t *d = o + ((size_t)y * W + x) * 4;
                memcpy(d, b + ((size_t)y * W + x) * 4, 4);
                if (scale <= 0.001)
                    continue;
                double sx = cx + (x + 0.5 - cx) / scale, sy = cy + (y + 0.5 - cy) / scale;
                if (sx < 0 || sy < 0 || sx >= W || sy >= H)
                    continue;
                const uint8_t *s = px(a, W, H, (int)sx, (int)sy);
                for (int c = 0; c < 4; c++)
                    d[c] = (uint8_t)(d[c] + (s[c] - d[c]) * fade + 0.5);
            }
        break;
    }
    case 0x6D617474: { /* gradient wipe: B where the matte (srcC, else left to right) is darker than the time */
        const uint8_t *m = src[2];
        double soft = NUM("soft", 10) / 100.0;
        soft = soft < 0.001 ? 0.001 : soft;
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                const uint8_t *mp = m ? m + ((size_t)y * W + x) * 4 : NULL;
                double g = mp ? (mp[0] * 30 + mp[1] * 59 + mp[2] * 11) / 25500.0 : (x + 0.5) / W;
                double v = (t * (1 + soft) - g) / soft; /* a soft edge */
                v = v < 0 ? 0 : v > 1 ? 1 : v;
                uint8_t *d = o + ((size_t)y * W + x) * 4;
                const uint8_t *sb = b + ((size_t)y * W + x) * 4;
                for (int c = 0; c < 4; c++)
                    d[c] = (uint8_t)(d[c] + (sb[c] - d[c]) * v + 0.5);
            }
        break;
    }
    case 0x74726176: { /* travelling matte: B through the matte's light, A through its dark */
        const uint8_t *m = src[2];
        for (size_t i = 0; m && i < n; i++) {
            double g = (m[i * 4] * 30 + m[i * 4 + 1] * 59 + m[i * 4 + 2] * 11) / 25500.0;
            for (int c = 0; c < 4; c++)
                o[i * 4 + (size_t)c] = (uint8_t)(a[i * 4 + (size_t)c] + (b[i * 4 + (size_t)c] - a[i * 4 + (size_t)c]) * g + 0.5);
        }
        break;
    }
    default:
        break;
    }
#undef NUM
#undef FIX
    bb_free(blank);
    return o;
}
