/*
 * Still images for the Toolbox on Linux through libjpeg (libjpeg-turbo):
 * QuickTime's Photo-JPEG and Motion JPEG frames decoded, and encoded as
 * baseline JPEG for its compressor, as ImageIO does them on macOS
 * (BlueBoxHost's Images.swift installs one or the other).
 */
#if defined(__linux__)
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <jpeglib.h>

#include "bbmem.h"
#include "hostjpeg.h"

typedef struct {
    struct jpeg_error_mgr pub;
    jmp_buf back;
} jerr;

/* A damaged image ends the call rather than the process. */
static void jerr_exit(j_common_ptr c) { longjmp(((jerr *)c->err)->back, 1); }
static void jerr_quiet(j_common_ptr c, int level) { (void)c, (void)level; }

bool hostjpeg_decode(const uint8_t *data, size_t len, uint8_t **rgba, int *w, int *h, void *ctx)
{
    (void)ctx;
    *rgba = NULL;
    if (!data || len < 4 || data[0] != 0xFF || data[1] != 0xD8)
        return false;
    struct jpeg_decompress_struct d;
    jerr e;
    /* volatile: kept across the longjmp */
    uint8_t *volatile out = NULL;
    d.err = jpeg_std_error(&e.pub);
    e.pub.error_exit = jerr_exit;
    e.pub.emit_message = jerr_quiet;
    if (setjmp(e.back)) {
        jpeg_destroy_decompress(&d);
        bb_host_free(out);
        return false;
    }
    jpeg_create_decompress(&d);
    jpeg_mem_src(&d, data, (unsigned long)len);
    if (jpeg_read_header(&d, TRUE) != JPEG_HEADER_OK) {
        jpeg_destroy_decompress(&d);
        return false;
    }
    d.out_color_space = JCS_EXT_RGBX; /* the fourth byte set to 255 */
    jpeg_start_decompress(&d);
    int width = (int)d.output_width, height = (int)d.output_height;
    if (width <= 0 || height <= 0 || width > 16384 || height > 16384 || d.output_components != 4) {
        jpeg_destroy_decompress(&d);
        return false;
    }
    out = bb_host_malloc((size_t)width * (size_t)height * 4);
    if (!out) {
        jpeg_destroy_decompress(&d);
        return false;
    }
    while (d.output_scanline < d.output_height) {
        JSAMPROW row = out + (size_t)d.output_scanline * (size_t)width * 4;
        jpeg_read_scanlines(&d, &row, 1);
    }
    jpeg_finish_decompress(&d);
    jpeg_destroy_decompress(&d);
    *rgba = out;
    *w = width;
    *h = height;
    return true;
}

bool hostjpeg_encode(const uint8_t *rgba, int w, int h, double quality, uint8_t **out, size_t *len, void *ctx)
{
    (void)ctx;
    *out = NULL;
    *len = 0;
    if (!rgba || w <= 0 || h <= 0)
        return false;
    struct jpeg_compress_struct c;
    jerr e;
    unsigned char *volatile buf = NULL;
    unsigned long n = 0;
    c.err = jpeg_std_error(&e.pub);
    e.pub.error_exit = jerr_exit;
    e.pub.emit_message = jerr_quiet;
    if (setjmp(e.back)) {
        jpeg_destroy_compress(&c);
        bb_host_free(buf);
        return false;
    }
    jpeg_create_compress(&c);
    unsigned char *mem = NULL;
    jpeg_mem_dest(&c, &mem, &n);
    c.image_width = (JDIMENSION)w;
    c.image_height = (JDIMENSION)h;
    c.input_components = 4;
    c.in_color_space = JCS_EXT_RGBX;
    jpeg_set_defaults(&c);
    int q = (int)(quality * 100 + 0.5);
    jpeg_set_quality(&c, q < 1 ? 1 : q > 100 ? 100 : q, TRUE);
    /* At high qualities the colour keeps its full resolution (libjpeg
     * halves it both ways by default, which a quality near 1 should not). */
    if (quality >= 0.75)
        for (int i = 0; i < c.num_components; i++)
            c.comp_info[i].h_samp_factor = c.comp_info[i].v_samp_factor = 1;
    jpeg_start_compress(&c, TRUE);
    while (c.next_scanline < c.image_height) {
        JSAMPROW row = (JSAMPROW)(rgba + (size_t)c.next_scanline * (size_t)w * 4);
        jpeg_write_scanlines(&c, &row, 1);
    }
    jpeg_finish_compress(&c);
    buf = mem;
    jpeg_destroy_compress(&c);
    if (!buf || !n) {
        bb_host_free(buf);
        return false;
    }
    *out = buf;
    *len = n;
    return true;
}
#endif
