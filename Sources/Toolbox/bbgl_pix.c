/*
 * Blue Box's OpenGL: pixels and textures (bbgl.h).  Images come in through
 * the unpacking state (byte swapping, row length, skips, alignment) in any
 * of OpenGL 1.2's formats and types (the packed ones and BGRA too), pass
 * the pixel transfer (scale, bias, the maps) and become 32-bit pixels; they
 * go out the other way.  Texture objects keep their levels' pixels (rows
 * from the bottom, as OpenGL numbers them) and give the GPU a texture made
 * from them when drawn with, complete; pixel rectangles and bitmaps are
 * drawn as textured rectangles at the raster position.
 */
#include <stdlib.h>

#include "bbgl_int.h"
#include "tb_internal.h"

/* ---------------------------------------------------------------------- */
/* Pixel storage and transfer */

void bbgl_PixelStorei(GLenum pname, GLint v)
{
    bbgl_ctx *c = CTX;
    bbgl_store *s = NULL;
    switch (pname) {
    case GL_PACK_SWAP_BYTES: c->pack.swap = v != 0; return;
    case GL_PACK_LSB_FIRST: c->pack.lsb = v != 0; return;
    case GL_UNPACK_SWAP_BYTES: c->unpack.swap = v != 0; return;
    case GL_UNPACK_LSB_FIRST: c->unpack.lsb = v != 0; return;
    default: break;
    }
    bool pack = pname == GL_PACK_ROW_LENGTH || pname == GL_PACK_SKIP_ROWS || pname == GL_PACK_SKIP_PIXELS ||
                pname == GL_PACK_ALIGNMENT || pname == GL_PACK_IMAGE_HEIGHT || pname == GL_PACK_SKIP_IMAGES;
    s = pack ? &c->pack : &c->unpack;
    if (v < 0) {
        bbgl_error(GL_INVALID_VALUE);
        return;
    }
    switch (pname) {
    case GL_PACK_ROW_LENGTH: case GL_UNPACK_ROW_LENGTH: s->row_length = v; break;
    case GL_PACK_SKIP_ROWS: case GL_UNPACK_SKIP_ROWS: s->skip_rows = v; break;
    case GL_PACK_SKIP_PIXELS: case GL_UNPACK_SKIP_PIXELS: s->skip_pixels = v; break;
    case GL_PACK_IMAGE_HEIGHT: case GL_UNPACK_IMAGE_HEIGHT: s->image_height = v; break;
    case GL_PACK_SKIP_IMAGES: case GL_UNPACK_SKIP_IMAGES: s->skip_images = v; break;
    case GL_PACK_ALIGNMENT: case GL_UNPACK_ALIGNMENT:
        if (v != 1 && v != 2 && v != 4 && v != 8) {
            bbgl_error(GL_INVALID_VALUE);
            return;
        }
        s->alignment = v;
        break;
    case GL_UNPACK_CLIENT_STORAGE_APPLE: break;
    default: bbgl_error(GL_INVALID_ENUM); break;
    }
}
void bbgl_PixelStoref(GLenum pname, GLfloat v) { bbgl_PixelStorei(pname, (GLint)lrintf(v)); }

void bbgl_PixelTransferf(GLenum pname, GLfloat v)
{
    if (LISTED())
        return;
    bbgl_server *s = &CTX->s;
    switch (pname) {
    case GL_MAP_COLOR: s->map_color = v != 0; break;
    case GL_MAP_STENCIL: s->map_stencil = v != 0; break;
    case GL_INDEX_SHIFT: s->index_shift = (int)v; break;
    case GL_INDEX_OFFSET: s->index_offset = (int)v; break;
    case GL_RED_SCALE: s->scale[0] = v; break;
    case GL_GREEN_SCALE: s->scale[1] = v; break;
    case GL_BLUE_SCALE: s->scale[2] = v; break;
    case GL_ALPHA_SCALE: s->scale[3] = v; break;
    case GL_DEPTH_SCALE: s->scale[4] = v; break;
    case GL_RED_BIAS: s->bias[0] = v; break;
    case GL_GREEN_BIAS: s->bias[1] = v; break;
    case GL_BLUE_BIAS: s->bias[2] = v; break;
    case GL_ALPHA_BIAS: s->bias[3] = v; break;
    case GL_DEPTH_BIAS: s->bias[4] = v; break;
    case GL_POST_CONVOLUTION_RED_SCALE: case GL_POST_CONVOLUTION_GREEN_SCALE: case GL_POST_CONVOLUTION_BLUE_SCALE:
    case GL_POST_CONVOLUTION_ALPHA_SCALE:
        s->pc_scale[pname - GL_POST_CONVOLUTION_RED_SCALE] = v;
        break;
    case GL_POST_CONVOLUTION_RED_BIAS: case GL_POST_CONVOLUTION_GREEN_BIAS: case GL_POST_CONVOLUTION_BLUE_BIAS:
    case GL_POST_CONVOLUTION_ALPHA_BIAS:
        s->pc_bias[pname - GL_POST_CONVOLUTION_RED_BIAS] = v;
        break;
    case GL_POST_COLOR_MATRIX_RED_SCALE: case GL_POST_COLOR_MATRIX_GREEN_SCALE: case GL_POST_COLOR_MATRIX_BLUE_SCALE:
    case GL_POST_COLOR_MATRIX_ALPHA_SCALE:
        s->pcm_scale[pname - GL_POST_COLOR_MATRIX_RED_SCALE] = v;
        break;
    case GL_POST_COLOR_MATRIX_RED_BIAS: case GL_POST_COLOR_MATRIX_GREEN_BIAS: case GL_POST_COLOR_MATRIX_BLUE_BIAS:
    case GL_POST_COLOR_MATRIX_ALPHA_BIAS:
        s->pcm_bias[pname - GL_POST_COLOR_MATRIX_RED_BIAS] = v;
        break;
    default: bbgl_error(GL_INVALID_ENUM); break;
    }
}
void bbgl_PixelTransferi(GLenum pname, GLint v) { bbgl_PixelTransferf(pname, (float)v); }

void bbgl_PixelZoom(GLfloat x, GLfloat y)
{
    if (LISTED())
        return;
    CTX->s.zoom_x = x;
    CTX->s.zoom_y = y;
}

static int pixmap_index(GLenum map)
{
    if (map < GL_PIXEL_MAP_I_TO_I || map > GL_PIXEL_MAP_A_TO_A) {
        bbgl_error(GL_INVALID_ENUM);
        return -1;
    }
    return (int)(map - GL_PIXEL_MAP_I_TO_I);
}

void bbgl_PixelMapfv(GLenum map, GLsizei n, const GLfloat *values)
{
    if (LISTED())
        return;
    int i = pixmap_index(map);
    if (i < 0)
        return;
    if (n < 1 || n > MAX_PIXEL_MAP || ((i <= 1 || (i >= 2 && i <= 5)) && (n & (n - 1)))) {
        bbgl_error(GL_INVALID_VALUE);
        return;
    }
    CTX->s.pixmap_size[i] = n;
    memcpy(CTX->s.pixmap[i], values, (size_t)n * sizeof(float));
}

void bbgl_PixelMapuiv(GLenum map, GLsizei n, const GLuint *values)
{
    float f[MAX_PIXEL_MAP];
    int i = map - GL_PIXEL_MAP_I_TO_I;
    for (GLsizei k = 0; k < n && k < MAX_PIXEL_MAP; k++)
        f[k] = i <= 1 ? (float)values[k] : (float)((double)values[k] / 4294967295.0);
    bbgl_PixelMapfv(map, n > MAX_PIXEL_MAP ? MAX_PIXEL_MAP + 1 : n, f);
}

void bbgl_PixelMapusv(GLenum map, GLsizei n, const GLushort *values)
{
    float f[MAX_PIXEL_MAP];
    int i = map - GL_PIXEL_MAP_I_TO_I;
    for (GLsizei k = 0; k < n && k < MAX_PIXEL_MAP; k++)
        f[k] = i <= 1 ? (float)values[k] : (float)values[k] / 65535.0f;
    bbgl_PixelMapfv(map, n > MAX_PIXEL_MAP ? MAX_PIXEL_MAP + 1 : n, f);
}

void bbgl_GetPixelMapfv(GLenum map, GLfloat *values)
{
    int i = pixmap_index(map);
    if (i >= 0)
        memcpy(values, CTX->s.pixmap[i], (size_t)CTX->s.pixmap_size[i] * sizeof(float));
}

void bbgl_GetPixelMapuiv(GLenum map, GLuint *values)
{
    int i = pixmap_index(map);
    if (i < 0)
        return;
    for (int k = 0; k < CTX->s.pixmap_size[i]; k++)
        values[k] = i <= 1 ? (GLuint)CTX->s.pixmap[i][k] : (GLuint)(clampf(CTX->s.pixmap[i][k], 0, 1) * 4294967295.0);
}

void bbgl_GetPixelMapusv(GLenum map, GLushort *values)
{
    int i = pixmap_index(map);
    if (i < 0)
        return;
    for (int k = 0; k < CTX->s.pixmap_size[i]; k++)
        values[k] = i <= 1 ? (GLushort)CTX->s.pixmap[i][k] : (GLushort)(clampf(CTX->s.pixmap[i][k], 0, 1) * 65535.0f);
}

/* ---------------------------------------------------------------------- */
/* Formats and types */

static int format_components(GLenum f)
{
    switch (f) {
    case GL_COLOR_INDEX: case GL_STENCIL_INDEX: case GL_DEPTH_COMPONENT: case GL_RED: case GL_GREEN: case GL_BLUE:
    case GL_ALPHA: case GL_LUMINANCE:
        return 1;
    case GL_LUMINANCE_ALPHA: return 2;
    case GL_RGB: case GL_BGR: return 3;
    case GL_RGBA: case GL_BGRA: return 4;
    default: return 0;
    }
}

/* A packed type's components and bytes; 0 when not packed. */
static int packed_bytes(GLenum t, int *comps)
{
    switch (t) {
    case GL_UNSIGNED_BYTE_3_3_2: case GL_UNSIGNED_BYTE_2_3_3_REV: *comps = 3; return 1;
    case GL_UNSIGNED_SHORT_5_6_5: case GL_UNSIGNED_SHORT_5_6_5_REV: *comps = 3; return 2;
    case GL_UNSIGNED_SHORT_4_4_4_4: case GL_UNSIGNED_SHORT_4_4_4_4_REV: case GL_UNSIGNED_SHORT_5_5_5_1:
    case GL_UNSIGNED_SHORT_1_5_5_5_REV:
        *comps = 4;
        return 2;
    case GL_UNSIGNED_INT_8_8_8_8: case GL_UNSIGNED_INT_8_8_8_8_REV: case GL_UNSIGNED_INT_10_10_10_2:
    case GL_UNSIGNED_INT_2_10_10_10_REV:
        *comps = 4;
        return 4;
    default: return 0;
    }
}

static int type_bytes(GLenum t)
{
    switch (t) {
    case GL_UNSIGNED_BYTE: case GL_BYTE: return 1;
    case GL_UNSIGNED_SHORT: case GL_SHORT: return 2;
    case GL_UNSIGNED_INT: case GL_INT: case GL_FLOAT: return 4;
    default: return 0;
    }
}

bool bbgl_format_ok(GLenum format, GLenum type)
{
    int n = format_components(format);
    if (!n)
        return false;
    if (type == GL_BITMAP)
        return format == GL_COLOR_INDEX || format == GL_STENCIL_INDEX;
    int pc;
    if (packed_bytes(type, &pc))
        return pc == n;
    return type_bytes(type) > 0;
}

/* The bytes of one image row and image, and where pixel (x, y, z) starts,
 * for an image of w x h x d in format and type, by the storage state. */
typedef struct {
    size_t group;     /* bytes a pixel (0 for bitmaps) */
    size_t row, image;
    int elem;         /* bytes an element (swapping) */
    const bbgl_store *st;
    int w;
} layout;

static void layout_of(layout *l, const bbgl_store *st, int w, int h, GLenum format, GLenum type)
{
    l->st = st;
    l->w = w;
    int rl = st->row_length > 0 ? st->row_length : w;
    int ih = st->image_height > 0 ? st->image_height : h;
    int a = st->alignment > 0 ? st->alignment : 1;
    if (type == GL_BITMAP) {
        l->group = 0;
        l->elem = 1;
        size_t bytes = ((size_t)rl + 7) / 8;
        l->row = (bytes + (size_t)a - 1) / (size_t)a * (size_t)a;
    } else {
        int pc, pb = packed_bytes(type, &pc);
        l->elem = pb ? pb : type_bytes(type);
        l->group = pb ? (size_t)pb : (size_t)l->elem * (size_t)format_components(format);
        size_t bytes = l->group * (size_t)rl;
        l->row = l->elem >= a ? bytes : (bytes + (size_t)a - 1) / (size_t)a * (size_t)a;
    }
    l->image = l->row * (size_t)ih;
}

