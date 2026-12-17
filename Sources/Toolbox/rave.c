/*
 * RAVE, QuickDraw 3D's rasterizer interface (QuickDraw™ 3D Accelerator,
 * RAVE.h), on the host's renderer (r3d.h): two engines, draw contexts
 * whose method table is transition vectors to the calls here, textures
 * and bitmaps.
 *
 * A draw context renders into a host frame its rectangle's size; drawing
 * is batched there, and QARenderEnd (or QASwapBuffers, with
 * kQATag_DontSwap set) reads the frame back into the device: a memory
 * device's pixels at its pixel type, or a GDevice's pixel map through the
 * clip region the program gave.  Vertex coordinates are the draw
 * context's own (0, 0 at its rectangle's top left).
 *
 * There are two engines, as a Mac with a 3D accelerator had: Blue Box's
 * (vendor Apple, an engine ID of its own), saying the features it has are
 * fast, as games choose an engine on that; and Apple's software engine
 * (kQAEngine_AppleSW), saying none is, which some programs look for as
 * well (Combat Mission draws offscreen with it and won't start without
 * it).  Both draw through the host's renderer.  Textures and bitmaps of
 * colour table pixels (CL4, CL8) draw through the table bound to them,
 * index 0 clear if the table says so.  The buffer access calls read the
 * frame drawn so far into memory the program may change (32-bit pixels,
 * 32-bit depths) and put back what it changed; a texture or bitmap can be
 * made from what a context has drawn.  RAVE 1.6's OpenGL blending (the
 * source and destination factors), depth and alpha fog and the alpha test
 * are the host renderer's; what a program sets of them on the interactive
 * renderer's context goes on to QuickDraw 3D's drawing too.  Multiple
 * textures are not supported yet.
 *
 * A program can be given an ATI engine as well (machine_set_rave_engine,
 * the raveengine setting), for games that look for one by its vendor
 * (Bugdom and Nanosaur: without one they take a low-memory mode and leave
 * out their fog).  It is Blue Box's engine again, first in the list,
 * answering as ATI's 3D Rage Pro engine (ATI RAVE Engine 4.4.3, the
 * "ATI 3DRage QD3D Rave Engine": vendor 1, engine ID 4, revision 43, a
 * chip ID of 0x406) with the features Blue Box's engine has, and taking
 * ATI's own tags (1000 up) on the state the renderer has: its fog tags
 * as RAVE's, its fog mode numbered its way, depth writes; the others are
 * kept and do nothing.  Its gestalt 1000 gives the context drawing on a
 * device (Nanosaur's way to the interactive renderer's, for its fog).
 * The interactive renderer draws with it.  Off, there is no such engine,
 * and those tags are ignored as before.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "machine.h"
#include "q3_internal.h"
#include "tb_internal.h"

enum {
    kQANoErr = 0, kQAError = 1, kQAOutOfMemory = 2, kQANotSupported = 3, kQAParamErr = 5, kQAGestaltUnknown = 6,
};
enum { kQADeviceMemory = 0, kQADeviceGDevice = 1 };
enum {
    kQAPixel_Alpha1 = 0, kQAPixel_RGB16 = 1, kQAPixel_ARGB16 = 2, kQAPixel_RGB32 = 3, kQAPixel_ARGB32 = 4,
    kQAPixel_CL4 = 5, kQAPixel_CL8 = 6, kQAPixel_RGB16_565 = 7, kQAPixel_RGB24 = 8, kQAPixel_ARGB16_4444 = 10,
};
enum {
    TAG_ZFunction = 0, TAG_Antialias = 8, TAG_Blend = 9, TAG_PerspectiveZ = 10, TAG_TextureFilter = 11,
    TAG_TextureOp = 12, TAG_Texture = 13, TAG_FogMode = 17, TAG_ZBufferMask = 28, TAG_AlphaTestFunc = 31,
    TAG_DontSwap = 32, TAG_BitmapFilter = 54, TAG_GL_TextureWrapU = 101, TAG_GL_TextureWrapV = 102,
    TAG_GL_BlendSrc = 109, TAG_GL_BlendDst = 110,
};
enum {
    TAG_ColorBG_a = 1, TAG_ColorBG_r, TAG_ColorBG_g, TAG_ColorBG_b, TAG_Width = 5, TAG_ZMinOffset = 6,
    TAG_ZMinScale = 7, TAG_FogColor_a = 18, TAG_FogColor_r, TAG_FogColor_g, TAG_FogColor_b, TAG_FogStart = 22,
    TAG_FogEnd = 23, TAG_FogDensity = 24, TAG_FogMaxDepth = 25, TAG_AlphaTestRef = 46, TAG_BitmapScale_x = 52,
    TAG_BitmapScale_y = 53,
};
enum { kQABlend_OpenGL = 2 };
enum { kQAVertexMode_Point, kQAVertexMode_Line, kQAVertexMode_Polyline, kQAVertexMode_Tri, kQAVertexMode_Strip,
       kQAVertexMode_Fan };
enum {
    kQAGestalt_OptionalFeatures, kQAGestalt_FastFeatures, kQAGestalt_VendorID, kQAGestalt_EngineID,
    kQAGestalt_Revision, kQAGestalt_ASCIINameLength, kQAGestalt_ASCIIName, kQAGestalt_TextureMemory,
    kQAGestalt_FastTextureMemory, kQAGestalt_DrawContextPixelTypesAllowed,
    kQAGestalt_DrawContextPixelTypesPreferred, kQAGestalt_TexturePixelTypesAllowed,
    kQAGestalt_TexturePixelTypesPreferred, kQAGestalt_BitmapPixelTypesAllowed,
    kQAGestalt_BitmapPixelTypesPreferred, kQAGestalt_OptionalFeatures2, kQAGestalt_MultiTextureMax,
};
enum { kQAContext_NoZBuffer = 1, kQAContext_DoubleBuffer = 4 };
enum { kQATexture_Mipmap = 2, kQATexture_NoCopy = 32, kQATexture_FlipOrigin = 64 };
enum { kQAVersion_1_6 = 4 };

#define ENGINE_ID 0x426C7565 /* 'Blue' */
#define TAG_CTX 0x51416463u  /* 'QAdc' */
#define TAG_TEX 0x51417478u  /* 'QAtx' */
#define TAG_BMP 0x5141626Du  /* 'QAbm' */
static const char *const engine_names[3] = { "Blue Box Metal Engine", "Apple Software Engine",
                                             "ATI 3D Rage Pro (Blue Box Metal Engine)" };

/* The ATI engine (engine 2), as ATI's RAVE engine 4.4.3 answered for a 3D
 * Rage Pro (its TtEngineGestalt and SetChipID): vendor kQAVendor_ATI,
 * engine ID 4, revision 43; the chip ID it gives as engine-specific
 * integer 1011 (PCI 0x4750 at revision 0x5C).  Texture memory: what a
 * 16 MB card had (Bugdom wants 2.25 MB or more). */
enum {
    ATI_VENDOR = 1, ATI_ENGINE_ID = 4, ATI_REVISION = 43, ATI_CHIP = 0x406, ATI_TEXTURE_MEMORY = 16u << 20,
};
/* ATI's engine-specific tags (from kQATag_EngineSpecific_Minimum). */
enum {
    ATI_TAG_FIRST = 1000, ATI_TAG_COUNT = 64,
    ATI_TriangleCache = 1000, ATI_FogMode = 1002, ATI_FogColor_r = 1003, ATI_FogColor_g, ATI_FogColor_b,
    ATI_FogColor_a, ATI_FogDensity = 1007, ATI_FogStart = 1008, ATI_FogEnd = 1009, ATI_ChipID = 1011,
    ATI_ZWrite = 1022, ATI_AlphaTestRef = 1025, ATI_TextureCompression = 1027,
};
/* ATI's fog modes for kQATag_FogMode's and back: none, exponential,
 * exponential squared, alpha, linear (one table both ways in its engine). */
static const uint8_t ati_fog_modes[5] = { 0, 3, 4, 1, 2 };

typedef struct {
    gaddr guest;
    int texture;
    int width, height;
    bool bitmap, alpha1;
    /* NoCopy: the program's pixels, read again at QATextureDetach. */
    int format;
    uint32_t flags;
    gaddr image;
    uint32_t row_bytes;
    /* Colour table pixels: the indices, kept to draw again through
     * another table; the table bound (a guest TQAColorTable or 0). */
    int cl_bits;
    uint8_t *indices;
    gaddr ctab;
    bool owns_image; /* made from a context: ours to free */
} rtex;

typedef struct {
    gaddr guest;
    int devtype;
    gaddr gdevice;
    int32_t mem_row_bytes, mem_type, mem_width, mem_height;
    gaddr mem_base;
    int left, top, width, height;
    gaddr clip;
    uint32_t flags;
    uint32_t ints[160];
    float floats[160];
    gaddr texture, multitexture;
    r3d_frame *frame;
    uint32_t *pixels;
    bool rendering;
    bool external; /* QuickDraw 3D's: drawing into a view's frame, which the view begins and shows */
    gaddr notice[5], notice_ref[5];
    r3d_vertex *submitted;
    int nsubmitted;
    /* The buffer access calls' memory. */
    gaddr draw_buffer, z_buffer;
    uint32_t *access_px;
    float *access_z;
    /* A context of the ATI engine (or the interactive renderer's with it):
     * ATI's tags taken, kept here; set once ATI's fog tags are used, when
     * RAVE's own fog tags no longer change the fog, as in ATI's engine. */
    bool ati, ati_fog;
    uint32_t ati_ints[ATI_TAG_COUNT];
    float ati_floats[ATI_TAG_COUNT];
} rctx;

