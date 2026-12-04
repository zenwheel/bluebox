/*
 * Blue Box's OpenGL: the imaging subset (OpenGL 1.2's ARB_imaging, which
 * Apple's OpenGLLibrary 1.2.1 exports): colour tables, convolution
 * filters (1D, 2D and separable, with their border modes), the colour
 * matrix's scale and bias, the histogram and minmax.  They are stages of
 * the pixel transfer (bbgl_pix.c), in the specification's order:
 *
 *   scale and bias, the colour maps           (bbgl_pix.c's transfer)
 *   the colour table                          bbgl_img_table
 *   convolution, post-convolution scale/bias  bbgl_convolve
 *   the post-convolution colour table         \
 *   the colour matrix, its scale and bias      | bbgl_img_post, a pixel
 *   the post-colour-matrix colour table        | at a time
 *   the histogram, minmax                     /
 *
 * Convolution needs the whole image, so with a filter on the stages after
 * it wait for bbgl_convolve; without one they run as each pixel is
 * transferred.  All on the CPU, in floats.
 */
#include <stdlib.h>

#include "bbgl_int.h"
#include "tb_internal.h"

#define IMG (&CTX->img)

static bool listed(void) { return CTX->list_mode == GL_COMPILE; }

/* ---------------------------------------------------------------------- */
/* Formats: which components a table, filter, histogram or minmax keeps */

enum { HAS_R = 1, HAS_G = 2, HAS_B = 4, HAS_A = 8, HAS_L = 16, HAS_I = 32 };

static int components_of(GLenum internal)
{
    switch (bbgl_base_of((GLint)internal)) {
    case R3D_GL_ALPHA: return HAS_A;
    case R3D_GL_LUMINANCE: return HAS_L;
    case R3D_GL_LUMINANCE_ALPHA: return HAS_L | HAS_A;
    case R3D_GL_INTENSITY: return HAS_I;
    case R3D_GL_RGB: return HAS_R | HAS_G | HAS_B;
    case R3D_GL_RGBA: return HAS_R | HAS_G | HAS_B | HAS_A;
    default: return 0;
    }
}

/* The formats the imaging calls take for the program's pixels. */
static bool pixel_format_ok(GLenum format)
{
    switch (format) {
    case GL_RED: case GL_GREEN: case GL_BLUE: case GL_ALPHA: case GL_RGB: case GL_BGR: case GL_RGBA: case GL_BGRA:
    case GL_LUMINANCE: case GL_LUMINANCE_ALPHA:
        return true;
    default: return false;
    }
}

static bool pow2(int n) { return n > 0 && !(n & (n - 1)); }

static int lookup(float v, int width)
{
    int i = (int)lrintf(clampf(v, 0, 1) * (float)(width - 1));
    return i < 0 ? 0 : i >= width ? width - 1 : i;
}

/* ---------------------------------------------------------------------- */
/* Colour tables */

/* Its table (k 0, 1, 2: COLOR_TABLE, POST_CONVOLUTION, POST_COLOR_MATRIX),
 * *proxy for a proxy target; -1 for no table target. */
static int table_index(GLenum target, bool *proxy)
{
    *proxy = false;
    switch (target) {
    case GL_COLOR_TABLE: return 0;
    case GL_POST_CONVOLUTION_COLOR_TABLE: return 1;
    case GL_POST_COLOR_MATRIX_COLOR_TABLE: return 2;
    case GL_PROXY_COLOR_TABLE: *proxy = true; return 0;
    case GL_PROXY_POST_CONVOLUTION_COLOR_TABLE: *proxy = true; return 1;
    case GL_PROXY_POST_COLOR_MATRIX_COLOR_TABLE: *proxy = true; return 2;
    default: return -1;
    }
}

static bbgl_ctable *table_of(GLenum target)
{
    bool proxy;
    int k = table_index(target, &proxy);
    if (k < 0) {
        bbgl_error(GL_INVALID_ENUM);
        return NULL;
    }
    return proxy ? &IMG->proxy[k] : &IMG->table[k];
}

/* A table's entries from RGBA pixels: scaled and biased, clamped, those
 * of its format kept (luminance and intensity from red). */
static void table_fill(bbgl_ctable *t, int start, int n, const float *rgba)
{
    for (int i = 0; i < n; i++) {
        float *e = t->t + (size_t)(start + i) * 4, c[4];
        for (int k = 0; k < 4; k++)
            c[k] = clampf(rgba[4 * i + k] * t->scale[k] + t->bias[k], 0, 1);
        memcpy(e, c, 16);
    }
}

/* A table of `width` made, or for a proxy the size checked. */
static bbgl_ctable *table_make(GLenum target, GLenum internal, int width)
{
    bool proxy;
    int k = table_index(target, &proxy);
    if (k < 0) {
        bbgl_error(GL_INVALID_ENUM);
        return NULL;
    }
    if (!components_of(internal)) {
        bbgl_error(GL_INVALID_ENUM);
        return NULL;
    }
    if (width < 0 || (width && !pow2(width))) {
        bbgl_error(GL_INVALID_VALUE);
        return NULL;
    }
    if (proxy) {
        bbgl_ctable *p = &IMG->proxy[k];
        bool fits = width <= TABLE_MAX;
        p->width = fits ? width : 0;
        p->format = fits ? internal : 0;
        return NULL;
    }
    if (width > TABLE_MAX) {
        bbgl_error(GL_TABLE_TOO_LARGE);
        return NULL;
    }
    bbgl_ctable *t = &IMG->table[k];
    float *e = width ? bb_host_calloc((size_t)width, 16) : NULL;
    if (width && !e) {
        bbgl_error(GL_OUT_OF_MEMORY);
        return NULL;
    }
    bb_host_free(t->t);
    t->t = e;
    t->width = width;
    t->format = internal;
    return t;
}

