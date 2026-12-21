/*
 * The host's 3D renderer, as QuickDraw 3D and RAVE draw through it: a
 * frame (a colour and a depth buffer), state, batches of triangles, lines
 * and points already in window coordinates, textures, and the frame read
 * back into host memory.  Everything before (transforming, lighting,
 * clipping) is the caller's, platform-neutral C; a host implements only
 * this: Metal on macOS (r3d_metal.m), OpenGL through EGL on Linux
 * (r3d_gl.c); elsewhere nothing (r3d_none.c).
 */
#ifndef R3D_H
#define R3D_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "present.h"

/* Whether this build has a host renderer (OpenGL's exports, AGL's
 * contexts and their hibernation are built on it; whether it works is
 * r3d_available's to say at run time). */
#if defined(__APPLE__) || defined(__linux__)
#define R3D_HOST 1
#else
#define R3D_HOST 0
#endif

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

/* Whether the host can render (Metal on macOS; OpenGL on Linux, if EGL
 * gives a context). */
bool r3d_available(void);

r3d_frame *r3d_frame_new(int width, int height);
void r3d_frame_free(r3d_frame *f);
/* A frame's slot, and the frame in a slot (NULL: none). */
int r3d_frame_slot(const r3d_frame *f);
r3d_frame *r3d_frame_at(int slot);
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
/* Finish the frame without reading it back, for the screen: the GPU draws
 * it and copies it into one of two buffers of the frame's own (*ring),
 * which the screen's presenter shows from (the GPU's presenter: Metal on
 * macOS, GTK's OpenGL on Linux) at place p, scaled as it says, where mask
 * (p->w * p->h bytes, a byte a pixel of the screen's rectangle) is not 0,
 * its colours as the screen's depth (16 or 32) keeps them.  keep: the
 * frame goes on after (OpenGL's, as r3d_flush_late).  1: shown so; 0:
 * ended but not shown (read it with r3d_shown_read); -1: nothing done,
 * where frames can't be shown so (no presenter on the renderer's display
 * or device). */
int r3d_end_shown(r3d_frame *f, bool keep, const present_3d_place *p, const uint8_t *mask, int depth, int *ring);
/* Whether frames can be shown so now. */
bool r3d_can_show(void);
/* Buffer ring of the frame (as r3d_end_shown left it) read back into
 * pixels (as r3d_begin's), when the guest's memory wants the frame. */
void r3d_shown_read(r3d_frame *f, int ring, uint32_t *pixels);
/* The frame no longer shown so (its pixels in the guest's memory now). */
void r3d_shown_hide(r3d_frame *f);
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

/* ---- OpenGL's draws (bbgl.c) ----
 *
 * Blue Box's OpenGL transforms and lights on the CPU and gives the GPU
 * vertices in clip space (OpenGL's: z from -w to w), which it clips,
 * divides and maps by the draw's viewport, with the fixed-function
 * fragment state of OpenGL 1.2 per draw: two texture units with their
 * environments, the colour sum, fog, the alpha, stencil and depth tests,
 * blending or a logical operation, masks, the scissor box and the polygon
 * stipple.  A logical operation and an index mask read the colour buffer
 * in the shader: the Apple GPUs' framebuffer fetch, or on others a copy
 * of the colour buffer made before the draws that need it. */
enum { R3D_GL_UNITS = 2, R3D_GL_CLIPS = 6 };

typedef struct {
    float pos[4];             /* clip space */
    float col[4], bcol[4];    /* the front and back colours */
    float spec[4], bspec[4];  /* the secondary colours; spec[3] the fog distance */
    float tex[R3D_GL_UNITS][4];
    float clip[R3D_GL_CLIPS]; /* the user clip planes' distances (inside: >= 0) */
} r3d_glvertex;

/* What a fragment is: drawn (textured by the units), a pixel rectangle's
 * (unit 0's texel is the colour), a bitmap's (the colour where unit 0's
 * texel has alpha), or a clear's (the colour as given, nothing else). */
enum { R3D_GL_DRAW, R3D_GL_IMAGE, R3D_GL_BITMAP, R3D_GL_CLEAR };
/* A unit's texture's base format, and its environment. */
enum { R3D_GL_ALPHA, R3D_GL_LUMINANCE, R3D_GL_LUMINANCE_ALPHA, R3D_GL_INTENSITY, R3D_GL_RGB, R3D_GL_RGBA };
enum { R3D_GL_MODULATE, R3D_GL_REPLACE, R3D_GL_DECAL, R3D_GL_BLEND, R3D_GL_ADD, R3D_GL_COMBINE };
/* GL 1.3's combiner (env R3D_GL_COMBINE): its functions, argument sources and
 * operands, below in OpenGL's order. */
enum {
    R3D_GL_C_REPLACE, R3D_GL_C_MODULATE, R3D_GL_C_ADD, R3D_GL_C_ADD_SIGNED,
    R3D_GL_C_INTERPOLATE, R3D_GL_C_SUBTRACT, R3D_GL_C_DOT3_RGB, R3D_GL_C_DOT3_RGBA
};
enum { R3D_GL_S_TEXTURE, R3D_GL_S_CONSTANT, R3D_GL_S_PRIMARY, R3D_GL_S_PREVIOUS };
enum { R3D_GL_O_COLOR, R3D_GL_O_ONE_MINUS_COLOR, R3D_GL_O_ALPHA, R3D_GL_O_ONE_MINUS_ALPHA };