enum { MAX_CTX = 64, MAX_TEX = 4096 };
static rctx *ctxs[MAX_CTX];
static rtex *texs[MAX_TEX];
static gaddr engines[3];
/* Whether there is an ATI engine (machine_set_rave_engine). */
static bool ati_engine;
/* ATI tags met whose meaning isn't known, said once each. */
static uint64_t ati_tags_said;

void machine_set_rave_engine(int engine) { ati_engine = engine == 1; }
int machine_rave_engine(void) { return ati_engine ? 1 : 0; }

static gaddr engine_at(int i)
{
    if (i < 0 || (i == 2 && !ati_engine))
        return 0;
    if (!engines[i] && r3d_available()) {
        engines[i] = tb_NewPtr(16, true, true);
        if (engines[i]) {
            wr32(engines[i], 0x51416567); /* 'QAeg' */
            wr32(engines[i] + 4, (uint32_t)i);
        }
    }
    return engines[i];
}

/* Which engine e is (0, 1, or 2 the ATI engine), or -1. */
static int engine_index(gaddr e)
{
    for (int i = 0; e && i < 3; i++)
        if (engines[i] == e && (i < 2 || ati_engine))
            return i;
    return -1;
}

/* The engines in the order a program finds them: the ATI engine first,
 * as a Mac's accelerator came before Apple's engines. */
static int engine_after(int i)
{
    if (i < 0)
        return ati_engine ? 2 : 0;
    return i == 2 ? 0 : i == 0 ? 1 : -1;
}

static rctx *ctx_of(gaddr dc)
{
    if (!dc)
        return NULL;
    uint32_t priv = rd32(dc);
    if ((priv >> 16) != (TAG_CTX >> 16))
        return NULL;
    unsigned i = priv & 0xFFFF;
    return i < MAX_CTX && ctxs[i] && ctxs[i]->guest == dc ? ctxs[i] : NULL;
}

static rtex *tex_of(gaddr t)
{
    if (!t)
        return NULL;
    uint32_t tag = rd32(t), i = rd32(t + 4);
    if ((tag != TAG_TEX && tag != TAG_BMP) || i >= MAX_TEX || !texs[i] || texs[i]->guest != t)
        return NULL;
    return texs[i];
}

/* ---------------------------------------------------------------------- */
/* Vertices and state */

/* Depth as the frame keeps it: z (or, with perspective z, from 1/w),
 * scaled a hair short of the cleared depth so that what is drawn at z = 1
 * still passes a less-than test against it, as the engines of the time
 * drew it (Combat Mission's sky is at z = 1). */
static float depth_of(const rctx *x, float z, float invw)
{
    if (x->ints[TAG_PerspectiveZ])
        z = invw > 0 ? 1.0f / (1.0f + invw) : 1.0f;
    return fminf(fmaxf(z, 0), 1) * (1.0f - 1.0f / 65536);
}

static void gouraud(const rctx *x, gaddr v, r3d_vertex *o)
{
    o->x = rdf(v);
    o->y = rdf(v + 4);
    o->z = depth_of(x, rdf(v + 8), rdf(v + 12));
    o->invw = 1;
    o->r = rdf(v + 16);
    o->g = rdf(v + 20);
    o->b = rdf(v + 24);
    o->a = rdf(v + 28);
    o->u = o->v = 0;
    o->kd_r = o->kd_g = o->kd_b = 1;
    o->ks_r = o->ks_g = o->ks_b = 0;
    o->fog = rdf(v + 8); /* no 1/w: fog by z */
}

static void textured(const rctx *x, gaddr v, r3d_vertex *o)
{
    float invw = rdf(v + 12);
    o->x = rdf(v);
    o->y = rdf(v + 4);
    o->z = depth_of(x, rdf(v + 8), invw);
    o->invw = invw > 0 ? invw : 1;
    o->r = rdf(v + 16);
    o->g = rdf(v + 20);
    o->b = rdf(v + 24);
    o->a = rdf(v + 28);
    o->u = rdf(v + 32) / o->invw;
    /* v from the bottom, as QuickDraw 3D's (its interactive renderer
     * handed RAVE its own): the renderer's is from the top. */
    o->v = 1 - rdf(v + 36) / o->invw;
    o->kd_r = rdf(v + 40);
    o->kd_g = rdf(v + 44);
    o->kd_b = rdf(v + 48);
    o->ks_r = rdf(v + 52);
    o->ks_g = rdf(v + 56);
    o->ks_b = rdf(v + 60);
    o->fog = invw > 0 ? 1.0f / invw : rdf(v + 8);
}

/* What a program sets that the host's renderer has as state beyond the
 * basics: OpenGL's blending, fog and the alpha test (RAVE 1.6). */
static void rave_apply_state(const rctx *x, r3d_state *s)
{
    if (x->ints[TAG_Blend] == kQABlend_OpenGL) {
        s->blend = R3D_BLEND_GL;
        s->blend_src = (int)x->ints[TAG_GL_BlendSrc];
        s->blend_dst = (int)x->ints[TAG_GL_BlendDst];
    }
    uint32_t fog = x->ints[TAG_FogMode];
    if (fog >= R3D_FOG_ALPHA && fog <= R3D_FOG_EXP2) {
        s->fog = (int)fog;
        s->fog_start = x->floats[TAG_FogStart];
        s->fog_end = x->floats[TAG_FogEnd];
        s->fog_density = x->floats[TAG_FogDensity];
        s->fog_rgb[0] = x->floats[TAG_FogColor_r];
        s->fog_rgb[1] = x->floats[TAG_FogColor_g];
        s->fog_rgb[2] = x->floats[TAG_FogColor_b];
    }
    uint32_t at = x->ints[TAG_AlphaTestFunc];
    if (at > R3D_ALPHA_NONE && at < R3D_ALPHA_TRUE) {
        s->alpha_test = (int)at;
        s->alpha_ref = x->floats[TAG_AlphaTestRef];
    }
}

static r3d_state state_of(const rctx *x, bool texture)
{
    r3d_state s;
    memset(&s, 0, sizeof s);
    s.zfunc = x->flags & kQAContext_NoZBuffer ? 0 : (int)x->ints[TAG_ZFunction];
    s.zwrite = x->ints[TAG_ZBufferMask] != 0;
    s.blend = x->ints[TAG_Blend] == 0 ? R3D_BLEND_PREMULTIPLY : R3D_BLEND_INTERPOLATE;
    rtex *t = texture ? tex_of(x->texture) : NULL;
    s.texture = t ? t->texture : 0;
    s.texop = (int)x->ints[TAG_TextureOp];
    s.linear = x->ints[TAG_TextureFilter] != 0;
    s.clamp_u = x->ints[TAG_GL_TextureWrapU] != 0;
    s.clamp_v = x->ints[TAG_GL_TextureWrapV] != 0;
    s.size = x->floats[TAG_Width] > 0 ? x->floats[TAG_Width] : 1;
    rave_apply_state(x, &s);
    return s;
}

static void begin(rctx *x)
{
    if (x->rendering || x->external)
        return;
    uint32_t bg = (uint32_t)lrintf(fminf(fmaxf(x->floats[TAG_ColorBG_a], 0), 1) * 255) << 24 |
                  (uint32_t)lrintf(fminf(fmaxf(x->floats[TAG_ColorBG_r], 0), 1) * 255) << 16 |
                  (uint32_t)lrintf(fminf(fmaxf(x->floats[TAG_ColorBG_g], 0), 1) * 255) << 8 |
                  (uint32_t)lrintf(fminf(fmaxf(x->floats[TAG_ColorBG_b], 0), 1) * 255);
    r3d_begin(x->frame, NULL, bg, 1.0f);
    x->rendering = true;
}

static void draw(rctx *x, bool texture, int prim, const r3d_vertex *v, int n)
{
    begin(x);
    r3d_state s = state_of(x, texture);
    r3d_draw(x->frame, &s, prim, v, n);
}

/* A run of n vertices of vertex mode m as primitives. */
static void draw_mode(rctx *x, bool texture, int mode, const r3d_vertex *v, int n)
{
    switch (mode) {
    case kQAVertexMode_Point: draw(x, texture, R3D_POINTS, v, n); return;
    case kQAVertexMode_Line: draw(x, texture, R3D_LINES, v, n & ~1); return;
    case kQAVertexMode_Tri: draw(x, texture, R3D_TRIANGLES, v, n - n % 3); return;
    default: break;
    }
    if (n < 2)
        return;
    bool lines = mode == kQAVertexMode_Polyline;
    int count = lines ? 2 * (n - 1) : 3 * (n - 2);
    if (count <= 0)
        return;
    r3d_vertex *o = bb_malloc((size_t)count * sizeof *o, BB_TAG(r3d_vertex));
    if (!o)
        return;
    int k = 0;
    for (int i = 0; i + 1 < n && lines; i++) {
        o[k++] = v[i];
        o[k++] = v[i + 1];
    }
    for (int i = 0; i + 2 < n && !lines; i++) {
        o[k++] = mode == kQAVertexMode_Fan ? v[0] : v[i];
        o[k++] = v[i + 1];
        o[k++] = v[i + 2];
    }
    draw(x, texture, lines ? R3D_LINES : R3D_TRIANGLES, o, k);
    bb_free(o);
}

/* ---------------------------------------------------------------------- */
/* Showing the frame */