static size_t layout_at(const layout *l, int x, int y, int z)
{
    const bbgl_store *st = l->st;
    return (size_t)(st->skip_images + z) * l->image + (size_t)(st->skip_rows + y) * l->row +
           (size_t)(st->skip_pixels + x) * l->group;
}

static uint32_t read_elem(const uint8_t *p, int bytes, bool swap)
{
    uint32_t v = 0;
    if (bytes == 1)
        return p[0];
    if (bytes == 2) {
        uint16_t s;
        memcpy(&s, p, 2);
        return swap ? (uint16_t)(s << 8 | s >> 8) : s;
    }
    memcpy(&v, p, 4);
    return swap ? __builtin_bswap32(v) : v;
}

static void write_elem(uint8_t *p, int bytes, uint32_t v, bool swap)
{
    if (bytes == 1) {
        p[0] = (uint8_t)v;
    } else if (bytes == 2) {
        uint16_t s = (uint16_t)v;
        if (swap)
            s = (uint16_t)(s << 8 | s >> 8);
        memcpy(p, &s, 2);
    } else {
        if (swap)
            v = __builtin_bswap32(v);
        memcpy(p, &v, 4);
    }
}

/* One component of a non-packed type, as a float (colours normalized). */
static float component(const uint8_t *p, GLenum type, bool swap, bool norm)
{
    uint32_t u = read_elem(p, type_bytes(type), swap);
    switch (type) {
    case GL_UNSIGNED_BYTE: return norm ? u / 255.0f : (float)u;
    case GL_BYTE: return norm ? (2.0f * (float)(int8_t)u + 1) / 255.0f : (float)(int8_t)u;
    case GL_UNSIGNED_SHORT: return norm ? u / 65535.0f : (float)u;
    case GL_SHORT: return norm ? (2.0f * (float)(int16_t)u + 1) / 65535.0f : (float)(int16_t)u;
    case GL_UNSIGNED_INT: return norm ? (float)(u / 4294967295.0) : (float)u;
    case GL_INT: return norm ? (float)((2.0 * (int32_t)u + 1) / 4294967295.0) : (float)(int32_t)u;
    case GL_FLOAT: {
        float f;
        memcpy(&f, &u, 4);
        return f;
    }
    default: return 0;
    }
}

/* A packed pixel's components, in the order the format names them. */
static void unpack_packed(uint32_t v, GLenum type, float c[4])
{
#define F(sh, bits) ((float)((v >> (sh)) & ((1u << (bits)) - 1)) / (float)((1u << (bits)) - 1))
    switch (type) {
    case GL_UNSIGNED_BYTE_3_3_2: c[0] = F(5, 3), c[1] = F(2, 3), c[2] = F(0, 2); break;
    case GL_UNSIGNED_BYTE_2_3_3_REV: c[0] = F(0, 3), c[1] = F(3, 3), c[2] = F(6, 2); break;
    case GL_UNSIGNED_SHORT_5_6_5: c[0] = F(11, 5), c[1] = F(5, 6), c[2] = F(0, 5); break;
    case GL_UNSIGNED_SHORT_5_6_5_REV: c[0] = F(0, 5), c[1] = F(5, 6), c[2] = F(11, 5); break;
    case GL_UNSIGNED_SHORT_4_4_4_4: c[0] = F(12, 4), c[1] = F(8, 4), c[2] = F(4, 4), c[3] = F(0, 4); break;
    case GL_UNSIGNED_SHORT_4_4_4_4_REV: c[0] = F(0, 4), c[1] = F(4, 4), c[2] = F(8, 4), c[3] = F(12, 4); break;
    case GL_UNSIGNED_SHORT_5_5_5_1: c[0] = F(11, 5), c[1] = F(6, 5), c[2] = F(1, 5), c[3] = F(0, 1); break;
    case GL_UNSIGNED_SHORT_1_5_5_5_REV: c[0] = F(0, 5), c[1] = F(5, 5), c[2] = F(10, 5), c[3] = F(15, 1); break;
    case GL_UNSIGNED_INT_8_8_8_8: c[0] = F(24, 8), c[1] = F(16, 8), c[2] = F(8, 8), c[3] = F(0, 8); break;
    case GL_UNSIGNED_INT_8_8_8_8_REV: c[0] = F(0, 8), c[1] = F(8, 8), c[2] = F(16, 8), c[3] = F(24, 8); break;
    case GL_UNSIGNED_INT_10_10_10_2: c[0] = F(22, 10), c[1] = F(12, 10), c[2] = F(2, 10), c[3] = F(0, 2); break;
    case GL_UNSIGNED_INT_2_10_10_10_REV: c[0] = F(0, 10), c[1] = F(10, 10), c[2] = F(20, 10), c[3] = F(30, 2); break;
    default: break;
    }
#undef F
}

static uint32_t pack_packed(const float c[4], GLenum type)
{
#define P(x, sh, bits) ((uint32_t)lrintf(clampf(x, 0, 1) * (float)((1u << (bits)) - 1)) << (sh))
    switch (type) {
    case GL_UNSIGNED_BYTE_3_3_2: return P(c[0], 5, 3) | P(c[1], 2, 3) | P(c[2], 0, 2);
    case GL_UNSIGNED_BYTE_2_3_3_REV: return P(c[0], 0, 3) | P(c[1], 3, 3) | P(c[2], 6, 2);
    case GL_UNSIGNED_SHORT_5_6_5: return P(c[0], 11, 5) | P(c[1], 5, 6) | P(c[2], 0, 5);
    case GL_UNSIGNED_SHORT_5_6_5_REV: return P(c[0], 0, 5) | P(c[1], 5, 6) | P(c[2], 11, 5);
    case GL_UNSIGNED_SHORT_4_4_4_4: return P(c[0], 12, 4) | P(c[1], 8, 4) | P(c[2], 4, 4) | P(c[3], 0, 4);
    case GL_UNSIGNED_SHORT_4_4_4_4_REV: return P(c[0], 0, 4) | P(c[1], 4, 4) | P(c[2], 8, 4) | P(c[3], 12, 4);
    case GL_UNSIGNED_SHORT_5_5_5_1: return P(c[0], 11, 5) | P(c[1], 6, 5) | P(c[2], 1, 5) | P(c[3], 0, 1);
    case GL_UNSIGNED_SHORT_1_5_5_5_REV: return P(c[0], 0, 5) | P(c[1], 5, 5) | P(c[2], 10, 5) | P(c[3], 15, 1);
    case GL_UNSIGNED_INT_8_8_8_8: return P(c[0], 24, 8) | P(c[1], 16, 8) | P(c[2], 8, 8) | P(c[3], 0, 8);
    case GL_UNSIGNED_INT_8_8_8_8_REV: return P(c[0], 0, 8) | P(c[1], 8, 8) | P(c[2], 16, 8) | P(c[3], 24, 8);
    case GL_UNSIGNED_INT_10_10_10_2: return P(c[0], 22, 10) | P(c[1], 12, 10) | P(c[2], 2, 10) | P(c[3], 0, 2);
    case GL_UNSIGNED_INT_2_10_10_10_REV: return P(c[0], 0, 10) | P(c[1], 10, 10) | P(c[2], 20, 10) | P(c[3], 30, 2);
    default: return 0;
    }
#undef P
}

/* A colour index through the transfer state's shift and offset, then the
 * I_TO_R/G/B/A maps. */
static int index_shifted(float index)
{
    bbgl_server *s = &CTX->s;
    int i = (int)index;
    i = s->index_shift >= 0 ? i << s->index_shift : i >> -s->index_shift;
    return i + s->index_offset;
}

/* In colour index mode, an index stays one: shifted, offset and through
 * the I_TO_I map when MAP_COLOR is on. */
static float index_to_index(float index)
{
    bbgl_server *s = &CTX->s;
    int i = index_shifted(index), n = s->pixmap_size[0];
    return s->map_color && n > 0 ? s->pixmap[0][i & (n - 1)] : (float)i;
}

static void index_to_rgba(float index, float out[4])
{
    bbgl_server *s = &CTX->s;
    if (CTX->index_mode) {
        bbgl_index_color(index_to_index(index), out);
        return;
    }
    int i = index_shifted(index);
    for (int k = 0; k < 4; k++) {
        int m = 2 + k; /* I_TO_R ... I_TO_A */
        int n = s->pixmap_size[m];
        out[k] = n > 0 ? s->pixmap[m][i & (n - 1)] : 0;
    }
}

/* The dimensions of the image the pixel transfer is for (a convolution
 * filter of the same applies to it): 2 for pixel rectangles, the
 * texture's for its images, 3 none. */
BB_HOST static int xfer_dims = 2;
/* Images the transfer leaves alone (colour tables', filters' images:
 * taken "stopping after the final expansion to RGBA"), and packed as
 * counts, not normalized (the histogram's). */
BB_HOST static bool no_transfer, pack_counts, lum_red;

/* Scale and bias, then the colour maps if asked; then the imaging
 * subset's colour table, and (with no convolution to wait for) the stages
 * after it. */
static void transfer(float c[4])
{
    if (no_transfer)
        return;
    bbgl_server *s = &CTX->s;
    for (int k = 0; k < 4; k++) {
        c[k] = c[k] * s->scale[k] + s->bias[k];
        if (s->map_color) {
            int m = 6 + k; /* R_TO_R ... A_TO_A */
            int n = s->pixmap_size[m];
            int at = (int)lrintf(clampf(c[k], 0, 1) * (float)(n - 1));
            c[k] = s->pixmap[m][at];
        }
        c[k] = clampf(c[k], 0, 1);
    }
    if (bbgl_img_any()) {
        bbgl_img_table(c);
        if (!bbgl_img_convolving(xfer_dims))
            bbgl_img_post(c);
    }
}

/* The imaging subset's convolution (and the stages after it) for a colour
 * image of dims dimensions, w by h: the image to use after, its size
 * into *w and *h; NULL (the image freed) when there is nothing to draw or
 * store: the histogram or minmax keeps it, or no memory. */
static float *imaging(float *rgba, int *w, int *h, int dims)
{
    if (rgba && bbgl_img_convolving(dims))
        rgba = bbgl_convolve(rgba, w, h, dims);
    if (rgba && bbgl_img_sinks()) {
        bb_host_free(rgba);
        rgba = NULL;
    }
    return rgba;
}

/* An image unpacked into RGBA floats (w * h * d * 4), rows as given (the
 * first from the bottom). Depth and stencil formats give their value in
 * [0]. */
bool bbgl_unpack_rgba(int w, int h, int d, GLenum format, GLenum type, const void *data, float *out)
{
    if (!data)
        return false;
    bbgl_store *st = &CTX->unpack;
    layout l;
    layout_of(&l, st, w, h, format, type);
    int n = format_components(format), pc = 0, pb = packed_bytes(type, &pc);
    const uint8_t *base = data;
    bool norm = format != GL_COLOR_INDEX && format != GL_STENCIL_INDEX;
    for (int z = 0; z < d; z++)
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                float *o = out + (((size_t)z * (size_t)h + (size_t)y) * (size_t)w + (size_t)x) * 4;
                float c[4] = { 0, 0, 0, 1 };
                if (type == GL_BITMAP) {
                    size_t at = (size_t)(st->skip_images + z) * l.image + (size_t)(st->skip_rows + y) * l.row;
                    int px = st->skip_pixels + x;
                    uint8_t byte = base[at + (size_t)(px / 8)];
                    int bit = st->lsb ? (byte >> (px & 7)) & 1 : (byte >> (7 - (px & 7))) & 1;
                    c[0] = (float)bit;
                } else {
                    const uint8_t *p = base + layout_at(&l, x, y, z);
                    if (pb) {
                        unpack_packed(read_elem(p, pb, st->swap), type, c);
                    } else {
                        for (int k = 0; k < n; k++)
                            c[k] = component(p + (size_t)k * (size_t)l.elem, type, st->swap, norm);
                    }
                }
                switch (format) {
                case GL_COLOR_INDEX: index_to_rgba(c[0], o); continue;
                case GL_STENCIL_INDEX: case GL_DEPTH_COMPONENT:
                    o[0] = format == GL_DEPTH_COMPONENT ? clampf(c[0] * CTX->s.scale[4] + CTX->s.bias[4], 0, 1) : c[0];
                    o[1] = o[2] = 0, o[3] = 1;
                    continue;
                case GL_RED: o[0] = c[0], o[1] = o[2] = 0, o[3] = 1; break;
                case GL_GREEN: o[1] = c[0], o[0] = o[2] = 0, o[3] = 1; break;
                case GL_BLUE: o[2] = c[0], o[0] = o[1] = 0, o[3] = 1; break;
                case GL_ALPHA: o[0] = o[1] = o[2] = 0, o[3] = c[0]; break;
                case GL_LUMINANCE: o[0] = o[1] = o[2] = c[0], o[3] = 1; break;
                case GL_LUMINANCE_ALPHA: o[0] = o[1] = o[2] = c[0], o[3] = c[1]; break;
                case GL_RGB: o[0] = c[0], o[1] = c[1], o[2] = c[2], o[3] = 1; break;
                case GL_BGR: o[0] = c[2], o[1] = c[1], o[2] = c[0], o[3] = 1; break;
                case GL_RGBA: memcpy(o, c, 16); break;
                case GL_BGRA: o[0] = c[2], o[1] = c[1], o[2] = c[0], o[3] = c[3]; break;
                default: break;
                }
                transfer(o);
            }
    return true;
}