static bool is_proxy_table(GLenum target)
{
    return target == GL_PROXY_COLOR_TABLE || target == GL_PROXY_POST_CONVOLUTION_COLOR_TABLE ||
           target == GL_PROXY_POST_COLOR_MATRIX_COLOR_TABLE;
}

void bbgl_ColorTable(GLenum target, GLenum internal, GLsizei width, GLenum format, GLenum type, const GLvoid *table)
{
    if (!is_proxy_table(target) && listed())
        return;
    if (CTX->in_begin) {
        bbgl_error(GL_INVALID_OPERATION);
        return;
    }
    if (!pixel_format_ok(format) || !bbgl_format_ok(format, type)) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    bbgl_ctable *t = table_make(target, internal, width);
    if (!t || !width || !table)
        return;
    float *rgba = bb_host_malloc((size_t)width * 16);
    if (rgba && bbgl_unpack_plain(width, 1, format, type, table, rgba))
        table_fill(t, 0, width, rgba);
    bb_host_free(rgba);
}

void bbgl_ColorSubTable(GLenum target, GLsizei start, GLsizei count, GLenum format, GLenum type, const GLvoid *data)
{
    if (listed())
        return;
    bool proxy;
    int k = table_index(target, &proxy);
    if (k < 0 || proxy || !pixel_format_ok(format) || !bbgl_format_ok(format, type)) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    bbgl_ctable *t = &IMG->table[k];
    if (start < 0 || count < 0 || start + count > t->width) {
        bbgl_error(GL_INVALID_VALUE);
        return;
    }
    if (!count || !data)
        return;
    float *rgba = bb_host_malloc((size_t)count * 16);
    if (rgba && bbgl_unpack_plain(count, 1, format, type, data, rgba))
        table_fill(t, start, count, rgba);
    bb_host_free(rgba);
}

void bbgl_CopyColorTable(GLenum target, GLenum internal, GLint x, GLint y, GLsizei width)
{
    if (listed())
        return;
    bool proxy;
    if (table_index(target, &proxy) < 0 || proxy) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    bbgl_ctable *t = table_make(target, internal, width);
    if (!t || !width)
        return;
    float *rgba = bb_host_malloc((size_t)width * 16);
    if (rgba && bbgl_read_rgba(x, y, width, 1, rgba))
        table_fill(t, 0, width, rgba);
    bb_host_free(rgba);
}

void bbgl_CopyColorSubTable(GLenum target, GLsizei start, GLint x, GLint y, GLsizei width)
{
    if (listed())
        return;
    bool proxy;
    int k = table_index(target, &proxy);
    if (k < 0 || proxy) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    bbgl_ctable *t = &IMG->table[k];
    if (start < 0 || width < 0 || start + width > t->width) {
        bbgl_error(GL_INVALID_VALUE);
        return;
    }
    if (!width)
        return;
    float *rgba = bb_host_malloc((size_t)width * 16);
    if (rgba && bbgl_read_rgba(x, y, width, 1, rgba))
        table_fill(t, start, width, rgba);
    bb_host_free(rgba);
}

void bbgl_ColorTableParameterfv(GLenum target, GLenum pname, const GLfloat *v)
{
    if (listed())
        return;
    bool proxy;
    int k = table_index(target, &proxy);
    if (k < 0 || proxy) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    bbgl_ctable *t = &IMG->table[k];
    if (pname == GL_COLOR_TABLE_SCALE)
        memcpy(t->scale, v, 16);
    else if (pname == GL_COLOR_TABLE_BIAS)
        memcpy(t->bias, v, 16);
    else
        bbgl_error(GL_INVALID_ENUM);
}

void bbgl_ColorTableParameteriv(GLenum target, GLenum pname, const GLint *v)
{
    GLfloat f[4] = { (GLfloat)v[0], (GLfloat)v[1], (GLfloat)v[2], (GLfloat)v[3] };
    bbgl_ColorTableParameterfv(target, pname, f);
}

/* A table's entries as RGBA (luminance into red, green and blue). */
static void table_rgba(const bbgl_ctable *t, float *out)
{
    int has = components_of(t->format);
    for (int i = 0; i < t->width; i++) {
        const float *e = t->t + (size_t)i * 4;
        float *o = out + (size_t)i * 4;
        if (has & HAS_L)
            o[0] = o[1] = o[2] = e[0], o[3] = (has & HAS_A) ? e[3] : 1;
        else if (has & HAS_I)
            o[0] = o[1] = o[2] = o[3] = e[0];
        else if (has == HAS_A)
            o[0] = o[1] = o[2] = 0, o[3] = e[3];
        else
            o[0] = e[0], o[1] = e[1], o[2] = e[2], o[3] = (has & HAS_A) ? e[3] : 1;
    }
}

void bbgl_GetColorTable(GLenum target, GLenum format, GLenum type, GLvoid *table)
{
    bool proxy;
    int k = table_index(target, &proxy);
    if (k < 0 || proxy || !pixel_format_ok(format) || !bbgl_format_ok(format, type)) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    bbgl_ctable *t = &IMG->table[k];
    if (!t->width || !table)
        return;
    float *rgba = bb_host_malloc((size_t)t->width * 16);
    if (!rgba)
        return;
    table_rgba(t, rgba);
    bbgl_pack_table(t->width, 1, format, type, rgba, table);
    bb_host_free(rgba);
}