typedef struct {
    int32_t texture;           /* r3d_texture_new_gl's, or 0: the unit off */
    uint8_t dims;              /* 2 or 3 */
    uint8_t base, env;         /* R3D_GL_ALPHA ..., R3D_GL_MODULATE ... */
    uint8_t min, mag;          /* OpenGL's filters: 0 nearest, 1 linear, 2-5 the mipmap ones in OpenGL's order */
    uint8_t wrap[3];           /* s, t, r: 0 repeat, 1 to the edge */
    /* The combiner (used when env is R3D_GL_COMBINE): its RGB and alpha
     * functions, each one's three arguments' sources and operands, and the
     * two scales applied after. */
    uint8_t combine_rgb, combine_alpha;  /* R3D_GL_C_REPLACE ... */
    uint8_t src_rgb[3], src_alpha[3];    /* R3D_GL_S_TEXTURE ... */
    uint8_t op_rgb[3], op_alpha[3];      /* R3D_GL_O_COLOR ... */
    float rgb_scale, alpha_scale;
    float env_color[4];
} r3d_glunit;

typedef struct {
    int32_t vx, vy, vw, vh;    /* the viewport, OpenGL's (from the bottom left) */
    float near, far;           /* the depth range */
    int32_t sx, sy, sw, sh;    /* the scissor box, when scissor */
    uint8_t scissor, mode;
    uint8_t depth_test, depth_func, depth_write; /* functions: OpenGL's less 0x0200 ... always 0x0207, less 0x200 */
    uint8_t stencil_test, stencil_func, stencil_ref, stencil_mask, stencil_write;
    uint8_t stencil_ops[3];    /* fail, depth fail, pass: 0 keep, 1 zero, 2 replace, 3 incr, 4 decr, 5 invert */
    uint8_t blend;
    uint16_t blend_src, blend_dst, blend_eq; /* OpenGL's factors and equation */
    float blend_color[4];
    uint8_t color_mask;        /* bits 0-3: red, green, blue, alpha written */
    uint8_t logic_op;          /* 0 none, else 1 + OpenGL's op from GL_CLEAR 0x1500 (blending off) */
    uint8_t index_masked, index_mask; /* colour index mode: the index's bits written, when not all */
    uint8_t alpha_func;        /* 0 none, else OpenGL's never 0x200 ... always 0x207, less 0x1FF */
    float alpha_ref;
    uint8_t cull;              /* 0 none, 1 front, 2 back, 3 both */
    uint8_t front_ccw, two_side, color_sum;
    uint8_t fog;               /* 0 none, 1 linear, 2 exp, 3 exp2 */
    float fog_color[4], fog_start, fog_end, fog_density;
    uint8_t stipple, point_smooth, clips, offset;
    float offset_factor, offset_units, point_size;
    r3d_glunit unit[R3D_GL_UNITS];
    uint32_t stipple_bits[32]; /* rows from the bottom, bit 31 the leftmost */
} r3d_glstate;

/* A frame for OpenGL: as r3d_frame_new, with a stencil buffer if asked;
 * begun at once (cleared to 0 and depth 1) and never ended: it goes on
 * from frame to frame, read with r3d_read and r3d_flush_late. */
r3d_frame *r3d_frame_new_gl(int width, int height, bool stencil);
void r3d_gl_draw(r3d_frame *f, const r3d_glstate *s, int primitive, const r3d_glvertex *v, int count);
/* The frame so far drawn and read back while the caller goes on, the frame
 * going on (as r3d_end_late, collected with r3d_collect). */
bool r3d_flush_late(r3d_frame *f);
/* The stencil buffer read back mid-frame (a byte a pixel, top row first),
 * or replaced for what is drawn after. */
void r3d_read_stencil(r3d_frame *f, uint8_t *stencil);
void r3d_write_stencil(r3d_frame *f, const uint8_t *stencil);
/* An OpenGL texture: 2D (depth 1) or 3D, its levels (each half the one
 * before, at least 1) filled by r3d_texture_upload: pixels as
 * r3d_texture_new's, width * height * depth of them, rows top first.
 * Its maker keeps the pixels (r3d_texture_derived). */
int r3d_texture_new_gl(int dims, int width, int height, int depth, int levels);
void r3d_texture_upload(int texture, int level, int x, int y, int z, int width, int height, int depth,
                        const uint32_t *pixels);

/* ---- The host's side (r3d_metal.m, r3d_gl.c), by the frame's or texture's slot ---- */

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
/* OpenGL's (see above). */
bool r3dh_frame_make_gl(int slot, int width, int height, bool stencil);
void r3dh_gl_draw(int slot, const r3d_glstate *s, int primitive, const r3d_glvertex *v, int count);
void r3dh_flush_late(int slot);
void r3dh_read_stencil(int slot, uint8_t *stencil);
void r3dh_write_stencil(int slot, const uint8_t *stencil);
bool r3dh_texture_make_gl(int slot, int dims, int width, int height, int depth, int levels);
void r3dh_texture_upload(int slot, int level, int x, int y, int z, int width, int height, int depth,
                         const uint32_t *pixels);
/* How logical operations and index masks read the colour buffer: true by
 * framebuffer fetch (where the GPU has it), false from a copy made before
 * the draws that need it (as on GPUs without it).  Fetch is the default;
 * BLUEBOX_GL_NOFETCH=1 starts with the copy, and the tests switch. */
bool r3dh_gl_fetch(void);
void r3dh_gl_set_fetch(bool fetch);
/* Frames shown on the GPU (r3d_end_shown; r3d_gl.c's and r3d_metal.m's,
 * false elsewhere). */
bool r3dh_can_show(void);
/* The host's EGL display (GDK's, before the machine runs): drawn on it from
 * the start, so a program's first frames can be shown so too. */
void r3dh_use_display(void *egl);
int r3dh_end_shown(int slot, bool keep, const present_3d_place *p, const uint8_t *mask, int depth, int *ring);
void r3dh_shown_read(int slot, int ring, uint32_t *pixels);
void r3dh_shown_hide(int slot);

#endif