/* RGBA floats (w * h, rows from the bottom) packed into the program's
 * memory by the packing state. */
static void pack_rgba(int w, int h, int d, GLenum format, GLenum type, const float *in, void *data)
{
    bbgl_store *st = &CTX->pack;
    layout l;
    layout_of(&l, st, w, h, format, type);
    int pc = 0, pb = packed_bytes(type, &pc);
    uint8_t *base = data;
    for (int z = 0; z < d; z++)
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                const float *i = in + (((size_t)z * (size_t)h + (size_t)y) * (size_t)w + (size_t)x) * 4;
                float c[4];
                int n = 0;
                switch (format) {
                case GL_RED: c[n++] = i[0]; break;
                case GL_GREEN: c[n++] = i[1]; break;
                case GL_BLUE: c[n++] = i[2]; break;
                case GL_ALPHA: c[n++] = i[3]; break;
                case GL_LUMINANCE: c[n++] = lum_red ? i[0] : clampf(i[0] + i[1] + i[2], 0, 1); break;
                case GL_LUMINANCE_ALPHA:
                    c[n++] = lum_red ? i[0] : clampf(i[0] + i[1] + i[2], 0, 1), c[n++] = i[3];
                    break;
                case GL_RGB: c[n++] = i[0], c[n++] = i[1], c[n++] = i[2]; break;
                case GL_BGR: c[n++] = i[2], c[n++] = i[1], c[n++] = i[0]; break;
                case GL_BGRA: c[n++] = i[2], c[n++] = i[1], c[n++] = i[0], c[n++] = i[3]; break;
                case GL_DEPTH_COMPONENT: case GL_STENCIL_INDEX: case GL_COLOR_INDEX: c[n++] = i[0]; break;
                default: c[n++] = i[0], c[n++] = i[1], c[n++] = i[2], c[n++] = i[3]; break;
                }
                bool norm = format != GL_STENCIL_INDEX && format != GL_COLOR_INDEX && !pack_counts;
                if (type == GL_BITMAP) {
                    size_t at = (size_t)(st->skip_images + z) * l.image + (size_t)(st->skip_rows + y) * l.row;
                    int px = st->skip_pixels + x;
                    uint8_t *b = &base[at + (size_t)(px / 8)];
                    int sh = st->lsb ? (px & 7) : 7 - (px & 7);
                    *b = (uint8_t)((*b & ~(1 << sh)) | (c[0] != 0 ? 1 << sh : 0));
                    continue;
                }
                uint8_t *p = base + layout_at(&l, x, y, z);
                if (pb) {
                    write_elem(p, pb, pack_packed(c, type), st->swap);
                    continue;
                }
                for (int k = 0; k < n; k++) {
                    float v = c[k];
                    uint32_t u = 0;
                    switch (type) {
                    case GL_UNSIGNED_BYTE: u = norm ? (uint32_t)lrintf(clampf(v, 0, 1) * 255) : (uint32_t)v; break;
                    case GL_BYTE: u = (uint32_t)(int32_t)(norm ? lrintf((clampf(v, -1, 1) * 255 - 1) / 2) : (long)v); break;
                    case GL_UNSIGNED_SHORT: u = norm ? (uint32_t)lrintf(clampf(v, 0, 1) * 65535) : (uint32_t)v; break;
                    case GL_SHORT:
                        u = (uint32_t)(int32_t)(norm ? lrintf((clampf(v, -1, 1) * 65535 - 1) / 2) : (long)v);
                        break;
                    case GL_UNSIGNED_INT: u = norm ? (uint32_t)(clampf(v, 0, 1) * 4294967295.0) : (uint32_t)v; break;
                    case GL_INT:
                        u = (uint32_t)(int32_t)(norm ? (clampf(v, -1, 1) * 4294967295.0 - 1) / 2 : (double)v);
                        break;
                    case GL_FLOAT: memcpy(&u, &v, 4); break;
                    }
                    write_elem(p + (size_t)k * (size_t)l.elem, l.elem, u, st->swap);
                }
            }
}

void bbgl_pack_image(int w, int h, int d, GLenum format, GLenum type, const float *rgba, void *data)
{
    pack_rgba(w, h, d, format, type, rgba, data);
}

void bbgl_pack_counts(int w, GLenum format, GLenum type, const float *counts, void *data)
{
    pack_counts = lum_red = true;
    pack_rgba(w, 1, 1, format, type, counts, data);
    pack_counts = lum_red = false;
}

void bbgl_pack_table(int w, int h, GLenum format, GLenum type, const float *rgba, void *data)
{
    lum_red = true;
    pack_rgba(w, h, 1, format, type, rgba, data);
    lum_red = false;
}

bool bbgl_unpack_plain(int w, int h, GLenum format, GLenum type, const void *data, float *out)
{
    no_transfer = true;
    bool ok = bbgl_unpack_rgba(w, h, 1, format, type, data, out);
    no_transfer = false;
    return ok;
}

static uint32_t to_argb(const float c[4])
{
    return (uint32_t)lrintf(clampf(c[3], 0, 1) * 255) << 24 | (uint32_t)lrintf(clampf(c[0], 0, 1) * 255) << 16 |
           (uint32_t)lrintf(clampf(c[1], 0, 1) * 255) << 8 | (uint32_t)lrintf(clampf(c[2], 0, 1) * 255);
}

static void from_argb(uint32_t p, float c[4])
{
    c[0] = (float)((p >> 16) & 0xFF) / 255.0f;
    c[1] = (float)((p >> 8) & 0xFF) / 255.0f;
    c[2] = (float)(p & 0xFF) / 255.0f;
    c[3] = (float)(p >> 24) / 255.0f;
}

/* The common images straight to 32-bit pixels, without the floats: bytes
 * of RGBA, RGB, BGRA, BGR, luminance (and alpha), alpha, and the 8888
 * packings, when the transfer changes nothing.  False: not one of those. */
static bool unpack_fast(int w, int h, int d, GLenum format, GLenum type, const void *data, uint32_t *out)
{
    bbgl_server *s = &CTX->s;
    for (int k = 0; k < 4; k++)
        if (s->scale[k] != 1 || s->bias[k] != 0)
            return false;
    if (s->map_color || !data || bbgl_img_any())
        return false;
    int n;
    if (type == GL_UNSIGNED_BYTE) {
        switch (format) {
        case GL_RGBA: case GL_BGRA: n = 4; break;
        case GL_RGB: case GL_BGR: n = 3; break;
        case GL_LUMINANCE_ALPHA: n = 2; break;
        case GL_LUMINANCE: case GL_ALPHA: n = 1; break;
        default: return false;
        }
    } else if ((type == GL_UNSIGNED_INT_8_8_8_8_REV || type == GL_UNSIGNED_INT_8_8_8_8) &&
               (format == GL_BGRA || format == GL_RGBA)) {
        n = 4;
    } else {
        return false;
    }
    bbgl_store *st = &CTX->unpack;
    layout l;
    layout_of(&l, st, w, h, format, type);
    const uint8_t *base = data;
    for (int z = 0; z < d; z++)
        for (int y = 0; y < h; y++) {
            const uint8_t *p = base + layout_at(&l, 0, y, z);
            uint32_t *o = out + ((size_t)z * (size_t)h + (size_t)y) * (size_t)w;
            for (int x = 0; x < w; x++, p += n) {
                uint32_t r, g, b, a = 0xFF;
                if (type != GL_UNSIGNED_BYTE) {
                    uint32_t v = read_elem(p, 4, st->swap);
                    uint8_t c[4];
                    if (type == GL_UNSIGNED_INT_8_8_8_8)
                        c[0] = (uint8_t)(v >> 24), c[1] = (uint8_t)(v >> 16), c[2] = (uint8_t)(v >> 8), c[3] = (uint8_t)v;
                    else
                        c[0] = (uint8_t)v, c[1] = (uint8_t)(v >> 8), c[2] = (uint8_t)(v >> 16), c[3] = (uint8_t)(v >> 24);
                    bool bgr = format == GL_BGRA;
                    r = bgr ? c[2] : c[0], g = c[1], b = bgr ? c[0] : c[2], a = c[3];
                } else {
                    switch (format) {
                    case GL_RGBA: r = p[0], g = p[1], b = p[2], a = p[3]; break;
                    case GL_BGRA: r = p[2], g = p[1], b = p[0], a = p[3]; break;
                    case GL_RGB: r = p[0], g = p[1], b = p[2]; break;
                    case GL_BGR: r = p[2], g = p[1], b = p[0]; break;
                    case GL_LUMINANCE_ALPHA: r = g = b = p[0], a = p[1]; break;
                    case GL_LUMINANCE: r = g = b = p[0]; break;
                    default: r = g = b = 0, a = p[0]; break; /* GL_ALPHA */
                    }
                }
                o[x] = a << 24 | r << 16 | g << 8 | b;
            }
        }
    return true;
}

/* A 32-bit pixel made the stored pixel of base format `base`. */
static uint32_t texel_argb(uint32_t p, int base)
{
    uint32_t r = (p >> 16) & 0xFF, a = p >> 24;
    switch (base) {
    case R3D_GL_ALPHA: return a << 24;
    case R3D_GL_LUMINANCE: return 0xFF000000u | r << 16 | r << 8 | r;
    case R3D_GL_LUMINANCE_ALPHA: return a << 24 | r << 16 | r << 8 | r;
    case R3D_GL_INTENSITY: return r << 24 | r << 16 | r << 8 | r;
    case R3D_GL_RGB: return 0xFF000000u | (p & 0xFFFFFF);
    default: return p;
    }
}

/* ---------------------------------------------------------------------- */
/* Texture objects */

int bbgl_base_of(GLint internal)
{
    switch (internal) {
    case 1: case GL_LUMINANCE: case GL_LUMINANCE4: case GL_LUMINANCE8: case GL_LUMINANCE12: case GL_LUMINANCE16:
        return R3D_GL_LUMINANCE;
    case 2: case GL_LUMINANCE_ALPHA: case GL_LUMINANCE4_ALPHA4: case GL_LUMINANCE6_ALPHA2: case GL_LUMINANCE8_ALPHA8:
    case GL_LUMINANCE12_ALPHA4: case GL_LUMINANCE12_ALPHA12: case GL_LUMINANCE16_ALPHA16:
        return R3D_GL_LUMINANCE_ALPHA;
    case GL_ALPHA: case GL_ALPHA4: case GL_ALPHA8: case GL_ALPHA12: case GL_ALPHA16: return R3D_GL_ALPHA;
    case GL_INTENSITY: case GL_INTENSITY4: case GL_INTENSITY8: case GL_INTENSITY12: case GL_INTENSITY16:
        return R3D_GL_INTENSITY;
    case 3: case GL_RGB: case GL_R3_G3_B2: case GL_RGB4: case GL_RGB5: case GL_RGB8: case GL_RGB10: case GL_RGB12:
    case GL_RGB16: case GL_BGR:
        return R3D_GL_RGB;
    case 4: case GL_RGBA: case GL_RGBA2: case GL_RGBA4: case GL_RGB5_A1: case GL_RGBA8: case GL_RGB10_A2:
    case GL_RGBA12: case GL_RGBA16: case GL_BGRA:
        return R3D_GL_RGBA;
    default: return -1;
    }
}

/* Unpacked RGBA made the stored pixel of base format `base`. */
static uint32_t texel(const float c[4], int base)
{
    float t[4];
    switch (base) {
    case R3D_GL_ALPHA: t[0] = t[1] = t[2] = 0, t[3] = c[3]; break;
    case R3D_GL_LUMINANCE: t[0] = t[1] = t[2] = c[0], t[3] = 1; break;
    case R3D_GL_LUMINANCE_ALPHA: t[0] = t[1] = t[2] = c[0], t[3] = c[3]; break;
    case R3D_GL_INTENSITY: t[0] = t[1] = t[2] = t[3] = c[0]; break;
    case R3D_GL_RGB: t[0] = c[0], t[1] = c[1], t[2] = c[2], t[3] = 1; break;
    default: memcpy(t, c, 16); break;
    }
    return to_argb(t);
}

static int target_dims(GLenum target)
{
    switch (target) {
    case GL_TEXTURE_1D: case GL_PROXY_TEXTURE_1D: return 1;
    case GL_TEXTURE_2D: case GL_PROXY_TEXTURE_2D: return 2;
    case GL_TEXTURE_3D: case GL_PROXY_TEXTURE_3D: return 3;
    default: return 0;
    }
}