static int table_param(GLenum target, GLenum pname, float *v)
{
    bbgl_ctable *t = table_of(target);
    if (!t)
        return 0;
    int has = components_of(t->format);
    switch (pname) {
    case GL_COLOR_TABLE_SCALE: memcpy(v, t->scale, 16); return 4;
    case GL_COLOR_TABLE_BIAS: memcpy(v, t->bias, 16); return 4;
    case GL_COLOR_TABLE_FORMAT: v[0] = (float)(t->format ? t->format : GL_RGBA); return 1;
    case GL_COLOR_TABLE_WIDTH: v[0] = (float)t->width; return 1;
    case GL_COLOR_TABLE_RED_SIZE: v[0] = t->width && (has & HAS_R) ? 8 : 0; return 1;
    case GL_COLOR_TABLE_GREEN_SIZE: v[0] = t->width && (has & HAS_G) ? 8 : 0; return 1;
    case GL_COLOR_TABLE_BLUE_SIZE: v[0] = t->width && (has & HAS_B) ? 8 : 0; return 1;
    case GL_COLOR_TABLE_ALPHA_SIZE: v[0] = t->width && (has & HAS_A) ? 8 : 0; return 1;
    case GL_COLOR_TABLE_LUMINANCE_SIZE: v[0] = t->width && (has & HAS_L) ? 8 : 0; return 1;
    case GL_COLOR_TABLE_INTENSITY_SIZE: v[0] = t->width && (has & HAS_I) ? 8 : 0; return 1;
    default: bbgl_error(GL_INVALID_ENUM); return 0;
    }
}

void bbgl_GetColorTableParameterfv(GLenum target, GLenum pname, GLfloat *v)
{
    float f[4];
    int n = table_param(target, pname, f);
    for (int i = 0; i < n; i++)
        v[i] = f[i];
}

void bbgl_GetColorTableParameteriv(GLenum target, GLenum pname, GLint *v)
{
    float f[4];
    int n = table_param(target, pname, f);
    for (int i = 0; i < n; i++)
        v[i] = (GLint)lrintf(f[i]);
}

/* A colour through table k (Table 3.16 of the specification). */
static void apply_table(int k, float c[4])
{
    bbgl_ctable *t = &IMG->table[k];
    if (!t->width || !t->t)
        return;
    int has = components_of(t->format), w = t->width;
    const float *e = t->t;
    if (has & HAS_I) {
        for (int i = 0; i < 4; i++)
            c[i] = e[(size_t)lookup(c[i], w) * 4];
        return;
    }
    if (has & HAS_L)
        for (int i = 0; i < 3; i++)
            c[i] = e[(size_t)lookup(c[i], w) * 4];
    if (has & HAS_R)
        for (int i = 0; i < 3; i++)
            c[i] = e[(size_t)lookup(c[i], w) * 4 + (size_t)i];
    if (has & HAS_A)
        c[3] = e[(size_t)lookup(c[3], w) * 4 + 3];
}

/* ---------------------------------------------------------------------- */
/* Convolution filters */

static int filter_index(GLenum target)
{
    switch (target) {
    case GL_CONVOLUTION_1D: return 0;
    case GL_CONVOLUTION_2D: return 1;
    case GL_SEPARABLE_2D: return 2;
    default: return -1;
    }
}

/* A filter's image from RGBA pixels: scaled and biased, not clamped. */
static bool filter_set(int k, GLenum internal, int w, int h, const float *row, const float *col)
{
    bbgl_filter *f = &IMG->filter[k];
    size_t n = k == 2 ? (size_t)w + (size_t)h : (size_t)w * (size_t)h;
    float *v = bb_host_malloc(n * 16);
    if (!v) {
        bbgl_error(GL_OUT_OF_MEMORY);
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        const float *src = k == 2 && i >= (size_t)w ? col + (i - (size_t)w) * 4 : row + i * 4;
        for (int c = 0; c < 4; c++)
            v[i * 4 + (size_t)c] = src[c] * f->scale[c] + f->bias[c];
    }
    bb_host_free(f->f);
    f->f = v;
    f->w = w;
    f->h = h;
    f->format = internal;
    return true;
}

static bool filter_args(GLenum target, int want, GLenum internal, int w, int h)
{
    if (filter_index(target) != want) {
        bbgl_error(GL_INVALID_ENUM);
        return false;
    }
    if (!components_of(internal)) {
        bbgl_error(GL_INVALID_ENUM);
        return false;
    }
    if (w < 0 || w > CONV_MAX || h < 0 || h > CONV_MAX) {
        bbgl_error(GL_INVALID_VALUE);
        return false;
    }
    return true;
}

void bbgl_ConvolutionFilter1D(GLenum target, GLenum internal, GLsizei w, GLenum format, GLenum type,
                              const GLvoid *image)
{
    if (listed())
        return;
    if (!filter_args(target, 0, internal, w, 1))
        return;
    if (!pixel_format_ok(format) || !bbgl_format_ok(format, type)) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    float *rgba = bb_host_calloc((size_t)(w ? w : 1), 16);
    if (rgba && (!image || bbgl_unpack_plain(w, 1, format, type, image, rgba)))
        filter_set(0, internal, w, 1, rgba, NULL);
    bb_host_free(rgba);
}