static int device_format(int32_t rave_type)
{
    switch (rave_type) {
    case kQAPixel_RGB16: return Q3PX_RGB16;
    case kQAPixel_ARGB16: return Q3PX_ARGB16;
    case kQAPixel_RGB32: return Q3PX_RGB32;
    case kQAPixel_ARGB32: return Q3PX_ARGB32;
    case kQAPixel_RGB16_565: return Q3PX_RGB16_565;
    case kQAPixel_RGB24: return Q3PX_RGB24;
    default: return -1;
    }
}

/* A GDevice context's destination: its pixel map, and the clip. */
static bool device_dest(rctx *x, pixdst *d, hrgn *clip)
{
    if (!x->gdevice || !rd32(x->gdevice))
        return false;
    gaddr pmh = rd32(rd32(x->gdevice) + GDevice_gdPMap_off);
    gaddr pm = pmh ? rd32(pmh) : 0;
    if (!pm)
        return false;
    d->base = PixMap_baseAddr(pm);
    d->row_bytes = (uint16_t)PixMap_rowBytes(pm) & 0x3FFF;
    d->bounds = qrect_get(pm + PixMap_bounds_off);
    d->depth = PixMap_pixelSize(pm);
    d->ctab = PixMap_pmTable(pm);
    pixdst_clamp(d);
    hrgn_init(clip);
    if (x->clip && rd32(x->clip))
        rgn_read(x->clip, clip);
    else
        hrgn_rect(clip, d->bounds);
    return true;
}

/* A frame for the screen shown a frame late (lateframe.c), not waited
 * for.  False: end it and show it now (a memory device, which the
 * program reads). */
static bool present_late(rctx *x)
{
    pixdst d;
    hrgn clip;
    if (x->devtype == kQADeviceMemory || r3d_frame_width(x->frame) != x->width ||
        r3d_frame_height(x->frame) != x->height || !device_dest(x, &d, &clip))
        return false;
    bool ok = q3_late_put(x->frame, x->pixels, &d, x->left, x->top, &clip);
    if (ok)
        pace_dest(d.base);
    hrgn_free(&clip);
    return ok;
}

static void present(rctx *x)
{
    if (x->external)
        return;
    if (x->rendering && x->devtype != kQADeviceMemory) {
        pixdst d;
        hrgn clip;
        if (device_dest(x, &d, &clip)) {
            pace_gpu_frame((uintptr_t)x, d.base);
            hrgn_free(&clip);
        }
    }
    if (x->rendering) {
        x->rendering = false;
        if (present_late(x))
            return;
        r3d_end(x->frame, x->pixels);
    } else {
        q3_late_finish(x->frame); /* its last frame, if it waits, in x->pixels first */
    }
    if (x->devtype == kQADeviceMemory) {
        int fmt = device_format(x->mem_type);
        if (fmt < 0 || !x->mem_base)
            return;
        for (int row = 0; row < x->height; row++) {
            int ty = x->top + row;
            if (ty < 0 || ty >= x->mem_height)
                continue;
            for (int col = 0; col < x->width; col++) {
                int tx = x->left + col;
                if (tx < 0 || tx >= x->mem_width)
                    continue;
                uint32_t v = x->pixels[(size_t)row * (size_t)x->width + (size_t)col];
                gaddr p = x->mem_base + (uint32_t)ty * (uint32_t)x->mem_row_bytes;
                switch (fmt) {
                case Q3PX_RGB32:
                case Q3PX_ARGB32: wr32(p + (uint32_t)tx * 4, fmt == Q3PX_RGB32 ? v & 0xFFFFFF : v); break;
                case Q3PX_RGB24:
                    wr8(p + (uint32_t)tx * 3, (uint8_t)(v >> 16));
                    wr8(p + (uint32_t)tx * 3 + 1, (uint8_t)(v >> 8));
                    wr8(p + (uint32_t)tx * 3 + 2, (uint8_t)v);
                    break;
                case Q3PX_RGB16_565:
                    wr16(p + (uint32_t)tx * 2, (uint16_t)((v >> 8 & 0xF800) | (v >> 5 & 0x07E0) | (v >> 3 & 0x1F)));
                    break;
                default:
                    wr16(p + (uint32_t)tx * 2, (uint16_t)((fmt == Q3PX_ARGB16 && v >> 31 ? 0x8000 : 0) |
                                                          (v >> 9 & 0x7C00) | (v >> 6 & 0x03E0) | (v >> 3 & 0x1F)));
                    break;
                }
            }
        }
        return;
    }
    pixdst d;
    hrgn clip;
    if (!device_dest(x, &d, &clip))
        return;
    pace_dest(d.base);
    q3_put_pixels(x->pixels, x->width, x->height, &d, x->left, x->top, &clip);
    hrgn_free(&clip);
}

static void notify(rctx *x, int method)
{
    gaddr fn = x->notice[method];
    if (fn) {
        uint32_t args[4] = { x->guest, x->notice_ref[method] };
        ppc_call(fn, args, 2);
    }
}

/* ---------------------------------------------------------------------- */
/* The draw context's methods */

/* An ATI tag whose meaning isn't known: kept, and said once. */
static void ati_unknown_tag(uint32_t tag, const char *kind)
{
    uint64_t bit = 1ull << (tag - ATI_TAG_FIRST);
    if (!(ati_tags_said & bit)) {
        ati_tags_said |= bit;
        LOGF(LOG_UNIMPL, "RAVE: ATI engine %s tag %u kept, not used\n", kind, tag);
    }
}

static bool is_ati_tag(const rctx *x, uint32_t tag)
{
    return x->ati && tag >= ATI_TAG_FIRST && tag < ATI_TAG_FIRST + ATI_TAG_COUNT;
}

/* RAVE's fog tags, which ATI's engine ignores once its own are used. */
static bool rave_fog_tag(uint32_t tag, bool is_float)
{
    return is_float ? tag >= TAG_FogColor_a && tag <= TAG_FogDensity : tag == TAG_FogMode;
}

static float clamp01(float v) { return fminf(fmaxf(v, 0), 1); }

/* ATI's float tags (ATI RAVE Engine 4.4.3's SetFloat): its fog colour,
 * density, start and end are RAVE's, the colour clamped to 0..1; 1025 is
 * the alpha test's reference.  Others (1014, the second texture's blend
 * factor) are kept. */
static void ati_set_float(rctx *x, uint32_t tag, float v)
{
    x->ati_floats[tag - ATI_TAG_FIRST] = v;
    switch (tag) {
    case ATI_FogColor_r: x->floats[TAG_FogColor_r] = clamp01(v); break;
    case ATI_FogColor_g: x->floats[TAG_FogColor_g] = clamp01(v); break;
    case ATI_FogColor_b: x->floats[TAG_FogColor_b] = clamp01(v); break;
    case ATI_FogColor_a: x->floats[TAG_FogColor_a] = clamp01(v); break;
    case ATI_FogDensity: x->floats[TAG_FogDensity] = v; break;
    case ATI_FogStart: x->floats[TAG_FogStart] = v; break;
    case ATI_FogEnd: x->floats[TAG_FogEnd] = v; break;
    case ATI_AlphaTestRef: x->floats[TAG_AlphaTestRef] = clamp01(v); return;
    default: ati_unknown_tag(tag, "float"); return;
    }
    x->ati_fog = true;
}

/* ATI's integer tags (its SetInt): 1002 the fog mode in its numbering,
 * 1022 depth writes; 1000 (its triangle cache) and 1027 (how hard to
 * compress textures: 4 not at all, 8 hard, else its default) change
 * nothing here, where nothing is cached or compressed.  Others (the
 * second texture's, the LOD bias, its own alpha test) are kept. */
static void ati_set_int(rctx *x, uint32_t tag, uint32_t v)
{
    x->ati_ints[tag - ATI_TAG_FIRST] = v;
    switch (tag) {
    case ATI_FogMode:
        v = v < 4 ? v : 4;
        x->ati_ints[tag - ATI_TAG_FIRST] = v;
        x->ints[TAG_FogMode] = ati_fog_modes[v];
        x->ati_fog = true;
        break;
    case ATI_ZWrite: x->ints[TAG_ZBufferMask] = v != 0; break;
    case ATI_TriangleCache: x->ati_ints[tag - ATI_TAG_FIRST] = v != 0; break;
    case ATI_TextureCompression: x->ati_ints[tag - ATI_TAG_FIRST] = v == 4 || v == 8 ? v : 6; break;
    case ATI_ChipID: x->ati_ints[tag - ATI_TAG_FIRST] = ATI_CHIP; break; /* the engine's to say */
    default: ati_unknown_tag(tag, "integer"); break;
    }
}

/* A program that looks for ATI's engine without one: the setting that
 * gives it one, said once (tb_option_hint). */
BB_HOST static bool ati_suggested;

static void suggest_ati(const char *what)
{
    if (ati_suggested)
        return;
    ati_suggested = true;
    char why[160];
    snprintf(why, sizeof why, "RAVE: the program %s (games that look for ATI's draw in software, in a smaller view or "
                              "without fog otherwise)", what);
    tb_option_hint("rave-engine", "ati", why);
}

