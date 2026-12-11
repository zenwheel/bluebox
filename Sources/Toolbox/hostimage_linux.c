/*
 * The host's still images on Linux (hostvideo.h's hostimage_*), as
 * ImageIO gives them on macOS (hostvideo_apple.m): JPEG through libjpeg
 * (hostjpeg.c) and PNG through libpng, read as RGBA and written from it.
 * Translation Manager's image translators (hostxlat.c), Flash's bitmaps
 * (qt_flash.c), QuickTime's graphics exporters (qt_gexport.c) and the
 * screen saver's backdrop (bluebox screensaver --backdrop) read and write
 * through them.  Both libraries are the host's, linked as libjpeg is;
 * neither wants a display.
 */
#if defined(__linux__)
#include <png.h>
#include <setjmp.h>
#include <stdlib.h>
#include <string.h>

#include "bbmem.h"
#include "hostjpeg.h"
#include "hostvideo.h"

#define FOUR(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))

enum { MAX_SIDE = 16384 };

bool hostimage_can_decode(uint32_t file_type)
{
    return file_type == FOUR('J', 'P', 'E', 'G') || file_type == FOUR('P', 'N', 'G', 'f');
}

bool hostimage_can_encode(uint32_t file_type) { return hostimage_can_decode(file_type); }

/* ---- PNG in ---- */

static bool png_decode(const uint8_t *data, size_t len, uint8_t **rgba, int *w, int *h)
{
    png_image im;
    memset(&im, 0, sizeof im);
    im.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_memory(&im, data, len))
        return false;
    if (im.width == 0 || im.height == 0 || im.width > MAX_SIDE || im.height > MAX_SIDE) {
        png_image_free(&im);
        return false;
    }
    im.format = PNG_FORMAT_RGBA;
    size_t n = (size_t)im.width * im.height * 4;
    uint8_t *out = bb_host_malloc(n);
    if (!out) {
        png_image_free(&im);
        return false;
    }
    if (!png_image_finish_read(&im, NULL, out, 0, NULL)) {
        png_image_free(&im);
        bb_host_free(out);
        return false;
    }
    /* On white, as a picture without transparency shows it (and as
     * ImageIO's are drawn on macOS), the alpha then 255. */
    for (size_t i = 0; i < n; i += 4) {
        unsigned a = out[i + 3];
        if (a != 255)
            for (int c = 0; c < 3; c++)
                out[i + c] = (uint8_t)((out[i + c] * a + 255 * (255 - a) + 127) / 255);
        out[i + 3] = 255;
    }
    *rgba = out;
    *w = (int)im.width;
    *h = (int)im.height;
    return true;
}

bool hostimage_decode(const uint8_t *data, size_t len, uint8_t **rgba, int *w, int *h)
{
    *rgba = NULL;
    *w = *h = 0;
    if (!data || len < 8)
        return false;
    if (data[0] == 0xFF && data[1] == 0xD8)
        return hostjpeg_decode(data, len, rgba, w, h, NULL);
    if (!png_sig_cmp(data, 0, 8))
        return png_decode(data, len, rgba, w, h);
    return false;
}

/* ---- PNG out ---- */

typedef struct {
    uint8_t *buf;
    size_t len, cap;
    bool failed;
} membuf;

static void mem_write(png_structp p, png_bytep data, png_size_t n)
{
    membuf *m = png_get_io_ptr(p);
    if (m->failed)
        return;
    if (m->len + n > m->cap) {
        size_t cap = m->cap ? m->cap * 2 : 4096;
        while (cap < m->len + n)
            cap *= 2;
        uint8_t *b = bb_host_realloc(m->buf, cap);
        if (!b) {
            m->failed = true;
            return;
        }
        m->buf = b;
        m->cap = cap;
    }
    memcpy(m->buf + m->len, data, n);
    m->len += n;
}

static void mem_flush(png_structp p) { (void)p; }

static bool png_encode(const uint8_t *rgba, int w, int h, double dpi, uint8_t **out, size_t *len)
{
    png_structp p = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    png_infop info = p ? png_create_info_struct(p) : NULL;
    if (!info) {
        png_destroy_write_struct(&p, NULL);
        return false;
    }
    /* volatile: kept across the longjmp */
    membuf m = {0};
    uint8_t *volatile row = NULL;
    if (setjmp(png_jmpbuf(p))) {
        png_destroy_write_struct(&p, &info);
        bb_host_free(row);
        bb_host_free(m.buf);
        return false;
    }
    png_set_write_fn(p, &m, mem_write, mem_flush);
    png_set_IHDR(p, info, (png_uint_32)w, (png_uint_32)h, 8, PNG_COLOR_TYPE_RGB, PNG_INTERLACE_NONE,
                 PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    if (dpi > 0) {
        png_uint_32 ppm = (png_uint_32)(dpi / 0.0254 + 0.5);
        png_set_pHYs(p, info, ppm, ppm, PNG_RESOLUTION_METER);
    }
    png_write_info(p, info);
    /* RGB: the fourth byte is not alpha (as ImageIO's NoneSkipLast). */
    row = bb_host_malloc((size_t)w * 3);
    if (!row)
        png_error(p, "no memory");
    for (int y = 0; y < h; y++) {
        const uint8_t *src = rgba + (size_t)y * (size_t)w * 4;
        for (int x = 0; x < w; x++)
            memcpy(row + (size_t)x * 3, src + (size_t)x * 4, 3);
        png_write_row(p, row);
    }
    png_write_end(p, NULL);
    png_destroy_write_struct(&p, &info);
    bb_host_free(row);
    if (m.failed || !m.len) {
        bb_host_free(m.buf);
        return false;
    }
    *out = m.buf;
    *len = m.len;
    return true;
}

bool hostimage_encode(uint32_t file_type, const uint8_t *rgba, int w, int h, double quality, double dpi, uint8_t **out,
                      size_t *len)
{
    *out = NULL;
    *len = 0;
    if (!rgba || w <= 0 || h <= 0 || w > MAX_SIDE || h > MAX_SIDE)
        return false;
    if (file_type == FOUR('J', 'P', 'E', 'G'))
        return hostjpeg_encode(rgba, w, h, quality, out, len, NULL);
    if (file_type == FOUR('P', 'N', 'G', 'f'))
        return png_encode(rgba, w, h, dpi, out, len);
    return false;
}
#endif