void bbgl_ConvolutionFilter2D(GLenum target, GLenum internal, GLsizei w, GLsizei h, GLenum format, GLenum type,
                              const GLvoid *image)
{
    if (listed())
        return;
    if (!filter_args(target, 1, internal, w, h))
        return;
    if (!pixel_format_ok(format) || !bbgl_format_ok(format, type)) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    float *rgba = bb_host_calloc((size_t)(w ? w : 1) * (size_t)(h ? h : 1), 16);
    if (rgba && (!image || bbgl_unpack_plain(w, h, format, type, image, rgba)))
        filter_set(1, internal, w, h, rgba, NULL);
    bb_host_free(rgba);
}

void bbgl_SeparableFilter2D(GLenum target, GLenum internal, GLsizei w, GLsizei h, GLenum format, GLenum type,
                            const GLvoid *row, const GLvoid *column)
{
    if (listed())
        return;
    if (!filter_args(target, 2, internal, w, h))
        return;
    if (!pixel_format_ok(format) || !bbgl_format_ok(format, type)) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    float *r = bb_host_calloc((size_t)(w ? w : 1), 16), *c = bb_host_calloc((size_t)(h ? h : 1), 16);
    if (r && c && (!row || bbgl_unpack_plain(w, 1, format, type, row, r)) &&
        (!column || bbgl_unpack_plain(h, 1, format, type, column, c)))
        filter_set(2, internal, w, h, r, c);
    bb_host_free(r);
    bb_host_free(c);
}

void bbgl_CopyConvolutionFilter1D(GLenum target, GLenum internal, GLint x, GLint y, GLsizei w)
{
    if (listed())
        return;
    if (!filter_args(target, 0, internal, w, 1))
        return;
    float *rgba = bb_host_calloc((size_t)(w ? w : 1), 16);
    if (rgba && (!w || bbgl_read_rgba(x, y, w, 1, rgba)))
        filter_set(0, internal, w, 1, rgba, NULL);
    bb_host_free(rgba);
}

void bbgl_CopyConvolutionFilter2D(GLenum target, GLenum internal, GLint x, GLint y, GLsizei w, GLsizei h)
{
    if (listed())
        return;
    if (!filter_args(target, 1, internal, w, h))
        return;
    float *rgba = bb_host_calloc((size_t)(w ? w : 1) * (size_t)(h ? h : 1), 16);
    if (rgba && (!w || !h || bbgl_read_rgba(x, y, w, h, rgba)))
        filter_set(1, internal, w, h, rgba, NULL);
    bb_host_free(rgba);
}

void bbgl_ConvolutionParameterfv(GLenum target, GLenum pname, const GLfloat *v)
{
    if (listed())
        return;
    int k = filter_index(target);
    if (k < 0) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    bbgl_filter *f = &IMG->filter[k];
    switch (pname) {
    case GL_CONVOLUTION_BORDER_MODE: {
        GLenum m = (GLenum)v[0];
        if (m != GL_REDUCE && m != GL_CONSTANT_BORDER && m != GL_REPLICATE_BORDER)
            bbgl_error(GL_INVALID_VALUE);
        else
            f->border_mode = m;
        break;
    }
    case GL_CONVOLUTION_BORDER_COLOR: memcpy(f->border_color, v, 16); break;
    case GL_CONVOLUTION_FILTER_SCALE: memcpy(f->scale, v, 16); break;
    case GL_CONVOLUTION_FILTER_BIAS: memcpy(f->bias, v, 16); break;
    default: bbgl_error(GL_INVALID_ENUM); break;
    }
}

void bbgl_ConvolutionParameteriv(GLenum target, GLenum pname, const GLint *v)
{
    GLfloat f[4] = { (GLfloat)v[0], 0, 0, 0 };
    if (pname != GL_CONVOLUTION_BORDER_MODE) {
        /* a colour's integers map to [-1, 1]; the scale and bias are as given */
        for (int i = 0; i < 4; i++)
            f[i] = pname == GL_CONVOLUTION_BORDER_COLOR ? (GLfloat)((2.0 * v[i] + 1) / 4294967295.0) : (GLfloat)v[i];
    }
    bbgl_ConvolutionParameterfv(target, pname, f);
}

void bbgl_ConvolutionParameterf(GLenum target, GLenum pname, GLfloat v)
{
    if (pname != GL_CONVOLUTION_BORDER_MODE) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    GLfloat f[4] = { v, 0, 0, 0 };
    bbgl_ConvolutionParameterfv(target, pname, f);
}

void bbgl_ConvolutionParameteri(GLenum target, GLenum pname, GLint v) { bbgl_ConvolutionParameterf(target, pname, (GLfloat)v); }

static int filter_param(GLenum target, GLenum pname, float *v)
{
    int k = filter_index(target);
    if (k < 0) {
        bbgl_error(GL_INVALID_ENUM);
        return 0;
    }
    bbgl_filter *f = &IMG->filter[k];
    switch (pname) {
    case GL_CONVOLUTION_BORDER_MODE: v[0] = (float)f->border_mode; return 1;
    case GL_CONVOLUTION_BORDER_COLOR: memcpy(v, f->border_color, 16); return 4;
    case GL_CONVOLUTION_FILTER_SCALE: memcpy(v, f->scale, 16); return 4;
    case GL_CONVOLUTION_FILTER_BIAS: memcpy(v, f->bias, 16); return 4;
    case GL_CONVOLUTION_FORMAT: v[0] = (float)(f->format ? f->format : GL_RGBA); return 1;
    case GL_CONVOLUTION_WIDTH: v[0] = (float)f->w; return 1;
    case GL_CONVOLUTION_HEIGHT: v[0] = (float)f->h; return 1;
    case GL_MAX_CONVOLUTION_WIDTH: v[0] = CONV_MAX; return 1;
    case GL_MAX_CONVOLUTION_HEIGHT: v[0] = k == 0 ? 1 : CONV_MAX; return 1;
    default: bbgl_error(GL_INVALID_ENUM); return 0;
    }
}

