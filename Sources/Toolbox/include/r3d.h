/*
 * The host's 3D renderer, as QuickDraw 3D and RAVE draw through it: a
 * frame (a colour and a depth buffer), state, batches of triangles, lines
 * and points already in window coordinates, textures, and the frame read
 * back into host memory.  Everything before (transforming, lighting,
 * clipping) is the caller's, platform-neutral C; a host implements only
 * this: Metal on macOS (r3d_metal.m), OpenGL on Linux later.
 */
#ifndef R3D_H
#define R3D_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A vertex as RAVE's TQAVTexture has it: x and y in pixels from the
 * frame's top left, z from 0 (near) to 1 (far), invw 1/w for perspective
 * (1 for none).  Untextured, r g b a is the colour; textured, the colour
 * is the texel times kd plus ks (as RAVE's modulate), its alpha the
 * texel's times a.  u and v are the texture coordinates themselves (not
 * divided by w), 0 to 1 across the texture, v from its top.  fog is the
 * depth fog is reckoned by: 1/w (RAVE's 1/invW; QuickDraw 3D's camera
 * depth, 1 at yon), or z without perspective. */
typedef struct {
    float x, y, z, invw;
    float r, g, b, a;
    float u, v;
    float kd_r, kd_g, kd_b;
    float ks_r, ks_g, ks_b;
    float fog;
} r3d_vertex;

/* Depth tests: RAVE's kQAZFunction values. */
enum { R3D_Z_NONE = 0, R3D_Z_LT, R3D_Z_EQ, R3D_Z_LE, R3D_Z_GT, R3D_Z_NE, R3D_Z_GE, R3D_Z_TRUE, R3D_Z_FALSE };
/* Blending: none, or RAVE's three (premultiplied colours, colours
 * interpolated by their alpha, or OpenGL's source and destination
 * factors: blend_src and blend_dst, GL_ZERO, GL_ONE or GL_SRC_COLOR
 * 0x300 to GL_SRC_ALPHA_SATURATE 0x308). */
enum { R3D_BLEND_NONE = 0, R3D_BLEND_PREMULTIPLY, R3D_BLEND_INTERPOLATE, R3D_BLEND_GL };
/* Fog: RAVE's kQAFogMode values.  The fraction f of the colour kept
 * (the rest the fog's colour), at fog depth d: the vertex alpha (alpha
 * mode), (end - d) / (end - start), exp(-density d), exp(-(density d)^2). */
enum { R3D_FOG_NONE = 0, R3D_FOG_ALPHA, R3D_FOG_LINEAR, R3D_FOG_EXP, R3D_FOG_EXP2 };
/* Alpha tests: RAVE's kQAAlphaTest values (the fragment's alpha against
 * alpha_ref; a fragment failing is not drawn). */
enum { R3D_ALPHA_NONE = 0, R3D_ALPHA_LT, R3D_ALPHA_EQ, R3D_ALPHA_LE, R3D_ALPHA_GT, R3D_ALPHA_NE, R3D_ALPHA_GE,
       R3D_ALPHA_TRUE };
/* What a texel does (RAVE's kQATextureOp bits): modulate by kd (and add
 * ks), or decal (the texel over the colour by its alpha); 0 is the texel
 * alone. */
enum { R3D_TEXOP_MODULATE = 1, R3D_TEXOP_HIGHLIGHT = 2, R3D_TEXOP_DECAL = 4 };
enum { R3D_TRIANGLES, R3D_LINES, R3D_POINTS };

typedef struct {
    int zfunc;
    bool zwrite;
    int blend;
    int texture;      /* r3d_texture_new's, or 0 */
    int texop;
    bool linear;      /* bilinear filtering; else nearest */
    bool clamp_u, clamp_v;
    float size;       /* points' size in pixels */
    int blend_src, blend_dst; /* R3D_BLEND_GL's factors */
    int fog;                  /* R3D_FOG_ */
    float fog_start, fog_end, fog_density;
    float fog_rgb[3];
    int alpha_test; /* R3D_ALPHA_ */
    float alpha_ref;
} r3d_state;

typedef struct r3d_frame r3d_frame;

/* Whether the host can render (Metal on macOS; none on Linux yet). */
bool r3d_available(void);

