/*
 * JPEG through libjpeg on Linux (hostjpeg.c), as machine.h's image
 * decoder and encoder (macOS has ImageIO's, in BlueBoxHost).
 */
#ifndef HOSTJPEG_H
#define HOSTJPEG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A JPEG's pixels as RGBA rows (alpha 255; *rgba the host's, bb_host_malloc). */
bool hostjpeg_decode(const uint8_t *data, size_t len, uint8_t **rgba, int *w, int *h, void *ctx);
/* RGBA rows as a baseline JPEG at quality 0 to 1 (*out the host's, bb_host_malloc). */
bool hostjpeg_encode(const uint8_t *rgba, int w, int h, double quality, uint8_t **out, size_t *len, void *ctx);

#endif