void bbgl_GetConvolutionParameterfv(GLenum target, GLenum pname, GLfloat *v)
{
    float f[4];
    int n = filter_param(target, pname, f);
    for (int i = 0; i < n; i++)
        v[i] = f[i];
}

void bbgl_GetConvolutionParameteriv(GLenum target, GLenum pname, GLint *v)
{
    float f[4];
    int n = filter_param(target, pname, f);
    for (int i = 0; i < n; i++)
        v[i] = pname == GL_CONVOLUTION_BORDER_COLOR ? (GLint)llrint((clampf(f[i], -1, 1) * 4294967295.0 - 1) / 2)
                                                    : (GLint)lrintf(f[i]);
}

void bbgl_GetConvolutionFilter(GLenum target, GLenum format, GLenum type, GLvoid *image)
{
    int k = filter_index(target);
    if (k < 0 || k == 2 || !pixel_format_ok(format) || !bbgl_format_ok(format, type)) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    bbgl_filter *f = &IMG->filter[k];
    if (f->f && image && f->w && f->h)
        bbgl_pack_table(f->w, f->h, format, type, f->f, image);
}

void bbgl_GetSeparableFilter(GLenum target, GLenum format, GLenum type, GLvoid *row, GLvoid *column, GLvoid *span)
{
    (void)span; /* (unused, as the specification has it) */
    if (target != GL_SEPARABLE_2D || !pixel_format_ok(format) || !bbgl_format_ok(format, type)) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    bbgl_filter *f = &IMG->filter[2];
    if (!f->f)
        return;
    if (row && f->w)
        bbgl_pack_table(f->w, 1, format, type, f->f, row);
    if (column && f->h)
        bbgl_pack_table(f->h, 1, format, type, f->f + (size_t)f->w * 4, column);
}

/* The filter that applies to an image of dims dimensions: its index, or -1. */
static int active_filter(int dims)
{
    bbgl_enables *e = &CTX->s.e;
    if (dims == 1)
        return e->conv1d && IMG->filter[0].f ? 0 : -1;
    if (dims == 2)
        return e->conv2d && IMG->filter[1].f ? 1 : e->separable && IMG->filter[2].f ? 2 : -1;
    return -1;
}

bool bbgl_img_convolving(int dims) { return active_filter(dims) >= 0; }

/* A source pixel for the filter at (x, y): within the image, or by the
 * border mode outside it. */
static const float *source(const float *img, int w, int h, int x, int y, const bbgl_filter *f)
{
    if (x < 0 || y < 0 || x >= w || y >= h) {
        if (f->border_mode == GL_CONSTANT_BORDER)
            return f->border_color;
        x = x < 0 ? 0 : x >= w ? w - 1 : x;
        y = y < 0 ? 0 : y >= h ? h - 1 : y;
    }
    return img + ((size_t)y * (size_t)w + (size_t)x) * 4;
}

float *bbgl_convolve(float *rgba, int *w, int *h, int dims)
{
    int k = active_filter(dims);
    if (k < 0 || !rgba)
        return rgba;
    const bbgl_filter *f = &IMG->filter[k];
    int fw = f->w, fh = k == 0 ? 1 : f->h, W = *w, H = dims > 1 ? *h : 1;
    bool reduce = f->border_mode == GL_REDUCE;
    int ow = reduce ? W - fw + 1 : W, oh = reduce ? H - fh + 1 : H;
    int cx = reduce ? 0 : fw / 2, cy = reduce ? 0 : fh / 2;
    if (ow <= 0 || oh <= 0) {
        bb_host_free(rgba);
        *w = *h = 0;
        return NULL;
    }
    float *out = bb_host_malloc((size_t)ow * (size_t)oh * 16);
    if (!out) {
        bb_host_free(rgba);
        return NULL;
    }
    int has = components_of(f->format);
    /* which of R, G, B, A the filter convolves (luminance: the colour;
     * intensity: all four), the rest passed through from the source */
    bool conv[4] = { (has & (HAS_R | HAS_L | HAS_I)) != 0, (has & (HAS_G | HAS_L | HAS_I)) != 0,
                     (has & (HAS_B | HAS_L | HAS_I)) != 0, (has & (HAS_A | HAS_I)) != 0 };
    /* the filter's value for component c (luminance and intensity in red) */
    int fc[4] = { 0, (has & (HAS_L | HAS_I)) ? 0 : 1, (has & (HAS_L | HAS_I)) ? 0 : 2, (has & HAS_I) ? 0 : 3 };
    for (int y = 0; y < oh; y++)
        for (int x = 0; x < ow; x++) {
            float sum[4] = { 0, 0, 0, 0 };
            for (int m = 0; m < fh; m++)
                for (int n = 0; n < fw; n++) {
                    const float *s = source(rgba, W, H, x + n - cx, y + m - cy, f);
                    for (int c = 0; c < 4; c++) {
                        if (!conv[c])
                            continue;
                        float fv = k == 2 ? f->f[(size_t)n * 4 + (size_t)fc[c]] *
                                                f->f[((size_t)fw + (size_t)m) * 4 + (size_t)fc[c]]
                                          : f->f[((size_t)m * (size_t)fw + (size_t)n) * 4 + (size_t)fc[c]];
                        sum[c] += s[c] * fv;
                    }
                }
            const float *centre = source(rgba, W, H, x + (reduce ? fw / 2 : 0), y + (reduce ? fh / 2 : 0), f);
            float *o = out + ((size_t)y * (size_t)ow + (size_t)x) * 4;
            for (int c = 0; c < 4; c++)
                o[c] = conv[c] ? sum[c] : centre[c];
            bbgl_img_post(o);
        }
    bb_host_free(rgba);
    *w = ow;
    if (dims > 1)
        *h = oh;
    return out;
}