static int tex_index(bbgl_group *g, GLuint name, bool *found)
{
    int lo = 0, hi = g->ntex;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (g->tex[mid]->name < name)
            lo = mid + 1;
        else
            hi = mid;
    }
    *found = lo < g->ntex && g->tex[lo]->name == name;
    return lo;
}

bbgl_tex *bbgl_tex_get(GLuint name, bool make)
{
    bbgl_group *g = CTX->group;
    bool found;
    int at = tex_index(g, name, &found);
    if (found)
        return g->tex[at];
    if (!make)
        return NULL;
    if (g->ntex == g->cap) {
        int cap = g->cap ? g->cap * 2 : 64;
        bbgl_tex **n = bb_host_realloc(g->tex, (size_t)cap * sizeof *n);
        if (!n)
            return NULL;
        g->tex = n;
        g->cap = cap;
    }
    bbgl_tex *t = bb_host_calloc(1, sizeof *t);
    if (!t)
        return NULL;
    t->name = name;
    t->min = GL_NEAREST_MIPMAP_LINEAR;
    t->mag = GL_LINEAR;
    t->wrap_s = t->wrap_t = t->wrap_r = GL_REPEAT;
    t->priority = 1;
    t->min_lod = -1000;
    t->max_lod = 1000;
    t->max_level = 1000;
    t->dirty = true;
    memmove(g->tex + at + 1, g->tex + at, (size_t)(g->ntex - at) * sizeof *g->tex);
    g->tex[at] = t;
    g->ntex++;
    return t;
}

bbgl_tex *bbgl_bound(int unit, int dims)
{
    bbgl_ctx *c = CTX;
    if (dims < 1 || dims > 3)
        return NULL;
    GLuint name = c->s.bound[unit][dims - 1];
    if (!name)
        return &c->def[unit][dims - 1];
    return bbgl_tex_get(name, false);
}

void bbgl_tex_free(bbgl_tex *t)
{
    if (!t)
        return;
    for (int i = 0; i < MAX_LEVELS; i++) {
        bb_host_free(t->level[i].px);
        t->level[i].px = NULL;
    }
    if (t->r3d)
        r3d_texture_free(t->r3d);
    t->r3d = 0;
}

static void release(bbgl_tex *t)
{
    if (t->r3d)
        r3d_texture_free(t->r3d);
    t->r3d = 0;
    t->dirty = true;
}

void bbgl_release_textures(bbgl_ctx *c)
{
    if (!c)
        return;
    bbgl_ctx *was = CTX;
    CTX = c;
    bbgl_free_temps();
    CTX = was;
    for (int i = 0; i < c->group->ntex; i++)
        release(c->group->tex[i]);
    for (int u = 0; u < UNITS; u++)
        for (int k = 0; k < 3; k++)
            release(&c->def[u][k]);
    bbgl_bitmaps_free(c);
}

void bbgl_tex_params(bbgl_tex *t, bbgl_texparams *p, bool save)
{
    if (!t)
        return;
    if (save) {
        p->min = t->min, p->mag = t->mag, p->wrap_s = t->wrap_s, p->wrap_t = t->wrap_t, p->wrap_r = t->wrap_r;
        memcpy(p->border, t->border, 16);
        p->priority = t->priority, p->min_lod = t->min_lod, p->max_lod = t->max_lod;
        p->base_level = t->base_level, p->max_level = t->max_level, p->generate = t->generate;
    } else {
        t->min = p->min, t->mag = p->mag, t->wrap_s = p->wrap_s, t->wrap_t = p->wrap_t, t->wrap_r = p->wrap_r;
        memcpy(t->border, p->border, 16);
        t->priority = p->priority, t->min_lod = p->min_lod, t->max_lod = p->max_lod;
        t->base_level = p->base_level, t->max_level = p->max_level, t->generate = p->generate;
        t->dirty = true;
    }
}

void bbgl_GenTextures(GLsizei n, GLuint *names)
{
    if (CTX->in_begin) {
        bbgl_error(GL_INVALID_OPERATION);
        return;
    }
    if (n < 0) {
        bbgl_error(GL_INVALID_VALUE);
        return;
    }
    bbgl_group *g = CTX->group;
    GLuint next = g->ntex ? g->tex[g->ntex - 1]->name + 1 : 1;
    for (GLsizei i = 0; i < n; i++) {
        /* a name none has: after the highest, or the first free from 1 */
        GLuint name = next;
        if (name == 0 || name > 0x7FFFFFFF) {
            name = 1;
            while (bbgl_tex_get(name, false))
                name++;
        }
        bbgl_tex_get(name, true);
        names[i] = name;
        next = name + 1;
    }
}

void bbgl_DeleteTextures(GLsizei n, const GLuint *names)
{
    bbgl_ctx *c = CTX;
    if (c->in_begin) {
        bbgl_error(GL_INVALID_OPERATION);
        return;
    }
    bbgl_group *g = c->group;
    for (GLsizei i = 0; i < n; i++) {
        GLuint name = names[i];
        if (!name)
            continue;
        bool found;
        int at = tex_index(g, name, &found);
        if (!found)
            continue;
        for (int u = 0; u < UNITS; u++)
            for (int k = 0; k < 3; k++)
                if (c->s.bound[u][k] == name) {
                    c->s.bound[u][k] = 0;
                    DIRTY();
                }
        bbgl_tex_free(g->tex[at]);
        bb_host_free(g->tex[at]);
        memmove(g->tex + at, g->tex + at + 1, (size_t)(g->ntex - at - 1) * sizeof *g->tex);
        g->ntex--;
    }
}

void bbgl_BindTexture(GLenum target, GLuint name)
{
    if (LISTED())
        return;
    bbgl_ctx *c = CTX;
    if (c->in_begin) {
        bbgl_error(GL_INVALID_OPERATION);
        return;
    }
    int dims = target_dims(target);
    if (!dims || target == GL_PROXY_TEXTURE_1D || target == GL_PROXY_TEXTURE_2D || target == GL_PROXY_TEXTURE_3D) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    if (name) {
        bbgl_tex *t = bbgl_tex_get(name, true);
        if (!t)
            return;
        if (t->target && t->target != target) {
            bbgl_error(GL_INVALID_OPERATION);
            return;
        }
        t->target = target;
    }
    c->s.bound[c->s.active_unit][dims - 1] = name;
    DIRTY();
}

GLboolean bbgl_IsTexture(GLuint name)
{
    bbgl_tex *t = name ? bbgl_tex_get(name, false) : NULL;
    return t && t->target;
}

GLboolean bbgl_AreTexturesResident(GLsizei n, const GLuint *names, GLboolean *res)
{
    for (GLsizei i = 0; i < n; i++)
        res[i] = GL_TRUE;
    return GL_TRUE;
}

void bbgl_PrioritizeTextures(GLsizei n, const GLuint *names, const GLclampf *prio)
{
    for (GLsizei i = 0; i < n; i++) {
        bbgl_tex *t = bbgl_tex_get(names[i], false);
        if (t)
            t->priority = clampf(prio[i], 0, 1);
    }
}

static bbgl_tex *target_tex(GLenum target)
{
    int dims = target_dims(target);
    if (!dims) {
        bbgl_error(GL_INVALID_ENUM);
        return NULL;
    }
    return bbgl_bound(CTX->s.active_unit, dims);
}

void bbgl_TexParameterfv(GLenum target, GLenum pname, const GLfloat *v)
{
    if (LISTED())
        return;
    bbgl_tex *t = target_tex(target);
    if (!t)
        return;
    GLenum e = (GLenum)v[0];
    switch (pname) {
    case GL_TEXTURE_MIN_FILTER:
        if (e != GL_NEAREST && e != GL_LINEAR && e != GL_NEAREST_MIPMAP_NEAREST && e != GL_LINEAR_MIPMAP_NEAREST &&
            e != GL_NEAREST_MIPMAP_LINEAR && e != GL_LINEAR_MIPMAP_LINEAR) {
            bbgl_error(GL_INVALID_ENUM);
            return;
        }
        t->min = e;
        break;
    case GL_TEXTURE_MAG_FILTER:
        if (e != GL_NEAREST && e != GL_LINEAR) {
            bbgl_error(GL_INVALID_ENUM);
            return;
        }
        t->mag = e;
        break;
    case GL_TEXTURE_WRAP_S: case GL_TEXTURE_WRAP_T: case GL_TEXTURE_WRAP_R:
        if (e != GL_REPEAT && e != GL_CLAMP && e != GL_CLAMP_TO_EDGE && e != GL_CLAMP_TO_BORDER) {
            bbgl_error(GL_INVALID_ENUM);
            return;
        }
        if (pname == GL_TEXTURE_WRAP_S)
            t->wrap_s = e;
        else if (pname == GL_TEXTURE_WRAP_T)
            t->wrap_t = e;
        else
            t->wrap_r = e;
        break;
    case GL_TEXTURE_BORDER_COLOR:
        for (int i = 0; i < 4; i++)
            t->border[i] = clampf(v[i], 0, 1);
        break;
    case GL_TEXTURE_PRIORITY: t->priority = clampf(v[0], 0, 1); break;
    case GL_TEXTURE_MIN_LOD: t->min_lod = v[0]; break;
    case GL_TEXTURE_MAX_LOD: t->max_lod = v[0]; break;
    case GL_TEXTURE_BASE_LEVEL:
        if (v[0] < 0) {
            bbgl_error(GL_INVALID_VALUE);
            return;
        }
        t->base_level = (int)v[0];
        t->dirty = true;
        break;
    case GL_TEXTURE_MAX_LEVEL:
        if (v[0] < 0) {
            bbgl_error(GL_INVALID_VALUE);
            return;
        }
        t->max_level = (int)v[0];
        t->dirty = true;
        break;
    case GL_GENERATE_MIPMAP: t->generate = v[0] != 0; break;
    default: bbgl_error(GL_INVALID_ENUM); return;
    }
    DIRTY();
}

void bbgl_TexParameteriv(GLenum target, GLenum pname, const GLint *v)
{
    GLfloat f[4] = { (float)v[0], 0, 0, 0 };
    if (pname == GL_TEXTURE_BORDER_COLOR)
        for (int i = 0; i < 4; i++)
            f[i] = (float)((2.0 * v[i] + 1) / 4294967295.0);
    if (pname == GL_TEXTURE_PRIORITY)
        f[0] = (float)((2.0 * v[0] + 1) / 4294967295.0);
    bbgl_TexParameterfv(target, pname, f);
}
void bbgl_TexParameterf(GLenum target, GLenum pname, GLfloat v) { bbgl_TexParameterfv(target, pname, &v); }
void bbgl_TexParameteri(GLenum target, GLenum pname, GLint v)
{
    GLfloat f = (float)v;
    bbgl_TexParameterfv(target, pname, &f);
}

void bbgl_GetTexParameterfv(GLenum target, GLenum pname, GLfloat *v)
{
    bbgl_tex *t = target_tex(target);
    if (!t)
        return;
    switch (pname) {
    case GL_TEXTURE_MIN_FILTER: v[0] = (float)t->min; break;
    case GL_TEXTURE_MAG_FILTER: v[0] = (float)t->mag; break;
    case GL_TEXTURE_WRAP_S: v[0] = (float)t->wrap_s; break;
    case GL_TEXTURE_WRAP_T: v[0] = (float)t->wrap_t; break;
    case GL_TEXTURE_WRAP_R: v[0] = (float)t->wrap_r; break;
    case GL_TEXTURE_BORDER_COLOR: memcpy(v, t->border, 16); break;
    case GL_TEXTURE_PRIORITY: v[0] = t->priority; break;
    case GL_TEXTURE_RESIDENT: v[0] = 1; break;
    case GL_TEXTURE_MIN_LOD: v[0] = t->min_lod; break;
    case GL_TEXTURE_MAX_LOD: v[0] = t->max_lod; break;
    case GL_TEXTURE_BASE_LEVEL: v[0] = (float)t->base_level; break;
    case GL_TEXTURE_MAX_LEVEL: v[0] = (float)t->max_level; break;
    case GL_GENERATE_MIPMAP: v[0] = t->generate; break;
    default: bbgl_error(GL_INVALID_ENUM); break;
    }
}

void bbgl_GetTexParameteriv(GLenum target, GLenum pname, GLint *v)
{
    GLfloat f[4] = { 0 };
    bbgl_GetTexParameterfv(target, pname, f);
    if (pname == GL_TEXTURE_BORDER_COLOR)
        for (int i = 0; i < 4; i++)
            v[i] = (GLint)lrint(((double)f[i] * 4294967295.0 - 1) / 2);
    else if (pname == GL_TEXTURE_PRIORITY)
        v[0] = (GLint)lrint(((double)f[0] * 4294967295.0 - 1) / 2);
    else
        v[0] = (GLint)f[0];
}

/* Proxies: a level of the size asked fits when it is no more than the
 * maximum (and a power of two plus the border each way). */
BB_HOST static bbgl_tex proxy[3];