static void m_setFloat(ppc_cpu *c)
{
    rctx *x = ctx_of(Q3R(0));
    uint32_t tag = Q3R(1);
    LOGF(LOG_TRAPS, "  QA setFloat %u = %g\n", tag, (double)q3_farg(c, 0));
    if (x && is_ati_tag(x, tag))
        ati_set_float(x, tag, q3_farg(c, 0));
    else if (x && !ati_engine && tag >= ATI_TAG_FIRST && tag < ATI_TAG_FIRST + ATI_TAG_COUNT)
        suggest_ati("sets ATI's own tags");
    else if (x && tag < 160 && !(x->ati_fog && rave_fog_tag(tag, true)))
        x->floats[tag] = q3_farg(c, 0);
    Q3RETURN(0);
}

static void m_setInt(ppc_cpu *c)
{
    rctx *x = ctx_of(Q3R(0));
    uint32_t tag = Q3R(1);
    LOGF(LOG_TRAPS, "  QA setInt %u = %u\n", tag, Q3R(2));
    if (x && is_ati_tag(x, tag)) {
        ati_set_int(x, tag, Q3R(2));
    } else if (x && !ati_engine && tag >= ATI_TAG_FIRST && tag < ATI_TAG_FIRST + ATI_TAG_COUNT) {
        suggest_ati("sets ATI's own tags");
    } else if (x && tag < 160 && !(x->ati_fog && rave_fog_tag(tag, false))) {
        x->ints[tag] = Q3R(2);
        if (x->ati && tag == TAG_FogMode)
            x->ati_ints[ATI_FogMode - ATI_TAG_FIRST] = ati_fog_modes[Q3R(2) < 4 ? Q3R(2) : 4];
        if (x->ati && tag == TAG_ZBufferMask)
            x->ati_ints[ATI_ZWrite - ATI_TAG_FIRST] = Q3R(2) != 0;
    }
    Q3RETURN(0);
}

static void m_setPtr(ppc_cpu *c)
{
    rctx *x = ctx_of(Q3R(0));
    if (x && Q3R(1) == TAG_Texture)
        x->texture = Q3R(2);
    else if (x && Q3R(1) == 26)
        x->multitexture = Q3R(2);
    Q3RETURN(0);
}

static void m_getFloat(ppc_cpu *c)
{
    rctx *x = ctx_of(Q3R(0));
    uint32_t tag = Q3R(1);
    q3_return_float(c, !x ? 0 : is_ati_tag(x, tag) ? x->ati_floats[tag - ATI_TAG_FIRST] : tag < 160 ? x->floats[tag] : 0);
}

static void m_getInt(ppc_cpu *c)
{
    rctx *x = ctx_of(Q3R(0));
    uint32_t tag = Q3R(1);
    Q3RETURN(!x ? 0 : is_ati_tag(x, tag) ? x->ati_ints[tag - ATI_TAG_FIRST] : tag < 160 ? x->ints[tag] : 0);
}

static void m_getPtr(ppc_cpu *c)
{
    rctx *x = ctx_of(Q3R(0));
    Q3RETURN(!x ? 0 : Q3R(1) == TAG_Texture ? x->texture : Q3R(1) == 26 ? x->multitexture : 0);
}

static void m_drawPoint(ppc_cpu *c)
{
    rctx *x = ctx_of(Q3R(0));
    if (x) {
        r3d_vertex v;
        gouraud(x, Q3R(1), &v);
        draw(x, false, R3D_POINTS, &v, 1);
    }
    Q3RETURN(0);
}

static void m_drawLine(ppc_cpu *c)
{
    rctx *x = ctx_of(Q3R(0));
    if (x) {
        r3d_vertex v[2];
        gouraud(x, Q3R(1), &v[0]);
        gouraud(x, Q3R(2), &v[1]);
        draw(x, false, R3D_LINES, v, 2);
    }
    Q3RETURN(0);
}

static void m_drawTriGouraud(ppc_cpu *c)
{
    rctx *x = ctx_of(Q3R(0));
    if (x) {
        r3d_vertex v[3];
        for (int i = 0; i < 3; i++)
            gouraud(x, Q3R(1 + i), &v[i]);
        draw(x, false, R3D_TRIANGLES, v, 3);
    }
    Q3RETURN(0);
}

static void m_drawTriTexture(ppc_cpu *c)
{
    rctx *x = ctx_of(Q3R(0));
    if (x) {
        r3d_vertex v[3];
        for (int i = 0; i < 3; i++)
            textured(x, Q3R(1 + i), &v[i]);
        draw(x, true, R3D_TRIANGLES, v, 3);
    }
    Q3RETURN(0);
}

static void draw_v(ppc_cpu *c, bool texture)
{
    rctx *x = ctx_of(Q3R(0));
    uint32_t n = Q3R(1), mode = Q3R(2);
    gaddr verts = Q3R(3);
    if (!x || !n || n > 1000000 || !verts) {
        Q3RETURN(0);
        return;
    }
    r3d_vertex *v = bb_malloc(n * sizeof *v, BB_TAG(r3d_vertex));
    if (v) {
        for (uint32_t i = 0; i < n; i++) {
            if (texture)
                textured(x, verts + i * 64, &v[i]);
            else
                gouraud(x, verts + i * 32, &v[i]);
        }
        draw_mode(x, texture, (int)mode, v, (int)n);
        bb_free(v);
    }
    Q3RETURN(0);
}
static void m_drawVGouraud(ppc_cpu *c) { draw_v(c, false); }
static void m_drawVTexture(ppc_cpu *c) { draw_v(c, true); }

static void m_drawBitmap(ppc_cpu *c)
{
    rctx *x = ctx_of(Q3R(0));
    rtex *b = tex_of(Q3R(2));
    if (!x || !b) {
        Q3RETURN(0);
        return;
    }
    r3d_vertex at;
    gouraud(x, Q3R(1), &at);
    float sx = x->floats[TAG_BitmapScale_x] > 0 ? x->floats[TAG_BitmapScale_x] : 1;
    float sy = x->floats[TAG_BitmapScale_y] > 0 ? x->floats[TAG_BitmapScale_y] : 1;
    float x0 = at.x, y0 = at.y, x1 = x0 + b->width * sx, y1 = y0 + b->height * sy;
    r3d_vertex q[6];
    float xs[6] = { x0, x1, x0, x1, x1, x0 }, ys[6] = { y0, y0, y1, y0, y1, y1 };
    float us[6] = { 0, 1, 0, 1, 1, 0 }, vs[6] = { 0, 0, 1, 0, 1, 1 };
    for (int i = 0; i < 6; i++) {
        q[i] = at;
        q[i].x = xs[i];
        q[i].y = ys[i];
        q[i].u = us[i];
        q[i].v = vs[i];
        /* A 1-bit bitmap draws in the vertex's colour. */
        q[i].kd_r = b->alpha1 ? at.r : 1;
        q[i].kd_g = b->alpha1 ? at.g : 1;
        q[i].kd_b = b->alpha1 ? at.b : 1;
        q[i].a = b->alpha1 ? at.a : 1;
    }
    begin(x);
    r3d_state s = state_of(x, false);
    s.texture = b->texture;
    s.texop = R3D_TEXOP_MODULATE;
    s.blend = R3D_BLEND_INTERPOLATE;
    s.linear = x->ints[TAG_BitmapFilter] != 0;
    s.clamp_u = s.clamp_v = true;
    r3d_draw(x->frame, &s, R3D_TRIANGLES, q, 6);
    Q3RETURN(0);
}

static void m_renderStart(ppc_cpu *c)
{
    rctx *x = ctx_of(Q3R(0));
    if (x && !x->external) {
        x->rendering = false;
        begin(x);
    }
    Q3RETURN(0);
}

static void m_renderEnd(ppc_cpu *c)
{
    rctx *x = ctx_of(Q3R(0));
    if (!x) {
        Q3RETURN(kQAParamErr);
        return;
    }
    if (x->external) {
        /* the view shows the frame */
    } else if (!x->ints[TAG_DontSwap]) {
        present(x);
    } else if (x->rendering) {
        r3d_end(x->frame, x->pixels);
        x->rendering = false;
    }
    notify(x, 0); /* kQAMethod_RenderCompletion */
    Q3RETURN(kQANoErr);
}

static void m_renderAbort(ppc_cpu *c)
{
    rctx *x = ctx_of(Q3R(0));
    if (x && x->rendering && !x->external) {
        r3d_end(x->frame, NULL);
        x->rendering = false;
    }
    Q3RETURN(kQANoErr);
}

static void m_noErr(ppc_cpu *c) { Q3RETURN(kQANoErr); }
static void m_notSupported(ppc_cpu *c) { Q3RETURN(kQANotSupported); }
static void m_busy(ppc_cpu *c) { Q3RETURN(0); }
static void m_nothing(ppc_cpu *c) { Q3RETURN(0); }

static void submit(ppc_cpu *c, bool texture)
{
    rctx *x = ctx_of(Q3R(0));
    uint32_t n = Q3R(1);
    gaddr verts = Q3R(2);
    if (!x || n > 1000000) {
        Q3RETURN(0);
        return;
    }
    r3d_vertex *v = bb_realloc(x->submitted, (n ? n : 1) * sizeof *v, BB_TAG(r3d_vertex));
    if (!v) {
        Q3RETURN(0);
        return;
    }
    x->submitted = v;
    x->nsubmitted = (int)n;
    for (uint32_t i = 0; i < n; i++) {
        if (texture)
            textured(x, verts + i * 64, &v[i]);
        else
            gouraud(x, verts + i * 32, &v[i]);
    }
    Q3RETURN(0);
}
static void m_submitVerticesGouraud(ppc_cpu *c) { submit(c, false); }
static void m_submitVerticesTexture(ppc_cpu *c) { submit(c, true); }