/* ---------------------------------------------------------------------- */
/* The histogram and minmax */

static bool hist_format_ok(GLenum f) { return components_of(f) && bbgl_base_of((GLint)f) != R3D_GL_INTENSITY; }

void bbgl_Histogram(GLenum target, GLsizei width, GLenum internal, GLboolean sink)
{
    bool proxy = target == GL_PROXY_HISTOGRAM;
    if (!proxy && listed())
        return;
    if (target != GL_HISTOGRAM && !proxy) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    if (width < 0 || (width && !pow2(width))) {
        bbgl_error(GL_INVALID_VALUE);
        return;
    }
    if (!hist_format_ok(internal)) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    bbgl_imaging *im = IMG;
    if (proxy) {
        bool fits = width <= TABLE_MAX;
        im->proxy_hist_width = fits ? width : 0;
        im->proxy_hist_format = fits ? internal : 0;
        im->proxy_hist_sink = fits && sink;
        return;
    }
    if (width > TABLE_MAX) {
        bbgl_error(GL_TABLE_TOO_LARGE);
        return;
    }
    uint32_t *h = width ? bb_host_calloc((size_t)width * 4, 4) : NULL;
    if (width && !h) {
        bbgl_error(GL_OUT_OF_MEMORY);
        return;
    }
    bb_host_free(im->hist);
    im->hist = h;
    im->hist_width = width;
    im->hist_format = internal;
    im->hist_sink = sink != 0;
}

void bbgl_ResetHistogram(GLenum target)
{
    if (listed())
        return;
    if (target != GL_HISTOGRAM) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    if (IMG->hist)
        memset(IMG->hist, 0, (size_t)IMG->hist_width * 16);
}

void bbgl_GetHistogram(GLenum target, GLboolean reset, GLenum format, GLenum type, GLvoid *values)
{
    if (target != GL_HISTOGRAM) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    if (!pixel_format_ok(format) || !bbgl_format_ok(format, type)) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    bbgl_imaging *im = IMG;
    if (im->hist && values && im->hist_width) {
        float *f = bb_host_malloc((size_t)im->hist_width * 16);
        if (f) {
            int has = components_of(im->hist_format);
            for (int i = 0; i < im->hist_width; i++)
                for (int c = 0; c < 4; c++) {
                    /* luminance's count is red's; what the format lacks is 0 */
                    bool kept = (has & HAS_L) ? (c == 0 || (c == 3 && (has & HAS_A))) : (has & (1 << c)) != 0;
                    f[i * 4 + c] = kept ? (float)im->hist[i * 4 + c] : 0;
                }
            bbgl_pack_counts(im->hist_width, format, type, f, values);
            bb_host_free(f);
        }
    }
    if (reset && im->hist)
        memset(im->hist, 0, (size_t)im->hist_width * 16);
}

static int hist_param(GLenum target, GLenum pname, float *v)
{
    bool proxy = target == GL_PROXY_HISTOGRAM;
    if (target != GL_HISTOGRAM && !proxy) {
        bbgl_error(GL_INVALID_ENUM);
        return 0;
    }
    bbgl_imaging *im = IMG;
    int width = proxy ? im->proxy_hist_width : im->hist_width;
    GLenum format = proxy ? im->proxy_hist_format : im->hist_format;
    int has = width ? components_of(format) : 0;
    switch (pname) {
    case GL_HISTOGRAM_WIDTH: v[0] = (float)width; return 1;
    case GL_HISTOGRAM_FORMAT: v[0] = (float)(format ? format : GL_RGBA); return 1;
    case GL_HISTOGRAM_RED_SIZE: v[0] = (has & HAS_R) ? 32 : 0; return 1;
    case GL_HISTOGRAM_GREEN_SIZE: v[0] = (has & HAS_G) ? 32 : 0; return 1;
    case GL_HISTOGRAM_BLUE_SIZE: v[0] = (has & HAS_B) ? 32 : 0; return 1;
    case GL_HISTOGRAM_ALPHA_SIZE: v[0] = (has & HAS_A) ? 32 : 0; return 1;
    case GL_HISTOGRAM_LUMINANCE_SIZE: v[0] = (has & HAS_L) ? 32 : 0; return 1;
    case GL_HISTOGRAM_SINK: v[0] = (proxy ? im->proxy_hist_sink : im->hist_sink) ? 1 : 0; return 1;
    default: bbgl_error(GL_INVALID_ENUM); return 0;
    }
}

void bbgl_GetHistogramParameterfv(GLenum target, GLenum pname, GLfloat *v)
{
    float f[4];
    if (hist_param(target, pname, f))
        v[0] = f[0];
}