static bbgl_tex *level_tex(GLenum target)
{
    switch (target) {
    case GL_PROXY_TEXTURE_1D: return &proxy[0];
    case GL_PROXY_TEXTURE_2D: return &proxy[1];
    case GL_PROXY_TEXTURE_3D: return &proxy[2];
    default: return target_tex(target);
    }
}

void bbgl_GetTexLevelParameteriv(GLenum target, GLint level, GLenum pname, GLint *v)
{
    bbgl_tex *t = level_tex(target);
    if (!t)
        return;
    if (level < 0 || level >= LEVELS_ASKED) {
        bbgl_error(GL_INVALID_VALUE);
        return;
    }
    static const bbgl_level none;
    const bbgl_level *l = level < MAX_LEVELS ? &t->level[level] : &none;
    int base = l->w ? l->base : -1;
    switch (pname) {
    case GL_TEXTURE_WIDTH: v[0] = l->w; break;
    case GL_TEXTURE_HEIGHT: v[0] = l->h; break;
    case GL_TEXTURE_DEPTH: v[0] = l->d; break;
    case GL_TEXTURE_BORDER: v[0] = l->border; break;
    case GL_TEXTURE_COMPONENTS: v[0] = l->w ? l->internal : 1; break;
    case GL_TEXTURE_RED_SIZE: case GL_TEXTURE_GREEN_SIZE: case GL_TEXTURE_BLUE_SIZE:
        v[0] = base == R3D_GL_RGB || base == R3D_GL_RGBA ? 8 : 0;
        break;
    case GL_TEXTURE_ALPHA_SIZE:
        v[0] = base == R3D_GL_ALPHA || base == R3D_GL_LUMINANCE_ALPHA || base == R3D_GL_RGBA ? 8 : 0;
        break;
    case GL_TEXTURE_LUMINANCE_SIZE: v[0] = base == R3D_GL_LUMINANCE || base == R3D_GL_LUMINANCE_ALPHA ? 8 : 0; break;
    case GL_TEXTURE_INTENSITY_SIZE: v[0] = base == R3D_GL_INTENSITY ? 8 : 0; break;
    case GL_TEXTURE_DEPTH_SIZE: v[0] = 0; break;
    default: bbgl_error(GL_INVALID_ENUM); break;
    }
}

void bbgl_GetTexLevelParameterfv(GLenum target, GLint level, GLenum pname, GLfloat *v)
{
    GLint i = 0;
    bbgl_GetTexLevelParameteriv(target, level, pname, &i);
    v[0] = (float)i;
}

static bool pow2(int n) { return n > 0 && !(n & (n - 1)); }

/* A level of t made: w x h x d pixels (rows from the bottom). */
static bool level_make(bbgl_tex *t, int level, GLint internal, int w, int h, int d, int border, int base,
                       const float *rgba)
{
    bbgl_level *l = &t->level[level];
    size_t n = (size_t)w * (size_t)h * (size_t)d;
    uint32_t *px = NULL;
    if (n) {
        px = bb_host_malloc(n * 4);
        if (!px) {
            bbgl_error(GL_OUT_OF_MEMORY);
            return false;
        }
        for (size_t i = 0; i < n; i++)
            px[i] = rgba ? texel(rgba + 4 * i, base) : texel((const float[4]){ 0, 0, 0, 0 }, base);
    }
    bool same = l->px && l->w == w && l->h == h && l->d == d && l->base == base;
    bb_host_free(l->px);
    l->px = px;
    l->w = w, l->h = h, l->d = d, l->border = border, l->internal = internal, l->base = base;
    if (same && t->r3d && !t->dirty && level >= t->base_level && level - t->base_level < t->r3d_levels && px)
        r3d_texture_upload(t->r3d, level - t->base_level, 0, 0, 0, w, h, d, px);
    else
        t->dirty = true;
    return true;
}

/* A level of t given its pixels (w x h x d, the base format's already): kept. */
static void level_take(bbgl_tex *t, int level, GLint internal, int w, int h, int d, int base, uint32_t *px)
{
    bbgl_level *l = &t->level[level];
    bool same = l->px && l->w == w && l->h == h && l->d == d && l->base == base;
    bb_host_free(l->px);
    l->px = px;
    l->w = w, l->h = h, l->d = d, l->border = 0, l->internal = internal, l->base = base;
    if (same && t->r3d && !t->dirty && level >= t->base_level && level - t->base_level < t->r3d_levels)
        r3d_texture_upload(t->r3d, level - t->base_level, 0, 0, 0, w, h, d, px);
    else
        t->dirty = true;
}

/* Every level below base made from the one before (SGIS_generate_mipmap),
 * a box filter. */
static void generate_mipmaps(bbgl_tex *t)
{
    int b = t->base_level;
    for (int lv = b; lv + 1 < MAX_LEVELS; lv++) {
        bbgl_level *l = &t->level[lv];
        if (!l->px || (l->w == 1 && l->h == 1 && l->d == 1))
            break;
        int w = l->w > 1 ? l->w / 2 : 1, h = l->h > 1 ? l->h / 2 : 1, d = l->d > 1 ? l->d / 2 : 1;
        size_t n = (size_t)w * (size_t)h * (size_t)d;
        float *rgba = bb_host_malloc(n * 16);
        if (!rgba)
            return;
        for (int z = 0; z < d; z++)
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++) {
                    float s[4] = { 0, 0, 0, 0 };
                    int cnt = 0;
                    for (int dz = 0; dz < (l->d > 1 ? 2 : 1); dz++)
                        for (int dy = 0; dy < (l->h > 1 ? 2 : 1); dy++)
                            for (int dx = 0; dx < (l->w > 1 ? 2 : 1); dx++) {
                                uint32_t p = l->px[((size_t)(2 * z + dz) * (size_t)l->h + (size_t)(2 * y + dy)) *
                                                       (size_t)l->w +
                                                   (size_t)(2 * x + dx)];
                                float c[4];
                                from_argb(p, c);
                                for (int k = 0; k < 4; k++)
                                    s[k] += c[k];
                                cnt++;
                            }
                    float *o = rgba + (((size_t)z * (size_t)h + (size_t)y) * (size_t)w + (size_t)x) * 4;
                    for (int k = 0; k < 4; k++)
                        o[k] = s[k] / (float)cnt;
                }
        /* (already the base format's: stored as RGBA) */
        level_make(t, lv + 1, l->internal, w, h, d, 0, R3D_GL_RGBA, rgba);
        t->level[lv + 1].base = l->base;
        bb_host_free(rgba);
    }
    t->dirty = true;
}

static bool image_args(GLenum target, GLint level, GLint internal, int w, int h, int d, GLint border, GLenum format,
                       GLenum type, int dims, int *base)
{
    if (CTX->in_begin) {
        bbgl_error(GL_INVALID_OPERATION);
        return false;
    }
    if (target_dims(target) != dims) {
        bbgl_error(GL_INVALID_ENUM);
        return false;
    }
    *base = bbgl_base_of(internal);
    if (*base < 0 || !bbgl_format_ok(format, type)) {
        bbgl_error(*base < 0 ? GL_INVALID_VALUE : GL_INVALID_ENUM);
        return false;
    }
    if (format == GL_STENCIL_INDEX || format == GL_DEPTH_COMPONENT) {
        bbgl_error(GL_INVALID_ENUM);
        return false;
    }
    if (level < 0 || level >= MAX_LEVELS || (border != 0 && border != 1) || w < 0 || h < 0 || d < 0) {
        bbgl_error(GL_INVALID_VALUE);
        return false;
    }
    int max = dims == 3 ? MAX_3D_TEXTURE : MAX_TEXTURE;
    if (w - 2 * border > max || h - 2 * border > max || d - 2 * border > max ||
        (w && !pow2(w - 2 * border)) || (dims > 1 && h && !pow2(h - 2 * border)) ||
        (dims > 2 && d && !pow2(d - 2 * border))) {
        bbgl_error(GL_INVALID_VALUE);
        return false;
    }
    return true;
}

/* glTexImage: the image unpacked; a proxy's size only. */
static void tex_image(GLenum target, GLint level, GLint internal, int w, int h, int d, GLint border, GLenum format,
                      GLenum type, const void *pixels, int dims)
{
    int base;
    bool proxied = target == GL_PROXY_TEXTURE_1D || target == GL_PROXY_TEXTURE_2D || target == GL_PROXY_TEXTURE_3D;
    if (!proxied && LISTED())
        return;
    if (!image_args(target, level, internal, w, h, d, border, format, type, dims, &base)) {
        if (proxied && bbgl_GetError() == GL_INVALID_VALUE) {
            bbgl_tex *p = level_tex(target);
            if (p && level >= 0 && level < MAX_LEVELS)
                memset(&p->level[level], 0, sizeof p->level[level]);
        }
        return;
    }
    bbgl_tex *t = level_tex(target);
    if (!t)
        return;
    if (proxied) {
        bbgl_level *l = &t->level[level];
        l->w = w, l->h = h, l->d = d, l->border = border, l->internal = internal, l->base = base;
        return;
    }
    /* the border's texels dropped: the image inside it kept */
    int iw = w - 2 * border, ih = dims > 1 ? h - 2 * border : 1, id = dims > 2 ? d - 2 * border : 1;
    if (iw < 0)
        iw = 0;
    float *rgba = NULL;
    if (pixels && iw > 0 && ih > 0 && id > 0 && !border) {
        size_t n = (size_t)iw * (size_t)ih * (size_t)id;
        uint32_t *px = bb_host_malloc(n * 4);
        if (px && unpack_fast(iw, ih, id, format, type, pixels, px)) {
            for (size_t i = 0; i < n; i++)
                px[i] = texel_argb(px[i], base);
            level_take(t, level, internal, iw, ih, id, base, px);
            if (t->generate && level == t->base_level)
                generate_mipmaps(t);
            DIRTY();
            return;
        }
        bb_host_free(px);
    }
    if (pixels && iw > 0 && ih > 0 && id > 0) {
        float *all = bb_host_malloc((size_t)w * (size_t)(dims > 1 ? h : 1) * (size_t)(dims > 2 ? d : 1) * 16);
        if (!all) {
            bbgl_error(GL_OUT_OF_MEMORY);
            return;
        }
        xfer_dims = dims;
        bbgl_unpack_rgba(w, dims > 1 ? h : 1, dims > 2 ? d : 1, format, type, pixels, all);
        xfer_dims = 2;
        rgba = all;
        if (dims < 3 && !border && format != GL_COLOR_INDEX && bbgl_img_any()) {
            /* convolved, the texture the size it comes out (REDUCE makes it smaller) */
            rgba = all = imaging(all, &iw, &ih, dims);
            if (!rgba)
                return;
        }
        if (border) {
            for (int z = 0; z < id; z++)
                for (int y = 0; y < ih; y++)
                    memmove(rgba + (((size_t)z * (size_t)ih + (size_t)y) * (size_t)iw) * 4,
                            all + ((((size_t)(z + (dims > 2)) * (size_t)(dims > 1 ? h : 1)) + (size_t)(y + (dims > 1))) *
                                       (size_t)w +
                                   1) *
                                      4,
                            (size_t)iw * 16);
        }
    }
    level_make(t, level, internal, iw, ih, id, border, base, rgba);
    bb_host_free(rgba);
    if (t->generate && level == t->base_level)
        generate_mipmaps(t);
    DIRTY();
}

void bbgl_TexImage1D(GLenum target, GLint level, GLint internal, GLsizei w, GLint border, GLenum format, GLenum type,
                     const GLvoid *pixels)
{
    tex_image(target, level, internal, w, 1, 1, border, format, type, pixels, 1);
}

void bbgl_TexImage2D(GLenum target, GLint level, GLint internal, GLsizei w, GLsizei h, GLint border, GLenum format,
                     GLenum type, const GLvoid *pixels)
{
    tex_image(target, level, internal, w, h, 1, border, format, type, pixels, 2);
}

void bbgl_TexImage3D(GLenum target, GLint level, GLint internal, GLsizei w, GLsizei h, GLsizei d, GLint border,
                     GLenum format, GLenum type, const GLvoid *pixels)
{
    tex_image(target, level, internal, w, h, d, border, format, type, pixels, 3);
}

/* A part of a level replaced, from RGBA (w * h * d). */
static void level_update(bbgl_tex *t, int level, int x, int y, int z, int w, int h, int d, const float *rgba)
{
    bbgl_level *l = &t->level[level];
    for (int k = 0; k < d; k++)
        for (int j = 0; j < h; j++)
            for (int i = 0; i < w; i++)
                l->px[((size_t)(z + k) * (size_t)l->h + (size_t)(y + j)) * (size_t)l->w + (size_t)(x + i)] =
                    texel(rgba + (((size_t)k * (size_t)h + (size_t)j) * (size_t)w + (size_t)i) * 4, l->base);
    if (t->r3d && !t->dirty && level >= t->base_level && level - t->base_level < t->r3d_levels) {
        uint32_t *part = bb_host_malloc((size_t)w * (size_t)h * (size_t)d * 4);
        if (part) {
            for (int k = 0; k < d; k++)
                for (int j = 0; j < h; j++)
                    memcpy(part + ((size_t)k * (size_t)h + (size_t)j) * (size_t)w,
                           l->px + ((size_t)(z + k) * (size_t)l->h + (size_t)(y + j)) * (size_t)l->w + (size_t)x,
                           (size_t)w * 4);
            r3d_texture_upload(t->r3d, level - t->base_level, x, y, z, w, h, d, part);
            bb_host_free(part);
        } else {
            t->dirty = true;
        }
    } else {
        t->dirty = true;
    }
    if (t->generate && level == t->base_level)
        generate_mipmaps(t);
}

