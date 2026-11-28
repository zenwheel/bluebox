/*
 * The Apple Event Manager's calls that take or give a descriptor's data by
 * pointer (docs/SDK.md).  A descriptor's data is kept as a Mac keeps it,
 * big-endian, so the Toolbox's own (an FSSpec in a Navigation reply, an
 * event's attributes, a coercion's result) and the program's are one; the
 * data of the types with numbers in them is converted at the call, the
 * program's side in host order: the integer and floating-point types, the
 * four-character codes, a process serial number, a Point, a Rect, an
 * FSSpec (whose host record is larger: its size is the host's).  Other
 * types (text, aliases, lists of bytes) are copied as they are.
 */
#include <string.h>

#include "sdk_internal.h"

/* How a type's data converts: its elements' width (0: bytes as they are),
 * or an FSSpec. */
enum { AE_FSSPEC = -1 };

static int width_of(DescType t)
{
    switch (t) {
    case 'shor': case 'qdpt': case 'qdrt':
        return 2;
    case 'long': case 'magn': case 'type': case 'enum': case 'keyw': case 'sign': case 'sing': case 'psn ':
    case 'prop':
        return 4;
    case 'doub': case 'comp':
        return 8;
    case 'fss ':
        return AE_FSSPEC;
    }
    return 0;
}

enum { GUEST_FSSPEC = 70 };

static void swap(uint8_t *p, size_t n, int w)
{
    for (size_t i = 0; i + (size_t)w <= n; i += (size_t)w)
        for (int a = 0, b = w - 1; a < b; a++, b--) {
            uint8_t t = p[i + a];
            p[i + a] = p[i + b];
            p[i + b] = t;
        }
}

/* The host's data as the guest's (big-endian, an FSSpec packed), in the
 * call's frame; *glen its guest length. */
static gaddr data_in(sdk_frame *f, DescType type, const void *data, Size len, int32_t *glen)
{
    *glen = 0;
    if (!data || len <= 0)
        return 0;
    int w = width_of(type);
    if (w == AE_FSSPEC && len >= (Size)sizeof(FSSpec)) {
        const FSSpec *s = data;
        gaddr g = sdk_alloc(f, GUEST_FSSPEC);
        wr16(g, (uint16_t)s->vRefNum);
        wr32(g + 2, (uint32_t)s->parID);
        gput(g + 6, s->name, 64);
        *glen = GUEST_FSSPEC;
        return g;
    }
    gaddr g = sdk_buf_in(f, data, (size_t)len);
    if (w > 1 && g) {
        uint8_t tmp[256];
        for (size_t at = 0; at < (size_t)len; at += sizeof tmp) {
            size_t n = (size_t)len - at < sizeof tmp ? (size_t)len - at : sizeof tmp;
            memcpy(tmp, (const uint8_t *)data + at, n);
            swap(tmp, n, w);
            gput(g + (uint32_t)at, tmp, (uint32_t)n);
        }
    }
    *glen = (int32_t)len;
    return g;
}

/* The guest's glen bytes at g into the host's buffer of max bytes, as the
 * host has them; returns the host's length of the whole. */
static Size data_out(DescType type, gaddr g, int32_t glen, void *data, Size max)
{
    int w = width_of(type);
    if (w == AE_FSSPEC && glen >= GUEST_FSSPEC) {
        FSSpec s;
        s.vRefNum = (SInt16)rd16(g);
        s.parID = (SInt32)rd32(g + 2);
        gget(s.name, g + 6, 64);
        if (data && max > 0)
            memcpy(data, &s, (size_t)(max < (Size)sizeof s ? max : (Size)sizeof s));
        return (Size)sizeof s;
    }
    size_t n = data && max > 0 ? (size_t)(max < glen ? max : glen) : 0;
    if (n) {
        gget(data, g, (uint32_t)n);
        if (w > 1)
            swap(data, n, w);
    }
    return glen;
}

/* The guest's length for a host buffer of max bytes of this type. */
static int32_t guest_max(DescType type, Size max)
{
    if (max <= 0)
        return 0;
    if (width_of(type) == AE_FSSPEC && max >= (Size)sizeof(FSSpec))
        return GUEST_FSSPEC;
    return max > 0x7FFFFFF0 ? 0x7FFFFFF0 : (int32_t)max;
}

OSErr AECreateDesc(DescType type, const void *data, Size size, AEDesc *result)
{
    sdk_frame f;
    sdk_enter(&f, "AECreateDesc");
    int32_t glen;
    gaddr gd = data_in(&f, type, data, size, &glen);
    gaddr gr = result ? sdk_alloc(&f, 8) : 0;
    OSErr e = (OSErr)tb_AECreateDesc((int32_t)type, gd, glen, gr);
    if (result) {
        result->descriptorType = (DescType)rd32(gr);
        result->dataHandle = (TBHandle)SDK_N(rd32(gr + 4));
    }
    sdk_leave(&f);
    return e;
}