void bbgl_GetHistogramParameteriv(GLenum target, GLenum pname, GLint *v)
{
    float f[4];
    if (hist_param(target, pname, f))
        v[0] = (GLint)lrintf(f[0]);
}

static void minmax_reset(void)
{
    for (int k = 0; k < 4; k++) {
        IMG->min[k] = 3.402823466e38f;
        IMG->max[k] = -3.402823466e38f;
    }
}

void bbgl_Minmax(GLenum target, GLenum internal, GLboolean sink)
{
    if (listed())
        return;
    if (target != GL_MINMAX || !hist_format_ok(internal)) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    IMG->minmax_format = internal;
    IMG->minmax_sink = sink != 0;
    minmax_reset();
}

void bbgl_ResetMinmax(GLenum target)
{
    if (listed())
        return;
    if (target != GL_MINMAX) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    minmax_reset();
}

void bbgl_GetMinmax(GLenum target, GLboolean reset, GLenum format, GLenum type, GLvoid *values)
{
    if (target != GL_MINMAX || !pixel_format_ok(format) || !bbgl_format_ok(format, type)) {
        bbgl_error(GL_INVALID_ENUM);
        return;
    }
    bbgl_imaging *im = IMG;
    if (values) {
        int has = components_of(im->minmax_format);
        float v[8];
        for (int c = 0; c < 4; c++) {
            bool kept = (has & HAS_L) ? (c == 0 || (c == 3 && (has & HAS_A))) : (has & (1 << c)) != 0;
            v[c] = kept ? im->min[c] : 0;
            v[4 + c] = kept ? im->max[c] : 0;
        }
        bbgl_pack_table(2, 1, format, type, v, values);
    }
    if (reset)
        minmax_reset();
}

static int minmax_param(GLenum target, GLenum pname, float *v)
{
    if (target != GL_MINMAX) {
        bbgl_error(GL_INVALID_ENUM);
        return 0;
    }
    switch (pname) {
    case GL_MINMAX_FORMAT: v[0] = (float)IMG->minmax_format; return 1;
    case GL_MINMAX_SINK: v[0] = IMG->minmax_sink ? 1 : 0; return 1;
    default: bbgl_error(GL_INVALID_ENUM); return 0;
    }
}

void bbgl_GetMinmaxParameterfv(GLenum target, GLenum pname, GLfloat *v)
{
    float f[1];
    if (minmax_param(target, pname, f))
        v[0] = f[0];
}

void bbgl_GetMinmaxParameteriv(GLenum target, GLenum pname, GLint *v)
{
    float f[1];
    if (minmax_param(target, pname, f))
        v[0] = (GLint)lrintf(f[0]);
}

/* ---------------------------------------------------------------------- */
/* The stages, a pixel at a time */

bool bbgl_img_any(void)
{
    bbgl_ctx *c = CTX;
    bbgl_server *s = &c->s;
    bbgl_enables *e = &s->e;
    if (c->index_mode)
        return false;
    if (e->color_table || e->post_conv_table || e->post_cm_table || e->conv1d || e->conv2d || e->separable ||
        e->histogram || e->minmax || !bbgl_is_identity(&c->color[c->color_n]))
        return true;
    for (int k = 0; k < 4; k++)
        if (s->pc_scale[k] != 1 || s->pc_bias[k] != 0 || s->pcm_scale[k] != 1 || s->pcm_bias[k] != 0)
            return true;
    return false;
}

bool bbgl_img_sinks(void)
{
    bbgl_enables *e = &CTX->s.e;
    return (e->histogram && IMG->hist && IMG->hist_sink) || (e->minmax && IMG->minmax_sink);
}

void bbgl_img_table(float c[4])
{
    if (CTX->s.e.color_table)
        apply_table(0, c);
}

void bbgl_img_post(float c[4])
{
    bbgl_ctx *x = CTX;
    bbgl_server *s = &x->s;
    bbgl_imaging *im = IMG;
    /* after convolution (whether or not there was one) */
    for (int k = 0; k < 4; k++)
        c[k] = c[k] * s->pc_scale[k] + s->pc_bias[k];
    if (s->e.post_conv_table)
        apply_table(1, c);
    const mat4 *m = &x->color[x->color_n];
    if (!bbgl_is_identity(m)) {
        float o[4];
        mat_transform(m, c, o);
        memcpy(c, o, 16);
    }
    for (int k = 0; k < 4; k++)
        c[k] = clampf(c[k] * s->pcm_scale[k] + s->pcm_bias[k], 0, 1);
    if (s->e.post_cm_table)
        apply_table(2, c);
    if (s->e.histogram && im->hist && im->hist_width) {
        int has = components_of(im->hist_format);
        for (int k = 0; k < 4; k++) {
            bool kept = (has & HAS_L) ? (k == 0 || (k == 3 && (has & HAS_A))) : (has & (1 << k)) != 0;
            if (!kept)
                continue;
            /* luminance counted by the red component, as the specification has it */
            im->hist[(size_t)lookup(c[k], im->hist_width) * 4 + (size_t)k]++;
        }
    }
    if (s->e.minmax)
        for (int k = 0; k < 4; k++) {
            if (c[k] < im->min[k])
                im->min[k] = c[k];
            if (c[k] > im->max[k])
                im->max[k] = c[k];
        }
}

void bbgl_img_free(bbgl_ctx *c)
{
    bbgl_imaging *im = &c->img;
    for (int i = 0; i < 3; i++) {
        bb_host_free(im->table[i].t);
        bb_host_free(im->filter[i].f);
        im->table[i].t = NULL;
        im->filter[i].f = NULL;
    }
    bb_host_free(im->hist);
    im->hist = NULL;
}

