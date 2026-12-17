/*
 * r3d.h's host side where the host has no renderer (neither macOS's Metal
 * nor Linux's OpenGL): nothing renders, and QuickDraw 3D's and RAVE's
 * libraries aren't there (cfm.c asks r3d_available).
 */
#include <stddef.h>

#include "r3d.h"

#if !R3D_HOST

bool r3dh_available(void) { return false; }
bool r3dh_frame_make(int slot, int width, int height) { return false; }
void r3dh_frame_drop(int slot) {}
bool r3dh_frame_live(int slot) { return false; }
void r3dh_begin(int slot, const uint32_t *pixels, uint32_t clear_argb, float clear_z) {}
void r3dh_clear(int slot, int x0, int y0, int x1, int y1, bool color, uint32_t argb, bool depth, float z) {}
void r3dh_draw(int slot, const r3d_state *s, int primitive, const r3d_vertex *v, int count) {}
void r3dh_end(int slot, uint32_t *pixels) {}
void r3dh_end_late(int slot) {}
const uint32_t *r3dh_collect(int slot) { return NULL; }
void r3dh_read(int slot, uint32_t *pixels, float *depth) {}
void r3dh_write(int slot, const uint32_t *pixels, const float *depth) {}
bool r3dh_texture_make(int slot, int width, int height, const uint32_t *pixels, bool mipmap) { return false; }
void r3dh_texture_drop(int slot) {}
bool r3dh_texture_live(int slot) { return false; }
void r3dh_texture_read(int slot, uint32_t *pixels) {}
void r3dh_drop_all(void) {}
bool r3dh_frame_make_gl(int slot, int width, int height, bool stencil) { return false; }
void r3dh_gl_draw(int slot, const r3d_glstate *s, int primitive, const r3d_glvertex *v, int count) {}
void r3dh_flush_late(int slot) {}
void r3dh_read_stencil(int slot, uint8_t *stencil) {}
void r3dh_write_stencil(int slot, const uint8_t *stencil) {}
bool r3dh_texture_make_gl(int slot, int dims, int width, int height, int depth, int levels) { return false; }
void r3dh_texture_upload(int slot, int level, int x, int y, int z, int width, int height, int depth,
                         const uint32_t *pixels)
{
}
bool r3dh_gl_fetch(void) { return false; }
void r3dh_gl_set_fetch(bool fetch) {}
bool r3dh_can_show(void) { return false; }
void r3dh_use_display(void *egl) {}
int r3dh_end_shown(int slot, bool keep, const present_3d_place *p, const uint8_t *mask, int depth, int *ring)
{
    return -1;
}
void r3dh_shown_read(int slot, int ring, uint32_t *pixels) {}
void r3dh_shown_hide(int slot) {}
#endif