static gaddr desc_in(sdk_frame *f, const AEDesc *d)
{
    if (!d)
        return 0;
    gaddr g = sdk_alloc(f, 8);
    wr32(g, (uint32_t)d->descriptorType);
    wr32(g + 4, SDK_G(d->dataHandle));
    return g;
}

static void desc_out(gaddr g, AEDesc *d)
{
    if (d && g) {
        d->descriptorType = (DescType)rd32(g);
        d->dataHandle = (TBHandle)SDK_N(rd32(g + 4));
    }
}

OSErr AECoercePtr(DescType type, const void *data, Size size, DescType toType, AEDesc *result)
{
    sdk_frame f;
    sdk_enter(&f, "AECoercePtr");
    int32_t glen;
    gaddr gd = data_in(&f, type, data, size, &glen);
    gaddr gr = result ? sdk_alloc(&f, 8) : 0;
    OSErr e = (OSErr)tb_AECoercePtr((int32_t)type, gd, glen, (int32_t)toType, gr);
    desc_out(gr, result);
    sdk_leave(&f);
    return e;
}

OSErr AEPutPtr(AEDescList *list, SInt32 index, DescType type, const void *data, Size size)
{
    sdk_frame f;
    sdk_enter(&f, "AEPutPtr");
    gaddr gl = desc_in(&f, list);
    int32_t glen;
    gaddr gd = data_in(&f, type, data, size, &glen);
    OSErr e = (OSErr)tb_AEPutPtr(gl, index, (int32_t)type, gd, glen);
    desc_out(gl, list);
    sdk_leave(&f);
    return e;
}

OSErr AEPutParamPtr(AERecord *record, AEKeyword keyword, DescType type, const void *data, Size size)
{
    sdk_frame f;
    sdk_enter(&f, "AEPutParamPtr");
    gaddr gr = desc_in(&f, record);
    int32_t glen;
    gaddr gd = data_in(&f, type, data, size, &glen);
    OSErr e = (OSErr)tb_AEPutParamPtr(gr, (int32_t)keyword, (int32_t)type, gd, glen);
    desc_out(gr, record);
    sdk_leave(&f);
    return e;
}

OSErr AEPutAttributePtr(AppleEvent *event, AEKeyword keyword, DescType type, const void *data, Size size)
{
    sdk_frame f;
    sdk_enter(&f, "AEPutAttributePtr");
    gaddr gr = desc_in(&f, event);
    int32_t glen;
    gaddr gd = data_in(&f, type, data, size, &glen);
    OSErr e = (OSErr)tb_AEPutAttributePtr(gr, (int32_t)keyword, (int32_t)type, gd, glen);
    desc_out(gr, event);
    sdk_leave(&f);
    return e;
}

/* The three "get a pointer's worth" calls: the item's data coerced to
 * desired, into the host's buffer.  Their guest buffer is the host's size
 * (an FSSpec's the guest's), and what comes back is converted by the type
 * it is. */
enum { GET_NTH, GET_PARAM, GET_ATTR };

static OSErr get_ptr(int which, const char *name, const AEDesc *from, SInt32 index, AEKeyword keyword,
                     DescType desired, AEKeyword *key_out, DescType *type_out, void *data, Size max, Size *size_out)
{
    sdk_frame f;
    sdk_enter(&f, name);
    gaddr gf = desc_in(&f, from);
    gaddr gk = sdk_alloc(&f, 4), gt = sdk_alloc(&f, 4), gs = sdk_alloc(&f, 4);
    wr32(gk, 0);
    wr32(gt, 0);
    wr32(gs, 0);
    int32_t gmax = guest_max(desired, max);
    gaddr gd = gmax ? sdk_alloc(&f, (size_t)gmax) : 0; /* only what the call writes comes back */
    OSErr e;
    if (which == GET_NTH)
        e = (OSErr)tb_AEGetNthPtr(gf, index, (int32_t)desired, gk, gt, gd, gmax, gs);
    else if (which == GET_PARAM)
        e = (OSErr)tb_AEGetParamPtr(gf, (int32_t)keyword, (int32_t)desired, gt, gd, gmax, gs);
    else
        e = (OSErr)tb_AEGetAttributePtr(gf, (int32_t)keyword, (int32_t)desired, gt, gd, gmax, gs);
    DescType type = (DescType)rd32(gt);
    int32_t glen = (int32_t)rd32(gs);
    Size size = glen;
    if (e == noErr) {
        int32_t have = glen < gmax ? glen : gmax;
        size = data_out(type, gd, have, data, max);
        if (glen > have) /* more than the buffer held: its whole size */
            size = width_of(type) == AE_FSSPEC ? (Size)sizeof(FSSpec) : glen;
    }
    if (key_out)
        *key_out = (AEKeyword)rd32(gk);
    if (type_out)
        *type_out = type;
    if (size_out)
        *size_out = size;
    sdk_leave(&f);
    return e;
}

OSErr AEGetNthPtr(const AEDescList *list, SInt32 index, DescType desiredType, AEKeyword *keyword, DescType *typeCode,
                  void *data, Size maximumSize, Size *actualSize)
{
    return get_ptr(GET_NTH, "AEGetNthPtr", list, index, 0, desiredType, keyword, typeCode, data, maximumSize,
                   actualSize);
}