static void trimesh(ppc_cpu *c, bool texture)
{
    rctx *x = ctx_of(Q3R(0));
    uint32_t n = Q3R(1);
    gaddr tris = Q3R(2);
    if (!x || !n || n > 1000000 || !x->nsubmitted) {
        Q3RETURN(0);
        return;
    }
    r3d_vertex *v = bb_malloc(n * 3 * sizeof *v, BB_TAG(r3d_vertex));
    int k = 0;
    for (uint32_t i = 0; v && i < n; i++) {
        uint32_t a = rd32(tris + i * 16 + 4), b = rd32(tris + i * 16 + 8), d = rd32(tris + i * 16 + 12);
        if (a >= (uint32_t)x->nsubmitted || b >= (uint32_t)x->nsubmitted || d >= (uint32_t)x->nsubmitted)
            continue;
        v[k++] = x->submitted[a];
        v[k++] = x->submitted[b];
        v[k++] = x->submitted[d];
    }
    if (v)
        draw(x, texture, R3D_TRIANGLES, v, k);
    bb_free(v);
    Q3RETURN(0);
}
static void m_drawTriMeshGouraud(ppc_cpu *c) { trimesh(c, false); }
static void m_drawTriMeshTexture(ppc_cpu *c) { trimesh(c, true); }

static void m_setNoticeMethod(ppc_cpu *c)
{
    rctx *x = ctx_of(Q3R(0));
    uint32_t m = Q3R(1);
    if (!x || m >= 5) {
        Q3RETURN(kQAParamErr);
        return;
    }
    x->notice[m] = Q3R(2);
    x->notice_ref[m] = Q3R(3);
    Q3RETURN(kQANoErr);
}

static void m_getNoticeMethod(ppc_cpu *c)
{
    rctx *x = ctx_of(Q3R(0));
    uint32_t m = Q3R(1);
    if (!x || m >= 5) {
        Q3RETURN(kQAParamErr);
        return;
    }
    if (Q3R(2))
        wr32(Q3R(2), x->notice[m]);
    if (Q3R(3))
        wr32(Q3R(3), x->notice_ref[m]);
    Q3RETURN(kQANoErr);
}

static void clear(ppc_cpu *c, bool color)
{
    rctx *x = ctx_of(Q3R(0));
    gaddr r = Q3R(1);
    if (!x) {
        Q3RETURN(kQAParamErr);
        return;
    }
    begin(x);
    int x0 = 0, y0 = 0, x1 = x->width, y1 = x->height;
    if (r) {
        x0 = (int32_t)rd32(r);
        x1 = (int32_t)rd32(r + 4);
        y0 = (int32_t)rd32(r + 8);
        y1 = (int32_t)rd32(r + 12);
    }
    uint32_t bg = (uint32_t)lrintf(fminf(fmaxf(x->floats[TAG_ColorBG_a], 0), 1) * 255) << 24 |
                  (uint32_t)lrintf(fminf(fmaxf(x->floats[TAG_ColorBG_r], 0), 1) * 255) << 16 |
                  (uint32_t)lrintf(fminf(fmaxf(x->floats[TAG_ColorBG_g], 0), 1) * 255) << 8 |
                  (uint32_t)lrintf(fminf(fmaxf(x->floats[TAG_ColorBG_b], 0), 1) * 255);
    r3d_clear(x->frame, x0, y0, x1, y1, color, bg, !color, 1.0f);
    Q3RETURN(kQANoErr);
}
static void m_clearDrawBuffer(ppc_cpu *c) { clear(c, true); }
static void m_clearZBuffer(ppc_cpu *c) { clear(c, false); }

static void m_swapBuffers(ppc_cpu *c)
{
    rctx *x = ctx_of(Q3R(0));
    if (x) {
        if (x->rendering)
            present(x);
        else if (x->ints[TAG_DontSwap]) {
            x->rendering = false;
            /* Already read back by QARenderEnd: show it. */
            int t = x->ints[TAG_DontSwap];
            x->ints[TAG_DontSwap] = 0;
            present(x);
            x->ints[TAG_DontSwap] = (uint32_t)t;
        }
    }
    Q3RETURN(kQANoErr);
}

/* ---------------------------------------------------------------------- */
/* Buffer access: the frame drawn so far, in memory the program may
 * change, put back when it says it has finished. */

static bool access_ready(rctx *x)
{
    size_t n = (size_t)x->width * (size_t)x->height;
    if (!x->frame || !n)
        return false;
    if (!x->access_px)
        x->access_px = bb_malloc(n * 4, BB_BYTES);
    if (!x->access_z)
        x->access_z = bb_malloc(n * 4, BB_BYTES);
    return x->access_px && x->access_z;
}

/* accessDrawBuffer(drawContext, TQAPixelBuffer *): RGB32 pixels. */
static void m_accessDrawBuffer(ppc_cpu *c)
{
    rctx *x = ctx_of(Q3R(0));
    gaddr out = Q3R(1);
    if (!x || !out || !access_ready(x)) {
        Q3RETURN(x && out ? kQAOutOfMemory : kQAParamErr);
        return;
    }
    uint32_t n = (uint32_t)(x->width * x->height);
    if (!x->draw_buffer)
        x->draw_buffer = tb_NewPtr((int32_t)(n * 4), false, false);
    if (!x->draw_buffer) {
        Q3RETURN(kQAOutOfMemory);
        return;
    }
    begin(x);
    r3d_read(x->frame, x->access_px, NULL);
    for (uint32_t i = 0; i < n; i++)
        wr32(x->draw_buffer + 4 * i, x->access_px[i] & 0xFFFFFF);
    wr32(out, (uint32_t)x->width * 4);
    wr32(out + 4, kQAPixel_RGB32);
    wr32(out + 8, (uint32_t)x->width);
    wr32(out + 12, (uint32_t)x->height);
    wr32(out + 16, x->draw_buffer);
    Q3RETURN(kQANoErr);
}

static void m_accessDrawBufferEnd(ppc_cpu *c)
{
    rctx *x = ctx_of(Q3R(0));
    if (!x || !x->draw_buffer || !access_ready(x)) {
        Q3RETURN(kQAParamErr);
        return;
    }
    uint32_t n = (uint32_t)(x->width * x->height);
    for (uint32_t i = 0; i < n; i++)
        x->access_px[i] = rd32(x->draw_buffer + 4 * i) | 0xFF000000u;
    r3d_write(x->frame, x->access_px, NULL);
    Q3RETURN(kQANoErr);
}

/* The depths as 32-bit unsigned numbers, big-endian, 0 near. */
static const double z_scale = 4294967295.0 / (1.0 - 1.0 / 65536);

static void m_accessZBuffer(ppc_cpu *c)
{
    rctx *x = ctx_of(Q3R(0));
    gaddr out = Q3R(1);
    if (!x || !out || (x->flags & kQAContext_NoZBuffer) || !access_ready(x)) {
        Q3RETURN(x && out && (x->flags & kQAContext_NoZBuffer) ? kQANotSupported : kQAParamErr);
        return;
    }
    uint32_t n = (uint32_t)(x->width * x->height);
    if (!x->z_buffer)
        x->z_buffer = tb_NewPtr((int32_t)(n * 4), false, false);
    if (!x->z_buffer) {
        Q3RETURN(kQAOutOfMemory);
        return;
    }
    begin(x);
    r3d_read(x->frame, NULL, x->access_z);
    for (uint32_t i = 0; i < n; i++)
        wr32(x->z_buffer + 4 * i, (uint32_t)fmin(fmax(x->access_z[i] * z_scale, 0), 4294967295.0));
    wr32(out, (uint32_t)x->width);
    wr32(out + 4, (uint32_t)x->height);
    wr32(out + 8, (uint32_t)x->width * 4);
    wr32(out + 12, x->z_buffer);
    wr32(out + 16, 32);
    wr32(out + 20, 1);
    Q3RETURN(kQANoErr);
}

static void m_accessZBufferEnd(ppc_cpu *c)
{
    rctx *x = ctx_of(Q3R(0));
    if (!x || !x->z_buffer || !access_ready(x)) {
        Q3RETURN(kQAParamErr);
        return;
    }
    uint32_t n = (uint32_t)(x->width * x->height);
    for (uint32_t i = 0; i < n; i++)
        x->access_z[i] = (float)(rd32(x->z_buffer + 4 * i) / z_scale);
    r3d_write(x->frame, NULL, x->access_z);
    Q3RETURN(kQANoErr);
}

static void new_rtex_from(ppc_cpu *c, bool bitmap);
static void m_textureFromContext(ppc_cpu *c) { new_rtex_from(c, false); }
static void m_bitmapFromContext(ppc_cpu *c) { new_rtex_from(c, true); }