/* ---------------------------------------------------------------------- */
/* Hibernating: what the gets can't read back or set again (a histogram's
 * counts, minmax's values), the rest of the imaging subset's state, and
 * the accumulation buffer, copied whole into the machine's memory and
 * back.  The context's own copies are the host's; these are blocks the
 * snapshot keeps. */

struct bbgl_saved {
    bbgl_imaging img; /* its tables', filters' and histogram's values in the machine's blocks */
    bool color_table, post_conv_table, post_cm_table, conv1d, conv2d, separable, histogram, minmax;
    float pc_scale[4], pc_bias[4], pcm_scale[4], pcm_bias[4];
    mat4 color[2];
    int color_n;
    float *accum; /* accum_w * accum_h * 4; NULL: none made yet */
    int accum_w, accum_h;
};

static size_t filter_floats(const bbgl_filter *f, int k)
{
    if (!f->f)
        return 0;
    return (k == 2 ? (size_t)f->w + (size_t)f->h : (size_t)f->w * (size_t)f->h) * 4;
}

/* n bytes of p copied into the machine's memory (to_machine) or the host's. */
static void *copy_out(const void *p, size_t n, bool to_machine)
{
    if (!p || !n)
        return NULL;
    void *q = to_machine ? bb_malloc(n, BB_BYTES) : bb_host_malloc(n);
    if (q)
        memcpy(q, p, n);
    return q;
}

static void imaging_copy(bbgl_imaging *to, const bbgl_imaging *from, bool to_machine)
{
    *to = *from;
    for (int i = 0; i < 3; i++) {
        to->table[i].t = copy_out(from->table[i].t, (size_t)from->table[i].width * 16, to_machine);
        to->filter[i].f = copy_out(from->filter[i].f, filter_floats(&from->filter[i], i) * 4, to_machine);
        to->proxy[i].t = NULL;
    }
    to->hist = copy_out(from->hist, (size_t)from->hist_width * 16, to_machine);
}

bbgl_saved *bbgl_save(bbgl_ctx *c)
{
    bbgl_saved *x = bb_calloc(1, sizeof *x, BB_TAG(bbgl_saved));
    if (!x)
        return NULL;
    imaging_copy(&x->img, &c->img, true);
    bbgl_enables *e = &c->s.e;
    x->color_table = e->color_table, x->post_conv_table = e->post_conv_table, x->post_cm_table = e->post_cm_table;
    x->conv1d = e->conv1d, x->conv2d = e->conv2d, x->separable = e->separable;
    x->histogram = e->histogram, x->minmax = e->minmax;
    memcpy(x->pc_scale, c->s.pc_scale, 16);
    memcpy(x->pc_bias, c->s.pc_bias, 16);
    memcpy(x->pcm_scale, c->s.pcm_scale, 16);
    memcpy(x->pcm_bias, c->s.pcm_bias, 16);
    memcpy(x->color, c->color, sizeof x->color);
    x->color_n = c->color_n;
    if (c->accum) {
        x->accum = copy_out(c->accum, (size_t)c->accum_w * (size_t)c->accum_h * 16, true);
        if (x->accum)
            x->accum_w = c->accum_w, x->accum_h = c->accum_h;
    }
    return x;
}

void bbgl_load(bbgl_ctx *c, const bbgl_saved *x)
{
    if (!x)
        return;
    bbgl_img_free(c);
    imaging_copy(&c->img, &x->img, false);
    bbgl_enables *e = &c->s.e;
    e->color_table = x->color_table, e->post_conv_table = x->post_conv_table, e->post_cm_table = x->post_cm_table;
    e->conv1d = x->conv1d, e->conv2d = x->conv2d, e->separable = x->separable;
    e->histogram = x->histogram, e->minmax = x->minmax;
    memcpy(c->s.pc_scale, x->pc_scale, 16);
    memcpy(c->s.pc_bias, x->pc_bias, 16);
    memcpy(c->s.pcm_scale, x->pcm_scale, 16);
    memcpy(c->s.pcm_bias, x->pcm_bias, 16);
    memcpy(c->color, x->color, sizeof c->color);
    c->color_n = x->color_n == 1 ? 1 : 0;
    bb_host_free(c->accum);
    c->accum = NULL;
    /* for the frame's size (else as a resized frame's: made again when used) */
    if (x->accum && c->accum_bits && x->accum_w == c->width && x->accum_h == c->height) {
        c->accum = copy_out(x->accum, (size_t)x->accum_w * (size_t)x->accum_h * 16, false);
        c->accum_w = x->accum_w, c->accum_h = x->accum_h;
    }
    c->gpu_dirty = true;
}

void bbgl_saved_free(bbgl_saved *x)
{
    if (!x)
        return;
    for (int i = 0; i < 3; i++) {
        bb_free(x->img.table[i].t);
        bb_free(x->img.filter[i].f);
    }
    bb_free(x->img.hist);
    bb_free(x->accum);
    bb_free(x);
}

size_t bbgl_saved_bytes(const bbgl_saved *x)
{
    if (!x)
        return 0;
    size_t n = sizeof *x + (size_t)x->img.hist_width * 16 + (size_t)x->accum_w * (size_t)x->accum_h * 16;
    for (int i = 0; i < 3; i++)
        n += (size_t)x->img.table[i].width * 16 + filter_floats(&x->img.filter[i], i) * 4;
    return n;
}