/* A part of a level replaced from 32-bit pixels (w * h * d). */
static void level_update_argb(bbgl_tex *t, int level, int x, int y, int z, int w, int h, int d, uint32_t *px)
{
    bbgl_level *l = &t->level[level];
    size_t n = (size_t)w * (size_t)h * (size_t)d;
    for (size_t i = 0; i < n; i++)
        px[i] = texel_argb(px[i], l->base);
    for (int k = 0; k < d; k++)
        for (int j = 0; j < h; j++)
            memcpy(l->px + ((size_t)(z + k) * (size_t)l->h + (size_t)(y + j)) * (size_t)l->w + (size_t)x,
                   px + ((size_t)k * (size_t)h + (size_t)j) * (size_t)w, (size_t)w * 4);
    if (t->r3d && !t->dirty && level >= t->base_level && level - t->base_level < t->r3d_levels)
        r3d_texture_upload(t->r3d, level - t->base_level, x, y, z, w, h, d, px);
    else
        t->dirty = true;
    if (t->generate && level == t->base_level)
        generate_mipmaps(t);
}

static void tex_sub(GLenum target, GLint level, int x, int y, int z, int w, int h, int d, GLenum format, GLenum type,
                    const void *pixels, int dims)
{
    if (LISTED())
        return;
    if (CTX->in_begin) {
        bbgl_error(GL_INVALID_OPERATION);
        return;
    }
    if (target_dims(target) != dims || target == GL_PROXY_TEXTURE_1D || target == GL_PROXY_TEXTURE_2D ||
        target == GL_PROXY_TEXTURE_3D) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    if (!bbgl_format_ok(format, type) || format == GL_STENCIL_INDEX || format == GL_DEPTH_COMPONENT) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    bbgl_tex *t = target_tex(target);
    if (!t || level < 0 || level >= MAX_LEVELS) {
        bbgl_error(GL_INVALID_VALUE);
        return;
    }
    /* (the border isn't kept: the offsets are into the image inside it) */
    bbgl_level *l = &t->level[level];
    if (!l->px || x < 0 || y < 0 || z < 0 || w < 0 || h < 0 || d < 0 || x + w > l->w || y + h > l->h ||
        z + d > l->d) {
        bbgl_error(GL_INVALID_VALUE);
        return;
    }
    if (!w || !h || !d || !pixels)
        return;
    uint32_t *fast = bb_host_malloc((size_t)w * (size_t)h * (size_t)d * 4);
    if (fast && unpack_fast(w, h, d, format, type, pixels, fast)) {
        level_update_argb(t, level, x, y, z, w, h, d, fast);
        bb_host_free(fast);
        return;
    }
    bb_host_free(fast);
    float *rgba = bb_host_malloc((size_t)w * (size_t)h * (size_t)d * 16);
    if (!rgba) {
        bbgl_error(GL_OUT_OF_MEMORY);
        return;
    }
    xfer_dims = dims;
    bbgl_unpack_rgba(w, h, d, format, type, pixels, rgba);
    xfer_dims = 2;
    if (dims < 3 && format != GL_COLOR_INDEX && bbgl_img_any()) {
        rgba = imaging(rgba, &w, &h, dims);
        if (!rgba)
            return;
    }
    level_update(t, level, x, y, z, w, h, d, rgba);
    bb_host_free(rgba);
}

void bbgl_TexSubImage1D(GLenum target, GLint level, GLint x, GLsizei w, GLenum format, GLenum type, const GLvoid *p)
{
    tex_sub(target, level, x, 0, 0, w, 1, 1, format, type, p, 1);
}
void bbgl_TexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type,
                        const GLvoid *p)
{
    tex_sub(target, level, x, y, 0, w, h, 1, format, type, p, 2);
}
void bbgl_TexSubImage3D(GLenum target, GLint level, GLint x, GLint y, GLint z, GLsizei w, GLsizei h, GLsizei d,
                        GLenum format, GLenum type, const GLvoid *p)
{
    tex_sub(target, level, x, y, z, w, h, d, format, type, p, 3);
}

/* The levels the texture's filters use: its base, and with a mipmap
 * filter each down to 1 by 1, all there and halving. */
static bool complete(bbgl_tex *t, int *levels)
{
    int b = t->base_level;
    if (b >= MAX_LEVELS)
        return false;
    bbgl_level *l0 = &t->level[b];
    if (!l0->px || l0->w <= 0 || l0->h <= 0 || l0->d <= 0)
        return false;
    *levels = 1;
    if (t->min == GL_NEAREST || t->min == GL_LINEAR)
        return true;
    int w = l0->w, h = l0->h, d = l0->d;
    int last = t->max_level < MAX_LEVELS - 1 ? t->max_level : MAX_LEVELS - 1;
    for (int lv = b + 1; lv <= last && (w > 1 || h > 1 || d > 1); lv++) {
        w = w > 1 ? w / 2 : 1, h = h > 1 ? h / 2 : 1, d = d > 1 ? d / 2 : 1;
        bbgl_level *l = &t->level[lv];
        if (!l->px || l->w != w || l->h != h || l->d != d)
            return false;
        (*levels)++;
    }
    return true;
}

int bbgl_tex_host(bbgl_tex *t, int *dims, int *base)
{
    int levels = 0;
    if (!complete(t, &levels))
        return 0;
    bbgl_level *l0 = &t->level[t->base_level];
    int dm = t->target == GL_TEXTURE_3D ? 3 : 2;
    if (t->dirty || !t->r3d || t->r3d_w != l0->w || t->r3d_h != l0->h || t->r3d_d != l0->d || t->r3d_levels != levels ||
        t->r3d_dims != dm) {
        if (t->r3d)
            r3d_texture_free(t->r3d);
        t->r3d = r3d_texture_new_gl(dm, l0->w, l0->h, dm == 3 ? l0->d : 1, levels);
        if (!t->r3d)
            return 0;
        for (int i = 0; i < levels; i++) {
            bbgl_level *l = &t->level[t->base_level + i];
            r3d_texture_upload(t->r3d, i, 0, 0, 0, l->w, l->h, dm == 3 ? l->d : 1, l->px);
        }
        t->r3d_w = l0->w, t->r3d_h = l0->h, t->r3d_d = l0->d, t->r3d_levels = levels, t->r3d_dims = dm;
        t->dirty = false;
    }
    *dims = dm;
    *base = l0->base;
    return t->r3d;
}

void bbgl_GetTexImage(GLenum target, GLint level, GLenum format, GLenum type, GLvoid *pixels)
{
    if (CTX->in_begin) {
        bbgl_error(GL_INVALID_OPERATION);
        return;
    }
    bbgl_tex *t = target_tex(target);
    if (!t)
        return;
    if (level < 0 || level >= MAX_LEVELS) {
        bbgl_error(GL_INVALID_VALUE);
        return;
    }
    if (!bbgl_format_ok(format, type) || format == GL_COLOR_INDEX || format == GL_STENCIL_INDEX ||
        format == GL_DEPTH_COMPONENT) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    bbgl_level *l = &t->level[level];
    if (!l->px || !pixels)
        return;
    size_t n = (size_t)l->w * (size_t)l->h * (size_t)l->d;
    float *rgba = bb_host_malloc(n * 16);
    if (!rgba)
        return;
    for (size_t i = 0; i < n; i++) {
        from_argb(l->px[i], rgba + 4 * i);
        if (l->base == R3D_GL_LUMINANCE || l->base == R3D_GL_LUMINANCE_ALPHA || l->base == R3D_GL_INTENSITY)
            rgba[4 * i + 1] = rgba[4 * i + 2] = 0; /* (luminance read back as red) */
    }
    pack_rgba(l->w, l->h, l->d, format, type, rgba, pixels);
    bb_host_free(rgba);
}

/* ---------------------------------------------------------------------- */
/* The framebuffer read */

/* The frame's colours (and depths) as OpenGL numbers rows: from the bottom.
 * x, y, w, h clipped to the frame by the caller. */
static bool read_frame(int x, int y, int w, int h, float *rgba, float *depth, uint8_t *stencil)
{
    bbgl_ctx *c = CTX;
    if (!c->frame || w <= 0 || h <= 0)
        return false;
    int W = c->width, H = c->height;
    size_t n = (size_t)W * (size_t)H;
    uint32_t *px = rgba ? bb_host_malloc(n * 4) : NULL;
    float *dz = depth ? bb_host_malloc(n * 4) : NULL;
    uint8_t *st = stencil ? bb_host_malloc(n) : NULL;
    if ((rgba && !px) || (depth && !dz) || (stencil && !st)) {
        bb_host_free(px);
        bb_host_free(dz);
        bb_host_free(st);
        return false;
    }
    if (px || dz)
        r3d_read(c->frame, px, dz);
    if (st)
        r3d_read_stencil(c->frame, st);
    for (int j = 0; j < h; j++) {
        int row = H - 1 - (y + j); /* the frame's rows from the top */
        for (int i = 0; i < w; i++) {
            size_t at = (size_t)row * (size_t)W + (size_t)(x + i), o = (size_t)j * (size_t)w + (size_t)i;
            if (px)
                from_argb(px[at], rgba + 4 * o);
            if (dz)
                depth[o] = dz[at];
            if (st)
                stencil[o] = st[at];
        }
    }
    bb_host_free(px);
    bb_host_free(dz);
    bb_host_free(st);
    bbgl_free_temps();
    return true;
}

/* A rectangle of the frame (x, y from its bottom left) clipped to it: the
 * part inside, and where it starts in the rectangle asked for. */
static bool clip_rect(int *x, int *y, int *w, int *h, int *dx, int *dy)
{
    bbgl_ctx *c = CTX;
    *dx = *dy = 0;
    if (*x < 0)
        *dx = -*x, *w += *x, *x = 0;
    if (*y < 0)
        *dy = -*y, *h += *y, *y = 0;
    if (*x + *w > c->width)
        *w = c->width - *x;
    if (*y + *h > c->height)
        *h = c->height - *y;
    return *w > 0 && *h > 0;
}

void bbgl_ReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, GLvoid *pixels)
{
    bbgl_ctx *c = CTX;
    if (c->in_begin) {
        bbgl_error(GL_INVALID_OPERATION);
        return;
    }
    if (w < 0 || h < 0) {
        bbgl_error(GL_INVALID_VALUE);
        return;
    }
    if (!bbgl_format_ok(format, type) || (format == GL_COLOR_INDEX && !c->index_mode)) {
        bbgl_error(format == GL_COLOR_INDEX ? GL_INVALID_OPERATION : GL_INVALID_ENUM);
        return;
    }
    if (!pixels || !w || !h)
        return;
    float *rgba = bb_host_calloc((size_t)w * (size_t)h, 16);
    if (!rgba)
        return;
    int rx = x, ry = y, rw = w, rh = h, dx, dy;
    if (clip_rect(&rx, &ry, &rw, &rh, &dx, &dy)) {
        float *part = bb_host_malloc((size_t)rw * (size_t)rh * 16);
        float *dz = format == GL_DEPTH_COMPONENT ? bb_host_malloc((size_t)rw * (size_t)rh * 4) : NULL;
        uint8_t *st = format == GL_STENCIL_INDEX ? bb_host_malloc((size_t)rw * (size_t)rh) : NULL;
        if (part && read_frame(rx, ry, rw, rh, format == GL_DEPTH_COMPONENT || format == GL_STENCIL_INDEX ? NULL : part,
                               dz, st)) {
            for (int j = 0; j < rh; j++)
                for (int i = 0; i < rw; i++) {
                    float *o = rgba + (((size_t)(dy + j)) * (size_t)w + (size_t)(dx + i)) * 4;
                    size_t k = (size_t)j * (size_t)rw + (size_t)i;
                    if (dz)
                        o[0] = clampf(dz[k] * c->s.scale[4] + c->s.bias[4], 0, 1);
                    else if (st)
                        o[0] = st[k];
                    else if (c->index_mode) {
                        /* the frame's index: one, or a colour by the I_TO_R ... maps */
                        float idx = floorf(part[4 * k] * 255 + 0.5f);
                        if (format == GL_COLOR_INDEX) {
                            o[0] = index_to_index(idx);
                        } else {
                            int i = index_shifted(idx);
                            for (int m = 0; m < 4; m++) {
                                int n = c->s.pixmap_size[2 + m];
                                o[m] = n > 0 ? clampf(c->s.pixmap[2 + m][i & (n - 1)], 0, 1) : 0;
                            }
                        }
                    } else {
                        memcpy(o, part + 4 * k, 16);
                        transfer(o);
                    }
                }
        }
        bb_host_free(part);
        bb_host_free(dz);
        bb_host_free(st);
    }
    int pw = w, ph = h;
    bool color = format != GL_DEPTH_COMPONENT && format != GL_STENCIL_INDEX && format != GL_COLOR_INDEX;
    if (color && !c->index_mode && bbgl_img_convolving(2)) {
        rgba = bbgl_convolve(rgba, &pw, &ph, 2);
        if (!rgba)
            return;
    }
    if (!(color && bbgl_img_sinks()))
        pack_rgba(pw, ph, 1, format, type, rgba, pixels);
    bb_host_free(rgba);
}