static void (*const methods[35])(ppc_cpu *) = {
    m_setFloat,       m_setInt,         m_setPtr,
    m_getFloat,       m_getInt,         m_getPtr,
    m_drawPoint,      m_drawLine,       m_drawTriGouraud,
    m_drawTriTexture, m_drawVGouraud,   m_drawVTexture,
    m_drawBitmap,     m_renderStart,    m_renderEnd,
    m_renderAbort,    m_noErr,          m_noErr, /* flush, sync */
    m_submitVerticesGouraud, m_submitVerticesTexture, m_drawTriMeshGouraud,
    m_drawTriMeshTexture, m_setNoticeMethod, m_getNoticeMethod,
    m_nothing, /* submitMultiTextureParams */
    m_accessDrawBuffer, m_accessDrawBufferEnd, m_accessZBuffer, m_accessZBufferEnd,
    m_clearDrawBuffer, m_clearZBuffer,
    m_textureFromContext, m_bitmapFromContext,
    m_busy,           m_swapBuffers,
};
static const char *const method_names[35] = {
    "QA setFloat", "QA setInt", "QA setPtr", "QA getFloat", "QA getInt", "QA getPtr", "QA drawPoint",
    "QA drawLine", "QA drawTriGouraud", "QA drawTriTexture", "QA drawVGouraud", "QA drawVTexture",
    "QA drawBitmap", "QA renderStart", "QA renderEnd", "QA renderAbort", "QA flush", "QA sync",
    "QA submitVerticesGouraud", "QA submitVerticesTexture", "QA drawTriMeshGouraud", "QA drawTriMeshTexture",
    "QA setNoticeMethod", "QA getNoticeMethod", "QA submitMultiTextureParams", "QA accessDrawBuffer",
    "QA accessDrawBufferEnd", "QA accessZBuffer", "QA accessZBufferEnd", "QA clearDrawBuffer",
    "QA clearZBuffer", "QA textureFromContext", "QA bitmapFromContext", "QA busy", "QA swapBuffers",
};

/* ---------------------------------------------------------------------- */
/* The library */

static bool device_ok(gaddr dev)
{
    if (!dev)
        return false;
    uint32_t type = rd32(dev);
    if (type == kQADeviceMemory)
        return device_format((int32_t)rd32(dev + 8)) >= 0;
    return type == kQADeviceGDevice && rd32(dev + 4);
}

/* No device: any engine there is (Exobattle looks for fast texturing so). */
static void QADeviceGetFirstEngine(ppc_cpu *c)
{
    Q3RETURN(!Q3R(0) || device_ok(Q3R(0)) ? engine_at(engine_after(-1)) : 0);
}

static void QADeviceGetNextEngine(ppc_cpu *c)
{
    int i = engine_index(Q3R(1));
    Q3RETURN(i >= 0 && (!Q3R(0) || device_ok(Q3R(0))) ? engine_at(engine_after(i)) : 0);
}

gaddr q3v_rendering_rave_context(void); /* q3_view.c */

/* The ATI engine's own gestalt selectors: 1000, given a device in the
 * response, answers the ATI draw context drawing there now (ATI's engine
 * gives the one current on that card): one made on that device, else for
 * a screen the context of the QuickDraw 3D view being rendered, else 0. */
static int ati_gestalt(uint32_t sel, gaddr resp)
{
    if (sel != 1000) {
        LOGF(LOG_UNIMPL, "RAVE: ATI engine gestalt %u unknown\n", sel);
        return kQAGestaltUnknown;
    }
    gaddr dev = rd32(resp), found = 0;
    if (!device_ok(dev))
        return kQAError;
    for (int i = 0; i < MAX_CTX; i++) {
        rctx *x = ctxs[i];
        if (!x || !x->ati || x->external || x->devtype != (int)rd32(dev))
            continue;
        bool here = x->devtype == kQADeviceMemory ? x->mem_base == rd32(dev + 20) : x->gdevice == rd32(dev + 4);
        if (here && (!found || x->rendering))
            found = x->guest;
    }
    if (!found && rd32(dev) == kQADeviceGDevice) {
        rctx *x = ctx_of(q3v_rendering_rave_context());
        found = x && x->ati ? x->guest : 0;
    }
    wr32(resp, found);
    return kQANoErr;
}

static void QAEngineCheckDevice(ppc_cpu *c)
{
    Q3RETURN(engine_index(Q3R(0)) >= 0 && device_ok(Q3R(1)) ? kQANoErr : kQANotSupported);
}

static void QAEngineGestalt(ppc_cpu *c)
{
    gaddr resp = Q3R(2);
    int e = engine_index(Q3R(0));
    if (e < 0 || !resp) {
        Q3RETURN(kQAParamErr);
        return;
    }
    uint32_t px16_32 = 1u << kQAPixel_RGB16 | 1u << kQAPixel_ARGB16 | 1u << kQAPixel_RGB32 | 1u << kQAPixel_ARGB32;
    uint32_t v;
    switch (Q3R(1)) {
    case kQAGestalt_OptionalFeatures:
        v = 1u << 0 | 1u << 1 | 1u << 2 | 1u << 3 | 1u << 4 | 1u << 5 | 1u << 8 | 1u << 13 | 1u << 14 | 1u << 17 |
            1u << 18 | 1u << 22 | 1u << 23 | 1u << 26 | 1u << 27 | 1u << 28 |
            1u << 29; /* CL4, CL8, alpha and depth fog, the alpha test, the draw and z buffers' access */
        break;
    case kQAGestalt_FastFeatures: v = e == 1 ? 0 : 1u << 0 | 1u << 1 | 1u << 2 | 1u << 3 | 1u << 4; break;
    case kQAGestalt_VendorID:
        v = e == 2 ? ATI_VENDOR : 0; /* kQAVendor_Apple */
        if (!ati_engine)
            suggest_ati("asks whose 3D engine it has");
        break;
    case kQAGestalt_EngineID: v = e == 2 ? ATI_ENGINE_ID : e ? 0 : ENGINE_ID; break; /* kQAEngine_AppleSW */
    case kQAGestalt_Revision: v = e == 2 ? ATI_REVISION : 0x00010600; break;
    case kQAGestalt_ASCIINameLength: v = (uint32_t)strlen(engine_names[e]); break;
    case kQAGestalt_ASCIIName:
        gput(resp, engine_names[e], (uint32_t)strlen(engine_names[e]) + 1);
        Q3RETURN(kQANoErr);
        return;
    case kQAGestalt_TextureMemory:
    case kQAGestalt_FastTextureMemory: v = e == 2 ? ATI_TEXTURE_MEMORY : 64u << 20; break;
    case kQAGestalt_DrawContextPixelTypesAllowed:
    case kQAGestalt_DrawContextPixelTypesPreferred:
    case kQAGestalt_TexturePixelTypesAllowed: v = px16_32 | 1u << kQAPixel_CL4 | 1u << kQAPixel_CL8; break;
    case kQAGestalt_TexturePixelTypesPreferred: v = px16_32; break;
    case kQAGestalt_BitmapPixelTypesAllowed: v = px16_32 | 1u << kQAPixel_Alpha1 | 1u << kQAPixel_CL4 | 1u << kQAPixel_CL8; break;
    case kQAGestalt_BitmapPixelTypesPreferred: v = px16_32 | 1u << kQAPixel_Alpha1; break;
    case kQAGestalt_OptionalFeatures2: /* texture and bitmap from contexts, SwapBuffers */
        v = 1u << 1 | 1u << 2 | 1u << 4;
        break;
    case kQAGestalt_MultiTextureMax: v = 0; break;
    default:
        if (e == 2 && Q3R(1) >= 1000) {
            Q3RETURN(ati_gestalt(Q3R(1), resp));
            return;
        }
        LOGF(LOG_TRAPS, "  QAEngineGestalt %u: unknown\n", Q3R(1));
        Q3RETURN(kQAGestaltUnknown);
        return;
    }
    LOGF(LOG_TRAPS, "  QAEngineGestalt %u: %08X\n", Q3R(1), v);
    wr32(resp, v);
    Q3RETURN(kQANoErr);
}

static void QAEngineEnable(ppc_cpu *c) { Q3RETURN(kQANoErr); }
static void QAEngineDisable(ppc_cpu *c) { Q3RETURN(kQANoErr); }

/* The context's guest record, its methods and default state; 0 if
 * there's no memory for it. */
static gaddr publish(rctx *x, int slot)
{
    gaddr g = tb_NewPtr(8 + 35 * 4, false, true);
    if (!g)
        return 0;
    x->guest = g;
    wr32(g, (TAG_CTX & 0xFFFF0000u) | (uint32_t)slot);
    wr32(g + 4, kQAVersion_1_6);
    for (int i = 0; i < 35; i++)
        wr32(g + 8 + 4 * (uint32_t)i, cfm_native_tvector(methods[i], method_names[i]));
    x->ints[TAG_ZFunction] = x->flags & kQAContext_NoZBuffer ? 0 : 1; /* kQAZFunction_LT */
    x->ints[TAG_ZBufferMask] = 1;
    x->ints[27] = 0xF; /* the channel mask: all */
    x->floats[TAG_Width] = 1;
    x->floats[TAG_ZMinScale] = 1.0f / 65535;
    x->floats[TAG_BitmapScale_x] = x->floats[TAG_BitmapScale_y] = 1;
    x->ints[TAG_GL_BlendSrc] = 1; /* GL_ONE and GL_ZERO, OpenGL's own */
    x->floats[TAG_FogEnd] = x->floats[TAG_FogDensity] = 1;
    if (x->ati) {
        /* ATI's engine's defaults (its SetupState): white fog, depth
         * writes on, its own texture compression, its chip. */
        for (int i = 0; i < 4; i++) {
            x->floats[TAG_FogColor_a + i] = 1;
            x->ati_floats[ATI_FogColor_r - ATI_TAG_FIRST + i] = 1;
        }
        x->ati_floats[ATI_FogEnd - ATI_TAG_FIRST] = x->ati_floats[ATI_FogDensity - ATI_TAG_FIRST] = 1;
        x->ati_ints[ATI_ZWrite - ATI_TAG_FIRST] = 1;
        x->ati_ints[ATI_TextureCompression - ATI_TAG_FIRST] = 6;
        x->ati_ints[ATI_ChipID - ATI_TAG_FIRST] = ATI_CHIP;
    }
    ctxs[slot] = x;
    return g;
}