OSErr AEGetParamPtr(const AERecord *record, AEKeyword keyword, DescType desiredType, DescType *typeCode, void *data,
                    Size maximumSize, Size *actualSize)
{
    return get_ptr(GET_PARAM, "AEGetParamPtr", record, 0, keyword, desiredType, NULL, typeCode, data, maximumSize,
                   actualSize);
}

OSErr AEGetAttributePtr(const AppleEvent *event, AEKeyword keyword, DescType desiredType, DescType *typeCode,
                        void *data, Size maximumSize, Size *actualSize)
{
    return get_ptr(GET_ATTR, "AEGetAttributePtr", event, 0, keyword, desiredType, NULL, typeCode, data,
                   maximumSize, actualSize);
}

/* The sizes, as the host has the data (an FSSpec's larger). */
static Size host_size(DescType type, int32_t glen)
{
    return width_of(type) == AE_FSSPEC && glen >= GUEST_FSSPEC ? (Size)sizeof(FSSpec) : glen;
}

static OSErr size_of(int which, const char *name, const AEDesc *from, SInt32 index, AEKeyword keyword,
                     DescType *type_out, Size *size_out)
{
    sdk_frame f;
    sdk_enter(&f, name);
    gaddr gf = desc_in(&f, from);
    gaddr gt = sdk_alloc(&f, 4), gs = sdk_alloc(&f, 4);
    wr32(gt, 0);
    wr32(gs, 0);
    OSErr e = which == GET_NTH     ? (OSErr)tb_AESizeOfNthItem(gf, index, gt, gs)
              : which == GET_PARAM ? (OSErr)tb_AESizeOfParam(gf, (int32_t)keyword, gt, gs)
                                   : (OSErr)tb_AESizeOfAttribute(gf, (int32_t)keyword, gt, gs);
    DescType type = (DescType)rd32(gt);
    if (type_out)
        *type_out = type;
    if (size_out)
        *size_out = host_size(type, (int32_t)rd32(gs));
    sdk_leave(&f);
    return e;
}

OSErr AESizeOfNthItem(const AEDescList *list, SInt32 index, DescType *typeCode, Size *dataSize)
{
    return size_of(GET_NTH, "AESizeOfNthItem", list, index, 0, typeCode, dataSize);
}

OSErr AESizeOfParam(const AERecord *record, AEKeyword keyword, DescType *typeCode, Size *dataSize)
{
    return size_of(GET_PARAM, "AESizeOfParam", record, 0, keyword, typeCode, dataSize);
}

OSErr AESizeOfAttribute(const AppleEvent *event, AEKeyword keyword, DescType *typeCode, Size *dataSize)
{
    return size_of(GET_ATTR, "AESizeOfAttribute", event, 0, keyword, typeCode, dataSize);
}

/* ---- Carbon's accessors, on the data handle ---- */

void AEInitializeDesc(AEDesc *desc)
{
    if (desc) {
        desc->descriptorType = typeNull;
        desc->dataHandle = NULL;
    }
}

Size AEGetDescDataSize(const AEDesc *desc)
{
    return desc ? host_size(desc->descriptorType, (int32_t)TBGetHandleSize(desc->dataHandle)) : 0;
}

OSErr AEGetDescData(const AEDesc *desc, void *dst, Size max)
{
    if (!desc || !dst || max < 0)
        return paramErr;
    sdk_frame f;
    sdk_enter(&f, "AEGetDescData");
    gaddr h = SDK_G(desc->dataHandle);
    int32_t glen = h && rd32(h) ? tb_GetHandleSize(h) : 0;
    if (glen > 0)
        data_out(desc->descriptorType, rd32(h), glen, dst, max);
    sdk_leave(&f);
    return noErr;
}

OSErr AEReplaceDescData(DescType type, const void *data, Size len, AEDesc *desc)
{
    if (!desc || len < 0 || len > 0x7FFFFFF0)
        return paramErr;
    AEDisposeDesc(desc);
    return AECreateDesc(type, data, len, desc);
}

/* ---- Navigation Services' type list ---- */

gaddr sdk_NavTypeList_handle_in(Handle h)
{
    if (!h || !*h || GetHandleSize(h) < 8)
        return 0;
    const NavTypeList *tl = (const NavTypeList *)*h;
    Size room = (GetHandleSize(h) - 8) / 4;
    int n = tl->osTypeCount < 0 ? 0 : tl->osTypeCount > room ? (int)room : tl->osTypeCount;
    gaddr g = tb_NewHandle(8 + 4 * (n ? n : 1), false, true);
    gaddr p = g ? rd32(g) : 0;
    if (!p)
        return g;
    wr32(p, tl->componentSignature);
    wr16(p + 4, (uint16_t)tl->reserved);
    wr16(p + 6, (uint16_t)n);
    for (int i = 0; i < n; i++)
        wr32(p + 8 + 4 * (uint32_t)i, tl->osType[i]);
    return g;
}