/* ---------------------------------------------------------------------- */
/* Pixel rectangles and bitmaps */

/* An RGBA image (w * h floats, rows from the bottom) drawn at the raster
 * position, zoomed: a texture of it for this frame. */
static void draw_argb(int w, int h, const uint32_t *px)
{
    bbgl_ctx *c = CTX;
    bbgl_curvals *cur = &c->s.cur;
    int t = r3d_texture_new_gl(2, w, h, 1, 1);
    if (t) {
        r3d_texture_upload(t, 0, 0, 0, 0, w, h, 1, px);
        float x0 = cur->rpos[0], y0 = cur->rpos[1];
        float x1 = x0 + (float)w * c->s.zoom_x, y1 = y0 + (float)h * c->s.zoom_y;
        bbgl_draw_window_rect(R3D_GL_IMAGE, t, x0, y0, x1, y1, cur->rpos[2], cur->rcolor, 0, 0, 1, 1);
        bbgl_temp_texture(t);
    }
}

static void draw_image(int w, int h, const float *rgba)
{
    bbgl_ctx *c = CTX;
    bbgl_curvals *cur = &c->s.cur;
    uint32_t *px = bb_host_malloc((size_t)w * (size_t)h * 4);
    if (!px)
        return;
    for (size_t i = 0; i < (size_t)w * (size_t)h; i++)
        px[i] = to_argb(rgba + 4 * i);
    int t = r3d_texture_new_gl(2, w, h, 1, 1);
    if (t) {
        r3d_texture_upload(t, 0, 0, 0, 0, w, h, 1, px);
        float x0 = cur->rpos[0], y0 = cur->rpos[1];
        float x1 = x0 + (float)w * c->s.zoom_x, y1 = y0 + (float)h * c->s.zoom_y;
        bbgl_draw_window_rect(R3D_GL_IMAGE, t, x0, y0, x1, y1, cur->rpos[2], cur->rcolor, 0, 0, 1, 1);
        bbgl_temp_texture(t);
    }
    bb_host_free(px);
}

/* Depth values (w * h, rows from the bottom) written at the raster
 * position where the depth test passes. */
static void draw_depth(int w, int h, const float *rgba)
{
    bbgl_ctx *c = CTX;
    if (!c->frame || c->depth_bits <= 0)
        return;
    int W = c->width, H = c->height;
    float *dz = bb_host_malloc((size_t)W * (size_t)H * 4);
    if (!dz)
        return;
    r3d_read(c->frame, NULL, dz);
    bbgl_free_temps();
    int x0 = (int)floorf(c->s.cur.rpos[0]), y0 = (int)floorf(c->s.cur.rpos[1]);
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) {
            int x = x0 + i, y = y0 + j;
            if (x < 0 || y < 0 || x >= W || y >= H)
                continue;
            if (c->s.e.scissor_test && (x < c->s.scissor[0] || y < c->s.scissor[1] ||
                                        x >= c->s.scissor[0] + c->s.scissor[2] || y >= c->s.scissor[1] + c->s.scissor[3]))
                continue;
            dz[(size_t)(H - 1 - y) * (size_t)W + (size_t)x] = rgba[((size_t)j * (size_t)w + (size_t)i) * 4];
        }
    r3d_write(c->frame, NULL, dz);
    bb_host_free(dz);
}

/* Stencil indices (w * h, rows from the bottom) written at the raster
 * position, by the stencil writemask (and the index shift, offset and map). */
static void draw_stencil(int w, int h, const float *rgba)
{
    bbgl_ctx *c = CTX;
    if (!c->frame || c->stencil_bits <= 0)
        return;
    int W = c->width, H = c->height;
    uint8_t *st = bb_host_malloc((size_t)W * (size_t)H);
    if (!st)
        return;
    r3d_read_stencil(c->frame, st);
    bbgl_free_temps();
    int x0 = (int)floorf(c->s.cur.rpos[0]), y0 = (int)floorf(c->s.cur.rpos[1]);
    uint8_t mask = (uint8_t)c->s.stencil_writemask;
    bbgl_server *s = &c->s;
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) {
            int x = x0 + i, y = y0 + j;
            if (x < 0 || y < 0 || x >= W || y >= H)
                continue;
            int v = (int)rgba[((size_t)j * (size_t)w + (size_t)i) * 4];
            v = s->index_shift >= 0 ? v << s->index_shift : v >> -s->index_shift;
            v += s->index_offset;
            if (s->map_stencil && s->pixmap_size[1] > 0)
                v = (int)s->pixmap[1][v & (s->pixmap_size[1] - 1)];
            uint8_t *p = &st[(size_t)(H - 1 - y) * (size_t)W + (size_t)x];
            *p = (uint8_t)((*p & ~mask) | ((uint8_t)v & mask));
        }
    r3d_write_stencil(c->frame, st);
    bb_host_free(st);
}

static bool pixels_hit(void)
{
    bbgl_ctx *c = CTX;
    bbgl_curvals *cur = &c->s.cur;
    if (!cur->rvalid)
        return true;
    if (c->render_mode == GL_SELECT) {
        bbgl_select_hit(cur->rpos[2], cur->rpos[2]);
        return true;
    }
    return false;
}

static void feedback_raster(GLenum token)
{
    bbgl_ctx *c = CTX;
    r3d_glvertex v;
    memset(&v, 0, sizeof v);
    bbgl_curvals *cur = &c->s.cur;
    /* (the vertex in window coordinates: made clip coordinates again) */
    bbgl_server *s = &c->s;
    v.pos[0] = s->viewport[2] ? (cur->rpos[0] - (float)s->viewport[0]) * 2 / (float)s->viewport[2] - 1 : 0;
    v.pos[1] = s->viewport[3] ? (cur->rpos[1] - (float)s->viewport[1]) * 2 / (float)s->viewport[3] - 1 : 0;
    float range = s->depth_far - s->depth_near;
    v.pos[2] = range ? (cur->rpos[2] - s->depth_near) / range * 2 - 1 : 0;
    v.pos[3] = 1;
    memcpy(v.col, cur->rcolor, 16);
    memcpy(v.tex[0], cur->rtex[0], 16);
    bbgl_feedback_token((float)token);
    bbgl_feedback_vertex(&v, c->width, c->height);
}

void bbgl_DrawPixels(GLsizei w, GLsizei h, GLenum format, GLenum type, const GLvoid *pixels)
{
    bbgl_ctx *c = CTX;
    if (LISTED())
        return;
    if (c->in_begin) {
        bbgl_error(GL_INVALID_OPERATION);
        return;
    }
    if (w < 0 || h < 0) {
        bbgl_error(GL_INVALID_VALUE);
        return;
    }
    if (!bbgl_format_ok(format, type)) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    if (c->render_mode == GL_FEEDBACK) {
        if (c->s.cur.rvalid)
            feedback_raster(GL_DRAW_PIXEL_TOKEN);
        return;
    }
    if (pixels_hit() || !w || !h || !pixels)
        return;
    uint32_t *px = bb_host_malloc((size_t)w * (size_t)h * 4);
    if (px && unpack_fast(w, h, 1, format, type, pixels, px)) {
        draw_argb(w, h, px);
        bb_host_free(px);
        return;
    }
    bb_host_free(px);
    float *rgba = bb_host_malloc((size_t)w * (size_t)h * 16);
    if (!rgba)
        return;
    bbgl_unpack_rgba(w, h, 1, format, type, pixels, rgba);
    if (format == GL_DEPTH_COMPONENT)
        draw_depth(w, h, rgba);
    else if (format == GL_STENCIL_INDEX)
        draw_stencil(w, h, rgba);
    else if (format == GL_COLOR_INDEX || c->index_mode)
        draw_image(w, h, rgba);
    else if ((rgba = imaging(rgba, &w, &h, 2)) != NULL)
        draw_image(w, h, rgba);
    bb_host_free(rgba);
}

void bbgl_CopyPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum type)
{
    bbgl_ctx *c = CTX;
    if (LISTED())
        return;
    if (c->in_begin) {
        bbgl_error(GL_INVALID_OPERATION);
        return;
    }
    if (w < 0 || h < 0) {
        bbgl_error(GL_INVALID_VALUE);
        return;
    }
    if (type != GL_COLOR && type != GL_DEPTH && type != GL_STENCIL) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    if (c->render_mode == GL_FEEDBACK) {
        if (c->s.cur.rvalid)
            feedback_raster(GL_COPY_PIXEL_TOKEN);
        return;
    }
    if (pixels_hit() || !w || !h)
        return;
    float *rgba = bb_host_calloc((size_t)w * (size_t)h, 16);
    if (!rgba)
        return;
    int rx = x, ry = y, rw = w, rh = h, dx, dy;
    if (clip_rect(&rx, &ry, &rw, &rh, &dx, &dy)) {
        float *part = bb_host_malloc((size_t)rw * (size_t)rh * 16);
        float *dz = type == GL_DEPTH ? bb_host_malloc((size_t)rw * (size_t)rh * 4) : NULL;
        uint8_t *st = type == GL_STENCIL ? bb_host_malloc((size_t)rw * (size_t)rh) : NULL;
        if (part && read_frame(rx, ry, rw, rh, type == GL_COLOR ? part : NULL, dz, st))
            for (int j = 0; j < rh; j++)
                for (int i = 0; i < rw; i++) {
                    float *o = rgba + (((size_t)(dy + j)) * (size_t)w + (size_t)(dx + i)) * 4;
                    size_t k = (size_t)j * (size_t)rw + (size_t)i;
                    if (dz)
                        o[0] = dz[k];
                    else if (st)
                        o[0] = st[k];
                    else {
                        memcpy(o, part + 4 * k, 16);
                        transfer(o);
                    }
                }
        bb_host_free(part);
        bb_host_free(dz);
        bb_host_free(st);
    }
    if (type == GL_DEPTH)
        draw_depth(w, h, rgba);
    else if (type == GL_STENCIL)
        draw_stencil(w, h, rgba);
    else if (c->index_mode)
        draw_image(w, h, rgba);
    else if ((rgba = imaging(rgba, &w, &h, 2)) != NULL)
        draw_image(w, h, rgba);
    bb_host_free(rgba);
}

/* Bitmaps' textures, kept by their bits (text draws the same glyphs over
 * and over): a texture's alpha where the bitmap's bits are set. */
typedef struct bbgl_bitmap {
    int w, h;
    uint32_t hash;
    uint8_t *bits; /* w * h, one a pixel */
    int texture;
    uint32_t used;
} bbgl_bitmap;
enum { BITMAPS = 512 };
BB_HOST static uint32_t bitmap_clock;

void bbgl_bitmaps_free(bbgl_ctx *c)
{
    for (int i = 0; i < c->nbitmaps; i++) {
        bb_host_free(c->bitmaps[i].bits);
        if (c->bitmaps[i].texture)
            r3d_texture_free(c->bitmaps[i].texture);
    }
    bb_host_free(c->bitmaps);
    c->bitmaps = NULL;
    c->nbitmaps = 0;
}

static int bitmap_texture(int w, int h, const uint8_t *bits)
{
    bbgl_ctx *c = CTX;
    uint32_t hash = 2166136261u;
    size_t n = (size_t)w * (size_t)h;
    for (size_t i = 0; i < n; i++)
        hash = (hash ^ bits[i]) * 16777619u;
    for (int i = 0; i < c->nbitmaps; i++) {
        bbgl_bitmap *b = &c->bitmaps[i];
        if (b->w == w && b->h == h && b->hash == hash && !memcmp(b->bits, bits, n)) {
            b->used = ++bitmap_clock;
            return b->texture;
        }
    }
    if (!c->bitmaps) {
        c->bitmaps = bb_host_calloc(BITMAPS, sizeof *c->bitmaps);
        if (!c->bitmaps)
            return 0;
    }
    int slot = c->nbitmaps < BITMAPS ? c->nbitmaps++ : -1;
    if (slot < 0) { /* the least lately used let go of (its draws sent first) */
        slot = 0;
        for (int i = 1; i < BITMAPS; i++)
            if (c->bitmaps[i].used < c->bitmaps[slot].used)
                slot = i;
        bb_host_free(c->bitmaps[slot].bits);
        if (c->bitmaps[slot].texture)
            r3d_texture_free(c->bitmaps[slot].texture);
    }
    bbgl_bitmap *b = &c->bitmaps[slot];
    memset(b, 0, sizeof *b);
    b->bits = bb_host_malloc(n);
    uint32_t *px = bb_host_malloc(n * 4);
    if (!b->bits || !px) {
        bb_host_free(px);
        return 0;
    }
    memcpy(b->bits, bits, n);
    for (size_t i = 0; i < n; i++)
        px[i] = bits[i] ? 0xFFFFFFFFu : 0;
    b->w = w, b->h = h, b->hash = hash, b->used = ++bitmap_clock;
    b->texture = r3d_texture_new_gl(2, w, h, 1, 1);
    if (b->texture)
        r3d_texture_upload(b->texture, 0, 0, 0, 0, w, h, 1, px);
    bb_host_free(px);
    return b->texture;
}