static void QADrawContextNew(ppc_cpu *c)
{
    gaddr dev = Q3R(0), rect = Q3R(1), clip = Q3R(2), out = Q3R(5);
    uint32_t flags = Q3R(4);
    if (out)
        wr32(out, 0);
    if (!device_ok(dev) || !rect || !out || engine_index(Q3R(3)) < 0) {
        Q3RETURN(kQAParamErr);
        return;
    }
    int slot = -1;
    for (int i = 0; i < MAX_CTX; i++)
        if (!ctxs[i]) {
            slot = i;
            break;
        }
    int left = (int32_t)rd32(rect), right = (int32_t)rd32(rect + 4), top = (int32_t)rd32(rect + 8),
        bottom = (int32_t)rd32(rect + 12);
    if (slot < 0 || right <= left || bottom <= top) {
        Q3RETURN(slot < 0 ? kQAOutOfMemory : kQAParamErr);
        return;
    }
    rctx *x = bb_calloc(1, sizeof *x, BB_TAG(rctx));
    if (!x) {
        Q3RETURN(kQAOutOfMemory);
        return;
    }
    x->devtype = (int)rd32(dev);
    if (x->devtype == kQADeviceMemory) {
        x->mem_row_bytes = (int32_t)rd32(dev + 4);
        x->mem_type = (int32_t)rd32(dev + 8);
        x->mem_width = (int32_t)rd32(dev + 12);
        x->mem_height = (int32_t)rd32(dev + 16);
        x->mem_base = rd32(dev + 20);
    } else {
        x->gdevice = rd32(dev + 4);
    }
    x->left = left;
    x->top = top;
    x->width = right - left;
    x->height = bottom - top;
    x->clip = clip ? rd32(clip + 4) : 0;
    x->flags = flags;
    x->ati = engine_index(Q3R(3)) == 2;
    x->frame = r3d_frame_new(x->width, x->height);
    x->pixels = bb_calloc((size_t)x->width * (size_t)x->height, 4, BB_BYTES);
    gaddr g = x->frame && x->pixels ? publish(x, slot) : 0;
    if (!g) {
        r3d_frame_free(x->frame);
        bb_free(x->pixels);
        bb_free(x);
        Q3RETURN(kQAOutOfMemory);
        return;
    }
    wr32(out, g);
    Q3RETURN(kQANoErr);
}

/* A draw context drawing into a QuickDraw 3D view's frame, for its
 * interactive renderer's Q3InteractiveRenderer_GetRAVEDrawContexts:
 * the program sets state on it, or draws with it during the view's
 * frame, which the view begins and shows. */
gaddr rave_frame_context(r3d_frame *f, int width, int height, gaddr *engine)
{
    int slot = -1;
    for (int i = 0; i < MAX_CTX; i++)
        if (!ctxs[i]) {
            slot = i;
            break;
        }
    rctx *x = slot >= 0 && f ? bb_calloc(1, sizeof *x, BB_TAG(rctx)) : NULL;
    if (!x)
        return 0;
    x->external = true;
    x->rendering = true;
    x->frame = f;
    x->width = width;
    x->height = height;
    x->ati = ati_engine; /* the interactive renderer draws with the accelerator's engine */
    gaddr g = publish(x, slot);
    if (!g) {
        bb_free(x);
        return 0;
    }
    if (engine)
        *engine = engine_at(engine_after(-1));
    return g;
}

/* The interactive renderer's state for a triangle, with what the program
 * set on the view's context put over it: OpenGL blending, depth writes
 * off, fog, the alpha test, clamping.  False if dc isn't such a context. */
bool rave_frame_context_apply(gaddr dc, r3d_state *s);
bool rave_frame_context_apply(gaddr dc, r3d_state *s)
{
    rctx *x = ctx_of(dc);
    if (!x || !x->external)
        return false;
    rave_apply_state(x, s);
    if (x->ints[TAG_ZBufferMask] == 0)
        s->zwrite = false;
    if (x->ints[TAG_GL_TextureWrapU])
        s->clamp_u = true;
    if (x->ints[TAG_GL_TextureWrapV])
        s->clamp_v = true;
    return true;
}

void rave_frame_context_free(gaddr dc)
{
    rctx *x = ctx_of(dc);
    if (!x || !x->external)
        return;
    ctxs[rd32(x->guest) & 0xFFFF] = NULL;
    bb_free(x->submitted);
    wr32(x->guest, 0);
    tb_DisposePtr(x->guest);
    bb_free(x);
}

static void QADrawContextDelete(ppc_cpu *c)
{
    rctx *x = ctx_of(Q3R(0));
    if (x && !x->external) {
        ctxs[rd32(x->guest) & 0xFFFF] = NULL;
        r3d_frame_free(x->frame);
        bb_free(x->pixels);
        bb_free(x->submitted);
        bb_free(x->access_px);
        bb_free(x->access_z);
        if (x->draw_buffer)
            tb_DisposePtr(x->draw_buffer);
        if (x->z_buffer)
            tb_DisposePtr(x->z_buffer);
        wr32(x->guest, 0);
        tb_DisposePtr(x->guest);
        bb_free(x);
    }
    Q3RETURN(0);
}

static void QARegisterDrawMethod(ppc_cpu *c)
{
    gaddr dc = Q3R(0);
    uint32_t tag = Q3R(1);
    if (!dc || tag >= 35) {
        Q3RETURN(kQAParamErr);
        return;
    }
    wr32(dc + 8 + 4 * tag, Q3R(2));
    Q3RETURN(kQANoErr);
}

static int texture_format(uint32_t rave_type)
{
    switch (rave_type) {
    case kQAPixel_ARGB16_4444: return Q3PX_ARGB16_4444;
    default: return device_format((int32_t)rave_type);
    }
}

static int new_tex_slot(void)
{
    for (int i = 1; i < MAX_TEX; i++)
        if (!texs[i])
            return i;
    return -1;
}

/* A colour table: its tag, entry count, whether index 0 is clear, then
 * its 0xRRGGBB entries. */
#define TAG_CTAB 0x51416374 /* 'QAct' */

static uint32_t *cl_pixels(const rtex *t)
{
    uint32_t *px = bb_malloc((size_t)t->width * (size_t)t->height * 4, BB_BYTES);
    uint32_t entries = t->ctab ? rd32(t->ctab + 4) : 0;
    bool clear0 = t->ctab && rd32(t->ctab + 8);
    for (int y = 0; px && y < t->height; y++) {
        int sy = (t->flags & kQATexture_FlipOrigin) ? t->height - 1 - y : y;
        for (int x = 0; x < t->width; x++) {
            uint32_t i = t->indices[(size_t)sy * (size_t)t->width + (size_t)x];
            uint32_t v;
            if (!entries) /* no table yet: the index as grey */
                v = 0xFF000000u | (t->cl_bits == 4 ? i * 0x111111u : i * 0x010101u);
            else
                v = i < entries ? 0xFF000000u | (rd32(t->ctab + 12 + 4 * i) & 0xFFFFFF) : 0xFF000000u;
            if (clear0 && i == 0) /* clear, and black as premultiplied blending wants */
                v = 0;
            px[(size_t)y * (size_t)t->width + (size_t)x] = v;
        }
    }
    return px;
}

static int upload(rtex *t)
{
    uint32_t *px;
    if (t->cl_bits) {
        px = cl_pixels(t);
    } else if (t->alpha1) {
        px = bb_malloc((size_t)t->width * (size_t)t->height * 4, BB_BYTES);
        for (int y = 0; px && y < t->height; y++)
            for (int x = 0; x < t->width; x++) {
                bool on = rd8(t->image + (uint32_t)y * t->row_bytes + (uint32_t)(x >> 3)) & (0x80 >> (x & 7));
                px[(size_t)y * (size_t)t->width + (size_t)x] = on ? 0xFFFFFFFF : 0x00FFFFFF;
            }
    } else {
        px = q3_image_argb(t->image, t->width, t->height, t->row_bytes, t->format,
                           (t->flags & kQATexture_FlipOrigin) != 0);
    }
    if (!px)
        return 0;
    int id = r3d_texture_new(t->width, t->height, px, !t->bitmap && (t->flags & kQATexture_Mipmap));
    bb_free(px);
    return id;
}

/* A colour table texture's indices from its image, one a byte (CL4's
 * high nibble first). */
static void read_indices(rtex *t)
{
    for (int y = 0; t->indices && y < t->height; y++)
        for (int x = 0; x < t->width; x++) {
            uint8_t b = rd8(t->image + (uint32_t)y * t->row_bytes + (uint32_t)(t->cl_bits == 4 ? x >> 1 : x));
            t->indices[(size_t)y * (size_t)t->width + (size_t)x] =
                t->cl_bits == 8 ? b : (uint8_t)((x & 1) ? b & 0xF : b >> 4);
        }
}