r3d_frame *r3d_frame_new(int width, int height);
void r3d_frame_free(r3d_frame *f);
int r3d_frame_width(const r3d_frame *f);
int r3d_frame_height(const r3d_frame *f);
/* Start a frame: its colour buffer from pixels (width * height 32-bit
 * 0xAARRGGBB values, top row first) or, without them, cleared to
 * clear_argb; its depth buffer cleared to clear_z. */
void r3d_begin(r3d_frame *f, const uint32_t *pixels, uint32_t clear_argb, float clear_z);
/* Clear part of the frame mid-way (RAVE's clear calls): colour, depth or
 * both, x0 y0 x1 y1 in pixels. */
void r3d_clear(r3d_frame *f, int x0, int y0, int x1, int y1, bool color, uint32_t argb, bool depth, float z);
void r3d_draw(r3d_frame *f, const r3d_state *s, int primitive, const r3d_vertex *v, int count);
/* Finish the frame and read it into pixels (as r3d_begin's). */
void r3d_end(r3d_frame *f, uint32_t *pixels);

/* Finish the frame without waiting for it: the GPU draws it and reads it
 * back while the caller goes on, and r3d_collect waits for it then (the
 * frames so ended, oldest first, R3D_LATE_FRAMES at most; one more waits
 * for the oldest).  False if there is no host frame. */
bool r3d_end_late(r3d_frame *f);
/* The oldest frame r3d_end_late finished, waited for: its pixels (as
 * r3d_begin's), there until f ends two more frames late; NULL if none. */
const uint32_t *r3d_collect(r3d_frame *f);
/* Frames waiting to be shown (q3_pixels.c, lateframe.c): f's (NULL: all)
 * collected and shown now. */
void q3_late_finish(r3d_frame *f);
void q3_late_reset(void); /* a new machine: let go of, unshown */

/* Mid-frame: what has been drawn so far, its colours into pixels and its
 * depths (0 to 1) into depth (either may be NULL), the frame going on. */
void r3d_read(r3d_frame *f, uint32_t *pixels, float *depth);
/* Mid-frame: the colours, or the depths, replaced (either may be NULL),
 * for what is drawn after. */
void r3d_write(r3d_frame *f, const uint32_t *pixels, const float *depth);

/* A texture from width * height 0xAARRGGBB pixels, top row first; 0 if
 * it can't be made. */
int r3d_texture_new(int width, int height, const uint32_t *pixels, bool mipmap);
void r3d_texture_free(int texture);
/* A texture its maker makes again from the guest's own memory after
 * resuming (it lets go of it then): a snapshot need not carry it. */
void r3d_texture_derived(int texture);

/* Hibernating (r3d.c keeps the frames and textures with the machine):
 * before the snapshot, what the host has that the machine does not (a
 * frame's drawing so far, the textures' pixels) read back into it; after,
 * let go of again; resumed, the host's made again as each is used. */
void r3d_before_hibernate(void);
void r3d_after_hibernate(void);
void r3d_after_resume(void);
size_t r3d_saved_bytes(void);

/* ---- The host's side (r3d_metal.m), by the frame's or texture's slot ---- */

enum { R3D_MAX_FRAMES = 256, R3D_MAX_TEXTURES = 4096, R3D_LATE_FRAMES = 2 };

bool r3dh_available(void);
bool r3dh_frame_make(int slot, int width, int height);
void r3dh_frame_drop(int slot);
bool r3dh_frame_live(int slot);
void r3dh_begin(int slot, const uint32_t *pixels, uint32_t clear_argb, float clear_z);
void r3dh_clear(int slot, int x0, int y0, int x1, int y1, bool color, uint32_t argb, bool depth, float z);
void r3dh_draw(int slot, const r3d_state *s, int primitive, const r3d_vertex *v, int count);
void r3dh_end(int slot, uint32_t *pixels);
void r3dh_end_late(int slot);
const uint32_t *r3dh_collect(int slot);
void r3dh_read(int slot, uint32_t *pixels, float *depth);
void r3dh_write(int slot, const uint32_t *pixels, const float *depth);
bool r3dh_texture_make(int slot, int width, int height, const uint32_t *pixels, bool mipmap);
void r3dh_texture_drop(int slot);
bool r3dh_texture_live(int slot);
/* Level 0's pixels, as r3dh_texture_make was given them. */
void r3dh_texture_read(int slot, uint32_t *pixels);
/* Every frame and texture the host has, let go of. */
void r3dh_drop_all(void);

#endif