void bbgl_Bitmap(GLsizei w, GLsizei h, GLfloat xorig, GLfloat yorig, GLfloat xmove, GLfloat ymove, const GLubyte *bitmap)
{
    bbgl_ctx *c = CTX;
    if (LISTED())
        return;
    if (c->in_begin) {
        bbgl_error(GL_INVALID_OPERATION);
        return;
    }
    if (w < 0 || h < 0) {
        bbgl_error(GL_INVALID_VALUE);
        return;
    }
    bbgl_curvals *cur = &c->s.cur;
    if (!cur->rvalid)
        return;
    if (c->render_mode == GL_FEEDBACK) {
        feedback_raster(GL_BITMAP_TOKEN);
    } else if (c->render_mode == GL_SELECT) {
        bbgl_select_hit(cur->rpos[2], cur->rpos[2]);
    } else if (w > 0 && h > 0 && bitmap) {
        float *rgba = bb_host_malloc((size_t)w * (size_t)h * 16);
        uint8_t *bits = bb_host_malloc((size_t)w * (size_t)h);
        if (rgba && bits) {
            /* the bits by the unpacking state, as a 1-bit colour index image */
            bbgl_store *u = &c->unpack;
            int rl = u->row_length > 0 ? u->row_length : w;
            size_t row = ((size_t)rl + 7) / 8;
            size_t a = (size_t)(u->alignment > 0 ? u->alignment : 1);
            row = (row + a - 1) / a * a;
            for (int y = 0; y < h; y++)
                for (int x = 0; x < w; x++) {
                    int px = u->skip_pixels + x;
                    uint8_t byte = bitmap[(size_t)(u->skip_rows + y) * row + (size_t)(px / 8)];
                    bits[(size_t)y * (size_t)w + (size_t)x] =
                        (uint8_t)(u->lsb ? (byte >> (px & 7)) & 1 : (byte >> (7 - (px & 7))) & 1);
                }
            int t = bitmap_texture(w, h, bits);
            if (t) {
                float x0 = floorf(cur->rpos[0] - xorig), y0 = floorf(cur->rpos[1] - yorig);
                bbgl_draw_window_rect(R3D_GL_BITMAP, t, x0, y0, x0 + (float)w, y0 + (float)h, cur->rpos[2], cur->rcolor,
                                      0, 0, 1, 1);
            }
        }
        bb_host_free(rgba);
        bb_host_free(bits);
    }
    cur->rpos[0] += xmove;
    cur->rpos[1] += ymove;
}

/* ---------------------------------------------------------------------- */
/* Textures from the framebuffer */

static void copy_tex(GLenum target, GLint level, GLint internal, int tx, int ty, int tz, int x, int y, int w, int h,
                     int border, bool sub, int dims)
{
    bbgl_ctx *c = CTX;
    if (LISTED())
        return;
    if (c->in_begin) {
        bbgl_error(GL_INVALID_OPERATION);
        return;
    }
    if (target_dims(target) != dims) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    if (w < 0 || h < 0 || level < 0 || level >= MAX_LEVELS) {
        bbgl_error(GL_INVALID_VALUE);
        return;
    }
    float *rgba = bb_host_calloc((size_t)(w ? w : 1) * (size_t)(h ? h : 1), 16);
    if (!rgba)
        return;
    int rx = x, ry = y, rw = w, rh = h, dx, dy;
    if (w && h && clip_rect(&rx, &ry, &rw, &rh, &dx, &dy)) {
        float *part = bb_host_malloc((size_t)rw * (size_t)rh * 16);
        xfer_dims = dims;
        if (part && read_frame(rx, ry, rw, rh, part, NULL, NULL))
            for (int j = 0; j < rh; j++)
                for (int i = 0; i < rw; i++) {
                    float *o = rgba + (((size_t)(dy + j)) * (size_t)w + (size_t)(dx + i)) * 4;
                    memcpy(o, part + 4 * ((size_t)j * (size_t)rw + (size_t)i), 16);
                    transfer(o);
                }
        xfer_dims = 2;
        bb_host_free(part);
    }
    if (w && h && dims < 3 && !border && bbgl_img_any()) {
        rgba = imaging(rgba, &w, &h, dims);
        if (!rgba)
            return;
    }
    if (sub) {
        bbgl_tex *t = target_tex(target);
        bbgl_level *l = t ? &t->level[level] : NULL;
        if (!l || !l->px || tx < 0 || ty < 0 || tz < 0 || tx + w > l->w || ty + h > l->h || tz >= l->d) {
            bbgl_error(GL_INVALID_VALUE);
        } else if (w && h) {
            level_update(t, level, tx, ty, tz, w, h, 1, rgba);
            DIRTY();
        }
    } else {
        int base = bbgl_base_of(internal);
        bbgl_tex *t = target_tex(target);
        if (base < 0 || !t || (w && !pow2(w - 2 * border)) || (dims > 1 && h && !pow2(h - 2 * border))) {
            bbgl_error(GL_INVALID_VALUE);
        } else {
            level_make(t, level, internal, w, dims > 1 ? h : 1, 1, 0, base, rgba);
            if (t->generate && level == t->base_level)
                generate_mipmaps(t);
            DIRTY();
        }
    }
    bb_host_free(rgba);
}

void bbgl_CopyTexImage1D(GLenum target, GLint level, GLenum internal, GLint x, GLint y, GLsizei w, GLint border)
{
    copy_tex(target, level, (GLint)internal, 0, 0, 0, x, y, w, 1, border, false, 1);
}
void bbgl_CopyTexImage2D(GLenum target, GLint level, GLenum internal, GLint x, GLint y, GLsizei w, GLsizei h,
                         GLint border)
{
    copy_tex(target, level, (GLint)internal, 0, 0, 0, x, y, w, h, border, false, 2);
}
void bbgl_CopyTexSubImage1D(GLenum target, GLint level, GLint xoff, GLint x, GLint y, GLsizei w)
{
    copy_tex(target, level, 0, xoff, 0, 0, x, y, w, 1, 0, true, 1);
}
void bbgl_CopyTexSubImage2D(GLenum target, GLint level, GLint xoff, GLint yoff, GLint x, GLint y, GLsizei w, GLsizei h)
{
    copy_tex(target, level, 0, xoff, yoff, 0, x, y, w, h, 0, true, 2);
}
void bbgl_CopyTexSubImage3D(GLenum target, GLint level, GLint xoff, GLint yoff, GLint zoff, GLint x, GLint y, GLsizei w,
                            GLsizei h)
{
    copy_tex(target, level, 0, xoff, yoff, zoff, x, y, w, h, 0, true, 3);
}

/* ---------------------------------------------------------------------- */
/* The accumulation buffer */

/* The Metal frame has none, so it is Blue Box's own, in the host's memory:
 * a float a component (the range the specification keeps, [-1, 1], more
 * finely than the 16 bits a component the pixel format says), rows from
 * the bottom.  Made at its first use, for the frame's size. */
static float *accum_buf(void)
{
    bbgl_ctx *c = CTX;
    if (!c->accum_bits || c->index_mode)
        return NULL;
    if (c->accum && c->accum_w == c->width && c->accum_h == c->height)
        return c->accum;
    bb_host_free(c->accum);
    c->accum = bb_host_calloc((size_t)c->width * (size_t)c->height, 16);
    c->accum_w = c->width;
    c->accum_h = c->height;
    return c->accum;
}

/* What glAccum and its clear touch: the scissor box within the frame. */
static bool accum_box(int *x0, int *y0, int *x1, int *y1)
{
    bbgl_ctx *c = CTX;
    bbgl_server *s = &c->s;
    *x0 = 0, *y0 = 0, *x1 = c->width, *y1 = c->height;
    if (s->e.scissor_test) {
        if (s->scissor[0] > *x0)
            *x0 = s->scissor[0];
        if (s->scissor[1] > *y0)
            *y0 = s->scissor[1];
        if (s->scissor[0] + s->scissor[2] < *x1)
            *x1 = s->scissor[0] + s->scissor[2];
        if (s->scissor[1] + s->scissor[3] < *y1)
            *y1 = s->scissor[1] + s->scissor[3];
    }
    return *x0 < *x1 && *y0 < *y1;
}

void bbgl_accum_clear(void)
{
    float *a = accum_buf();
    int x0, y0, x1, y1;
    if (!a || !accum_box(&x0, &y0, &x1, &y1))
        return;
    const float *v = CTX->s.clear_accum;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++)
            memcpy(a + ((size_t)y * (size_t)CTX->width + (size_t)x) * 4, v, 16);
}

/* glAccum: the colour buffer's pixels (as glReadPixels reads them, no
 * transfer) into the buffer, and back (with the colour mask, nothing else
 * of the fragment operations, as the specification has it). */
void bbgl_Accum(GLenum op, GLfloat value)
{
    bbgl_ctx *c = CTX;
    if (LISTED())
        return;
    if (c->in_begin) {
        bbgl_error(GL_INVALID_OPERATION);
        return;
    }
    if (op != GL_ACCUM && op != GL_LOAD && op != GL_RETURN && op != GL_MULT && op != GL_ADD) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    if (!c->accum_bits || c->index_mode) {
        bbgl_error(GL_INVALID_OPERATION);
        return;
    }
    float *a = accum_buf();
    if (!a) {
        bbgl_error(GL_OUT_OF_MEMORY);
        return;
    }
    int x0, y0, x1, y1;
    if (c->render_mode != GL_RENDER || !c->frame || !accum_box(&x0, &y0, &x1, &y1))
        return;
    int W = c->width, H = c->height;
    bool reads = op == GL_ACCUM || op == GL_LOAD, writes = op == GL_RETURN;
    bbgl_server *s = &c->s;
    if (writes && (s->draw_buffer == GL_NONE ||
                   !(s->color_mask[0] || s->color_mask[1] || s->color_mask[2] || s->color_mask[3])))
        return;
    uint32_t *px = NULL;
    if (reads || writes) {
        px = bb_host_malloc((size_t)W * (size_t)H * 4);
        if (!px) {
            bbgl_error(GL_OUT_OF_MEMORY);
            return;
        }
        r3d_read(c->frame, px, NULL);
        bbgl_free_temps();
    }
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) {
            float *A = a + ((size_t)y * (size_t)W + (size_t)x) * 4, col[4];
            uint32_t *p = px ? &px[(size_t)(H - 1 - y) * (size_t)W + (size_t)x] : NULL;
            if (p)
                from_argb(*p, col);
            for (int k = 0; k < 4; k++) {
                switch (op) {
                case GL_ACCUM: A[k] = clampf(A[k] + value * col[k], -1, 1); break;
                case GL_LOAD: A[k] = clampf(value * col[k], -1, 1); break;
                case GL_ADD: A[k] = clampf(A[k] + value, -1, 1); break;
                case GL_MULT: A[k] = clampf(A[k] * value, -1, 1); break;
                default:
                    if (s->color_mask[k])
                        col[k] = clampf(value * A[k], 0, 1);
                    break;
                }
            }
            if (writes)
                *p = to_argb(col);
        }
    if (writes)
        r3d_write(c->frame, px, NULL);
    bb_host_free(px);
}

/* The colour buffer's pixels x, y, w, h (from the bottom left) as RGBA
 * floats, those off the frame 0 (the imaging subset's copies). */
bool bbgl_read_rgba(int x, int y, int w, int h, float *rgba)
{
    memset(rgba, 0, (size_t)w * (size_t)h * 16);
    int rx = x, ry = y, rw = w, rh = h, dx, dy;
    if (!clip_rect(&rx, &ry, &rw, &rh, &dx, &dy))
        return true;
    float *part = bb_host_malloc((size_t)rw * (size_t)rh * 16);
    if (!part || !read_frame(rx, ry, rw, rh, part, NULL, NULL)) {
        bb_host_free(part);
        return false;
    }
    for (int j = 0; j < rh; j++)
        memcpy(rgba + (((size_t)(dy + j)) * (size_t)w + (size_t)dx) * 4, part + (size_t)j * (size_t)rw * 4,
               (size_t)rw * 16);
    bb_host_free(part);
    return true;
}