static void new_image(ppc_cpu *c, bool bitmap)
{
    uint32_t flags = Q3R(1), type = Q3R(2);
    gaddr images = Q3R(3), out = Q3R(4);
    if (out)
        wr32(out, 0);
    int cl_bits = type == kQAPixel_CL4 ? 4 : type == kQAPixel_CL8 ? 8 : 0;
    int fmt = (type == kQAPixel_Alpha1 && bitmap) || cl_bits ? 0 : texture_format(type);
    if (engine_index(Q3R(0)) < 0 || !images || !out || fmt < 0) {
        Q3RETURN(fmt < 0 ? kQANotSupported : kQAParamErr);
        return;
    }
    int slot = new_tex_slot();
    rtex *t = slot > 0 ? bb_calloc(1, sizeof *t, BB_TAG(rtex)) : NULL;
    gaddr g = t ? tb_NewPtr(8, false, true) : 0;
    if (!g) {
        bb_free(t);
        Q3RETURN(kQAOutOfMemory);
        return;
    }
    t->guest = g;
    t->bitmap = bitmap;
    t->alpha1 = bitmap && type == kQAPixel_Alpha1;
    t->format = fmt;
    t->flags = flags;
    t->width = (int32_t)rd32(images);
    t->height = (int32_t)rd32(images + 4);
    t->row_bytes = rd32(images + 8);
    t->image = rd32(images + 12);
    t->cl_bits = cl_bits;
    if (cl_bits) {
        t->indices = t->width > 0 && t->height > 0 ? bb_malloc((size_t)t->width * (size_t)t->height, BB_BYTES) : NULL;
        read_indices(t);
    }
    t->texture = upload(t);
    if (!t->texture) {
        tb_DisposePtr(g);
        bb_free(t);
        Q3RETURN(kQAOutOfMemory);
        return;
    }
    wr32(g, bitmap ? TAG_BMP : TAG_TEX);
    wr32(g + 4, (uint32_t)slot);
    texs[slot] = t;
    wr32(out, g);
    Q3RETURN(kQANoErr);
}
static void QATextureNew(ppc_cpu *c) { new_image(c, false); }

/* A texture or bitmap of what the context has drawn (its frame so far, or
 * its last if it isn't drawing). */
static void new_rtex_from(ppc_cpu *c, bool bitmap)
{
    rctx *x = ctx_of(Q3R(0));
    gaddr out = Q3R(2);
    if (out)
        wr32(out, 0);
    if (!x || !out || !access_ready(x)) {
        Q3RETURN(kQAParamErr);
        return;
    }
    if (!x->rendering)
        q3_late_finish(x->frame); /* its last frame, if it waits */
    if (x->rendering)
        r3d_read(x->frame, x->access_px, NULL);
    else if (x->pixels)
        memcpy(x->access_px, x->pixels, (size_t)x->width * (size_t)x->height * 4);
    int slot = new_tex_slot();
    rtex *t = slot > 0 ? bb_calloc(1, sizeof *t, BB_TAG(rtex)) : NULL;
    gaddr g = t ? tb_NewPtr(8, false, true) : 0;
    gaddr image = g ? tb_NewPtr(x->width * x->height * 4, false, false) : 0;
    if (!image) {
        if (g)
            tb_DisposePtr(g);
        bb_free(t);
        Q3RETURN(kQAOutOfMemory);
        return;
    }
    for (int i = 0; i < x->width * x->height; i++)
        wr32(image + 4 * (uint32_t)i, x->access_px[i] & 0xFFFFFF);
    t->guest = g;
    t->bitmap = bitmap;
    t->format = Q3PX_RGB32;
    t->flags = Q3R(1) & ~(uint32_t)kQATexture_FlipOrigin;
    t->width = x->width;
    t->height = x->height;
    t->row_bytes = (uint32_t)x->width * 4;
    t->image = image;
    t->owns_image = true;
    t->texture = upload(t);
    wr32(g, bitmap ? TAG_BMP : TAG_TEX);
    wr32(g + 4, (uint32_t)slot);
    texs[slot] = t;
    wr32(out, g);
    Q3RETURN(t->texture ? kQANoErr : kQAOutOfMemory);
}
static void QABitmapNew(ppc_cpu *c) { new_image(c, true); }

static void QATextureDetach(ppc_cpu *c)
{
    rtex *t = tex_of(Q3R(1));
    if (t && (t->flags & kQATexture_NoCopy)) {
        if (t->cl_bits)
            read_indices(t);
        int id = upload(t);
        if (id) {
            r3d_texture_free(t->texture);
            t->texture = id;
        }
    }
    Q3RETURN(t ? kQANoErr : kQAParamErr);
}

static void QATextureDelete(ppc_cpu *c)
{
    rtex *t = tex_of(Q3R(1));
    if (t) {
        texs[rd32(t->guest + 4)] = NULL;
        r3d_texture_free(t->texture);
        wr32(t->guest, 0);
        tb_DisposePtr(t->guest);
        if (t->owns_image && t->image)
            tb_DisposePtr(t->image);
        bb_free(t->indices);
        bb_free(t);
    }
    Q3RETURN(0);
}

/* QAColorTableNew(engine, tableType, pixelData, transparentIndexFlag,
 * &table): 256 entries (CL8) or 16 (CL4) of RGB32. */
static void QAColorTableNew(ppc_cpu *c)
{
    uint32_t type = Q3R(1), n = type == 0 ? 256 : type == 1 ? 16 : 0;
    gaddr data = Q3R(2), out = Q3R(4);
    if (out)
        wr32(out, 0);
    if (engine_index(Q3R(0)) < 0 || !n || !data || !out) {
        Q3RETURN(kQAParamErr);
        return;
    }
    gaddr t = tb_NewPtr((int32_t)(12 + 4 * n), true, true);
    if (!t) {
        Q3RETURN(kQAOutOfMemory);
        return;
    }
    wr32(t, TAG_CTAB);
    wr32(t + 4, n);
    wr32(t + 8, Q3R(3) ? 1 : 0);
    for (uint32_t i = 0; i < n; i++)
        wr32(t + 12 + 4 * i, rd32(data + 4 * i));
    wr32(out, t);
    Q3RETURN(kQANoErr);
}

static void QAColorTableDelete(ppc_cpu *c)
{
    gaddr t = Q3R(1);
    if (t && rd32(t) == TAG_CTAB) {
        for (int i = 1; i < MAX_TEX; i++) /* nothing draws through it now */
            if (texs[i] && texs[i]->ctab == t)
                texs[i]->ctab = 0;
        wr32(t, 0);
        tb_DisposePtr(t);
    }
    Q3RETURN(0);
}

/* A colour table bound to a texture or bitmap of its pixels: drawn
 * through it from now on. */
static void bind_table(ppc_cpu *c)
{
    rtex *t = tex_of(Q3R(1));
    gaddr table = Q3R(2);
    if (!t || !t->cl_bits || (table && rd32(table) != TAG_CTAB)) {
        Q3RETURN(kQAParamErr);
        return;
    }
    t->ctab = table;
    int id = upload(t);
    if (id) {
        r3d_texture_free(t->texture);
        t->texture = id;
    }
    Q3RETURN(id ? kQANoErr : kQAOutOfMemory);
}
static void QARegisterDrawNotificationProc(ppc_cpu *c)
{
    static uint32_t next = 1;
    if (Q3R(3))
        wr32(Q3R(3), next++);
    Q3RETURN(kQANoErr);
}

const ppc_export rave_exports[] = {
    { "QADeviceGetFirstEngine", QADeviceGetFirstEngine },
    { "QADeviceGetNextEngine", QADeviceGetNextEngine },
    { "QAEngineCheckDevice", QAEngineCheckDevice },
    { "QAEngineGestalt", QAEngineGestalt },
    { "QAEngineEnable", QAEngineEnable },
    { "QAEngineDisable", QAEngineDisable },
    { "QADrawContextNew", QADrawContextNew },
    { "QADrawContextDelete", QADrawContextDelete },
    { "QARegisterDrawMethod", QARegisterDrawMethod },
    { "QATextureNew", QATextureNew },
    { "QATextureDetach", QATextureDetach },
    { "QATextureDelete", QATextureDelete },
    { "QATextureBindColorTable", bind_table },
    { "QABitmapNew", QABitmapNew },
    { "QABitmapDetach", QATextureDetach },
    { "QABitmapDelete", QATextureDelete },
    { "QABitmapBindColorTable", bind_table },
    { "QAColorTableNew", QAColorTableNew },
    { "QAColorTableDelete", QAColorTableDelete },
    { "QAAccessTexture", m_notSupported },
    { "QAAccessTextureEnd", m_notSupported },
    { "QAAccessBitmap", m_notSupported },
    { "QAAccessBitmapEnd", m_notSupported },
    { "QARegisterDrawNotificationProc", QARegisterDrawNotificationProc },
    { "QAUnregisterDrawNotificationProc", m_noErr },
    /* Engines a program or driver brings (RAVESystem.h) aren't taken. */
    { "QARegisterEngine", m_notSupported },
    { "QARegisterEngineWithRefCon", m_notSupported },
    { "QAGetCurrentEngineRefCon", m_nothing },
};
const unsigned rave_export_count = sizeof rave_exports / sizeof rave_exports[0];

/* Guest memory gone (a new machine): the contexts and textures with it. */
void rave_reset(void)
{
    for (int i = 0; i < MAX_CTX; i++)
        if (ctxs[i]) {
            if (!ctxs[i]->external)
                r3d_frame_free(ctxs[i]->frame);
            bb_free(ctxs[i]->pixels);
            bb_free(ctxs[i]->submitted);
            bb_free(ctxs[i]);
            ctxs[i] = NULL;
        }
    for (int i = 0; i < MAX_TEX; i++)
        if (texs[i]) {
            r3d_texture_free(texs[i]->texture);
            bb_free(texs[i]);
            texs[i] = NULL;
        }
    engines[0] = engines[1] = engines[2] = 0;
}

